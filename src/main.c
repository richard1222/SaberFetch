/* SaberFetch - a file downloader for PS3, by Richard (Saber).
 *
 * Add URLs with the on-screen keyboard or queue them in bulk from
 * USRDIR/links.txt; downloads run one at a time on a worker thread
 * with live progress and Range resume (.part files), landing in
 * /dev_hdd0/packages, /dev_hdd0/downloads, or a USB root.
 *
 * Structure follows Neon Lounge's proven frame loop: the OSK is
 * serviced on EVERY frame before the draw-suspended early-out,
 * because the VSH keyboard holds drawing suspended and can only
 * close when the app answers it. */
#include <SDL.h>
#include <io/pad.h>
#include <sysutil/sysutil.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "app.h"
#include "fetch_core.h"
#include "download.h"
#include "log.h"
#include "ui.h"
#include "display.h"
#include "runtime.h"
#include "osk.h"
#include <sys/process.h>

/* Round-3 fix (matches Neon Lounge): main() carries ~302 KB of
 * stack-resident Snap snapshots; the default primary-thread stack
 * is far smaller, so the process died in main's prologue call
 * sequence before its first statement could run. Give the primary
 * thread a 1 MB stack, exactly as Neon does. */
SYS_PROCESS_PARAM(1001, 0x100000);

/* Palette: deep navy + download-blue accent. */
#define COL_BG      0x0a1022
#define COL_PANEL   0x111c30
#define COL_ROWSEL  0x1d3a52
#define COL_ACCENT  0x38b6ff
#define COL_TEXT    0xf2f7ff
#define COL_MUTED   0x8fa3b8
#define COL_OK      0x76bc21
#define COL_FAIL    0xff5a4e
#define COL_WARN    0xffb84e

enum { B_UP=1,B_DOWN=2,B_LEFT=4,B_RIGHT=8,B_X=16,B_O=32,B_START=64,B_L1=128,B_R1=256,B_L2=512,B_R2=1024,B_TRI=2048,B_SQ=4096,B_SELECT=8192 };

static unsigned pad_buttons(void) {
    static unsigned held[7]; padInfo2 info; unsigned combined=0;
    memset(&info,0,sizeof(info));
    if(ioPadGetInfo2(&info)) return 0;
    for(int port=0;port<7;port++) {
        padData data; memset(&data,0,sizeof(data));
        if(!(info.port_status[port]&1)) { held[port]=0; continue; }
        if(ioPadGetData(port,&data)) { held[port]=0; continue; }
        if(data.len>0) held[port]=(data.BTN_UP?B_UP:0)|(data.BTN_DOWN?B_DOWN:0)|(data.BTN_LEFT?B_LEFT:0)|(data.BTN_RIGHT?B_RIGHT:0)|
        (data.BTN_CROSS?B_X:0)|(data.BTN_CIRCLE?B_O:0)|(data.BTN_START?B_START:0)|
        (data.BTN_L1?B_L1:0)|(data.BTN_R1?B_R1:0)|(data.BTN_L2?B_L2:0)|(data.BTN_R2?B_R2:0)|
        (data.BTN_TRIANGLE?B_TRI:0)|(data.BTN_SQUARE?B_SQ:0)|(data.BTN_SELECT?B_SELECT:0);
        combined|=held[port];
    }
    return combined;
}

static SfQueue  queue;
static Dl      *engine;
static int      selected;
static int      scroll_top;
static char     message[224];
static Uint32   message_until;
static int      defdest = SF_DEST_PACKAGES;
static char     osk_buf[SF_URL_MAX];

/* Speed estimate for the active entry. */
static int      spd_idx = -1;
static int64_t  spd_last_done;
static Uint32   spd_last_tick;
static double   spd_bps;

static void set_message(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    vsnprintf(message, sizeof(message), fmt, ap);
    va_end(ap);
    message_until = SDL_GetTicks() + 6000;
}

static void load_links(void) {
    FILE *f = fopen(SF_LINKS_PATH, "rb");
    if(!f) { set_message("No links.txt in USRDIR - TRI adds a URL by hand"); return; }
    size_t cap = 512 * 1024, len = 0;
    char *text = malloc(cap + 1);
    if(!text) { fclose(f); return; }
    size_t r;
    while(len < cap && (r = fread(text + len, 1, cap - len, f)) > 0) len += r;
    int truncated = (len == cap) && (fgetc(f) != EOF);
    fclose(f);
    text[len] = 0;
    /* Forgiving input hygiene: a UTF-8 BOM would poison the
     * first line, and an embedded NUL would silently cut the
     * rest of the file off from the C-string parser - turn NULs
     * into line breaks instead. */
    size_t start = 0;
    if(len >= 3 && (unsigned char)text[0] == 0xEF &&
       (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF) start = 3;
    for(size_t i = start; i < len; i++) if(text[i] == 0) text[i] = '\n';
    if(truncated) sf_log("links.txt: file larger than %u KB - tail ignored", (unsigned)(cap / 1024));
    SfParseStats st;
    dl_lock(engine);
    sf_links_parse(text + start, &queue, defdest, &st);
    dl_unlock(engine);
    free(text);
    sf_log("links.txt: +%d added, %d dup, %d invalid, %d overflow",
           st.added, st.duplicates, st.invalid, st.overflow);
    set_message("links.txt: %d added, %d duplicate, %d invalid", st.added, st.duplicates, st.invalid);
}

static const char *state_tag(SfState s) {
    switch(s) {
        case SF_ST_QUEUED:   return "QUEUED";
        case SF_ST_ACTIVE:   return "DOWNLD";
        case SF_ST_DONE:     return "DONE";
        case SF_ST_FAILED:   return "FAILED";
        case SF_ST_CANCELED: return "CANCEL";
        default:             return "?";
    }
}
static Uint32 state_color(SfState s) {
    switch(s) {
        case SF_ST_ACTIVE:   return COL_ACCENT;
        case SF_ST_DONE:     return COL_OK;
        case SF_ST_FAILED:   return COL_FAIL;
        case SF_ST_CANCELED: return COL_WARN;
        default:             return COL_MUTED;
    }
}

/* A snapshot of everything the frame needs, taken under the
 * engine lock so drawing never races the worker. */
typedef struct {
    int     count;
    int     current;
    int     running;
    SfEntry rows[SF_MAX_ENTRIES];
} Snap;

static void take_snap(Snap *s) {
    /* current/running come from dl_state(): the engine mutex is
     * non-recursive, so calling dl_current()/dl_get_running()
     * while holding dl_lock would deadlock the first frame. */
    dl_state(engine, &s->current, &s->running);
    dl_lock(engine);
    s->count = queue.count;
    memcpy(s->rows, queue.e, sizeof(SfEntry) * (size_t)queue.count);
    dl_unlock(engine);
}

static void draw(SDL_Surface *screen, const Snap *s) {
    ui_rect(screen, 0, 0, 1280, 720, COL_BG);
    ui_rect(screen, 0, 0, 1280, 64, COL_PANEL);
    ui_text(screen, 32, 8, 42, COL_TEXT, APP_NAME);
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "v%s - %s", APP_VERSION, APP_AUTHOR);
    ui_text(screen, 900, 22, 18, COL_MUTED, tmp);

    /* Status line. */
    const char *status = "Idle";
    if(s->current >= 0) status = "Downloading";
    else if(s->running) status = "Starting...";
    else {
        int done = 0;
        for(int i = 0; i < s->count; i++) if(s->rows[i].state == SF_ST_DONE) done++;
        if(s->count && done == s->count) status = "All downloads complete";
    }
    snprintf(tmp, sizeof(tmp), "%s   -   %d in queue   -   new downloads go to: %s",
             status, s->count, sf_dest_label(defdest));
    ui_text(screen, 32, 72, 18, COL_MUTED, tmp);

    /* Queue list. */
    const int y0 = 108, rowh = 46, visible = 9;
    if(s->count == 0) {
        ui_text(screen, 48, 150, 26, COL_TEXT, "Queue is empty.");
        ui_text(screen, 48, 200, 18, COL_MUTED, "Press TRI to type a URL, or put one URL per line in USRDIR/links.txt");
        ui_text(screen, 48, 228, 18, COL_MUTED, "and press START to load the file. X starts the downloads.");
    }
    for(int vi = 0; vi < visible; vi++) {
        int i = scroll_top + vi;
        if(i >= s->count) break;
        const SfEntry *e = &s->rows[i];
        int y = y0 + vi * rowh;
        if(i == selected) {
            ui_rect(screen, 28, y - 4, 1224, rowh - 4, COL_ROWSEL);
            ui_rect(screen, 28, y - 4, 5, rowh - 4, COL_ACCENT);
        }
        ui_text(screen, 48, y + 4, 18, state_color(e->state), state_tag(e->state));
        char name[80];
        snprintf(name, sizeof(name), "%s", e->filename);
        ui_text(screen, 150, y, 26, COL_TEXT, name);
        char sz[96], dsz[32], tsz[32];
        sf_format_size(dsz, sizeof(dsz), e->done);
        if(e->total >= 0) {
            sf_format_size(tsz, sizeof(tsz), e->total);
            snprintf(sz, sizeof(sz), "[%s] %s / %s", sf_dest_label(e->dest), dsz, tsz);
        } else {
            snprintf(sz, sizeof(sz), "[%s] %s", sf_dest_label(e->dest), dsz);
        }
        ui_text(screen, 880, y + 4, 18, COL_MUTED, sz);
    }

    /* Detail / progress block for the active or selected entry. */
    int di = s->current >= 0 ? s->current : selected;
    if(s->count > 0 && di >= 0 && di < s->count) {
        const SfEntry *e = &s->rows[di];
        ui_rect(screen, 28, 536, 1224, 92, COL_PANEL);
        char line[256];
        snprintf(line, sizeof(line), "%s", e->filename);
        ui_text(screen, 48, 544, 18, COL_TEXT, line);
        int pct = sf_percent(e->done, e->total);
        ui_rect(screen, 48, 574, 1184, 14, 0x060a14);
        if(pct > 0) ui_rect(screen, 48, 574, 1184 * pct / 100, 14, COL_ACCENT);
        char dsz[32], tsz[32];
        sf_format_size(dsz, sizeof(dsz), e->done);
        sf_format_size(tsz, sizeof(tsz), e->total);
        if(e->state == SF_ST_FAILED || e->state == SF_ST_CANCELED) {
            snprintf(line, sizeof(line), "%s: %s", state_tag(e->state), e->reason);
            ui_text(screen, 48, 596, 18, state_color(e->state), line);
        } else if(pct >= 0) {
            if(e->state == SF_ST_ACTIVE && spd_bps > 1.0)
                snprintf(line, sizeof(line), "%s / %s  (%d%%)  %.1f MB/s", dsz, tsz, pct, spd_bps / (1024.0 * 1024));
            else
                snprintf(line, sizeof(line), "%s / %s  (%d%%)", dsz, tsz, pct);
            ui_text(screen, 48, 596, 18, COL_MUTED, line);
        } else {
            snprintf(line, sizeof(line), "%s downloaded so far", dsz);
            ui_text(screen, 48, 596, 18, COL_MUTED, line);
        }
    }

    /* Transient message. */
    if(message[0] && SDL_GetTicks() < message_until)
        ui_text(screen, 32, 640, 18, COL_WARN, message);

    /* Footer. */
    ui_rect(screen, 0, 676, 1280, 44, COL_PANEL);
    ui_text(screen, 32, 688, 18, COL_MUTED,
            "TRI Add URL   X Start/Stop   CIR Cancel   SQU Retry   L1 Remove   L/R Dest   START Reload links   SEL Exit");
}

/* Present one frame and account for it: the first success is a
 * boot checkpoint, and failures are logged (bounded) instead of
 * silently discarded - the PCStream v1.10 freeze was exactly a
 * first-present failure whose return value nobody looked at. */
static void present_frame(int *first_frame, int *present_fails) {
    if(display_present() == 0) {
        if(!*first_frame) { *first_frame = 1; sf_log("boot: first frame presented"); }
        *present_fails = 0;
    } else {
        (*present_fails)++;
        if(*present_fails <= 5 || (*present_fails % 60) == 0)
            sf_log("present failed (%d consecutive)", *present_fails);
        SDL_Delay(50);
    }
}

/* First-minute heartbeat: proves the main loop is alive at
 * 1/2/5/10/20/30/60 s even if nothing else is happening. */
static void heartbeat(Uint32 boot_ticks, int *hb_idx) {
    static const Uint32 marks[] = { 1000, 2000, 5000, 10000, 20000, 30000, 60000 };
    Uint32 elapsed = SDL_GetTicks() - boot_ticks;
    while(*hb_idx < (int)(sizeof(marks) / sizeof(marks[0])) && elapsed >= marks[*hb_idx]) {
        sf_log("heartbeat: %u s", (unsigned)(marks[*hb_idx] / 1000));
        (*hb_idx)++;
    }
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    /* Boot checkpoints go through sf_log_boot (raw stdio, no SDL,
     * no lock) until SDL_Init is done: v1.00 called sf_log_init -
     * and with it SDL_CreateMutex/SDL_mutexP - BEFORE SDL_Init,
     * and died there on the console (black screen, no fetch.log
     * ever created, UI never appeared). Every init step leaves a
     * line, so any future startup death names its step. */
    sf_log_boot(SF_LOG_PATH, "main entered");
    sf_queue_init(&queue);
    if(SDL_Init(display_init_flags() | SDL_INIT_TIMER)) {
        sf_log_boot(SF_LOG_PATH, "SDL_Init FAILED");
        return 1;
    }
    sf_log_boot(SF_LOG_PATH, "SDL_Init ok");
    sf_log_init(SF_LOG_PATH);
    sf_log_rotate();
    sf_log("%s v%s starting", APP_NAME, APP_VERSION);

    if(runtime_init()) { sf_log("boot: runtime_init FAILED"); SDL_Quit(); return 4; }
    sf_log("boot: runtime ok");
    if(dl_net_init() != 0) sf_log("network init failed - downloads will error");
    else sf_log("boot: net ok");
    SDL_Surface *screen = display_open();
    if(!screen) { sf_log("boot: display_open FAILED"); display_close(); runtime_shutdown(); SDL_Quit(); return 2; }
    sf_log("boot: display ok");
    if(ui_font_open(SF_FONT_PATH)) { sf_log("boot: font FAILED"); display_close(); runtime_shutdown(); SDL_Quit(); return 3; }
    sf_log("boot: font ok");
    int pad_init = ioPadInit(7);
    if(pad_init != PAD_OK && (u32)pad_init != PAD_ERROR_ALREADY_INITIALIZED) {
        sf_log("boot: pad FAILED (%d)", pad_init);
        ui_font_close(); display_close(); runtime_shutdown(); SDL_Quit(); return 5;
    }
    sf_log("boot: pad ok");
    engine = dl_new(SF_CA_PATH);
    if(!engine) { sf_log("boot: engine FAILED"); ui_font_close(); display_close(); runtime_shutdown(); SDL_Quit(); return 6; }
    sf_log("boot: engine ok");
    dl_bind(engine, &queue);
    load_links();
    sf_log("ready");

    int running = 1;
    Uint32 boot_ticks = SDL_GetTicks();
    int hb_idx = 0;
    int first_frame = 0;
    int present_fails = 0;
    unsigned previous = 0;
    Uint32 repeat_at = 0;
    unsigned repeat_btn = 0;
    while(running) {
        SDL_Event event;
        sysUtilCheckCallback();
        while(SDL_PollEvent(&event)) if(event.type == SDL_QUIT) running = 0;
        if(!running || runtime_exit_requested()) break;

        /* The system keyboard is serviced on EVERY frame while it
         * is up, BEFORE the draw-suspended early-out (the Neon
         * 1.11 cancel freeze: the dialog can only close when the
         * app answers it, and a starved poll never answers). */
        if(sf_osk_is_open()) {
            if(sf_osk_enforce_deadline()) {
                set_message("%s", sf_osk_last_error());
            } else {
                int pr = sf_osk_poll(osk_buf, sizeof(osk_buf));
                if(pr == 1) {
                    char err[SF_REASON_MAX];
                    dl_lock(engine);
                    int idx = sf_queue_add(&queue, osk_buf, defdest, err, sizeof(err));
                    dl_unlock(engine);
                    if(idx >= 0) { char rd[SF_URL_MAX]; sf_url_redact(osk_buf, rd, sizeof(rd)); selected = idx; set_message("Added: %s", osk_buf); sf_log("added via OSK: %s", rd); }
                    else set_message("%s", err);
                } else if(pr == -1) {
                    set_message("Keyboard canceled");
                } else if(pr == -2) {
                    set_message("%s", sf_osk_last_error());
                }
            }
            if(!sf_osk_is_open()) {
                /* Dialog closed this frame: re-sync the pad state
                 * so the button that confirmed the keyboard is not
                 * seen as a fresh press by the main branch. */
                previous = pad_buttons();
            }
            Snap s; take_snap(&s);
            draw(screen, &s);
            present_frame(&first_frame, &present_fails);
            heartbeat(boot_ticks, &hb_idx);
            if(runtime_exit_requested()) break;
            SDL_Delay(16);
            continue;
        }

        if(runtime_draw_suspended()) {
            display_idle();
            SDL_Delay(50);
            continue;
        }

        /* Input with a simple hold-repeat for the d-pad. */
        unsigned now = pad_buttons();
        unsigned pressed = now & ~previous;
        Uint32 ticks = SDL_GetTicks();
        unsigned effective = pressed;
        if(now && now == previous && (now & (B_UP | B_DOWN))) {
            if(!repeat_btn) { repeat_btn = now; repeat_at = ticks + 350; }
            else if(ticks >= repeat_at) { effective |= now & (B_UP | B_DOWN); repeat_at = ticks + 90; }
        } else repeat_btn = 0;
        previous = now;

        Snap pre; take_snap(&pre);
        if(selected >= pre.count) selected = pre.count > 0 ? pre.count - 1 : 0;
        if(selected < 0) selected = 0;

        if(effective & B_UP)   { if(selected > 0) selected--; }
        if(effective & B_DOWN) { if(selected < pre.count - 1) selected++; }
        if(effective & (B_LEFT | B_RIGHT)) {
            dl_lock(engine);
            if(selected < queue.count && queue.e[selected].state == SF_ST_QUEUED) {
                int d = queue.e[selected].dest + ((effective & B_RIGHT) ? 1 : SF_DEST_COUNT - 1);
                queue.e[selected].dest = d % SF_DEST_COUNT;
            }
            dl_unlock(engine);
        }
        if(pressed & B_TRI) {
            if(sf_osk_open("https://") != 0 && sf_osk_last_error()[0])
                set_message("%s", sf_osk_last_error());
        }
        if(pressed & B_X) {
            int on = !dl_get_running(engine);
            dl_set_running(engine, on);
            set_message(on ? "Queue started" : "Queue stops after the current download");
        }
        if(pressed & B_O) {
            if(dl_current(engine) >= 0) { dl_cancel_current(engine); set_message("Canceling..."); }
        }
        if(pressed & B_SQ) {
            dl_lock(engine);
            if(selected < queue.count &&
               (queue.e[selected].state == SF_ST_FAILED || queue.e[selected].state == SF_ST_CANCELED)) {
                queue.e[selected].state = SF_ST_QUEUED;
                queue.e[selected].reason[0] = 0;
                set_message("Re-queued: %s", queue.e[selected].filename);
            }
            dl_unlock(engine);
        }
        if(pressed & B_L1) {
            /* The ACTIVE scan runs under the engine lock on purpose:
             * dl_current() checked outside the lock races the worker
             * starting a download, and removing an entry below the
             * active one would shift its index mid-transfer. */
            dl_lock(engine);
            int any_active = 0;
            for(int i = 0; i < queue.count; i++)
                if(queue.e[i].state == SF_ST_ACTIVE) any_active = 1;
            if(any_active) {
                set_message("Stop the download before editing the queue");
            } else if(selected < queue.count) {
                char nm[SF_NAME_MAX];
                snprintf(nm, sizeof(nm), "%s", queue.e[selected].filename);
                if(sf_queue_remove(&queue, selected) == 0) set_message("Removed: %s", nm);
            }
            dl_unlock(engine);
        }
        if(pressed & B_R1) {
            defdest = (defdest + 1) % SF_DEST_COUNT;
            set_message("New downloads go to: %s", sf_dest_label(defdest));
        }
        if(pressed & B_START) load_links();
        if(pressed & B_SELECT) break;

        /* Keep the selection in view. */
        if(selected < scroll_top) scroll_top = selected;
        if(selected >= scroll_top + 9) scroll_top = selected - 8;
        if(scroll_top < 0) scroll_top = 0;

        Snap s; take_snap(&s);
        /* Speed estimate from the active entry's counter. */
        if(s.current >= 0) {
            const SfEntry *e = &s.rows[s.current];
            if(spd_idx != s.current) { spd_idx = s.current; spd_last_done = e->done; spd_last_tick = ticks; spd_bps = 0; }
            else if(ticks - spd_last_tick >= 500) {
                double dt = (ticks - spd_last_tick) / 1000.0;
                double inst = (e->done - spd_last_done) / dt;
                spd_bps = spd_bps > 0 ? spd_bps * 0.5 + inst * 0.5 : inst;
                spd_last_done = e->done; spd_last_tick = ticks;
            }
        } else { spd_idx = -1; spd_bps = 0; }

        draw(screen, &s);
        present_frame(&first_frame, &present_fails);
        heartbeat(boot_ticks, &hb_idx);
        if(runtime_exit_requested()) break;
        SDL_Delay(16);
    }

    sf_log("exiting");
    if(sf_osk_is_open()) sf_osk_close();
    sf_osk_shutdown();
    dl_free(engine);            /* cancels any active download and joins */
    ui_font_close();
    display_close();
    runtime_shutdown();
    dl_net_shutdown();
    SDL_Quit();
    return 0;
}
