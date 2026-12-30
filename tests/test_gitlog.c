/* test_gitlog.c: the pure model of the Git timeline strip (gitlog.h): the parsers, the author colours, the date
 * labels, the lens, the hit test and the motion of the axis. The last checks run git.exe (git_exec and the log
 * service of git.c) in a fixture repository; without git.exe they are skipped. */
#include "test.h"
#include "gitlog.h"
#ifdef _WIN32
#include "git.h"
#include "util.h"
#endif

#include <math.h>
#include <stdlib.h>

#define H1 "ffffffffffffffffffffffffffffffffffffffff"
#define H2 "3333333333333333333333333333333333333333"
#define H3 "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
#define H4 "1111111111111111111111111111111111111111"
#define H5 "9999999999999999999999999999999999999999"

/* Adds one record of pass 1: fields with 0x1F between them, then a 0 byte. */
static size_t rec(char *buf, size_t len, const char *oid, const char *parents, const char *an, const char *ae,
                  const char *at, const char *ct, const char *refs, const char *subject) {
    int n = sprintf(buf + len, "%s%c%s%c%s%c%s%c%s%c%s%c%s%c%s", oid, 0x1f, parents, 0x1f, an, 0x1f, ae, 0x1f, at,
                    0x1f, ct, 0x1f, refs, 0x1f, subject);
    len += (size_t)n;
    buf[len++] = 0;
    return len;
}

static const char *pool_str(const GitLog *l, uint32_t off) { return l->pool + off; }

TEST(diff_pairs) {
    GlPair pairs[16];
    CHECK(gl_diff_pairs("@ --+ +@-++", 11, pairs) == 9);
    CHECK(pairs[2].left == 2 && pairs[2].right == 4);
    CHECK(pairs[3].left == 3 && pairs[3].right == -1);
    CHECK(pairs[5].left == -1 && pairs[5].right == 6);
    CHECK(pairs[6].left == 7 && pairs[6].right == 7);
    CHECK(pairs[7].left == 8 && pairs[7].right == 9);
    CHECK(pairs[8].left == -1 && pairs[8].right == 10);
}

TEST(snapshot_tree) {
    static const char data[] = "040000 tree " H1 "\tsrc\0"
                               "100644 blob " H2 "\tname\twith\nlines\0"
                               "100755 blob " H3 "\tgo\0"
                               "120000 blob " H4 "\tlink\0"
                               "160000 commit " H5 "\tmodule\0";
    GlTree t;
    CHECK(gl_tree_parse(data, sizeof data - 1, &t));
    CHECK(t.n == 5);
    if (t.n == 5) {
        CHECK(t.entries[0].folder && !strcmp(t.entries[0].oid, H1));
        CHECK(!strcmp(t.entries[1].name, "name\twith\nlines"));
        CHECK(t.entries[2].executable && t.entries[3].link && t.entries[4].submodule);
    }
    gl_tree_free(&t);
    CHECK(!gl_tree_parse(data, sizeof data - 2, &t));
    CHECK(!gl_tree_parse("100644 blob " H2 "\ta/b", sizeof("100644 blob " H2 "\ta/b"), &t));
    CHECK(gl_tree_parse("", 0, &t) && !t.n);
    gl_tree_free(&t);
    char buf[512];
    size_t len = rec(buf, 0, H1, H2 " " H3 " " H4, "A", "a", "1", "2", "", "octopus");
    len = rec(buf, len, H2, "", "B", "b", "3", "4", "", "parent");
    GitLog *l = gl_parse_log(buf, len, NULL);
    CHECK(l && l->n == 2 && l->graph[0].boundary && l->graph[0].links == 1);
    gl_free(l);
}

TEST(parse_log) {
    static char buf[4096];
    size_t len = 0;
    /* The order of git log: the newest first. */
    len = rec(buf, len, H5, H3 " " H4, "Asha Rao", "ASHA@Example.com", "5000", "5001", "HEAD -> main, origin/main", "Merge side");
    len = rec(buf, len, "short", H5, "Bad", "bad@example.com", "4000", "4000", "", "bad hash");
    len = rec(buf, len, H3, H2, "Ben Lee", "ben@example.com", "3000", "3100", "tag: v1.0, tag: rel, origin/x",
              "caf\xC3\xA9 \x1f with a separator");
    len = rec(buf, len, H4, H2, "asha old", "asha@example.com", "2500", "2500", "", "Side work");
    len = rec(buf, len, H2, H1, "Ben Lee", "Ben@example.com", "1000", "1000", "", "Second");
    len = rec(buf, len, H1, "", "\xC3\x89mile Zola", "emile@example.com", "1000", "1000", "", "First");
    len = rec(buf, len, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "", "Bad Time", "t@example.com", "abc", "1", "", "bad time");

    GitLog *l = gl_parse_log(buf, len, "asha@example.COM");
    CHECK(l != NULL);
    if (!l) return;
    CHECK(l->n == 5);                              /* two bad records are skipped */
    CHECK(l->lanes == 2 && l->graph[0].links == 3 && l->graph[0].above == 0);
    CHECK(l->graph[1].commit == 3 && l->graph[2].commit == 2);
    CHECK(l->graph[2].lane == 1 && l->graph[2].links == 1 && l->graph[2].below == 1);
    CHECK(l->graph[4].below == 0 && !l->graph[4].boundary);
    CHECK(!strcmp(pool_str(l, l->c[4].parent_ids), H3 " " H4));
    CHECK(!strcmp(pool_str(l, l->c[4].decorations), "HEAD -> main, origin/main"));
    CHECK(l->author_n == 3);                       /* unique by e-mail without case */
    /* Sorted by author time. The tie of H1 and H2 keeps the older commit first. */
    CHECK(!strcmp(l->c[0].oid, H1) && !strcmp(l->c[1].oid, H2));
    CHECK(!strcmp(l->c[2].oid, H4) && !strcmp(l->c[3].oid, H3) && !strcmp(l->c[4].oid, H5));
    for (int i = 1; i < l->n; i++) CHECK(l->c[i - 1].at <= l->c[i].at);
    CHECK(l->c[4].flags & GL_MERGE);
    CHECK(l->c[4].parents == 2 && l->c[3].parents == 1 && l->c[0].parents == 0);
    CHECK(l->c[4].flags & GL_HEAD);
    CHECK(l->head == 4);
    CHECK(!(l->c[3].flags & GL_HEAD) && !(l->c[3].flags & GL_MERGE));
    CHECK((l->c[3].flags & GL_TAG) != 0);
    CHECK(!strcmp(pool_str(l, l->c[3].refs), "v1.0, rel"));
    CHECK(!strcmp(pool_str(l, l->c[4].refs), ""));
    CHECK(!strcmp(pool_str(l, l->c[3].subject), "caf\xC3\xA9 \x1f with a separator"));   /* 0x1F stays in the subject */
    CHECK(l->c[3].at == 3000 && l->c[3].ct == 3100);
    CHECK(l->c[4].at == 5000 && l->c[4].ct == 5001);
    /* The authors. The name is the name of the newest commit. */
    const GitAuthor *asha = &l->authors[l->c[4].author];
    CHECK(l->c[2].author == l->c[4].author);
    CHECK(!strcmp(pool_str(l, asha->name), "Asha Rao"));
    CHECK(asha->me && asha->commits == 2);
    CHECK(!strcmp(asha->initials, "AR"));
    const GitAuthor *ben = &l->authors[l->c[3].author];
    CHECK(l->c[1].author == l->c[3].author);
    CHECK(!ben->me && ben->commits == 2 && !strcmp(ben->initials, "BL"));
    const GitAuthor *em = &l->authors[l->c[0].author];
    CHECK(!strcmp(em->initials, "\xC3\x89Z"));
    CHECK(em->hue == gl_hue("emile@example.com"));
    CHECK(gl_find(l, H3) == 3 && gl_find(l, H1) == 0 && gl_find(l, H5) == 4 && gl_find(l, H4) == 2);
    CHECK(gl_find(l, "0000000000000000000000000000000000000000") == -1);
    CHECK(gl_find(l, "abc") == -1);
    CHECK(l->newest_pushed == 4);

    /* Not pushed. */
    const char up[] = H5 "\n" H4 "\nzzzz\n" H5 "\n";
    CHECK(gl_mark_unpushed(l, up, sizeof up - 1) == 2);
    CHECK((l->c[4].flags & GL_UNPUSHED) && (l->c[2].flags & GL_UNPUSHED) && !(l->c[3].flags & GL_UNPUSHED));
    CHECK(l->newest_pushed == 3);
    gl_free(l);

    /* No commits, and a record with no end byte. */
    l = gl_parse_log("", 0, NULL);
    CHECK(l && l->n == 0 && l->head == -1 && l->newest_pushed == -1);
    gl_free(l);
    char one[512];
    size_t ol = rec(one, 0, H1, "", "Solo", "solo@example.com", "7", "7", "HEAD", "Only");
    l = gl_parse_log(one, ol - 1, NULL);   /* without the last 0 byte */
    CHECK(l && l->n == 1 && l->head == 0 && !l->authors[0].me && !strcmp(l->authors[0].initials, "S"));
    gl_free(l);
    /* two initials of 4 bytes each: the second does not fit, and no half of it stays */
    ol = rec(one, 0, H1, "", "\xF0\x9F\x98\x80 \xF0\x9F\x98\x81", "e@example.com", "7", "7", "HEAD", "Only");
    l = gl_parse_log(one, ol, NULL);
    CHECK(l && l->n == 1 && !strcmp(l->authors[0].initials, "\xF0\x9F\x98\x80"));
    gl_free(l);
}

TEST(shortstat) {
    char b[1024];
    int n = sprintf(b, "%c%s\n\n 1 file changed, 1 insertion(+)\n", 0x1e, H1);
    n += sprintf(b + n, "%c%s\n\n 4 files changed, 120 insertions(+), 18 deletions(-)\n", 0x1e, H2);
    n += sprintf(b + n, "%c%s\n\n 2 files changed, 5 deletions(-)\n", 0x1e, H3);
    n += sprintf(b + n, "%c%s\n", 0x1e, H4);   /* a merge: no line */
    GlSize s[8];
    int c = gl_parse_shortstat(b, (size_t)n, s, 8);
    CHECK(c == 4);
    if (c != 4) return;
    CHECK(!strcmp(s[0].oid, H1) && s[0].files == 1 && s[0].ins == 1 && s[0].del == 0);
    CHECK(!strcmp(s[1].oid, H2) && s[1].files == 4 && s[1].ins == 120 && s[1].del == 18);
    CHECK(s[2].files == 2 && s[2].ins == 0 && s[2].del == 5);
    CHECK(!strcmp(s[3].oid, H4) && s[3].files == 0 && s[3].ins == 0 && s[3].del == 0);
    CHECK(gl_parse_shortstat(b, (size_t)n, s, 2) == 2);   /* the limit */
    CHECK(gl_parse_shortstat("", 0, s, 8) == 0);
}

TEST(mark_height) {
    CHECK(fabsf(gl_mark_h(0, 8, 18) - 8.0f) < 1e-4f);
    CHECK(fabsf(gl_mark_h(1, 8, 18) - (8.0f + 10.0f / 12.0f)) < 1e-4f);
    CHECK(fabsf(gl_mark_h(4095, 8, 18) - 18.0f) < 1e-3f);
    CHECK(fabsf(gl_mark_h(100000, 8, 18) - 18.0f) < 1e-4f);
    CHECK(gl_mark_h(-5, 10, 34) == 10.0f);
}

/* 2026-01-01 00:00:00 UTC */
#define T2026 1767225600.0

static void view_ticks(TlView v, float width, int off, TlTick *t, int *n) {
    float pps = width / (float)(v.t1 - v.t0);
    *n = tl_ticks(v, pps, 72.0f, off, t, 300);
}

TEST(ticks) {
    static TlTick t[300];
    int n;
    /* Hours: one day over 1440 px gives a step of 3 hours. */
    TlView day = { T2026, T2026 + 86400 };
    view_ticks(day, 1440, 0, t, &n);
    CHECK(n == 9);
    if (n == 9) {
        CHECK(!strcmp(t[0].text, "Jan 1") && t[0].major);
        CHECK(!strcmp(t[1].text, "03:00") && !t[1].major);
        CHECK(!strcmp(t[8].text, "Jan 2") && t[8].t == T2026 + 86400);
        for (int i = 1; i < n; i++) CHECK(t[i].t - t[i - 1].t == 10800);
    }
    /* A zoom that gives hours of 1 hour (1 hour is 72 px or more). */
    TlView six = { T2026, T2026 + 6 * 3600 };
    view_ticks(six, 600, 0, t, &n);
    CHECK(n == 7 && t[1].t - t[0].t == 3600);
    /* Local midnight with an offset of +5:30 and of -8:00. */
    view_ticks(day, 1440, 19800, t, &n);
    bool found = false;
    for (int i = 0; i < n; i++) if (!strcmp(t[i].text, "Jan 2") && t[i].major) { found = true; CHECK(t[i].t == T2026 + 86400 - 19800); }
    CHECK(found);
    CHECK(n >= 1 && !strcmp(t[0].text, "06:00") && t[0].t == T2026 + 1800);
    view_ticks(day, 1440, -28800, t, &n);
    found = false;
    for (int i = 0; i < n; i++) if (!strcmp(t[i].text, "Jan 1") && t[i].major) { found = true; CHECK(t[i].t == T2026 + 28800); }
    CHECK(found);
    /* Days: 19 days over 900 px give a step of 2 days. */
    TlView d19 = { T2026 - 30 * 86400.0, T2026 - 11 * 86400.0 };   /* 2025-12-02 to 2025-12-21 */
    view_ticks(d19, 900, 0, t, &n);
    CHECK(n >= 9);
    for (int i = 1; i < n; i++) CHECK(t[i].t - t[i - 1].t == 172800);
    CHECK(n > 0 && !strcmp(t[0].text, "Dec 2") && !t[0].major);
    /* Single days: 5 days over 600 px. */
    TlView d5 = { T2026, T2026 + 5 * 86400.0 };
    view_ticks(d5, 600, 0, t, &n);
    CHECK(n == 6 && t[1].t - t[0].t == 86400);
    /* Weeks: 120 days over 900 px give a step of 2 weeks, on a Monday. */
    TlView w120 = { T2026, T2026 + 120 * 86400.0 };
    view_ticks(w120, 900, 0, t, &n);
    CHECK(n >= 8);
    for (int i = 0; i < n; i++) {
        long long days = (long long)floor(t[i].t / 86400.0);
        CHECK(((days + 3) % 7) == 0);
        if (i) CHECK(t[i].t - t[i - 1].t == 14 * 86400.0);
    }
    /* One week steps: 40 days over 900 px. */
    TlView w40 = { T2026, T2026 + 40 * 86400.0 };
    view_ticks(w40, 900, 0, t, &n);
    CHECK(n >= 5 && t[1].t - t[0].t == 7 * 86400.0);
    /* Months, with "Jan 2026" at the year change. */
    TlView m300 = { T2026 - 78 * 86400.0, T2026 + 222 * 86400.0 };   /* about 2025-10-15 to 2026-08-11 */
    view_ticks(m300, 900, 0, t, &n);
    found = false;
    bool nov = false;
    for (int i = 0; i < n; i++) {
        if (!strcmp(t[i].text, "Jan 2026")) { found = true; CHECK(t[i].t == T2026 && t[i].major); }
        if (!strcmp(t[i].text, "Nov")) nov = true;
        if (i) CHECK(t[i].t - t[i - 1].t >= 28 * 86400.0 && t[i].t - t[i - 1].t <= 31 * 86400.0);
    }
    CHECK(found && nov);
    /* Three months. */
    TlView m700 = { T2026 - 400 * 86400.0, T2026 + 300 * 86400.0 };
    view_ticks(m700, 900, 0, t, &n);
    CHECK(n >= 5);
    for (int i = 1; i < n; i++) CHECK(t[i].t - t[i - 1].t >= 89 * 86400.0 && t[i].t - t[i - 1].t <= 92 * 86400.0);
    /* Years. */
    TlView y5 = { T2026 - 3 * 365.25 * 86400, T2026 + 2 * 365.25 * 86400 };
    view_ticks(y5, 900, 0, t, &n);
    CHECK(n == 5 && !strcmp(t[0].text, "2024") && t[0].major);
    CHECK(!strcmp(t[2].text, "2026") && t[2].t == T2026);
    /* The order and the limits for every zoom from one hour to 8 years. */
    for (double span = 3600; span < 8 * 365.25 * 86400; span *= 1.37) {
        TlView v = { T2026 - span * 0.4, T2026 + span * 0.6 };
        view_ticks(v, 1000, 3600, t, &n);
        CHECK(n <= 300);
        for (int i = 0; i < n; i++) {
            CHECK(t[i].t >= v.t0 && t[i].t <= v.t1);
            if (i) CHECK(t[i].t > t[i - 1].t);
        }
    }
    CHECK(tl_ticks(day, 0.0f, 72.0f, 0, t, 300) == 0);
    CHECK(tl_ticks(day, 0.01f, 72.0f, 0, t, 0) == 0);
}

static unsigned lcg_state = 12345;
static float frand(void) { lcg_state = lcg_state * 1664525u + 1013904223u; return (float)(lcg_state >> 8) / (float)(1 << 24); }

static int cmp_f(const void *a, const void *b) { float x = *(const float *)a, y = *(const float *)b; return (x > y) - (x < y); }

TEST(lens) {
    enum { N = 1000 };
    static float bx[N];
    float cx = 400, R = 120, g;
    for (int i = 0; i < N; i++) bx[i] = frand() * 800.0f;
    qsort(bx, N, sizeof(float), cmp_f);
    const float ks[] = { 0.25f, 0.5f, 1.0f };
    for (int j = 0; j < 3; j++) {
        float prev = -1e9f;
        bool ordered = true;
        for (int i = 0; i < N; i++) {
            float x = tl_lens(bx[i], cx, ks[j], R, &g);
            if (x < prev - 1e-3f) ordered = false;
            prev = x;
            CHECK(g >= 0.0f && g <= 1.0f);
        }
        CHECK(ordered);
        /* No jump at the edge of the lens. */
        float e = 0.005f;
        CHECK(fabsf(tl_lens(cx + R - e, cx, ks[j], R, &g) - (cx + R - e)) < 0.01f);
        CHECK(fabsf(tl_lens(cx - R + e, cx, ks[j], R, &g) - (cx - R + e)) < 0.01f);
        CHECK(tl_lens(cx + R + 1, cx, ks[j], R, &g) == cx + R + 1 && g == 0.0f);
    }
    for (int i = 0; i < N; i++) CHECK(tl_lens(bx[i], cx, 0.0f, R, &g) == bx[i] && g == 0.0f);
    CHECK(tl_lens(cx, cx, 1.0f, R, &g) == cx && g == 1.0f);
    /* The marks move apart: a mark near the cursor goes further away from it. */
    for (int j = -100; j <= 100; j++) {
        float x = cx + R * j / 100.0f;
        CHECK(fabsf(tl_lens(x, cx, 1.0f, R, &g) - x) <= R * 0.05f);
    }
    CHECK(tl_lens(cx + 10, cx, 1.0f, R, &g) > cx + 10);
    CHECK(tl_lens(cx - 10, cx, 1.0f, R, &g) < cx - 10);
    CHECK(tl_lens(cx + R, cx, 1.0f, R, &g) == cx + R);
}

TEST(hit) {
    float x[] = { 100, 150, 160, 400 };
    uint8_t live[] = { 1, 1, 1, 1 };
    float d;
    CHECK(tl_hit(x, live, 0, 4, 157, 14, 0, false, &d) == 2 && fabsf(d - 3) < 1e-4f);
    CHECK(tl_hit(x, live, 0, 4, 200, 14, 0, false, &d) == -1);
    CHECK(tl_hit(x, live, 0, 4, 399, 14, 0, false, &d) == 3);
    CHECK(tl_hit(x, live, 1, 3, 100, 14, 0, false, &d) == -1);   /* outside lo..hi */
    live[2] = 0;
    CHECK(tl_hit(x, live, 0, 4, 159, 14, 0, false, &d) == 1);    /* a mark that is not live is skipped */
    CHECK(tl_hit(x, NULL, 0, 4, 159, 14, 0, false, &d) == 2);
    /* The Now dot. */
    CHECK(tl_hit(x, NULL, 0, 4, 200, 14, 203, true, &d) == TL_NOW);   /* the mark is too far */
    float y[] = { 198 };
    CHECK(tl_hit(y, NULL, 0, 1, 200, 14, 201, true, &d) == TL_NOW);   /* the dot is nearer */
    CHECK(tl_hit(y, NULL, 0, 1, 200, 14, 203, true, &d) == 0);        /* the mark is nearer */
    CHECK(tl_hit(y, NULL, 0, 1, 200, 14, 201, false, &d) == 0);       /* the dot is not live */
    CHECK(tl_hit(y, NULL, 0, 0, 200, 14, 215, true, &d) == -1);       /* the dot is 15 px away */
    CHECK(tl_hit(y, NULL, 0, 0, 200, 14, 209, true, &d) == TL_NOW);
    /* Groups. */
    float bx[] = { 10, 10.5f, 11.9f, 12.1f, 20 };
    int out[8];
    CHECK(tl_group(bx, NULL, 0, 5, 0, 2.0f, out, 8) == 3);
    CHECK(out[0] == 0 && out[1] == 1 && out[2] == 2);
    CHECK(tl_group(bx, NULL, 0, 5, 4, 2.0f, out, 8) == 1);
    uint8_t lv[] = { 1, 0, 1, 1, 1 };
    CHECK(tl_group(bx, lv, 0, 5, 0, 2.0f, out, 8) == 2);
    CHECK(tl_group(bx, NULL, 0, 5, 0, 2.0f, out, 1) == 3 && out[0] == 0);   /* the count is the total */
    CHECK(tl_group(bx, NULL, 0, 5, -1, 2.0f, out, 8) == 0);
}

TEST(range) {
    static char buf[2048];
    size_t len = 0;
    len = rec(buf, len, H3, "", "A", "a@x", "300", "300", "", "c");
    len = rec(buf, len, H2, "", "A", "a@x", "200", "200", "", "b");
    len = rec(buf, len, H1, "", "A", "a@x", "100", "100", "", "a");
    GitLog *l = gl_parse_log(buf, len, NULL);
    int lo, hi;
    tl_range(l, 100, 300, &lo, &hi);
    CHECK(lo == 0 && hi == 3);
    tl_range(l, 101, 299, &lo, &hi);
    CHECK(lo == 1 && hi == 2);
    tl_range(l, 400, 500, &lo, &hi);
    CHECK(lo == 3 && hi == 3);
    tl_range(l, 0, 50, &lo, &hi);
    CHECK(lo == 0 && hi == 0);
    gl_free(l);
}

TEST(view_and_motion) {
    double tmin = 0, tmax = 1e6;
    TlView v = tl_clamp((TlView){ 9e5, 1.2e6 }, tmin, tmax, 3600);
    CHECK(v.t1 == 1e6 && fabs(v.t0 - 7e5) < 1e-6);
    v = tl_clamp((TlView){ 5e5, 5e5 + 10 }, tmin, tmax, 3600);
    CHECK(fabs((v.t1 - v.t0) - 3600) < 1e-6 && v.t0 >= tmin && v.t1 <= tmax);
    v = tl_clamp((TlView){ -5e6, 5e6 }, tmin, tmax, 3600);
    CHECK(v.t0 == 0 && v.t1 == 1e6);
    v = tl_clamp((TlView){ -100, 5000 }, tmin, tmax, 3600);
    CHECK(v.t0 == 0 && fabs(v.t1 - 5100) < 1e-6);
    CHECK(fabs(tl_x((TlView){ 100, 200 }, 150, 14, 800) - 414) < 1e-9);
    CHECK(fabs(tl_t((TlView){ 100, 200 }, 414, 14, 800) - 150) < 1e-9);

    /* The zoom keeps the time under the cursor. */
    TlAxis a;
    memset(&a, 0, sizeof a);
    tl_axis_bounds(&a, 0, 1e7, 800);
    a.view = (TlView){ 1e6, 2e6 };
    double tc = a.view.t0 + 0.3 * (a.view.t1 - a.view.t0);
    tl_axis_zoom_at(&a, 0.3f, 2.0, 0);
    CHECK(fabs((a.view.t1 - a.view.t0) - 5e5) < 1e-3);
    CHECK(fabs(a.view.t0 + 0.3 * (a.view.t1 - a.view.t0) - tc) < 0.1);   /* 0.3f is not 0.3 */
    /* The same in 150 ms. */
    a.view = (TlView){ 1e6, 2e6 };
    tl_axis_zoom_at(&a, 0.3f, 2.0, 0.15f);
    CHECK(a.tw.kind == 2);
    CHECK(tl_axis_step(&a, 10.0, 0.016f, false, 0, 1e7));
    CHECK(tl_axis_step(&a, 10.075, 0.016f, false, 0, 1e7));
    double mid = a.view.t0 + 0.3 * (a.view.t1 - a.view.t0);
    CHECK(fabs(mid - tc) < 1.0);
    CHECK((a.view.t1 - a.view.t0) < 1e6 && (a.view.t1 - a.view.t0) > 5e5);
    tl_axis_step(&a, 10.2, 0.016f, false, 0, 1e7);
    CHECK(a.tw.kind == 0 && fabs((a.view.t1 - a.view.t0) - 5e5) < 1e-3);
    /* The zoom stops at one hour and at the full history. */
    tl_axis_zoom_at(&a, 0.5f, 1e9, 0);
    CHECK(fabs((a.view.t1 - a.view.t0) - 3600) < 1e-6);
    tl_axis_zoom_at(&a, 0.5f, 1e-9, 0);
    CHECK(a.view.t0 == 0 && a.view.t1 == 1e7);

    /* The lens strength: 1 after 140 ms, 0 after 220 ms. */
    memset(&a, 0, sizeof a);
    tl_axis_bounds(&a, 0, 1e7, 800);
    a.view = (TlView){ 1e6, 2e6 };
    a.on = true;
    CHECK(tl_axis_step(&a, 1.0, 0.07f, false, 0, 1e7));
    CHECK(a.k > 0.0f && a.k < 1.0f);
    CHECK(a.k > 0.5f);   /* ease out: more than the straight line at half the time */
    tl_axis_step(&a, 1.07, 0.07f, false, 0, 1e7);
    CHECK(a.k == 1.0f);
    CHECK(!tl_axis_step(&a, 1.2, 0.016f, false, 0, 1e7));   /* the lens is on and nothing moves: no frame needed */
    a.on = false;
    CHECK(tl_axis_step(&a, 2.0, 0.11f, false, 0, 1e7));
    CHECK(a.k > 0.0f && a.k < 1.0f);
    CHECK(!tl_axis_step(&a, 2.11, 0.11f, false, 0, 1e7));
    CHECK(a.k == 0.0f);
    /* Reduced motion: at once. */
    a.on = true;
    CHECK(!tl_axis_step(&a, 3.0, 0.0f, true, 0, 1e7));
    CHECK(a.k == 1.0f);
    tl_axis_set(&a, (TlView){ 3e6, 4e6 }, 0.15f);
    CHECK(a.tw.kind == 1);
    tl_axis_step(&a, 3.0, 0.0f, true, 0, 1e7);
    CHECK(a.tw.kind == 0 && a.view.t0 == 3e6 && a.view.t1 == 4e6);

    /* A linear move in 150 ms. */
    tl_axis_set(&a, (TlView){ 5e6, 6e6 }, 0.15f);
    tl_axis_step(&a, 5.0, 0.016f, false, 0, 1e7);
    tl_axis_step(&a, 5.075, 0.016f, false, 0, 1e7);
    CHECK(a.view.t0 > 3e6 && a.view.t0 < 5e6);
    tl_axis_step(&a, 5.2, 0.016f, false, 0, 1e7);
    CHECK(a.view.t0 == 5e6 && a.view.t1 == 6e6 && a.tw.kind == 0);

    /* Pan: a positive dx shows earlier times. The view stops at the limits. */
    a.view = (TlView){ 5e6, 6e6 };
    tl_axis_pan_px(&a, 80, 800);
    CHECK(fabs(a.view.t0 - 4.9e6) < 1e-3 && fabs(a.view.t1 - 5.9e6) < 1e-3);
    a.view = (TlView){ 0, 1e6 };
    a.vel = 2;
    tl_axis_pan_px(&a, 100, 800);
    CHECK(a.view.t0 == 0 && a.vel == 0);

    /* Inertia stops. */
    a.on = false;
    a.view = (TlView){ 5e6, 6e6 };
    a.vel = 1.5;
    a.px = 800;
    int frames = 0;
    double now = 10;
    while (tl_axis_step(&a, now, 0.016f, false, 0, 1e7) && frames < 5000) { now += 0.016; frames++; }
    CHECK(frames > 10 && frames < 2000);
    CHECK(a.vel == 0);
    CHECK(a.view.t0 < 5e6);
    /* Drag sets the velocity. With reduced motion there is no inertia. */
    a.view = (TlView){ 5e6, 6e6 };
    tl_axis_drag(&a, 10, 16, 800);
    CHECK(a.vel > 0);
    CHECK(!tl_axis_step(&a, now + 1, 0.016f, true, 0, 1e7));
    CHECK(a.vel == 0);
    a.vel = 1;
    a.dragging = true;
    double before = a.view.t0;
    tl_axis_step(&a, now + 2, 0.016f, false, 0, 1e7);
    CHECK(a.view.t0 == before);   /* no inertia while the mouse button is down */
}

TEST(colours_and_words) {
    CHECK(gl_hue("Asha@Example.com") == gl_hue("asha@example.com"));
    CHECK(gl_hue("a@x") == gl_hue("a@x"));
    bool seen[GL_HUES] = { false };
    char em[32];
    for (int i = 0; i < 500; i++) {
        sprintf(em, "user%d@example.com", i);
        int h = gl_hue(em);
        CHECK(h >= 0 && h < GL_HUES);
        if (h >= 0 && h < GL_HUES) seen[h] = true;
    }
    for (int i = 0; i < GL_HUES; i++) CHECK(seen[i]);
    CHECK(gl_hue("") >= 0 && gl_hue(NULL) >= 0);

    /* The strip colour of Normal: L.bar in src/look.c (dark 44, light 249). The window colours are checked too. */
    const uint8_t bar_dark[3] = { 44, 44, 44 }, bar_light[3] = { 249, 249, 249 };
    const uint8_t win_dark[3] = { 32, 32, 32 }, win_light[3] = { 243, 243, 243 };
    for (int h = 0; h < GL_HUES; h++) {
        uint8_t c[3];
        gl_palette(h, true, c);
        CHECK(gl_contrast(c, bar_dark) >= 3.0);
        CHECK(gl_contrast(c, win_dark) >= 3.0);
        gl_palette(h, false, c);
        CHECK(gl_contrast(c, bar_light) >= 3.0);
        CHECK(gl_contrast(c, win_light) >= 3.0);
    }
    const uint8_t black[3] = { 0, 0, 0 }, white[3] = { 255, 255, 255 };
    CHECK(fabs(gl_contrast(black, white) - 21.0) < 1e-6);
    CHECK(fabs(gl_contrast(white, white) - 1.0) < 1e-9);

    char s[64];
    int64_t now = 1800000000;
    gl_age(s, sizeof s, now, now - 5); CHECK(!strcmp(s, "1 minute ago"));
    gl_age(s, sizeof s, now, now + 50); CHECK(!strcmp(s, "1 minute ago"));
    gl_age(s, sizeof s, now, now - 5 * 60); CHECK(!strcmp(s, "5 minutes ago"));
    gl_age(s, sizeof s, now, now - 3 * 3600); CHECK(!strcmp(s, "3 hours ago"));
    gl_age(s, sizeof s, now, now - 1 * 3600); CHECK(!strcmp(s, "1 hour ago"));
    gl_age(s, sizeof s, now, now - 2 * 86400); CHECK(!strcmp(s, "2 days ago"));
    gl_age(s, sizeof s, now, now - 21 * 86400); CHECK(!strcmp(s, "3 weeks ago"));
    gl_age(s, sizeof s, now, now - 150 * 86400); CHECK(!strcmp(s, "5 months ago"));
    gl_age(s, sizeof s, now, now - 730 * 86400); CHECK(!strcmp(s, "2 years ago"));
    gl_span_words(s, sizeof s, 3 * 3600); CHECK(!strcmp(s, "3 hours"));
    gl_span_words(s, sizeof s, 1800); CHECK(!strcmp(s, "1 hour"));
    gl_span_words(s, sizeof s, 12 * 86400.0); CHECK(!strcmp(s, "12 days"));
    gl_span_words(s, sizeof s, 21 * 86400.0); CHECK(!strcmp(s, "3 weeks"));
    gl_span_words(s, sizeof s, 152 * 86400.0); CHECK(!strcmp(s, "5 months"));
    gl_age(s, 5, now, now - 5 * 60);   /* a short buffer must not overflow */
    CHECK(strlen(s) == 4);
}

/* ---- check 9 and the log service: a real repository (needs git.exe) ---------------------------------------- */

#ifdef _WIN32
static int run_git_in(const wchar_t *dir, const wchar_t *args) {
    wchar_t cmd[4096];
    _snwprintf(cmd, 4096, L"cmd.exe /d /c \"cd /d \"%ls\" && git %ls >NUL 2>NUL\"", dir, args);
    STARTUPINFOW si = { sizeof si };
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) return -1;
    WaitForSingleObject(pi.hProcess, 120000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return (int)code;
}

#define GID L"-c user.name=\"Asha Rao\" -c user.email=asha@example.invalid -c commit.gpgsign=false"

static wchar_t small_repo[MAX_PATH * 2], big_repo[MAX_PATH * 2];

/* 3 commits, a tag on the second. */
static bool make_small_repo(void) {
    fx_dir(L"small");
    fx_path(small_repo, L"small");
    bool ok = run_git_in(small_repo, L"init -q -b main") == 0;
    fx_file(L"small\\a.txt", "one\n");
    ok = ok && run_git_in(small_repo, L"add -A") == 0 && run_git_in(small_repo, GID L" commit -q -m first") == 0;
    fx_file(L"small\\a.txt", "one\ntwo\n");
    fx_file(L"small\\b.txt", "b\n");
    ok = ok && run_git_in(small_repo, L"add -A") == 0 && run_git_in(small_repo, GID L" commit -q -m second") == 0;
    ok = ok && run_git_in(small_repo, GID L" tag v1.0") == 0;
    fx_file(L"small\\a.txt", "two\n");
    ok = ok && run_git_in(small_repo, L"add -A") == 0 &&
         run_git_in(small_repo, GID L" commit -q -m \"third caf\x00e9\"") == 0;
    ok = ok && run_git_in(small_repo, L"config user.email asha@example.invalid") == 0;
    return ok;
}

/* Many commits (git fast-import), so that pass 1 takes some time. */
static bool make_big_repo(int commits) {
    fx_dir(L"big");
    fx_path(big_repo, L"big");
    if (run_git_in(big_repo, L"init -q -b main") != 0) return false;
    wchar_t stream[MAX_PATH * 2];
    fx_path(stream, L"stream.fi");
    FILE *f = _wfopen(stream, L"wb");
    if (!f) return false;
    for (int i = 0; i < commits; i++) {
        char msg[64], body[64];
        int ml = snprintf(msg, sizeof msg, "commit %d", i);
        int bl = snprintf(body, sizeof body, "line %d\n", i);
        fprintf(f, "commit refs/heads/main\ncommitter Ben Lee <ben@example.invalid> %d +0000\ndata %d\n%s\n"
                   "M 644 inline f%d.txt\ndata %d\n%s\n", 1700000000 + i * 600, ml, msg, i % 50, bl, body);
    }
    fclose(f);
    wchar_t args[MAX_PATH * 3];
    _snwprintf(args, countof(args), L"fast-import --quiet < \"%ls\"", stream);
    return run_git_in(big_repo, args) == 0;
}

static bool hex40(const char *s) {
    for (int i = 0; i < 40; i++) if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return false;
    return true;
}

TEST(real_exec) {
    CHECK(make_small_repo());
    char err[200];
    GitOutput o;
    const wchar_t *rp[] = { L"rev-parse", L"HEAD" };
    CHECK(git_exec(small_repo, rp, 2, 10000, 4096, NULL, &o, err, (int)sizeof err));
    CHECK(o.code == 0 && o.len == 41 && hex40(o.data) && o.data[40] == '\n' && o.data[41] == 0);
    git_output_free(&o);
    const wchar_t *ls[] = { L"--no-lazy-fetch", L"ls-tree", L"-z", L"HEAD~1" };
    CHECK(git_exec(small_repo, ls, countof(ls), 10000, 4096, NULL, &o, err, sizeof err));
    GlTree tree = { 0 };
    CHECK(!o.code && gl_tree_parse(o.data, o.len, &tree) && tree.n == 2);
    git_output_free(&o);
    if (tree.n == 2) {
        wchar_t oid[41];
        w_from_u8(oid, 41, tree.entries[0].oid, -1);
        const wchar_t *blob[] = { L"--no-lazy-fetch", L"cat-file", L"blob", oid };
        CHECK(git_exec(small_repo, blob, countof(blob), 10000, 4096, NULL, &o, err, sizeof err));
        CHECK(!o.code && !strcmp(o.data, "one\ntwo\n"));
        git_output_free(&o);
    }
    gl_tree_free(&tree);
    const wchar_t *bad[] = { L"log", L"--no-such-option-for-a-test" };
    CHECK(git_exec(small_repo, bad, 2, 10000, 4096, NULL, &o, err, (int)sizeof err));   /* git ran */
    CHECK(o.code != 0);
    git_output_free(&o);
    CHECK(!git_exec(small_repo, rp, 2, 10000, 8, NULL, &o, err, (int)sizeof err));   /* 41 bytes > 8 */
    CHECK(err[0] != 0 && o.data == NULL);
    volatile long cancel = 1;
    CHECK(!git_exec(small_repo, rp, 2, 10000, 4096, &cancel, &o, err, (int)sizeof err));
    CHECK(!strcmp(err, "cancelled"));
    /* An argument with a space and a quote goes to git as one argument. */
    const wchar_t *msg[] = { L"log", L"-1", L"--format=tformat:a \"b\" c" };
    CHECK(git_exec(small_repo, msg, 3, 10000, 4096, NULL, &o, err, (int)sizeof err));
    CHECK(o.code == 0 && !strcmp(o.data, "a \"b\" c\n"));
    git_output_free(&o);

    /* The three runs of pass 1. */
    const wchar_t *owner[] = { L"config", L"--get", L"user.email" };
    CHECK(git_exec(small_repo, owner, 3, 5000, 4096, NULL, &o, err, (int)sizeof err));
    CHECK(o.code == 0 && !strncmp(o.data, "asha@example.invalid", 20));
    git_output_free(&o);
    const wchar_t *up[] = { L"rev-list", L"HEAD", L"^@{upstream}", L"--" };
    CHECK(git_exec(small_repo, up, 4, 20000, 8 << 20, NULL, &o, err, (int)sizeof err));
    CHECK(o.code != 0);   /* no upstream */
    git_output_free(&o);
    const wchar_t *lg[] = { L"log", L"-z", L"--no-color", L"--format=%H%x1f%P%x1f%an%x1f%ae%x1f%at%x1f%ct%x1f%D%x1f%s",
                            L"-n", L"50000", L"HEAD", L"--" };
    CHECK(git_exec(small_repo, lg, countof(lg), 60000, (size_t)64 << 20, NULL, &o, err, (int)sizeof err));
    CHECK(o.code == 0);
    GitLog *l = gl_parse_log(o.data, o.len, "ASHA@example.invalid");
    git_output_free(&o);
    CHECK(l && l->n == 3);
    if (l && l->n == 3) {
        CHECK(l->head == 2 && (l->c[2].flags & GL_HEAD));
        CHECK((l->c[1].flags & GL_TAG) && !strcmp(l->pool + l->c[1].refs, "v1.0"));
        CHECK(!strcmp(l->pool + l->c[0].subject, "first"));
        CHECK(!strcmp(l->pool + l->c[2].subject, "third caf\xC3\xA9"));
        CHECK(l->author_n == 1 && l->authors[0].me && !strcmp(l->authors[0].initials, "AR"));
        CHECK(l->newest_pushed == 2);
    }
    gl_free(l);
}

static GitLog *wait_log(const wchar_t *root, bool *failed, int ms) {
    GitLog *l = NULL;
    for (int i = 0; i < ms / 10 && !(l = git_log_get(root, failed)) && !*failed; i++) { git_tick(); Sleep(10); }
    return l;
}

TEST(log_service) {
    bool failed = false;
    CHECK(git_log_get(small_repo, &failed) == NULL && !failed);
    uint64_t rev = git_log_revision();
    git_log_want(small_repo, false);
    GitLog *l = wait_log(small_repo, &failed, 10000);
    CHECK(l != NULL && !failed);
    if (!l) return;
    CHECK(l->n == 3 && git_log_revision() != rev);
    CHECK(git_log_get(big_repo, &failed) == NULL);   /* another root */

    /* pass 2: the sizes of all commits */
    int idx[3] = { 0, 1, 2 };
    CHECK(git_log_sizes_want(l, idx, 3));
    CHECK(!git_log_sizes_want(l, idx, 3));   /* a block is in flight */
    for (int i = 0; i < 1000; i++) {
        git_tick();
        int sized = 0;
        for (int k = 0; k < l->n; k++) sized += (l->c[k].flags & GL_SIZED) != 0;
        if (sized == l->n) break;
        Sleep(10);
    }
    for (int k = 0; k < l->n; k++) CHECK((l->c[k].flags & GL_SIZED) && git_log_sized_at(k) != 0);
    CHECK(l->c[0].files == 1 && l->c[0].ins == 1 && l->c[0].del == 0);   /* first: a.txt with one line */
    CHECK(l->c[1].files == 2 && l->c[1].ins == 2 && l->c[1].del == 0);   /* second: one line in a.txt, b.txt */
    CHECK(l->c[2].files == 1 && l->c[2].ins == 0 && l->c[2].del == 1);   /* third: one line goes from a.txt */
    CHECK(git_log_sizes_want(l, idx, 1));   /* the block is complete: a new one can go */

    /* queries: the details and the files of the second commit, and a ticket that is forgotten */
    {
        wchar_t c1[41], c0[41];
        for (int k = 0; k <= 40; k++) c1[k] = (wchar_t)(unsigned char)l->c[1].oid[k], c0[k] = (wchar_t)(unsigned char)l->c[0].oid[k];
        const wchar_t *qa[] = { L"show", L"-s", L"--no-color",
                                L"--format=%H%x00%an%x00%ae%x00%at%x00%cn%x00%ce%x00%ct%x00%P%x00%B", c1, L"--" };
        const wchar_t *qb[] = { L"diff-tree", L"-r", L"-M", L"-z", L"--raw", L"--numstat", L"--no-commit-id", c0, c1, L"--" };
        uint64_t ta = git_query(small_repo, qa, 6, 0), tb = git_query(small_repo, qb, 10, 0);
        uint64_t tc = git_query(small_repo, qa, 6, 0);
        CHECK(ta && tb && tc && ta != tb);
        git_query_forget(tc);
        GitOutput oa = { 0 }, ob = { 0 };
        bool fa = true, fb = true, ga = false, gb = false;
        for (int i = 0; i < 1000 && !(ga && gb); i++) {
            git_tick();
            if (!ga) ga = git_query_take(ta, &oa, &fa);
            if (!gb) gb = git_query_take(tb, &ob, &fb);
            Sleep(10);
        }
        CHECK(ga && gb && !fa && !fb && oa.code == 0 && ob.code == 0);
        GlDetail g;
        CHECK(gl_parse_detail(oa.data, oa.len, &g) && !strcmp(g.oid, l->c[1].oid));
        gl_detail_free(&g);
        GlChanges ch = { 0 };
        CHECK(gl_parse_changes(ob.data, ob.len, &ch) && ch.n == 2 && ch.ins == 2 && ch.del == 0);
        gl_changes_free(&ch);
        git_output_free(&oa);
        git_output_free(&ob);
        for (int i = 0; i < 50; i++) { git_tick(); Sleep(5); }
        CHECK(!git_query_take(tc, NULL, NULL));   /* forgotten */
    }

    /* A second root during pass 1 cancels the first, with no error. */
    if (big_repo[0]) {
        uint64_t t0 = GetTickCount64();
        git_log_want(big_repo, false);
        Sleep(40);
        git_log_want(small_repo, true);
        failed = false;
        GitLog *s = NULL;
        for (int i = 0; i < 1000; i++) {
            git_tick();
            s = git_log_get(small_repo, &failed);
            if ((s && s != l) || failed) break;
            Sleep(10);
        }
        CHECK(!failed);
        CHECK(git_log_get(big_repo, &failed) == NULL && !failed);   /* the big log never came */
        printf("  the second root: %llu ms\n", (unsigned long long)(GetTickCount64() - t0));
        /* and the big log, when it is wanted */
        uint64_t b0 = GetTickCount64();
        git_log_want(big_repo, false);
        GitLog *b = wait_log(big_repo, &failed, 30000);
        CHECK(b && !failed && b->n == GIT_PAGE_SIZE && b->more);
        for (int page = 1; b && page <= 3; page++) {
            char first[41];
            strcpy(first, b->c[0].oid);
            CHECK(git_log_page(1) == page);
            for (int i = 0; i < 500; i++) {
                git_tick();
                b = git_log_get(big_repo, &failed);
                if (failed || (b && b->page == page)) break;
                Sleep(10);
            }
            CHECK(b && b->n == GIT_PAGE_SIZE && b->page == page && b->more == (page < 3));
            CHECK(b && gl_find(b, first) < 0);
        }
        printf("  pass 1 of the big root: %llu ms\n", (unsigned long long)(GetTickCount64() - b0));
        /* A new log of the same root does not stop a query that runs. */
        const wchar_t *slow[] = { L"log", L"--stat", L"-n", L"4000", L"--" };
        uint64_t tq = git_query(big_repo, slow, countof(slow), (size_t)16 << 20);
        Sleep(60);
        git_log_want(big_repo, true);
        GitOutput oq = { 0 };
        bool fq = true, gq = false;
        for (int i = 0; i < 3000 && !gq; i++) {
            git_tick();
            gq = git_query_take(tq, &oq, &fq);
            Sleep(10);
        }
        CHECK(gq && !fq && oq.code == 0);
        git_output_free(&oq);
        /* git_quit during a pass 1 returns soon */
        git_log_want(big_repo, true);
        Sleep(30);
    }
    uint64_t q0 = GetTickCount64();
    git_quit();
    uint64_t q = GetTickCount64() - q0;
    printf("  git_quit: %llu ms\n", (unsigned long long)q);
    CHECK(q < 2000);
}

#endif
TEST(detail_and_changes) {
    /* git show -s --format=%H%x00%an%x00%ae%x00%at%x00%cn%x00%ce%x00%ct%x00%P%x00%B */
    static const char d[] = "1111111111111111111111111111111111111111\0Asha Rao\0asha@example.invalid\0" "100\0"
                            "Ben\0ben@example.invalid\0" "200\0aaaa bbbb\0Subject line\n\nBody one\nBody two\n\n";
    GlDetail g;
    CHECK(gl_parse_detail(d, sizeof d - 1, &g));
    CHECK(!strcmp(g.author, "Asha Rao") && !strcmp(g.email, "asha@example.invalid") && g.at == 100);
    CHECK(!strcmp(g.committer, "Ben") && !strcmp(g.cemail, "ben@example.invalid") && g.ct == 200);
    CHECK(!strcmp(g.parents, "aaaa bbbb"));
    CHECK(!strcmp(g.message, "Subject line\n\nBody one\nBody two"));   /* no breaks at the end */
    char subj[64];
    const char *body;
    gl_message_split(g.message, subj, (int)sizeof subj, &body);
    CHECK(!strcmp(subj, "Subject line") && !strcmp(body, "Body one\nBody two"));
    gl_message_split("Only a subject", subj, (int)sizeof subj, &body);
    CHECK(!strcmp(subj, "Only a subject") && !strcmp(body, ""));
    gl_message_split("ab\xC3\xA9", subj, 4, &body);   /* no half of a character at the cut */
    CHECK(!strcmp(subj, "ab"));
    gl_detail_free(&g);
    CHECK(!gl_parse_detail("short", 5, &g));

    /* diff-tree -r -M -z --raw --numstat: a change, a rename, a binary file, an add */
    static const char c[] =
        ":100644 100644 aaa bbb M\0src/a.c\0"
        ":100644 100644 ccc ddd R087\0old/b.c\0new/b.c\0"
        ":100644 100644 eee fff M\0img.png\0"
        ":000000 100644 000 ggg A\0docs/n e w.md\0"
        "3\t1\tsrc/a.c\0"
        "10\t2\t\0old/b.c\0new/b.c\0"
        "-\t-\timg.png\0"
        "7\t0\tdocs/n e w.md\0";
    GlChanges ch = { 0 };
    CHECK(gl_parse_changes(c, sizeof c - 1, &ch));
    CHECK(ch.n == 4);
    if (ch.n == 4) {
        CHECK(ch.f[0].status == 'M' && !strcmp(ch.pool + ch.f[0].path, "src/a.c") && ch.f[0].ins == 3 && ch.f[0].del == 1);
        CHECK(ch.f[1].status == 'R' && !strcmp(ch.pool + ch.f[1].path, "new/b.c") &&
              !strcmp(ch.pool + ch.f[1].old, "old/b.c") && ch.f[1].ins == 10);
        CHECK(ch.f[2].flags & GL_FILE_BINARY);
        CHECK(ch.f[3].status == 'A' && !strcmp(ch.pool + ch.f[3].path, "docs/n e w.md") && ch.f[3].old == 0);
    }
    CHECK(ch.ins == 20 && ch.del == 3);
    static const char u[] = "notes.txt\0src/scratch.c\0";
    CHECK(gl_add_untracked(u, sizeof u - 1, &ch));
    CHECK(ch.n == 6 && ch.f[5].status == '?' && !strcmp(ch.pool + ch.f[5].path, "src/scratch.c"));
    CHECK(!strcmp(gl_path_name("src/scratch.c"), "scratch.c") && !strcmp(gl_path_name("top"), "top"));
    gl_changes_free(&ch);
    CHECK(!gl_parse_changes("no tabs here", 12, &ch));
    gl_changes_free(&ch);

    /* the diff view: the cut and the binary mark */
    const char *dv = "diff --git a/x b/x\n@@ -1 +1 @@\n-a\n+b\n";
    bool bin, cut;
    CHECK(gl_diff_view(dv, strlen(dv), 5000, &bin, &cut) == strlen(dv) && !bin && !cut);
    size_t k = gl_diff_view(dv, strlen(dv), 2, &bin, &cut);
    CHECK(cut && k == strlen("diff --git a/x b/x\n@@ -1 +1 @@\n"));
    const char *bd = "diff --git a/i b/i\nBinary files a/i and b/i differ\n";
    gl_diff_view(bd, strlen(bd), 5000, &bin, &cut);
    CHECK(bin && !cut);
}

#ifdef _WIN32
static void on_wake(void) {}
#endif

int main(void) {
    RUN(diff_pairs);
    RUN(snapshot_tree);
    RUN(parse_log);
    RUN(shortstat);
    RUN(mark_height);
    RUN(ticks);
    RUN(lens);
    RUN(hit);
    RUN(range);
    RUN(view_and_motion);
    RUN(colours_and_words);
    RUN(detail_and_changes);
#ifdef _WIN32
    fx_begin(L"gitlog");
    git_init(on_wake);
    if (git_available()) {
        RUN(real_exec);
        if (!make_big_repo(20000)) { printf("  (the big repository was not made: no cancel check)\n"); big_repo[0] = 0; }
        RUN(log_service);
    } else {
        printf("(no git.exe on the search path: the runs are skipped)\n");
    }
    git_quit();
    fx_end();
#endif
    return TEST_EXIT();
}
