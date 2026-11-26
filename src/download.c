/* download.c - see download.h. The transfer core is plain libcurl
 * and compiles on the host too (SF_HOST, pthread shim) so the exact
 * code that runs on the console is exercised by the live host test
 * in tests/test_engine.c. Only the network bootstrap and the
 * thread/mutex primitives differ per platform. */
#ifdef SF_HOST
#define _DEFAULT_SOURCE 1   /* usleep/useconds_t under -std=c99 */
#endif
#include "download.h"
#include "app.h"
#include "log.h"
#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#ifdef SF_HOST
#include <pthread.h>
#include <unistd.h>
typedef pthread_mutex_t *SfMutex;
typedef pthread_t SfThread;
static SfMutex sf_mutex_new(void) { pthread_mutex_t *m = malloc(sizeof(*m)); if (m) pthread_mutex_init(m, NULL); return m; }
static void sf_mutex_free(SfMutex m) { if (m) { pthread_mutex_destroy(m); free(m); } }
static void sf_lock(SfMutex m) { pthread_mutex_lock(m); }
static void sf_unlock(SfMutex m) { pthread_mutex_unlock(m); }
static void sf_sleep_ms(int ms) { usleep((useconds_t)ms * 1000); }
#define SF_THREAD_FN void *
#define SF_THREAD_RET return NULL
#else
#include <SDL.h>
typedef SDL_mutex *SfMutex;
typedef SDL_Thread *SfThread;
static SfMutex sf_mutex_new(void) { return SDL_CreateMutex(); }
static void sf_mutex_free(SfMutex m) { if (m) SDL_DestroyMutex(m); }
static void sf_lock(SfMutex m) { SDL_LockMutex(m); }
static void sf_unlock(SfMutex m) { SDL_UnlockMutex(m); }
static void sf_sleep_ms(int ms) { SDL_Delay((Uint32)ms); }
#define SF_THREAD_FN int
#define SF_THREAD_RET return 0
#endif

#define SF_PATH_MAX 1024

struct Dl {
    SfMutex  lock;
    SfThread thread;
    SfQueue *q;                 /* borrowed, owned by the UI */
    char     ca_path[512];
    int      running;
    int      cancel;            /* cancel request for the active job */
    int      shutdown;
    int      current;           /* queue index being downloaded, -1 */
};

/* ---------------------------------------------------------------- */
/* Small helpers                                                     */
/* ---------------------------------------------------------------- */

static int64_t file_size_of(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0) return -1;
    return (int64_t)st.st_size;
}

static int dir_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

/* Host-test hook: SF_TEST_DEST redirects the Downloads destination
 * so tests/test_engine.c can run the unmodified transfer code
 * against a local server. Never set on the console build. */
static const char *engine_dest_dir(int dest)
{
#ifdef SF_HOST
    if (dest == SF_DEST_DOWNLOADS) {
        const char *t = getenv("SF_TEST_DEST");
        if (t && t[0]) return t;
    }
#endif
    return sf_dest_dir(dest);
}

/* ---------------------------------------------------------------- */
/* Transfer                                                          */
/* ---------------------------------------------------------------- */

typedef struct {
    Dl     *d;
    int     idx;
    FILE   *f;
    int64_t base;        /* resume offset in effect (bytes already on disk) */
    int64_t session;     /* bytes written by this transfer */
    int64_t hdr_total;   /* total from the final response headers, -1 ? */
    long    resp_code;   /* status code of the response being received */
    int64_t resp_cl;     /* Content-Length of the current response, -1 */
    int64_t range_total; /* total from Content-Range, -1 */
    int64_t range_start; /* start from Content-Range, -1 */
    int     write_error;
    int     range_bad;   /* 206 arrived for a range we did not ask for */
    int     restarted;   /* server ignored our Range: truncated in place */
    int     saw_body;
    char    part_path[SF_PATH_MAX];
} Xfer;

static int xfer_canceled(Xfer *x)
{
    sf_lock(x->d->lock);
    int c = x->d->cancel;
    sf_unlock(x->d->lock);
    return c;
}

static void xfer_publish(Xfer *x)
{
    sf_lock(x->d->lock);
    if (x->d->q && x->idx >= 0 && x->idx < x->d->q->count) {
        SfEntry *e = &x->d->q->e[x->idx];
        e->done = x->base + x->session;
        if (x->hdr_total >= 0) e->total = x->hdr_total;
    }
    sf_unlock(x->d->lock);
}

/* Case-insensitive "Name:" prefix match on a header line. */
static int header_is(const char *line, const char *name)
{
    size_t n = strlen(name);
    for (size_t i = 0; i < n; i++) {
        char a = line[i], b = name[i];
        if (a >= 'A' && a <= 'Z') a += 32;
        if (b >= 'A' && b <= 'Z') b += 32;
        if (a != b) return 0;
    }
    return line[n] == ':';
}

static int64_t parse_i64(const char *s)
{
    while (*s == ' ' || *s == '\t') s++;
    if (!*s || *s == '*') return -1;
    char *end = NULL;
    long long v = strtoll(s, &end, 10);
    if (end == s || v < 0) return -1;
    /* Trailing garbage ("123abc") means the header is not what it
     * claims to be: refuse the value rather than trusting half. */
    if (*end && *end != ' ' && *end != '\t' && *end != '\r' && *end != '\n')
        return -1;
    /* A server lying about sizes by orders of magnitude past any
     * real file (strtoll also clamps overflows to LLONG_MAX) is
     * treated as "unknown" so the size check cannot be weaponized
     * into failing every download at 100%. */
    if (v > ((long long)1 << 62)) return -1;
    return (int64_t)v;
}

static size_t header_cb(char *ptr, size_t size, size_t nmemb, void *userdata)
{
    Xfer *x = (Xfer *)userdata;
    size_t len = size * nmemb;
    char line[512];
    size_t n = len < sizeof(line) - 1 ? len : sizeof(line) - 1;
    memcpy(line, ptr, n);
    line[n] = 0;
    if (strncmp(line, "HTTP/", 5) == 0) {
        /* A new response in the chain (redirect hop or the final
         * one): reset per-response capture so only the final
         * response's numbers survive. */
        long code = 0;
        const char *sp = strchr(line, ' ');
        if (sp) code = strtol(sp + 1, NULL, 10);
        x->resp_code = code;
        x->resp_cl = -1;
        x->range_total = -1;
        x->range_start = -1;
        x->hdr_total = -1;
    } else if (header_is(line, "Content-Length")) {
        x->resp_cl = parse_i64(strchr(line, ':') + 1);
    } else if (header_is(line, "Content-Range")) {
        /* "bytes <a>-<b>/<total>" - total may be '*'. The START
         * is captured too: a 206 for a range other than the one
         * requested would silently corrupt the file if appended,
         * so write_cb refuses it. */
        const char *colon = strchr(line, ':');
        if (colon) {
            const char *p = colon + 1;
            while (*p == ' ') p++;
            if (strncmp(p, "bytes", 5) == 0) {
                p += 5;
                while (*p == ' ') p++;
                /* The start is followed by '-', so it cannot go
                 * through parse_i64 (which rightly rejects
                 * trailing junk on a whole-value header). */
                char *end = NULL;
                long long v = strtoll(p, &end, 10);
                if (end != p && v >= 0 && v <= ((long long)1 << 62))
                    x->range_start = (int64_t)v;
            }
        }
        const char *slash = strrchr(line, '/');
        if (slash) x->range_total = parse_i64(slash + 1);
    }
    /* Recompute the expected total from the freshest facts. */
    if (x->resp_code == 206) {
        if (x->range_total >= 0) x->hdr_total = x->range_total;
        else if (x->resp_cl >= 0) x->hdr_total = x->base + x->resp_cl;
    } else if (x->resp_code == 200) {
        if (x->resp_cl >= 0) x->hdr_total = x->resp_cl;
    }
    return len;
}

static size_t write_cb(void *ptr, size_t size, size_t nmemb, void *userdata)
{
    Xfer *x = (Xfer *)userdata;
    size_t bytes = size * nmemb;
    /* Bodies of non-data responses (404 pages, and especially a
     * 416 error page answering a resume) are consumed and dropped:
     * writing them would poison the .part they land in. */
    if (x->resp_code != 200 && x->resp_code != 206) return bytes;
    if (!x->saw_body) {
        x->saw_body = 1;
        /* A 206 must be for the range we asked for. A server (or
         * a middlebox) answering with a different range - or a
         * 206 with no Content-Range at all - would corrupt the
         * file silently if appended; refuse the body instead. */
        if (x->resp_code == 206 && x->range_start != x->base) {
            x->range_bad = 1;
            return 0;
        }
        /* Range-ignored guard: we asked to resume but the server
         * is sending the whole file (200). Never append a full
         * body to a partial file - truncate and start over in
         * place. (libcurl may also fail this with a range error
         * first; both paths are handled.) */
        if (x->base > 0 && x->resp_code == 200) {
            fclose(x->f);
            x->f = fopen(x->part_path, "wb");
            if (!x->f) { x->write_error = 1; return 0; }
            x->base = 0;
            x->restarted = 1;
            sf_log("dl: server ignored Range, restarting in place");
        }
    }
    if (!x->f) { x->write_error = 1; return 0; }
    size_t w = fwrite(ptr, 1, bytes, x->f);
    if (w != bytes) { x->write_error = 1; return 0; }   /* disk full etc. */
    x->session += (int64_t)w;
    return w;
}

static int progress_cb(void *clientp, curl_off_t dltotal, curl_off_t dlnow,
                       curl_off_t ultotal, curl_off_t ulnow)
{
    (void)ultotal; (void)ulnow;
    Xfer *x = (Xfer *)clientp;
    /* Derive the total from curl's counters only once the first
     * body byte has settled the resume question: before that, a
     * Range-ignoring server's full-size dltotal would be added to
     * the stale resume base and poison hdr_total permanently. */
    if (x->hdr_total < 0 && dltotal > 0 && (x->saw_body || x->base == 0))
        x->hdr_total = x->base + (int64_t)dltotal;
    xfer_publish(x);
    (void)dlnow;
    return xfer_canceled(x) ? 1 : 0;
}

static CURL *easy_new(Dl *d, const char *url, char *errbuf)
{
    int is_https = url && strncasecmp(url, "https://", 8) == 0;
    /* Fail closed: an https transfer with no CA bundle to verify
     * against is refused here, not silently downgraded to
     * unverified by a caller that forgot the bundle. */
    if (is_https && !d->ca_path[0]) return NULL;
    CURL *c = curl_easy_init();
    if (!c) return NULL;
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_ERRORBUFFER, errbuf);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_MAXREDIRS, 10L);
    /* Only http/https, ever - including after redirects. A user
     * URL (or a redirect) pointing at file://, ftp:// etc. is
     * refused by curl itself. An https URL may not be redirected
     * down to plaintext http: that would void the TLS integrity
     * of a file the user is about to install. */
    /* (The long-form options are "deprecated" in host curl 7.85+
     * headers in favor of _STR strings, but they are the only form
     * the PS3 portlib curl understands; the pragma keeps the host
     * -Werror build quiet without changing behavior anywhere.) */
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif
    curl_easy_setopt(c, CURLOPT_PROTOCOLS, (long)(CURLPROTO_HTTP | CURLPROTO_HTTPS));
    curl_easy_setopt(c, CURLOPT_REDIR_PROTOCOLS,
                     is_https ? (long)CURLPROTO_HTTPS
                              : (long)(CURLPROTO_HTTP | CURLPROTO_HTTPS));
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
    curl_easy_setopt(c, CURLOPT_USERAGENT, SF_USER_AGENT);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 512L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 30L);
    /* TLS is verified against the bundled CA, never skipped.
     * Plain http simply has nothing to verify. */
    if (d->ca_path[0]) {
        curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 1L);
        curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 2L);
        curl_easy_setopt(c, CURLOPT_CAINFO, d->ca_path);
    }
    return c;
}

/* HEAD probe used only after a 416: learn the remote total so the
 * resume decision can tell "already complete" from "stale part".
 * Returns the total, -1 when the probe says nothing usable, or
 * -2 when the user canceled during the probe. The probe carries
 * the progress callback so cancel reaches it too. */
static int64_t probe_total(Dl *d, const char *url)
{
    char errbuf[CURL_ERROR_SIZE] = "";
    CURL *c = easy_new(d, url, errbuf);
    if (!c) return -1;
    Xfer x;
    memset(&x, 0, sizeof(x));
    x.d = d; x.idx = -1; x.hdr_total = -1; x.resp_cl = -1; x.range_total = -1; x.range_start = -1;
    curl_easy_setopt(c, CURLOPT_NOBODY, 1L);
    curl_easy_setopt(c, CURLOPT_HEADERFUNCTION, header_cb);
    curl_easy_setopt(c, CURLOPT_HEADERDATA, &x);
    curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, progress_cb);
    curl_easy_setopt(c, CURLOPT_XFERINFODATA, &x);
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
    CURLcode rc = curl_easy_perform(c);
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(c);
    if (rc == CURLE_ABORTED_BY_CALLBACK) return -2;
    if (rc != CURLE_OK || code != 200) return -1;
    return x.resp_cl;
}

/* One entry's transfer. Returns 0 done, 1 canceled, -1 failed
 * (reason filled). Runs on the worker thread. */
static int transfer(Dl *d, int idx, char *reason, size_t rcap)
{
    char url[SF_URL_MAX], filename[SF_NAME_MAX];
    int dest;
    sf_lock(d->lock);
    if (!d->q || idx < 0 || idx >= d->q->count) {
        sf_unlock(d->lock);
        snprintf(reason, rcap, "Queue changed under the download");
        return -1;
    }
    SfEntry *e0 = &d->q->e[idx];
    snprintf(url, sizeof(url), "%s", e0->url);
    snprintf(filename, sizeof(filename), "%s", e0->filename);
    dest = e0->dest;
    sf_unlock(d->lock);

    /* USB sticks enumerate as /dev_usb000, /dev_usb001, ... -
     * use the first one that actually exists. */
    char usb_dir[32];
    const char *dir = engine_dest_dir(dest);
    if (dest == SF_DEST_USB) {
        dir = NULL;
        for (int n = 0; n < 8 && !dir; n++) {
            snprintf(usb_dir, sizeof(usb_dir), "/dev_usb%03d", n);
            if (dir_exists(usb_dir)) dir = usb_dir;
        }
        if (!dir) {
            snprintf(reason, rcap, "USB device not found");
            return -1;
        }
    }
    mkdir(dir, 0777);   /* fine if it already exists */

    char final_path[SF_PATH_MAX], part_path[SF_PATH_MAX];
    if (sf_path_join(final_path, sizeof(final_path), dir, filename) != 0) {
        snprintf(reason, rcap, "Destination path too long");
        return -1;
    }
    if (snprintf(part_path, sizeof(part_path), "%s.part", final_path) >= (int)sizeof(part_path)) {
        snprintf(reason, rcap, "Destination path too long");
        return -1;
    }

    int64_t part_size = file_size_of(part_path);
    if (part_size < 0) part_size = 0;
    int restarted_once = 0;

    for (int attempt = 0; attempt < 3; attempt++) {
        sf_lock(d->lock);
        int pre_cancel = d->cancel;
        sf_unlock(d->lock);
        if (pre_cancel) { snprintf(reason, rcap, "Canceled"); return 1; }
        char errbuf[CURL_ERROR_SIZE] = "";
        CURL *c = easy_new(d, url, errbuf);
        if (!c) { snprintf(reason, rcap, "Could not start the download"); return -1; }

        Xfer x;
        memset(&x, 0, sizeof(x));
        x.d = d; x.idx = idx; x.hdr_total = -1; x.resp_cl = -1; x.range_total = -1; x.range_start = -1;
        snprintf(x.part_path, sizeof(x.part_path), "%s", part_path);
        x.base = part_size;

        x.f = fopen(part_path, part_size > 0 ? "ab" : "wb");
        if (!x.f) {
            curl_easy_cleanup(c);
            snprintf(reason, rcap, "Could not create the file (disk full?)");
            return -1;
        }
        if (part_size > 0)
            curl_easy_setopt(c, CURLOPT_RESUME_FROM_LARGE, (curl_off_t)part_size);
        curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, write_cb);
        curl_easy_setopt(c, CURLOPT_WRITEDATA, &x);
        curl_easy_setopt(c, CURLOPT_HEADERFUNCTION, header_cb);
        curl_easy_setopt(c, CURLOPT_HEADERDATA, &x);
        curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, progress_cb);
        curl_easy_setopt(c, CURLOPT_XFERINFODATA, &x);
        curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);

        char redacted[SF_URL_MAX];
        sf_url_redact(url, redacted, sizeof(redacted));
        sf_log("dl: %s -> %s (resume from %lld)", redacted, part_path, (long long)part_size);
        CURLcode rc = curl_easy_perform(c);
        long code = 0;
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
        curl_easy_cleanup(c);
        /* A close-time flush failure (disk filled in the stdio
         * tail) is a write failure even when every fwrite and the
         * transfer itself reported success. */
        int close_failed = 0;
        if (x.f) { close_failed = fclose(x.f) != 0; x.f = NULL; }
        if (close_failed && !x.write_error) x.write_error = 1;
        xfer_publish(&x);

        if (xfer_canceled(&x)) { snprintf(reason, rcap, "Canceled"); return 1; }
        if (x.range_bad) {
            snprintf(reason, rcap, "Server answered with the wrong range");
            return -1;
        }
        if (rc == CURLE_OK && x.write_error) {
            snprintf(reason, rcap, "Write failed - disk full?");
            return -1;
        }

        /* 416 / range refusal with a partial on disk: ask the
         * server how big the file actually is before deciding.
         * Already-complete partials are finished, not deleted. */
        if ((rc == CURLE_RANGE_ERROR || code == 416) && part_size > 0 && !restarted_once) {
            int64_t total = probe_total(d, url);
            if (total == -2 || xfer_canceled(&x)) {
                snprintf(reason, rcap, "Canceled");
                return 1;
            }
            SfResume dec = sf_resume_decide(part_size, total);
            sf_log("dl: range refused (rc=%d http=%ld), probe total=%lld, decision=%d",
                   (int)rc, code, (long long)total, (int)dec);
            if (dec == SF_RESUME_COMPLETE) {
                rc = CURLE_OK; code = 200;
                x.hdr_total = total;
                goto verify;    /* the .part already IS the file */
            }
            remove(part_path);
            part_size = 0;
            restarted_once = 1;
            continue;           /* one fresh retry */
        }
        if (rc == CURLE_RANGE_ERROR) {
            snprintf(reason, rcap, "Server does not support resume");
            return -1;
        }
        if (rc == CURLE_ABORTED_BY_CALLBACK) { snprintf(reason, rcap, "Canceled"); return 1; }
        if (rc != CURLE_OK) {
            if (x.write_error)
                snprintf(reason, rcap, "Write failed - disk full?");
            else if (rc == CURLE_OPERATION_TIMEDOUT)
                snprintf(reason, rcap, "Connection stalled or timed out");
            else
                snprintf(reason, rcap, "Network error: %s", errbuf[0] ? errbuf : "unknown");
            return -1;
        }
        if (code != 200 && code != 206) {
            /* The .part holds an error page, not file data:
             * keeping it would poison any later resume. */
            remove(part_path);
            snprintf(reason, rcap, "Server returned HTTP %ld", code);
            return -1;
        }

        /* An empty answer to a resume request (no body bytes at
         * all) with no known total is indistinguishable from a
         * finished file - refuse rather than rename what may be
         * a truncated download. The 416-probe path above jumps
         * straight to verify: and never lands here. */
        if (x.session == 0 && part_size > 0) {
            snprintf(reason, rcap, "Server returned no data");
            return -1;
        }

    verify:
        {
            int64_t actual = file_size_of(part_path);
            int64_t expected = x.hdr_total;
            if (expected >= 0 && actual != expected) {
                snprintf(reason, rcap, "Incomplete download (%lld of %lld bytes)",
                         (long long)actual, (long long)expected);
                return -1;      /* .part kept: a retry resumes it */
            }
            /* Move into place. An existing final file is replaced
             * (it is the same download finished earlier or an old
             * copy the user asked to fetch again) - but park it as
             * .old first, so a failed rename cannot destroy the
             * previously good copy. */
            char bak_path[SF_PATH_MAX];
            int have_old = 0;
            if (file_size_of(final_path) >= 0 &&
                snprintf(bak_path, sizeof(bak_path), "%s.old", final_path) < (int)sizeof(bak_path)) {
                remove(bak_path);
                have_old = rename(final_path, bak_path) == 0;
                if (!have_old) remove(final_path);
            } else if (file_size_of(final_path) >= 0) {
                remove(final_path);
            }
            if (rename(part_path, final_path) != 0) {
                if (have_old) rename(bak_path, final_path);
                snprintf(reason, rcap, "Could not move the finished file into place");
                return -1;
            }
            if (have_old) remove(bak_path);
            sf_lock(d->lock);
            if (d->q && idx < d->q->count) {
                d->q->e[idx].done = actual;
                if (expected >= 0) d->q->e[idx].total = expected;
            }
            sf_unlock(d->lock);
            sf_log("dl: done %s (%lld bytes)", final_path, (long long)actual);
            return 0;
        }
    }
    snprintf(reason, rcap, "Download failed after retries");
    return -1;
}

/* ---------------------------------------------------------------- */
/* Worker                                                            */
/* ---------------------------------------------------------------- */

static SF_THREAD_FN worker_main(void *arg)
{
    Dl *d = (Dl *)arg;
    for (;;) {
        sf_lock(d->lock);
        int shutdown = d->shutdown;
        int idx = -1;
        if (!shutdown && d->running && d->q) idx = sf_queue_next(d->q);
        if (idx >= 0) {
            d->current = idx;
            d->cancel = 0;
            d->q->e[idx].state = SF_ST_ACTIVE;
        }
        sf_unlock(d->lock);
        if (shutdown) break;
        if (idx < 0) { sf_sleep_ms(60); continue; }

        char reason[SF_REASON_MAX] = "";
        int rc = transfer(d, idx, reason, sizeof(reason));

        sf_lock(d->lock);
        if (d->q && idx < d->q->count) {
            SfEntry *e = &d->q->e[idx];
            if (rc == 0) { e->state = SF_ST_DONE; e->reason[0] = 0; }
            else if (rc == 1) { e->state = SF_ST_CANCELED; snprintf(e->reason, sizeof(e->reason), "%s", reason); }
            else { e->state = SF_ST_FAILED; snprintf(e->reason, sizeof(e->reason), "%s", reason); }
        }
        if (rc == 1) d->running = 0;    /* a cancel stops the run */
        d->current = -1;
        d->cancel = 0;
        sf_unlock(d->lock);
        if (rc != 0 && rc != 1) sf_log("dl: failed: %s", reason);
    }
    SF_THREAD_RET;
}

/* ---------------------------------------------------------------- */
/* Public API                                                        */
/* ---------------------------------------------------------------- */

Dl *dl_new(const char *ca_path)
{
    Dl *d = calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->lock = sf_mutex_new();
    if (!d->lock) { free(d); return NULL; }
    d->current = -1;
    if (ca_path) snprintf(d->ca_path, sizeof(d->ca_path), "%s", ca_path);
#ifdef SF_HOST
    if (pthread_create(&d->thread, NULL, worker_main, d) != 0) {
        sf_mutex_free(d->lock); free(d); return NULL;
    }
#else
    d->thread = SDL_CreateThread(worker_main, "SaberFetch dl", d);
    if (!d->thread) { sf_mutex_free(d->lock); free(d); return NULL; }
#endif
    return d;
}

void dl_free(Dl *d)
{
    if (!d) return;
    sf_lock(d->lock);
    d->shutdown = 1;
    d->cancel = 1;
    d->running = 0;
    sf_unlock(d->lock);
#ifdef SF_HOST
    pthread_join(d->thread, NULL);
#else
    SDL_WaitThread(d->thread, NULL);
#endif
    sf_mutex_free(d->lock);
    free(d);
}

void dl_bind(Dl *d, SfQueue *q)
{
    if (!d) return;
    sf_lock(d->lock);
    d->q = q;
    sf_unlock(d->lock);
}

void dl_lock(Dl *d) { if (d) sf_lock(d->lock); }
void dl_unlock(Dl *d) { if (d) sf_unlock(d->lock); }

void dl_set_running(Dl *d, int on)
{
    if (!d) return;
    sf_lock(d->lock);
    d->running = on ? 1 : 0;
    sf_unlock(d->lock);
}

int dl_get_running(Dl *d)
{
    if (!d) return 0;
    sf_lock(d->lock);
    int r = d->running;
    sf_unlock(d->lock);
    return r;
}

int dl_current(Dl *d)
{
    if (!d) return -1;
    sf_lock(d->lock);
    int cur = d->current;
    sf_unlock(d->lock);
    return cur;
}

/* Read current+running under ONE lock acquisition. The engine
 * mutex is NOT recursive (SDL/lwmutex on the console, plain
 * pthread mutex on host): callers holding dl_lock() must never
 * call dl_current()/dl_get_running() - that deadlocks on the
 * first frame. Snapshot code uses this instead. */
void dl_state(Dl *d, int *current, int *running)
{
    int cur = -1, run = 0;
    if (d) {
        sf_lock(d->lock);
        cur = d->current;
        run = d->running;
        sf_unlock(d->lock);
    }
    if (current) *current = cur;
    if (running) *running = run;
}

void dl_cancel_current(Dl *d)
{
    if (!d) return;
    sf_lock(d->lock);
    if (d->current >= 0) d->cancel = 1;
    d->running = 0;
    sf_unlock(d->lock);
}

/* ---------------------------------------------------------------- */
/* Network bootstrap                                                 */
/* ---------------------------------------------------------------- */

static int net_ready;

#ifdef SF_HOST
int dl_net_init(void)
{
    if (net_ready) return 0;
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) return -1;
    net_ready = 1;
    return 0;
}
void dl_net_shutdown(void)
{
    if (!net_ready) return;
    curl_global_cleanup();
    net_ready = 0;
}
#else
#include <net/net.h>
#include <net/netctl.h>
#include <unistd.h>
int dl_net_init(void)
{
    if (net_ready) return 0;
    if (netInitialize() != 0) return -1;
    if (netCtlInit() != 0) { netFinalizeNetwork(); return -1; }
    /* Best effort: give DHCP a few seconds to land an address
     * instead of failing the first download on a cold boot. */
    for (int i = 0; i < 50; i++) {
        s32 state = 0;
        if (netCtlGetState(&state) != 0) break;
        if (state == NET_CTL_STATE_IPObtained || state == NET_CTL_STATE_Disconnected) break;
        usleep(100000);
    }
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
        netCtlTerm(); netFinalizeNetwork(); return -1;
    }
    net_ready = 1;
    return 0;
}
void dl_net_shutdown(void)
{
    if (!net_ready) return;
    curl_global_cleanup();
    netCtlTerm();
    netFinalizeNetwork();
    net_ready = 0;
}
#endif
