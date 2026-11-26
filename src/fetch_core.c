#include "fetch_core.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

/* ------------------------------------------------------------------ */
/* URL validation                                                      */
/* ------------------------------------------------------------------ */

int sf_url_validate(const char *url, char *err, size_t errcap)
{
    if (err && errcap) err[0] = 0;
    if (!url || !url[0]) {
        if (err && errcap) snprintf(err, errcap, "Empty URL");
        return -1;
    }
    size_t len = strlen(url);
    if (len >= SF_URL_MAX) {
        if (err && errcap) snprintf(err, errcap, "URL too long (max %d)", SF_URL_MAX - 1);
        return -1;
    }
    /* No spaces or control characters anywhere: the OSK and
     * links.txt both feed this, and curl would reject them later
     * with a much less readable error. DEL and backslash too. */
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)url[i];
        if (c <= 0x20 || c == 0x7f || c == '\\') {
            if (err && errcap) snprintf(err, errcap, "URL contains invalid characters");
            return -1;
        }
    }
    size_t scheme = 0;
    if (strncasecmp(url, "http://", 7) == 0) scheme = 7;
    else if (strncasecmp(url, "https://", 8) == 0) scheme = 8;
    else {
        if (err && errcap) snprintf(err, errcap, "Only http:// and https:// URLs are supported");
        return -1;
    }
    /* Host: from after the scheme to the first '/', '?' or '#'.
     * A port (':') and userinfo ('@') may appear inside it. */
    size_t host = 0;
    while (url[scheme + host] && url[scheme + host] != '/' &&
           url[scheme + host] != '?' && url[scheme + host] != '#')
        host++;
    if (host == 0) {
        if (err && errcap) snprintf(err, errcap, "URL has no host");
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Filename derivation                                                 */
/* ------------------------------------------------------------------ */

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

void sf_sanitize_filename(const char *in, char *out, size_t cap)
{
    if (!out || cap == 0) return;
    if (!in) in = "";
    char tmp[2048];
    size_t n = 0;
    for (size_t i = 0; in[i] && n < sizeof(tmp) - 1; i++) {
        unsigned char c = (unsigned char)in[i];
        /* Path separators and Windows-reserved characters become
         * '_'. This is what keeps a name like "..%2f..%2fEBOOT.BIN"
         * (after decoding) a single harmless file in the folder. */
        if (c < 0x20 || c == 0x7f || c == '/' || c == '\\' || c == ':' ||
            c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
            c = '_';
        tmp[n++] = (char)c;
    }
    tmp[n] = 0;
    /* Strip leading dots and spaces: no hidden files, and "." /
     * ".." can never survive as a name. */
    size_t start = 0;
    while (tmp[start] == '.' || tmp[start] == ' ') start++;
    /* Strip trailing dots and spaces too. */
    size_t end = strlen(tmp);
    while (end > start && (tmp[end - 1] == '.' || tmp[end - 1] == ' ')) end--;
    tmp[end] = 0;
    const char *name = tmp + start;
    if (!name[0]) name = SF_FALLBACK_NAME;
    size_t nl = strlen(name);
    if (nl < cap) {
        memcpy(out, name, nl + 1);
        return;
    }
    /* Too long: keep the extension (last dot with a short tail)
     * and truncate the stem so the total fits. The extension
     * logic needs room to be meaningful; tiny buffers just cut. */
    const char *dot = strrchr(name, '.');
    size_t ext = 0;
    if (cap > 11 && dot && dot != name && strlen(dot) <= 11) ext = strlen(dot);
    size_t stem = (cap - 1) - ext;
    memcpy(out, name, stem);
    if (ext) memcpy(out + stem, dot, ext);
    out[stem + ext] = 0;
}

void sf_url_filename(const char *url, char *out, size_t cap)
{
    if (!out || cap == 0) return;
    if (!url) { sf_sanitize_filename("", out, cap); return; }
    /* Work on the path only: drop scheme and authority. */
    const char *p = strstr(url, "://");
    p = p ? p + 3 : url;
    const char *path = strchr(p, '/');
    if (!path) { sf_sanitize_filename("", out, cap); return; }
    /* Strip query and fragment. */
    char raw[2048];
    size_t n = 0;
    for (size_t i = 0; path[i] && path[i] != '?' && path[i] != '#' && n < sizeof(raw) - 1; i++)
        raw[n++] = path[i];
    raw[n] = 0;
    /* Last path segment. */
    const char *seg = strrchr(raw, '/');
    seg = seg ? seg + 1 : raw;
    if (!seg[0]) { sf_sanitize_filename("", out, cap); return; }
    /* Percent-decode. A decoded '/' or NUL must never survive:
     * NUL ends the segment, '/' is left encoded-looking by
     * turning it into '_' before sanitize even sees it. */
    char dec[2048];
    size_t d = 0;
    for (size_t i = 0; seg[i] && d < sizeof(dec) - 1; i++) {
        if (seg[i] == '%' && hexval(seg[i + 1]) >= 0 && hexval(seg[i + 2]) >= 0) {
            int v = hexval(seg[i + 1]) * 16 + hexval(seg[i + 2]);
            i += 2;
            if (v == 0) break;              /* encoded NUL: stop */
            dec[d++] = (v == '/' || v == '\\') ? '_' : (char)v;
        } else {
            dec[d++] = seg[i];
        }
    }
    dec[d] = 0;
    sf_sanitize_filename(dec, out, cap);
}

/* ------------------------------------------------------------------ */
/* Destinations                                                        */
/* ------------------------------------------------------------------ */

const char *sf_dest_dir(int dest)
{
    switch (dest) {
        case SF_DEST_PACKAGES:  return "/dev_hdd0/packages";
        case SF_DEST_DOWNLOADS: return "/dev_hdd0/downloads";
        case SF_DEST_USB:       return "/dev_usb000";
        default:                return "/dev_hdd0/downloads";
    }
}

const char *sf_dest_label(int dest)
{
    switch (dest) {
        case SF_DEST_PACKAGES:  return "Packages";
        case SF_DEST_DOWNLOADS: return "Downloads";
        case SF_DEST_USB:       return "USB";
        default:                return "?";
    }
}

int sf_path_join(char *out, size_t cap, const char *dir, const char *name)
{
    if (!out || cap == 0 || !dir || !name || !name[0]) return -1;
    if (strchr(name, '/') || strchr(name, '\\')) return -1;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return -1;
    size_t dl = strlen(dir);
    int slash = (dl > 0 && dir[dl - 1] == '/') ? 0 : 1;
    if (dl + (size_t)slash + strlen(name) + 1 > cap) return -1;
    snprintf(out, cap, "%s%s%s", dir, slash ? "/" : "", name);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Queue                                                               */
/* ------------------------------------------------------------------ */

void sf_queue_init(SfQueue *q)
{
    if (q) memset(q, 0, sizeof(*q));
}

/* A derived filename must be unique in the queue - including
 * against other entries' ".part" files, or two downloads would
 * share on-disk state (entry "x" writes x.part while entry
 * "x.part" writes x.part as its final name). On conflict the
 * name gains a " (n)" suffix before the extension. */
static int name_conflicts(const SfQueue *q, const char *name)
{
    char part[SF_NAME_MAX + 8];
    snprintf(part, sizeof(part), "%s.part", name);
    for (int i = 0; i < q->count; i++) {
        const char *other = q->e[i].filename;
        if (strcmp(other, name) == 0) return 1;
        if (strcmp(other, part) == 0) return 1;
        char opart[SF_NAME_MAX + 8];
        snprintf(opart, sizeof(opart), "%s.part", other);
        if (strcmp(opart, name) == 0) return 1;
    }
    return 0;
}

static void disambiguate(const SfQueue *q, char *name, size_t cap)
{
    if (!name_conflicts(q, name)) return;
    char stem[SF_NAME_MAX], ext[16];
    snprintf(stem, sizeof(stem), "%s", name);
    ext[0] = 0;
    char *dot = strrchr(stem, '.');
    if (dot && dot != stem && strlen(dot) < sizeof(ext)) {
        snprintf(ext, sizeof(ext), "%s", dot);
        *dot = 0;
    }
    for (int n = 2; n < 100; n++) {
        char cand[SF_NAME_MAX + 24];
        snprintf(cand, sizeof(cand), "%s (%d)%s", stem, n, ext);
        if (!name_conflicts(q, cand)) {
            if (strlen(cand) < cap) snprintf(name, cap, "%s", cand);
            else sf_sanitize_filename(cand, name, cap);
            return;
        }
    }
}

int sf_queue_add(SfQueue *q, const char *url, int dest, char *err, size_t errcap)
{
    if (!q) return -1;
    if (sf_url_validate(url, err, errcap) != 0) return -1;
    for (int i = 0; i < q->count; i++) {
        if (strcmp(q->e[i].url, url) == 0) {
            if (err && errcap) snprintf(err, errcap, "Already in the queue");
            return -2;
        }
    }
    if (q->count >= SF_MAX_ENTRIES) {
        if (err && errcap) snprintf(err, errcap, "Queue is full (max %d)", SF_MAX_ENTRIES);
        return -3;
    }
    SfEntry *e = &q->e[q->count];
    memset(e, 0, sizeof(*e));
    snprintf(e->url, sizeof(e->url), "%s", url);
    sf_url_filename(url, e->filename, sizeof(e->filename));
    disambiguate(q, e->filename, sizeof(e->filename));
    e->dest = dest;
    e->state = SF_ST_QUEUED;
    e->total = -1;
    return q->count++;
}

void sf_url_redact(const char *url, char *out, size_t cap)
{
    if (!out || cap == 0) return;
    if (!url) { out[0] = 0; return; }
    const char *scheme = strstr(url, "://");
    if (!scheme) { snprintf(out, cap, "%s", url); return; }
    const char *auth = scheme + 3;
    const char *slash = strchr(auth, '/');
    const char *at = strchr(auth, '@');
    if (!at || (slash && at > slash)) { snprintf(out, cap, "%s", url); return; }
    /* Rebuild with the userinfo swapped for a marker, byte by
     * byte so the marker survives even if the tail truncates. */
    size_t pre = (size_t)(auth - url);
    if (pre + 4 >= cap) { snprintf(out, cap, "%s", url); return; }
    memcpy(out, url, pre);
    memcpy(out + pre, "***", 3);
    size_t w = pre + 3;
    size_t take = strlen(at);
    if (take > cap - 1 - w) take = cap - 1 - w;
    memcpy(out + w, at, take);
    out[w + take] = 0;
}

int sf_queue_remove(SfQueue *q, int idx)
{
    if (!q || idx < 0 || idx >= q->count) return -1;
    memmove(&q->e[idx], &q->e[idx + 1], (size_t)(q->count - idx - 1) * sizeof(SfEntry));
    q->count--;
    return 0;
}

int sf_queue_next(const SfQueue *q)
{
    if (!q) return -1;
    for (int i = 0; i < q->count; i++)
        if (q->e[i].state == SF_ST_QUEUED) return i;
    return -1;
}

void sf_links_parse(const char *text, SfQueue *q, int dest, SfParseStats *stats)
{
    SfParseStats local;
    if (!stats) stats = &local;
    memset(stats, 0, sizeof(*stats));
    if (!text || !q) return;
    const char *p = text;
    while (*p) {
        /* Extract one line with a hard length bound: an over-long
         * line is counted invalid, never truncated into a
         * half-URL that might parse as something else. */
        const char *nl = strchr(p, '\n');
        size_t linelen = nl ? (size_t)(nl - p) : strlen(p);
        char line[SF_URL_MAX + 64];
        int toolong = 0;
        if (linelen >= sizeof(line)) { toolong = 1; }
        else {
            memcpy(line, p, linelen);
            line[linelen] = 0;
        }
        p = nl ? nl + 1 : p + linelen;
        if (toolong) { stats->invalid++; continue; }
        /* Trim CR, spaces and tabs at both ends. */
        size_t L = strlen(line);
        while (L > 0 && (line[L - 1] == '\r' || line[L - 1] == ' ' || line[L - 1] == '\t'))
            line[--L] = 0;
        size_t s = 0;
        while (line[s] == ' ' || line[s] == '\t') s++;
        if (!line[s] || line[s] == '#') continue;   /* blank or comment */
        char err[SF_REASON_MAX];
        int rc = sf_queue_add(q, line + s, dest, err, sizeof(err));
        if (rc >= 0) stats->added++;
        else if (rc == -2) stats->duplicates++;
        else if (rc == -3) stats->overflow++;
        else stats->invalid++;
    }
}

/* ------------------------------------------------------------------ */
/* Resume + display                                                    */
/* ------------------------------------------------------------------ */

SfResume sf_resume_decide(int64_t part_size, int64_t remote_total)
{
    if (part_size <= 0) return SF_RESUME_FRESH;
    if (remote_total < 0) return SF_RESUME_FROM;    /* unknown: try append */
    if (part_size < remote_total) return SF_RESUME_FROM;
    if (part_size == remote_total) return SF_RESUME_COMPLETE;
    return SF_RESUME_RESTART;
}

int sf_percent(int64_t done, int64_t total)
{
    if (total <= 0) return -1;
    if (done <= 0) return 0;
    if (done >= total) return 100;
    /* done * 100 would overflow int64 for the absurd
     * server-declared totals parse_i64 admits (up to 2^62).
     * A double ratio is exact enough for a progress bar and
     * cannot overflow. */
    int pct = (int)((double)done / (double)total * 100.0);
    if (pct < 0) return 0;
    return pct > 100 ? 100 : pct;
}

void sf_format_size(char *out, size_t cap, int64_t bytes)
{
    if (!out || cap == 0) return;
    if (bytes < 0) { snprintf(out, cap, "?"); return; }
    if (bytes >= 1024LL * 1024 * 1024)
        snprintf(out, cap, "%.2f GB", (double)bytes / (1024.0 * 1024 * 1024));
    else if (bytes >= 1024 * 1024)
        snprintf(out, cap, "%.1f MB", (double)bytes / (1024.0 * 1024));
    else if (bytes >= 1024)
        snprintf(out, cap, "%.1f KB", (double)bytes / 1024.0);
    else
        snprintf(out, cap, "%lld B", (long long)bytes);
}
