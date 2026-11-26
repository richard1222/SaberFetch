#define _DEFAULT_SOURCE   /* localtime_r under -std=c99 on host */
#include "log.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/* sf_log is called from the worker thread, the UI thread and
 * sysutil callbacks. Without a lock, two appends can interleave
 * mid-line (and localtime's static buffer can tear). The mutex
 * is created in sf_log_init.
 *
 * HARD RULE (v1.00 black-screen fix): sf_log_init must only be
 * called AFTER SDL_Init. The first build called it as the very
 * first statement of main(), so SDL_CreateMutex/SDL_mutexP ran
 * before SDL_Init - and the process died/hung there on the
 * console: no fetch.log was ever created, the display was never
 * configured, and the UI never appeared. Both working sibling
 * apps (Neon Lounge, Controller Tester) only ever touch SDL
 * after SDL_Init. Pre-init boot checkpoints therefore use
 * sf_log_boot() below: raw stdio, no SDL, no lock - safe while
 * the process is still single-threaded. */
#ifdef SF_HOST
#include <pthread.h>
static pthread_mutex_t *log_lock;
#else
#include <SDL.h>
static SDL_mutex *log_lock;
#endif

static char log_path[512];
static unsigned log_calls;

static void lock_acquire(void)
{
    if (!log_lock) return;
#ifdef SF_HOST
    pthread_mutex_lock(log_lock);
#else
    SDL_mutexP(log_lock);
#endif
}

static void lock_release(void)
{
    if (!log_lock) return;
#ifdef SF_HOST
    pthread_mutex_unlock(log_lock);
#else
    SDL_mutexV(log_lock);
#endif
}

void sf_log_init(const char *path)
{
    if (path) snprintf(log_path, sizeof(log_path), "%s", path);
    else log_path[0] = 0;
    if (!log_lock) {
#ifdef SF_HOST
        static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
        log_lock = &m;
#else
        log_lock = SDL_CreateMutex();
#endif
    }
}

/* Boot checkpoint writer: plain fopen/fprintf/fflush/fclose with
 * NO SDL call and NO lock anywhere in the path, so it is safe as
 * the literal first statement of main() and after any later init
 * step. If a future build dies during startup, the last boot
 * line in the log names the step that killed it. */
void sf_log_boot(const char *path, const char *line)
{
    if (!path || !path[0] || !line) return;
    FILE *f = fopen(path, "a");
    if (!f) return;
    time_t now = time(NULL);
    struct tm lt;
    if (localtime_r(&now, &lt))
        fprintf(f, "[%02d:%02d:%02d] ", lt.tm_hour, lt.tm_min, lt.tm_sec);
    fputs("boot: ", f);
    fputs(line, f);
    fputc('\n', f);
    fflush(f);
    fclose(f);
}

static long log_size(void)
{
    FILE *f = fopen(log_path, "rb");
    if (!f) return -1;
    long size = -1;
    if (fseek(f, 0, SEEK_END) == 0) size = ftell(f);
    fclose(f);
    return size;
}

static void rotate_locked(void)
{
    if (log_size() < SF_LOG_MAX_BYTES) return;
    char old[560];
    snprintf(old, sizeof(old), "%s.old", log_path);
    remove(old);
    rename(log_path, old);
}

void sf_log(const char *fmt, ...)
{
    if (!log_path[0]) return;
    lock_acquire();
    /* Startup rotation alone would let one very long session
     * outgrow the cap; re-check cheaply every 128 lines. */
    if ((++log_calls & 127) == 0) rotate_locked();
    FILE *f = fopen(log_path, "a");
    if (f) {
        time_t now = time(NULL);
        struct tm lt;
        if (localtime_r(&now, &lt))
            fprintf(f, "[%02d:%02d:%02d] ", lt.tm_hour, lt.tm_min, lt.tm_sec);
        va_list ap;
        va_start(ap, fmt);
        vfprintf(f, fmt, ap);
        va_end(ap);
        fputc('\n', f);
        fflush(f);
        fclose(f);
    }
    lock_release();
}

void sf_log_rotate(void)
{
    if (!log_path[0]) return;
    lock_acquire();
    rotate_locked();
    lock_release();
}
