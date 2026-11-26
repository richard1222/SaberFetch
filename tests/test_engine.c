/* Live host test for the download engine (src/download.c built
 * with SF_HOST): drives the real transfer code against the local
 * Range-capable server in tests/range_server.py and checks fresh
 * downloads, resume, Range-ignoring servers, 404s, cancel, and
 * the 416 already-complete path - byte for byte. */
#define _DEFAULT_SOURCE
#include "fetch_core.h"
#include "download.h"
#include "log.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define SIZE 300000
#define PORT "18741"

static char dest[512];
static SfQueue q;
static Dl *dl;

static unsigned char pat(long i) { return (unsigned char)((i * 7 + 13) % 251); }

static void write_part(const char *name, long bytes)
{
    char path[768];
    snprintf(path, sizeof(path), "%s/%s.part", dest, name);
    FILE *f = fopen(path, "wb");
    assert(f);
    for (long i = 0; i < bytes; i++) fputc(pat(i), f);
    fclose(f);
}

static void expect_file(const char *name, long want_size)
{
    char path[768];
    snprintf(path, sizeof(path), "%s/%s", dest, name);
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "FAIL: %s missing\n", path); assert(0); }
    long i = 0;
    int c;
    while ((c = fgetc(f)) != EOF) {
        if (c != pat(i)) {
            fprintf(stderr, "FAIL: %s byte %ld = %d, want %d\n", name, i, c, pat(i));
            assert(0);
        }
        i++;
    }
    fclose(f);
    if (i != want_size) {
        fprintf(stderr, "FAIL: %s size %ld, want %ld\n", name, i, want_size);
        assert(0);
    }
}

static int file_exists(const char *suffix)
{
    char path[768];
    snprintf(path, sizeof(path), "%s/%s", dest, suffix);
    struct stat st;
    return stat(path, &st) == 0;
}

static void reset_case(const char *name)
{
    char path[768];
    snprintf(path, sizeof(path), "%s/%s", dest, name); remove(path);
    snprintf(path, sizeof(path), "%s/%s.part", dest, name); remove(path);
    sf_queue_init(&q);
}

/* Run the queue and wait for entry 0 to reach a terminal state. */
static SfState run_first(int timeout_ms)
{
    dl_set_running(dl, 1);
    int waited = 0;
    for (;;) {
        dl_lock(dl);
        SfState s = q.e[0].state;
        dl_unlock(dl);
        if (s == SF_ST_DONE || s == SF_ST_FAILED || s == SF_ST_CANCELED) return s;
        if (waited >= timeout_ms) return s;
        usleep(20000);
        waited += 20;
    }
}

static void add(const char *path)
{
    char url[256], err[128];
    snprintf(url, sizeof(url), "http://127.0.0.1:%s%s", PORT, path);
    int idx = sf_queue_add(&q, url, SF_DEST_DOWNLOADS, err, sizeof(err));
    assert(idx == 0);
}

int main(void)
{
    const char *d = getenv("SF_TEST_DEST");
    assert(d && d[0]);
    snprintf(dest, sizeof(dest), "%s", d);
    char logp[768];
    snprintf(logp, sizeof(logp), "%s/fetch.log", dest);
    sf_log_init(logp);
    assert(dl_net_init() == 0);
    dl = dl_new(NULL);          /* plain http: no CA bundle needed */
    assert(dl);
    dl_bind(dl, &q);
    char err[128];

    /* A: fresh download */
    reset_case("file.bin");
    add("/file.bin");
    assert(run_first(30000) == SF_ST_DONE);
    expect_file("file.bin", SIZE);
    assert(!file_exists("file.bin.part"));
    printf("A fresh download: ok\n");

    /* B: resume from a 120000-byte .part (server must see Range) */
    reset_case("file.bin");
    write_part("file.bin", 120000);
    add("/file.bin");
    assert(run_first(30000) == SF_ST_DONE);
    expect_file("file.bin", SIZE);
    printf("B resume: ok\n");

    /* C: Range-ignoring server + seeded .part: result must be the
     * exact file, not partial+full concatenated */
    reset_case("norng.bin");
    write_part("norng.bin", 120000);
    add("/norng.bin");
    assert(run_first(30000) == SF_ST_DONE);
    expect_file("norng.bin", SIZE);
    printf("C range-ignored restart: ok\n");

    /* D: 404 fails with the code in the reason, no poisoned .part */
    reset_case("missing.bin");
    add("/missing.bin");
    assert(run_first(30000) == SF_ST_FAILED);
    dl_lock(dl);
    snprintf(err, sizeof(err), "%s", q.e[0].reason);
    dl_unlock(dl);
    assert(strstr(err, "404") != NULL);
    assert(!file_exists("missing.bin.part"));
    assert(!file_exists("missing.bin"));
    printf("D 404 handling: ok (%s)\n", err);

    /* E: cancel a slow download; the .part stays for resume */
    reset_case("slow.bin");
    add("/slow.bin");
    dl_set_running(dl, 1);
    long seen = 0;
    for (int i = 0; i < 250 && seen <= 0; i++) {
        dl_lock(dl);
        seen = (long)q.e[0].done;
        dl_unlock(dl);
        if (seen <= 0) usleep(20000);
    }
    assert(seen > 0);
    dl_cancel_current(dl);
    assert(run_first(15000) == SF_ST_CANCELED);
    assert(file_exists("slow.bin.part"));
    printf("E cancel: ok (part kept at %ld bytes)\n", seen);

    /* F: .part already holds the whole file: the server answers
     * the resume with 416, the engine probes the total, decides
     * COMPLETE, and renames without re-downloading */
    reset_case("file.bin");
    write_part("file.bin", SIZE);
    add("/file.bin");
    assert(run_first(30000) == SF_ST_DONE);
    expect_file("file.bin", SIZE);
    printf("F 416-complete: ok\n");

    /* G: hostile 206 - server answers the resume with a range
     * starting at 0 and the full body. Appending it would
     * corrupt silently and even pass a naive size check, so the
     * ONLY acceptable outcomes are: FAILED with the seeded .part
     * byte-identical (the engine's own write-callback refusal),
     * or DONE with the exact file (curl refused the range first
     * and the engine restarted cleanly). Which one happens
     * depends on the curl version's internal range validation. */
    reset_case("wrong.bin");
    write_part("wrong.bin", 120000);
    add("/wrong.bin");
    {
        SfState gs = run_first(30000);
        dl_lock(dl);
        snprintf(err, sizeof(err), "%s", q.e[0].reason);
        dl_unlock(dl);
        if (gs == SF_ST_FAILED) {
            assert(strstr(err, "wrong range") != NULL);
            assert(!file_exists("wrong.bin"));
            char path[768];
            snprintf(path, sizeof(path), "%s/wrong.bin.part", dest);
            struct stat st;
            assert(stat(path, &st) == 0 && st.st_size == 120000);
            printf("G wrong-range 206 refused: ok (%s)\n", err);
        } else if (gs == SF_ST_DONE) {
            expect_file("wrong.bin", SIZE);
            printf("G wrong-range 206 refused: ok (curl pre-check + clean restart)\n");
        } else {
            fprintf(stderr, "FAIL: G ended in state %d (%s)\n", (int)gs, err);
            assert(0);
        }
    }

    /* H: 416 WITH an HTML body (real Apache/nginx behavior): the
     * body must never reach the .part; the complete partial is
     * probed and renamed byte-exact. */
    reset_case("b416.bin");
    write_part("b416.bin", SIZE);
    add("/b416.bin");
    assert(run_first(30000) == SF_ST_DONE);
    expect_file("b416.bin", SIZE);
    printf("H 416-with-body complete: ok\n");

    /* I: chunked response, no Content-Length anywhere: curl
     * knows where the stream ends, so the download completes
     * with the total legitimately unknown. */
    reset_case("chunk.bin");
    add("/chunk.bin");
    assert(run_first(30000) == SF_ST_DONE);
    expect_file("chunk.bin", SIZE);
    printf("I chunked no-length: ok\n");

    dl_free(dl);
    dl_net_shutdown();
    printf("test_engine: all passed\n");
    return 0;
}
