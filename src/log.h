/* log.h - plain-text app log, same discipline as Rich's other apps:
 * one line per event, opened/closed per write so a crash or a PS
 * button exit never loses the tail, and a hard size cap so the log
 * can never eat the disk (oldest content is dropped by rotation). */
#ifndef SF_LOG_H
#define SF_LOG_H

/* Set the log file path. On PS3 main() points this at
 * SF_LOG_PATH; on host the tests point it at a temp file.
 * Default (never called): log lines are dropped.
 * PS3: call ONLY after SDL_Init - sf_log_init creates an SDL
 * mutex, and SDL calls before SDL_Init killed v1.00 at startup
 * (black screen, no log). Use sf_log_boot() before this. */
void sf_log_init(const char *path);

/* Boot checkpoint: append one "boot: <line>" line using raw
 * stdio only - no SDL, no lock. Safe as the first statement of
 * main() and between init steps, while single-threaded. */
void sf_log_boot(const char *path, const char *line);

/* Append one timestamped line. Safe to call from any thread:
 * each call is a self-contained open/write/close. */
void sf_log(const char *fmt, ...);

/* Rotate if the file passed the cap: rename to <path>.old
 * (replacing any previous .old). Called once at startup. */
void sf_log_rotate(void);

#define SF_LOG_MAX_BYTES (256 * 1024)

#endif
