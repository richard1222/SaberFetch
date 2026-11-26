/* Host tests for SaberFetch's pure logic (fetch_core.c):
 * URL validation, filename derivation, links.txt parsing,
 * resume decisions, path joining, formatting. */
#define _DEFAULT_SOURCE
#include "fetch_core.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static char err[256];

static void expect_name(const char *url, const char *want)
{
    char out[SF_NAME_MAX];
    sf_url_filename(url, out, sizeof(out));
    if (strcmp(out, want) != 0) {
        fprintf(stderr, "FAIL filename %s -> '%s', want '%s'\n", url, out, want);
        assert(0);
    }
}

int main(void)
{
    /* ---------------- URL validation ---------------- */
    assert(sf_url_validate("http://example.com/file.pkg", err, sizeof(err)) == 0);
    assert(sf_url_validate("https://example.com/a/b.zip?x=1&y=2", err, sizeof(err)) == 0);
    assert(sf_url_validate("HTTP://EXAMPLE.COM/UP.PKG", err, sizeof(err)) == 0);
    assert(sf_url_validate("http://192.168.1.240:8080/f.bin", err, sizeof(err)) == 0);
    assert(sf_url_validate("https://user@example.com/f", err, sizeof(err)) == 0);
    assert(sf_url_validate("", err, sizeof(err)) != 0);
    assert(sf_url_validate(NULL, err, sizeof(err)) != 0);
    assert(sf_url_validate("ftp://example.com/f", err, sizeof(err)) != 0);
    assert(sf_url_validate("file:///dev_hdd0/x", err, sizeof(err)) != 0);
    assert(sf_url_validate("http://", err, sizeof(err)) != 0);
    assert(sf_url_validate("http:///path", err, sizeof(err)) != 0);
    assert(sf_url_validate("http://exa mple.com/f", err, sizeof(err)) != 0);
    assert(sf_url_validate("http://example.com/a b", err, sizeof(err)) != 0);
    assert(sf_url_validate("http://example.com\\f", err, sizeof(err)) != 0);
    assert(sf_url_validate("example.com/file", err, sizeof(err)) != 0);
    {   /* length boundary: exactly SF_URL_MAX-1 ok, SF_URL_MAX not */
        static char big[SF_URL_MAX + 64];
        strcpy(big, "http://h/");
        size_t base = strlen(big);
        memset(big + base, 'a', sizeof(big) - base - 1);
        big[SF_URL_MAX - 1] = 0;    /* total length SF_URL_MAX-1 */
        assert(strlen(big) == SF_URL_MAX - 1);
        assert(sf_url_validate(big, err, sizeof(err)) == 0);
        big[SF_URL_MAX - 1] = 'a'; big[SF_URL_MAX] = 0;
        assert(strlen(big) == SF_URL_MAX);
        assert(sf_url_validate(big, err, sizeof(err)) != 0);
    }

    /* ---------------- filename derivation ---------------- */
    expect_name("http://h/a/b/file.pkg", "file.pkg");
    expect_name("http://h/file.pkg?token=abc&x=1", "file.pkg");
    expect_name("http://h/file.pkg#frag", "file.pkg");
    expect_name("https://h/dir/", "download.bin");
    expect_name("https://h", "download.bin");
    expect_name("https://h/", "download.bin");
    expect_name("https://h/a%20b%20c.zip", "a b c.zip");
    expect_name("https://h/%41%42%43.bin", "ABC.bin");
    expect_name("https://h/100%done.zip", "100%done.zip");   /* lone % kept */
    expect_name("https://h/a%2fb.zip", "a_b.zip");           /* encoded slash neutralized */
    expect_name("https://h/a%5Cb.zip", "a_b.zip");           /* encoded backslash too */
    expect_name("https://h/..%2f..%2fEBOOT.BIN", "_.._EBOOT.BIN");
    expect_name("https://h/%2e%2e%2fsecret", "_secret");
    expect_name("https://h/name:with*bad;chars.pkg", "name_with_bad;chars.pkg");
    expect_name("https://h/name:with*bad?chars.pkg", "name_with_bad");  /* '?' starts the query */
    expect_name("https://h/...hidden", "hidden");
    expect_name("https://h/trailing.", "trailing");
    expect_name("https://h/%00.pkg", "download.bin");        /* encoded NUL ends segment */
    expect_name("https://h/UPPER.PKG", "UPPER.PKG");
    {   /* over-long name: truncated, extension preserved */
        char url[600], out[SF_NAME_MAX];
        strcpy(url, "http://h/");
        memset(url + 9, 'a', 400);
        strcpy(url + 409, ".pkg");
        sf_url_filename(url, out, sizeof(out));
        assert(strlen(out) == SF_NAME_MAX - 1);
        assert(strcmp(out + strlen(out) - 4, ".pkg") == 0);
    }
    {   /* sanitize: pure traversal attempts collapse to a plain name */
        char out[SF_NAME_MAX];
        sf_sanitize_filename("..", out, sizeof(out));
        assert(strcmp(out, "download.bin") == 0);
        sf_sanitize_filename("a/b\\c:d", out, sizeof(out));
        assert(strcmp(out, "a_b_c_d") == 0);
        sf_sanitize_filename("", out, sizeof(out));
        assert(strcmp(out, "download.bin") == 0);
    }

    /* ---------------- links.txt parsing ---------------- */
    {
        SfQueue q; SfParseStats st;
        sf_queue_init(&q);
        const char *txt =
            "# comment line\n"
            "\n"
            "   \n"
            "http://a.com/one.pkg\n"
            "  http://a.com/two.zip  \n"
            "\thttp://a.com/three.bin\t\n"
            "http://a.com/one.pkg\n"          /* duplicate */
            "not a url\n"                      /* invalid */
            "ftp://a.com/nope\n"               /* invalid */
            "http://a.com/four.pkg";           /* no trailing newline */
        sf_links_parse(txt, &q, SF_DEST_PACKAGES, &st);
        assert(st.added == 4);
        assert(st.duplicates == 1);
        assert(st.invalid == 2);
        assert(q.count == 4);
        assert(strcmp(q.e[0].filename, "one.pkg") == 0);
        assert(strcmp(q.e[1].filename, "two.zip") == 0);
        assert(strcmp(q.e[2].filename, "three.bin") == 0);
        assert(q.e[3].dest == SF_DEST_PACKAGES);
        /* second parse of the same file: everything is a duplicate */
        sf_links_parse(txt, &q, SF_DEST_PACKAGES, &st);
        assert(st.added == 0 && st.duplicates == 5 && st.invalid == 2);
    }
    {   /* CRLF line endings */
        SfQueue q; SfParseStats st;
        sf_queue_init(&q);
        sf_links_parse("http://a.com/x.pkg\r\nhttp://a.com/y.pkg\r\n", &q, SF_DEST_DOWNLOADS, &st);
        assert(st.added == 2);
        assert(strchr(q.e[0].url, '\r') == NULL);
        assert(q.e[0].dest == SF_DEST_DOWNLOADS);
    }
    {   /* a single over-long line is invalid, neighbors survive */
        SfQueue q; SfParseStats st;
        static char txt[8192];
        strcpy(txt, "http://a.com/ok.pkg\nhttp://a.com/");
        size_t n = strlen(txt);
        memset(txt + n, 'a', 2600);
        strcpy(txt + n + 2600, "\nhttp://a.com/ok2.pkg\n");
        sf_queue_init(&q);
        sf_links_parse(txt, &q, SF_DEST_PACKAGES, &st);
        assert(st.added == 2);
        assert(st.invalid == 1);
    }
    {   /* queue cap: overflow counted, nothing written past the end */
        SfQueue q; SfParseStats st = {0, 0, 0, 0};
        sf_queue_init(&q);
        char line[128];
        for (int i = 0; i < SF_MAX_ENTRIES + 6; i++) {
            snprintf(line, sizeof(line), "http://a.com/f%03d.pkg\n", i);
            SfParseStats one;
            sf_links_parse(line, &q, SF_DEST_PACKAGES, &one);
            st.added += one.added; st.overflow += one.overflow;
        }
        assert(q.count == SF_MAX_ENTRIES);
        assert(st.added == SF_MAX_ENTRIES);
        assert(st.overflow == 6);
    }

    /* ---------------- queue ops ---------------- */
    {
        SfQueue q;
        sf_queue_init(&q);
        char e2[128];
        assert(sf_queue_add(&q, "http://a.com/1", SF_DEST_PACKAGES, e2, sizeof(e2)) == 0);
        assert(sf_queue_add(&q, "http://a.com/2", SF_DEST_PACKAGES, e2, sizeof(e2)) == 1);
        assert(sf_queue_add(&q, "http://a.com/1", SF_DEST_PACKAGES, e2, sizeof(e2)) == -2);
        assert(sf_queue_add(&q, "gopher://a.com/1", SF_DEST_PACKAGES, e2, sizeof(e2)) == -1);
        assert(sf_queue_next(&q) == 0);
        q.e[0].state = SF_ST_DONE;
        assert(sf_queue_next(&q) == 1);
        assert(sf_queue_remove(&q, 0) == 0);
        assert(q.count == 1 && strcmp(q.e[0].filename, "2") == 0);
        assert(sf_queue_remove(&q, 5) == -1);
        assert(sf_queue_remove(&q, -1) == -1);
    }

    /* ---------------- resume decisions ---------------- */
    assert(sf_resume_decide(0, 1000) == SF_RESUME_FRESH);
    assert(sf_resume_decide(-5, 1000) == SF_RESUME_FRESH);
    assert(sf_resume_decide(500, 1000) == SF_RESUME_FROM);
    assert(sf_resume_decide(1000, 1000) == SF_RESUME_COMPLETE);
    assert(sf_resume_decide(1500, 1000) == SF_RESUME_RESTART);
    assert(sf_resume_decide(500, -1) == SF_RESUME_FROM);
    assert(sf_resume_decide(0, -1) == SF_RESUME_FRESH);
    assert(sf_resume_decide(500, 0) == SF_RESUME_RESTART);

    /* ---------------- path join ---------------- */
    {
        char out[256];
        assert(sf_path_join(out, sizeof(out), "/dev_hdd0/packages", "a.pkg") == 0);
        assert(strcmp(out, "/dev_hdd0/packages/a.pkg") == 0);
        assert(sf_path_join(out, sizeof(out), "/dev_hdd0/packages/", "a.pkg") == 0);
        assert(strcmp(out, "/dev_hdd0/packages/a.pkg") == 0);
        assert(sf_path_join(out, sizeof(out), "/d", "../evil") == -1);
        assert(sf_path_join(out, sizeof(out), "/d", "..") == -1);
        assert(sf_path_join(out, sizeof(out), "/d", ".") == -1);
        assert(sf_path_join(out, sizeof(out), "/d", "a/b") == -1);
        assert(sf_path_join(out, sizeof(out), "/d", "a\\b") == -1);
        assert(sf_path_join(out, sizeof(out), "/d", "") == -1);
        assert(sf_path_join(out, 12, "/dev_hdd0/packages", "a.pkg") == -1);  /* overflow */
    }

    /* ---------------- percent / format ---------------- */
    assert(sf_percent(0, 100) == 0);
    assert(sf_percent(50, 100) == 50);
    assert(sf_percent(100, 100) == 100);
    assert(sf_percent(150, 100) == 100);
    assert(sf_percent(10, -1) == -1);
    assert(sf_percent(10, 0) == -1);
    {   /* >2 GiB values: no 32-bit wrap */
        assert(sf_percent(3000000000LL, 6000000000LL) == 50);
        char b[32];
        sf_format_size(b, sizeof(b), 5000000000LL);
        assert(strstr(b, "GB") != NULL);
        sf_format_size(b, sizeof(b), 1536);
        assert(strcmp(b, "1.5 KB") == 0);
        sf_format_size(b, sizeof(b), -1);
        assert(strcmp(b, "?") == 0);
    }
    {   /* Absurd server-declared totals (up to the 2^62 parse
         * cap): percent must not signed-overflow into garbage. */
        int64_t huge = (int64_t)1 << 62;
        assert(sf_percent(huge / 2, huge) == 50);
        assert(sf_percent(1, huge) == 0);
        /* 2^62-1 is indistinguishable from 2^62 in a double:
         * 99 or 100 are both correct at that scale. */
        assert(sf_percent(huge - 1, huge) >= 99);
    }

    /* ---------------- filename collisions ---------------- */
    {   /* Distinct URLs deriving the same filename must not
         * share on-disk state: the later entries are renamed
         * with a " (n)" suffix. */
        SfQueue cq;
        char err[128];
        sf_queue_init(&cq);
        assert(sf_queue_add(&cq, "http://a.example.com/update.pkg", 0, err, sizeof(err)) == 0);
        assert(sf_queue_add(&cq, "http://b.example.com/update.pkg", 0, err, sizeof(err)) == 1);
        assert(strcmp(cq.e[0].filename, "update.pkg") == 0);
        assert(strcmp(cq.e[1].filename, "update (2).pkg") == 0);
        assert(sf_queue_add(&cq, "http://c.example.com/update.pkg", 0, err, sizeof(err)) == 2);
        assert(strcmp(cq.e[2].filename, "update (3).pkg") == 0);
        /* A URL whose own name is another entry's .part file. */
        SfQueue pq;
        sf_queue_init(&pq);
        assert(sf_queue_add(&pq, "http://a.example.com/game", 0, err, sizeof(err)) == 0);
        assert(sf_queue_add(&pq, "http://b.example.com/game.part", 0, err, sizeof(err)) == 1);
        assert(strcmp(pq.e[1].filename, "game (2).part") == 0);
    }

    /* ---------------- URL redaction for logs ---------------- */
    {
        char out[256];
        sf_url_redact("https://user:secret@host.com/f.pkg", out, sizeof(out));
        assert(strcmp(out, "https://***@host.com/f.pkg") == 0);
        assert(strstr(out, "secret") == NULL);
        sf_url_redact("http://host.com/f.pkg", out, sizeof(out));
        assert(strcmp(out, "http://host.com/f.pkg") == 0);
        sf_url_redact("http://host.com/a@b/f.pkg", out, sizeof(out));
        assert(strcmp(out, "http://host.com/a@b/f.pkg") == 0);
    }

    printf("test_fetch: all passed\n");
    return 0;
}
