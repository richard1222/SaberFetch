/* fetch_core.h - pure queue/URL/filename logic for SaberFetch.
 *
 * No platform calls, no curl, no threads: everything here is host
 * testable (tests/test_fetch.c). All sizes are int64_t - downloads
 * are routinely multi-GB and a 32-bit byte count wraps at 2 GiB.
 *
 * URLs and server responses are UNTRUSTED input. The rules below
 * exist so a hostile or broken URL can never produce a path that
 * escapes the chosen destination folder. */
#ifndef SF_FETCH_CORE_H
#define SF_FETCH_CORE_H

#include <stddef.h>
#include <stdint.h>

#define SF_URL_MAX      2048    /* longest accepted URL, incl NUL */
#define SF_NAME_MAX     160     /* longest derived filename, incl NUL */
#define SF_REASON_MAX   128
#define SF_MAX_ENTRIES  64
#define SF_FALLBACK_NAME "download.bin"

typedef enum {
    SF_ST_QUEUED = 0,
    SF_ST_ACTIVE,
    SF_ST_DONE,
    SF_ST_FAILED,
    SF_ST_CANCELED
} SfState;

typedef enum {
    SF_DEST_PACKAGES = 0,   /* /dev_hdd0/packages - Package Manager */
    SF_DEST_DOWNLOADS,      /* /dev_hdd0/downloads */
    SF_DEST_USB,            /* first USB device root */
    SF_DEST_COUNT
} SfDest;

typedef struct {
    char    url[SF_URL_MAX];
    char    filename[SF_NAME_MAX];
    int     dest;               /* SfDest */
    SfState state;
    int64_t done;               /* bytes on disk so far (incl. resumed base) */
    int64_t total;              /* expected total bytes, -1 = unknown */
    char    reason[SF_REASON_MAX]; /* failure/cancel explanation */
} SfEntry;

typedef struct {
    SfEntry e[SF_MAX_ENTRIES];
    int     count;
} SfQueue;

typedef struct {
    int added;
    int duplicates;
    int invalid;
    int overflow;   /* valid but the queue was full */
} SfParseStats;

/* Validate a user-supplied URL. Returns 0 when acceptable; on
 * failure returns -1 and writes a short human reason into err. */
int sf_url_validate(const char *url, char *err, size_t errcap);

/* Turn arbitrary text into a safe single filename: no separators,
 * no traversal, no control characters, length-capped with the
 * extension preserved. Always produces a non-empty result. */
void sf_sanitize_filename(const char *in, char *out, size_t cap);

/* Copy a URL with any userinfo (user:pass@) replaced by "***",
 * for safe logging. */
void sf_url_redact(const char *url, char *out, size_t cap);

/* Derive the download filename from a URL: last path segment,
 * query/fragment stripped, percent-decoded, then sanitized.
 * URLs with no usable segment yield SF_FALLBACK_NAME. */
void sf_url_filename(const char *url, char *out, size_t cap);

/* Destination directory for an SfDest (no trailing slash). */
const char *sf_dest_dir(int dest);
const char *sf_dest_label(int dest);

/* Join dir + name into out. Refuses (-1) when name is empty,
 * contains a separator or is "." / "..", or the result would
 * not fit. This is the last line of defense before any fopen. */
int sf_path_join(char *out, size_t cap, const char *dir, const char *name);

/* Queue operations. */
void sf_queue_init(SfQueue *q);

/* Add one URL (validated + filename derived). Returns the new
 * entry index, -1 invalid (err set), -2 duplicate, -3 full. */
int sf_queue_add(SfQueue *q, const char *url, int dest, char *err, size_t errcap);

/* Remove entry at idx (shifting the rest). Returns 0, or -1 when
 * out of range. The caller must not remove the ACTIVE entry. */
int sf_queue_remove(SfQueue *q, int idx);

/* Index of the first QUEUED entry, or -1. */
int sf_queue_next(const SfQueue *q);

/* Parse links.txt content (one URL per line) into the queue:
 * blank lines and '#' comments skipped, CRLF tolerated,
 * whitespace trimmed, duplicates and invalid lines counted. */
void sf_links_parse(const char *text, SfQueue *q, int dest, SfParseStats *stats);

/* Resume decision from the on-disk .part size and the remote
 * total (-1 when the server did not say). */
typedef enum {
    SF_RESUME_FRESH = 0,    /* no usable partial: start at 0 */
    SF_RESUME_FROM,         /* append starting at part_size */
    SF_RESUME_COMPLETE,     /* part already holds the whole file */
    SF_RESUME_RESTART       /* part is larger than the file: discard */
} SfResume;
SfResume sf_resume_decide(int64_t part_size, int64_t remote_total);

/* Display helpers. sf_percent returns -1 when total is unknown. */
int  sf_percent(int64_t done, int64_t total);
void sf_format_size(char *out, size_t cap, int64_t bytes);

#endif
