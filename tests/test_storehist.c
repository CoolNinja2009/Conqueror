/* The model of the storage graph (src/storehist.c): the estimate of the past, the join with recorded values, This PC, the
 * periods, the jumps, the forecast, the groups, the largest files and the text. */
#include "test.h"
#include "storehist.h"
#include "util.h"

#include <math.h>
#include <stdlib.h>

#define DAY 86400ll
#define GB 1000000000ull
#define T0 1700000000ll                 /* 2023-11-14 22:13:20 UTC, a Tuesday */

/* A scan by hand. Names: "" , "Videos", "Docs", then the files. */
static StScan *scan_new(const StItem *items, int n) {
    static const wchar_t names[] = L"\0Videos\0Docs\0film.mkv\0notes.txt\0=cmd.csv";
    StScan *s = calloc(1, sizeof *s);
    s->refs = 1;
    s->root = w_dup(L"C:\\data");
    s->names = malloc(sizeof names);
    memcpy(s->names, names, sizeof names);
    s->name_n = countof(names);
    s->items = malloc(sizeof *items * (size_t)(n ? n : 1));
    if (n) memcpy(s->items, items, sizeof *items * (size_t)n);
    s->n = n;
    s->dirs = malloc(sizeof(StDir) * 3);
    s->dirs[0] = (StDir){ ST_NONE, 0 };
    s->dirs[1] = (StDir){ 0, 1 };
    s->dirs[2] = (StDir){ 1, 8 };
    s->dir_n = 3;
    s->parts = calloc(3, sizeof(StPart));
    s->parts[1].name = 1;
    s->parts[2].name = 8;
    s->part_n = 3;
    for (int i = 0; i < n; i++) {
        s->bytes += items[i].size;
        s->files += items[i].count;
        s->parts[items[i].part].bytes += items[i].size;
    }
    return s;
}
#define FILM 13
#define NOTES 22
#define CMD 32

TEST(paths) {
    StItem it[] = { { T0, 5, 1, 2, FILM, 1, 1 }, { T0 + 1, 5, 9, 1, ST_NONE, 1, 7 }, { T0 + 2, 1, 1, 0, NOTES, 0, 5 } };
    StScan *s = scan_new(it, 3);
    wchar_t p[200];
    CHECK(st_item_path(s, &s->items[0], p, 200));
    CHECK_WSTR(p, L"C:\\data\\Videos\\Docs\\film.mkv");
    CHECK(st_item_path(s, &s->items[1], p, 200));       /* a cell: its folder */
    CHECK_WSTR(p, L"C:\\data\\Videos");
    CHECK(st_item_path(s, &s->items[2], p, 200));
    CHECK_WSTR(p, L"C:\\data\\notes.txt");
    CHECK(!st_item_path(s, &s->items[0], p, 12));
    CHECK(st_item_after(s, T0 - 1) == 0 && st_item_after(s, T0) == 1 && st_item_after(s, T0 + 9) == 3);
    st_scan_ref(s);
    st_scan_free(s);
    CHECK(s->n == 3);
    st_scan_free(s);
}

TEST(estimate) {
    /* the picture of the owner: 400 GB for a long time, then 400 GB more in one day */
    StItem it[] = { { T0, 400 * GB, 1, 0, NOTES, 0, 5 }, { T0 + 100 * DAY, 400 * GB, 1, 1, FILM, 1, 1 },
                    { T0 + 200 * DAY, 20 * GB, 1, 1, FILM, 1, 1 } };
    StScan *s = scan_new(it, 3);
    StPoint now = { T0 + 300 * DAY, 820 * GB, 0, 3, ST_RECORDED }, *p;
    int n = st_build(NULL, 0, s, &now, 100, &p);
    CHECK(n > 4);
    CHECK(p[0].used == 0 && p[0].at == T0 - 1);
    CHECK(fabs(st_value(p, n, T0 + 50 * DAY) - 400e9) < 1e6);
    CHECK(fabs(st_value(p, n, T0 + 99 * DAY) - 400e9) < 1e9);
    CHECK(fabs(st_value(p, n, T0 + 101 * DAY) - 800e9) < 1e6);     /* the step is steep */
    CHECK(fabs(st_value(p, n, T0 + 299 * DAY) - 820e9) < 1e6);
    CHECK(p[n - 1].src == ST_RECORDED && p[n - 2].src == ST_ESTIMATE);
    for (int i = 1; i < n; i++) CHECK(p[i].at >= p[i - 1].at);
    free(p);
    /* a drive: 100 GB that no file explains was there from the start */
    now.used = 920 * GB;
    now.total = 1000 * GB;
    n = st_build(NULL, 0, s, &now, 100, &p);
    CHECK(p[0].used == 100 * GB && p[0].total == 1000 * GB);
    CHECK(fabs(st_value(p, n, T0 + 50 * DAY) - 500e9) < 1e6);
    free(p);
    /* the files say more than the disk has (hard links): the shape gets smaller, and the end stays correct */
    now.used = 410 * GB;
    n = st_build(NULL, 0, s, &now, 100, &p);
    CHECK(p[0].used == 0);
    CHECK(fabs(st_value(p, n, T0 + 50 * DAY) - 200e9) < 1e6);
    CHECK(p[n - 1].used == 410 * GB);
    free(p);
    /* nothing to read */
    n = st_build(NULL, 0, NULL, &now, 100, &p);
    CHECK(n == 1 && p[0].used == 410 * GB);
    free(p);
    st_scan_free(s);
    s = scan_new(NULL, 0);
    n = st_build(NULL, 0, s, &now, 100, &p);
    CHECK(n == 1);
    free(p);
    st_scan_free(s);
}

TEST(joined) {
    /* Conqueror was closed for 10 days. A file of 50 GB came on day 3, and 20 GB went away at a time that nobody knows */
    StItem it[] = { { T0 - 10 * DAY, 100 * GB, 1, 0, NOTES, 0, 5 }, { T0 + 3 * DAY, 50 * GB, 1, 1, FILM, 1, 1 } };
    StScan *s = scan_new(it, 2);
    StPoint rec[] = { { T0, 120 * GB, 0, 0, ST_RECORDED }, { T0 + 10 * DAY, 150 * GB, 0, 0, ST_RECORDED } }, now = rec[1], *p;
    now.at += 60;
    int n = st_build(rec, 2, s, &now, 200, &p);
    CHECK(fabs(st_value(p, n, T0 + 2.9 * DAY) - (120e9 - 20e9 * 0.29)) < 0.3e9);
    CHECK(fabs(st_value(p, n, T0 + 3.1 * DAY) - (170e9 - 20e9 * 0.31)) < 0.3e9);
    CHECK(fabs(st_value(p, n, (double)rec[1].at) - 150e9) < 1);
    StBucket b[20];
    int c = st_buckets(p, n, s, (double)T0, (double)(T0 + 10 * DAY), ST_DAY, 0, b, 20);
    CHECK(c == 11);
    uint64_t gone = 0;
    for (int i = 0; i < c; i++) { gone += b[i].removed; CHECK(b[i].removed < 5 * GB); }
    CHECK(gone > 18 * GB && gone < 21 * GB);
    /* the same time as an estimate only: nobody knows what went away */
    for (int i = 0; i < n; i++) p[i].src = ST_ESTIMATE;
    c = st_buckets(p, n, s, (double)T0, (double)(T0 + 10 * DAY), ST_DAY, 0, b, 20);
    for (int i = 0; i < c; i++) CHECK(b[i].removed == 0);
    free(p);
    /* st_close: the same shape, and another one */
    StPoint x[] = { { 0, 0, 0, 0, 0 }, { 100, 100, 0, 0, 0 } }, y[] = { { 0, 1, 0, 0, 0 }, { 50, 50, 0, 0, 0 }, { 100, 100, 0, 0, 0 } },
            z[] = { { 0, 60, 0, 0, 0 }, { 100, 100, 0, 0, 0 } };
    CHECK(st_close(x, 2, y, 3, 0.02) && !st_close(x, 2, z, 2, 0.02));
    st_scan_free(s);
}

TEST(all_disks) {
    StPoint a[] = { { 100, 10, 100, 0, ST_ESTIMATE }, { 200, 20, 100, 0, ST_RECORDED }, { 300, 40, 100, 0, ST_RECORDED } };
    StPoint b[] = { { 250, 5, 50, 0, ST_RECORDED }, { 300, 5, 50, 0, ST_RECORDED } };
    const StPoint *in[] = { a, b };
    int n[] = { 3, 2 };
    StPoint *p;
    int c = st_combine(in, n, 2, &p);
    CHECK(c == 4);
    CHECK(p[0].at == 100 && p[0].used == 15 && p[0].total == 150);      /* the new disk makes no step */
    CHECK(p[1].used == 25 && p[2].at == 250 && p[2].used == 35 && p[3].used == 45);
    CHECK(p[0].src == ST_ESTIMATE && p[3].src == ST_RECORDED);
    free(p);
    n[0] = n[1] = 0;
    CHECK(st_combine(in, n, 2, &p) == 0 && !p);
}

TEST(rows_to_keep) {
    StPoint a = { T0, 500 * GB, 1000 * GB, 0, 1 }, b = a;
    CHECK(st_keep(NULL, &a));
    b.at += 30;
    b.used += 10 * GB;
    CHECK(!st_keep(&a, &b));                            /* too soon */
    b.at += 60;
    CHECK(st_keep(&a, &b));
    b.used = a.used + 1000000;
    CHECK(!st_keep(&a, &b));
    b.at = T0 + 7 * 3600;
    CHECK(st_keep(&a, &b));                             /* a small change waits 6 hours at most */
    b.used = a.used;
    CHECK(!st_keep(&a, &b));
    b.total++;
    CHECK(st_keep(&a, &b));
}

TEST(calendar) {
    int off = 19800;                                    /* India: +5:30 */
    int64_t d = st_step_start(T0, ST_DAY, 0);
    CHECK(d == 1699920000);                             /* 2023-11-14 */
    CHECK(st_step_start(T0, ST_WEEK, 0) == d - DAY);    /* Monday */
    CHECK(st_step_start(T0, ST_MONTH, 0) == 1698796800);
    CHECK(st_step_next(1698796800, ST_MONTH, 0) == 1701388800);
    CHECK(st_step_next(1701388800, ST_MONTH, 0) == 1704067200);    /* over the end of the year */
    CHECK(st_step_start(T0, ST_DAY, off) == 1699986600);            /* it is the 15th there */
    CHECK(st_step_start(T0, ST_HOUR, off) <= T0 && st_step_start(T0, ST_HOUR, off) > T0 - 3600);
    CHECK(st_step_start(-1, ST_DAY, 0) == -DAY);
    char s[40];
    st_date(s, sizeof s, T0, true, 0);
    CHECK(!strcmp(s, "2023-11-14 22:13"));
    st_date(s, sizeof s, 1709164800, false, 0);         /* a leap day */
    CHECK(!strcmp(s, "2024-02-29"));
    CHECK(st_step_for(DAY) == ST_HOUR && st_step_for(30 * DAY) == ST_DAY && st_step_for(365 * DAY) == ST_WEEK &&
          st_step_for(3000 * DAY) == ST_MONTH);
}

TEST(steps_and_figures) {
    StItem it[] = { { T0, 10 * GB, 1, 1, FILM, 1, 1 }, { T0 + 60, 2 * GB, 1, 0, NOTES, 0, 5 }, { T0 + 120, 1 * GB, 500, 1, ST_NONE, 1, 7 },
                    { T0 + 5 * DAY, 100 * GB, 1, 2, FILM, 2, 1 } };
    StScan *s = scan_new(it, 4);
    StPoint now = { T0 + 10 * DAY, 113 * GB, 0, 0, ST_RECORDED }, *p;
    int n = st_build(NULL, 0, s, &now, 1000, &p);
    StBucket b[40];
    int c = st_buckets(p, n, s, (double)(T0 - DAY), (double)now.at, ST_DAY, 0, b, 40);
    CHECK(c == 12);
    CHECK(b[1].files == 502 && b[1].added == 13 * GB && b[1].item == 0 && b[1].part == 1);
    CHECK(b[2].files == 0 && b[2].item == -1 && b[2].part == -1);
    CHECK(b[6].added == 100 * GB && b[6].part == 2);
    c = st_buckets(p, n, s, (double)(T0 - DAY), (double)now.at, ST_DAY, 0, b, 3);
    CHECK(c == 3 && b[2].t1 > now.at);                  /* the newest win */
    StStats st;
    st_stats(p, n, s, (double)(T0 - DAY), (double)now.at, 0, &st);
    CHECK(st.files == 503 && st.added == 113 * GB && st.removed == 0);
    CHECK(fabs(st.end - 113e9) < 1 && st.start == 0 && st.high >= 113e9);
    CHECK(st.best.t0 == st_step_start(T0 + 5 * DAY, ST_DAY, 0) && st.best.item == 3);
    StJump j[5];
    c = st_jumps(p, n, (double)(T0 - 30 * DAY), (double)now.at, 0, j, 5);
    CHECK(c == 2 && j[1].t0 == st.best.t0 && fabs(j[1].delta - 100e9) < 1e8);
    c = st_jumps(p, n, (double)(T0 - 30 * DAY), (double)now.at, 0, j, 1);
    CHECK(c == 1 && fabs(j[0].delta - 100e9) < 1e8);
    size_t len = 0;
    char *csv = st_csv(p, n, s, (double)T0, (double)now.at, ST_DAY, 0, &len);
    CHECK(csv && len == strlen(csv) && strstr(csv, "\"C:\\data\\Videos\\film.mkv\"") && strstr(csv, "2023-11-14,"));
    free(csv);
    free(p);
    st_scan_free(s);
}

TEST(csv_is_safe) {
    StItem it[] = { { T0, 10 * GB, 1, 0, CMD, 0, 5 } };
    StScan *s = scan_new(it, 1);
    free(s->root);
    s->root = w_dup(L"=1+1");
    StPoint now = { T0 + 10, 10 * GB, 0, 0, ST_RECORDED }, *p;
    int n = st_build(NULL, 0, s, &now, 10, &p);
    size_t len;
    char *csv = st_csv(p, n, s, (double)T0, (double)now.at, ST_DAY, 0, &len);
    CHECK(csv && strstr(csv, "\"'=1+1"));
    free(csv);
    free(p);
    st_scan_free(s);
}

TEST(future) {
    StPoint p[121];
    for (int i = 0; i <= 120; i++) p[i] = (StPoint){ T0 + i * DAY, 500 * GB + (uint64_t)i * GB, 1000 * GB, 0, ST_RECORDED };
    double day, full;
    CHECK(st_forecast(p, 121, (double)p[120].at, 1000 * GB, &day, &full));
    CHECK(fabs(day - 1e9) < 1e3);
    CHECK(fabs(full - (double)(p[120].at + 380 * DAY)) < DAY);
    for (int i = 100; i <= 120; i++) p[i].used += 200 * GB;     /* one jump does not change the usual growth much */
    CHECK(st_forecast(p, 121, (double)p[120].at, 1000 * GB, &day, &full) && day < 4e9);
    CHECK(!st_forecast(p, 3, (double)p[2].at, 1000 * GB, &day, &full));     /* two days are not enough */
    for (int i = 0; i <= 120; i++) p[i].used = 700 * GB - (uint64_t)i * GB;
    CHECK(st_forecast(p, 121, (double)p[120].at, 1000 * GB, &day, &full) && day < 0 && full == 0);
}

TEST(who) {
    StItem it[60];
    for (int i = 0; i < 60; i++)
        it[i] = (StItem){ T0 + i, (uint64_t)((i * 37) % 60 + 1), 1, (uint32_t)(i % 3), i % 10 ? FILM : ST_NONE, (uint16_t)(i % 3), (uint8_t)(1 + i % 2) };
    StScan *s = scan_new(it, 60);
    StGroup g[ST_TYPES];
    int c = st_groups(s, false, (double)T0, (double)(T0 + 30), true, g, ST_TYPES);
    CHECK(c == 3 && g[0].added >= g[1].added && g[1].added >= g[2].added);
    CHECK(g[0].files == 20 && g[0].added_files == 10);
    c = st_groups(s, true, 0, 1e18, false, g, ST_TYPES);
    CHECK(c == 2 && g[0].bytes >= g[1].bytes && g[0].bytes + g[1].bytes == s->bytes && g[0].added == g[0].bytes);
    int f[10];
    c = st_files(s, (double)T0, 1e18, -1, -1, f, 10);
    CHECK(c == 10);
    for (int i = 1; i < c; i++) CHECK(s->items[f[i - 1]].size >= s->items[f[i]].size);
    int big = 0;
    for (int i = 0; i < 60; i++) if (it[i].name != ST_NONE && it[i].size > s->items[f[9]].size) big++;
    CHECK(big == 9);
    c = st_files(s, (double)T0, (double)(T0 + 6), 1, -1, f, 10);
    CHECK(c == 2 && s->items[f[0]].part == 1);
    CHECK(st_files(s, 0, 1e18, -1, 9, f, 10) == 0);
    st_scan_free(s);
}

TEST(stack) {
    StItem it[] = { { 10, 5, 1, 1, FILM, 1, 1 }, { 20, 7, 1, 2, FILM, 2, 2 }, { 30, 11, 1, 0, NOTES, 0, 5 } };
    StScan *s = scan_new(it, 3);
    int ids[] = { 2, 1 };
    float v[15];
    st_stack(s, false, ids, 2, 0, 40, 5, v);
    CHECK(v[0] == 0 && v[1] == 0 && v[2] == 7 && v[4] == 7);      /* part 2 */
    CHECK(v[5] == 0 && v[6] == 5 && v[9] == 5);                   /* part 1 */
    CHECK(v[12] == 0 && v[13] == 11 && v[14] == 11);              /* the others */
    st_scan_free(s);
}

TEST(sizes_as_text) {
    uint64_t v = 0;
    CHECK(st_parse_size("500 GB", false, &v) && v == 500 * GB);
    CHECK(st_parse_size("1.5tb", false, &v) && v == 1500 * GB);
    CHECK(st_parse_size("1,5 TB ", false, &v) && v == 1500 * GB);
    CHECK(st_parse_size("200", false, &v) && v == 200 * GB);
    CHECK(st_parse_size("1,500 GB", false, &v) && v == 1500 * GB);
    CHECK(st_parse_size("1,250.5 GB", false, &v) && v == 1250500000000ull);
    CHECK(st_parse_size("500 MB", false, &v) && v == 500000000);
    CHECK(st_parse_size("1 GiB", true, &v) && v == 1073741824);
    CHECK(st_parse_size("10 MB", true, &v) && v == 10485760);
    CHECK(st_parse_size("900 b", false, &v) && v == 900);
    CHECK(!st_parse_size("", false, &v) && !st_parse_size("GB", false, &v) && !st_parse_size("5 parsecs", false, &v));
    CHECK(!st_parse_size("0", false, &v) && !st_parse_size("-5 GB", false, &v) && !st_parse_size("1.2.3 GB", false, &v));
    CHECK(!st_parse_size("999999999999 PB", false, &v));
}

int main(void) {
    RUN(paths);
    RUN(estimate);
    RUN(joined);
    RUN(all_disks);
    RUN(rows_to_keep);
    RUN(calendar);
    RUN(steps_and_figures);
    RUN(csv_is_safe);
    RUN(future);
    RUN(who);
    RUN(stack);
    RUN(sizes_as_text);
    return TEST_EXIT();
}
