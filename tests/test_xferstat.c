/* The speed and the time left of a transfer (src/xferstat.c), with a clock that the test gives. */
#include "test.h"
#include <math.h>
#include "xferstat.h"

#define MB 1e6
static bool close_to(double a, double b, double part) { return fabs(a - b) <= part * fabs(b) + 1e-9; }

/* Runs at `rate` bytes in a second for a job of `all` bytes, from the time a to the time b. */
static void run(XferStat *s, double a, double b, double rate, double all, double *bytes) {
    for (double t = a + 0.05; t <= b + 1e-6; t += 0.05) {
        *bytes += rate * 0.05;
        xferstat_feed(s, t, *bytes / all, (uint64_t)*bytes);
    }
}

TEST(a_steady_copy) {
    XferStat s;
    double bytes = 0;
    xferstat_begin(&s, 1000);
    CHECK(xferstat_speed(&s) == 0 && xferstat_average(&s) == 0 && xferstat_left(&s) < 0);
    run(&s, 1000, 1001.8, 100 * MB, 10000 * MB, &bytes);
    CHECK(xferstat_left(&s) < 0);                                  /* too early */
    run(&s, 1001.8, 1020, 100 * MB, 10000 * MB, &bytes);
    CHECK(close_to(xferstat_speed(&s), 100 * MB, 0.01) && close_to(xferstat_average(&s), 100 * MB, 0.01) && close_to(xferstat_peak(&s), 100 * MB, 0.02));
    CHECK(close_to(xferstat_left(&s), 80, 0.03));
}

TEST(it_follows_a_change) {
    XferStat s;
    double bytes = 0;
    xferstat_begin(&s, 0);
    run(&s, 0, 20, 200 * MB, 10000 * MB, &bytes);
    run(&s, 20, 40, 50 * MB, 10000 * MB, &bytes);
    CHECK(close_to(xferstat_speed(&s), 50 * MB, 0.02) && close_to(xferstat_average(&s), 125 * MB, 0.02) && close_to(xferstat_peak(&s), 200 * MB, 0.02));
    CHECK(close_to(xferstat_left(&s), 100, 0.05));                     /* 5,000 MB with 50 MB in a second */
    for (double t = 40; t < 55; t += 0.1) xferstat_feed(&s, t, bytes / (10000 * MB), (uint64_t)bytes);
    CHECK(xferstat_speed(&s) == 0 && xferstat_left(&s) < 0);       /* nothing moves */
}

TEST(the_time_left_is_calm) {
    XferStat s;
    double bytes = 0, before = -1;
    int changes = 0;
    xferstat_begin(&s, 0);
    for (int i = 1; i <= 200; i++) {                               /* bursts, for 10 seconds */
        run(&s, (i - 1) * 0.05, i * 0.05, i % 10 < 3 ? 300 * MB : 20 * MB, 5000 * MB, &bytes);
        if (xferstat_left(&s) != before) { changes++; before = xferstat_left(&s); }
    }
    CHECK(changes >= 5 && changes <= 10);
}

/* Windows takes the first part into memory, and then the disk gives the speed. */
TEST(a_burst_at_the_start) {
    XferStat s;
    double bytes = 0;
    xferstat_begin(&s, 0);
    run(&s, 0, 1.5, 400 * MB, 2000 * MB, &bytes);
    run(&s, 1.5, 5, 40 * MB, 2000 * MB, &bytes);
    CHECK(close_to(xferstat_left(&s), (2000 * MB - bytes) / (40 * MB), 0.15));
}

/* A copy that began before this window: its first bytes are no speed. */
TEST(a_copy_that_already_runs) {
    XferStat s;
    double bytes = 5000 * MB;
    xferstat_begin_at(&s, 100, 0.5, (uint64_t)bytes);
    run(&s, 100, 110, 100 * MB, 10000 * MB, &bytes);
    CHECK(close_to(xferstat_average(&s), 100 * MB, 0.02) && close_to(xferstat_peak(&s), 100 * MB, 0.03) && close_to(xferstat_speed(&s), 100 * MB, 0.02));
    CHECK(close_to(xferstat_left(&s), 40, 0.05));
}

TEST(the_graph_has_all_of_the_time) {
    static float v[XFER_POINTS];
    XferStat s;
    double bytes = 0;
    xferstat_begin(&s, 0);
    run(&s, 0, 10, 100 * MB, 1e12, &bytes);
    int n = xferstat_graph(&s, v);
    CHECK(n >= 40 && n <= 41 && close_to(v[0], 100 * MB, 0.03) && close_to(v[20], 100 * MB, 0.03) && close_to(v[n - 1], 100 * MB, 0.03));
    run(&s, 10, 600, 10 * MB, 1e12, &bytes);
    n = xferstat_graph(&s, v);
    double sum = 0;
    for (int i = 0; i < n; i++) sum += v[i] * fmin(s.step, 600 - i * s.step);
    CHECK(n > XFER_POINTS / 2 && n <= XFER_POINTS && close_to(sum, bytes, 0.01) && close_to(v[0], 100 * MB, 0.03) && close_to(v[n - 2], 10 * MB, 0.03));
    xferstat_feed(&s, 5000, 0.5, (uint64_t)(bytes + 4400 * MB));   /* no frame for a long time */
    n = xferstat_graph(&s, v);
    CHECK(n <= XFER_POINTS && close_to(v[n - 1], 1 * MB, 0.05));
}

TEST(the_highest_speed_is_in_the_graph) {
    static float v[XFER_POINTS];
    XferStat s;
    double bytes = 0;
    float most = 0;
    xferstat_begin(&s, 0);
    run(&s, 0, 0.6, 900 * MB, 1e12, &bytes);                       /* a short burst at the start */
    run(&s, 0.6, 12, 50 * MB, 1e12, &bytes);
    int n = xferstat_graph(&s, v);
    for (int i = 0; i < n; i++) if (v[i] > most) most = v[i];
    CHECK(most > 500 * MB && close_to(xferstat_peak(&s), most, 0.001));
    run(&s, 12, 400, 50 * MB, 1e12, &bytes);                       /* the points of the graph are longer now */
    CHECK(close_to(xferstat_peak(&s), most, 0.001));
}

/* A slow source gives its bytes in large parts. No part of the graph shows more than the speed over some time. */
TEST(bytes_in_lumps) {
    static float v[XFER_POINTS];
    XferStat s;
    float most = 0;
    xferstat_begin(&s, 0);
    for (int i = 1; i <= 300; i++) {                               /* 4 MB each 0.8 seconds: 5 MB in a second */
        xferstat_feed(&s, i * 0.1, i / 1000.0, (uint64_t)(i / 8) * 4000000);
        for (int k = 0, n = xferstat_graph(&s, v); k < n; k++) if (v[k] > most) most = v[k];
    }
    CHECK(most < 12 * MB && xferstat_peak(&s) > 4 * MB && xferstat_peak(&s) < 12 * MB);
}

TEST(the_average_without_the_shell) {
    XferStat s;
    double bytes = 0;
    xferstat_begin(&s, 0);
    run(&s, 0, 4, 100 * MB, 1e12, &bytes);
    CHECK(close_to(xferstat_average(&s), 100 * MB, 0.02));
    xferstat_bytes_end(&s);                                        /* the shell engine has the rest, and it gives no bytes */
    run(&s, 4, 12, 0, 1e12, &bytes);
    xferstat_bytes_end(&s);
    CHECK(close_to(xferstat_average(&s), 100 * MB, 0.02));
}

TEST(strange_values) {
    static float v[XFER_POINTS];
    XferStat s;
    xferstat_begin(&s, 5);
    xferstat_feed(&s, 5, 0.5, 100);                                /* no time went by */
    xferstat_feed(&s, 4, 0.5, 100);
    CHECK(xferstat_graph(&s, v) == 0 && xferstat_speed(&s) == 0);
    xferstat_feed(&s, 6, 0.5, 1000);
    xferstat_feed(&s, 7, 0.4, 500);                                /* a failed file takes its bytes back */
    CHECK(s.fraction == 0.5 && xferstat_speed(&s) >= 0 && xferstat_graph(&s, v) == 8 && v[7] == 0);
}

TEST(words) {
    static const struct { double s; const char *want; } left[] = {
        { -1, "" }, { 0, "A few seconds left" }, { 9.9, "A few seconds left" }, { 10, "About 10 seconds left" }, { 41, "About 45 seconds left" },
        { 55, "About 55 seconds left" }, { 56, "About 1 min left" }, { 89, "About 1 min left" }, { 240, "About 4 min left" },
        { 3569, "About 59 min left" }, { 3600, "About 1 h left" }, { 7800, "About 2 h 10 min left" }, { 90000, "More than a day left" } };
    static const struct { double s; const char *want; } clock[] = { { 0, "0:00" }, { 7.9, "0:07" }, { 725, "12:05" }, { 3723, "1:02:03" } };
    char b[64];
    for (int i = 0; i < (int)(sizeof left / sizeof *left); i++) {
        xferstat_left_text(b, sizeof b, left[i].s);
        CHECK(!strcmp(b, left[i].want));
    }
    for (int i = 0; i < (int)(sizeof clock / sizeof *clock); i++) {
        xferstat_clock(b, sizeof b, clock[i].s);
        CHECK(!strcmp(b, clock[i].want));
    }
}

int main(void) {
    RUN(a_steady_copy);
    RUN(it_follows_a_change);
    RUN(the_time_left_is_calm);
    RUN(a_burst_at_the_start);
    RUN(a_copy_that_already_runs);
    RUN(the_graph_has_all_of_the_time);
    RUN(the_highest_speed_is_in_the_graph);
    RUN(bytes_in_lumps);
    RUN(the_average_without_the_shell);
    RUN(strange_values);
    RUN(words);
    return TEST_EXIT();
}
