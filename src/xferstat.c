/* xferstat.c: the speed and the time left of a transfer (xferstat.h). */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "xferstat.h"

#define MARKS ((int)(sizeof ((XferStat *)0)->mark / sizeof ((XferStat *)0)->mark[0]))

static void mark(XferStat *s) {
    s->mark[s->at].t = s->last;
    s->mark[s->at].fraction = s->fraction;
    s->mark[s->at].bytes = s->bytes;
    s->at = (s->at + 1) % MARKS;
    if (s->marks < MARKS) s->marks++;
}

void xferstat_begin(XferStat *s, double t) { xferstat_begin_at(s, t, 0, 0); }
void xferstat_begin_at(XferStat *s, double t, double fraction, uint64_t bytes) {
    memset(s, 0, sizeof *s);
    s->fraction = fraction;
    s->bytes = s->bytes_begun = bytes;
    s->begun = s->last = s->left_at = t;
    s->step = 0.25;
    s->left = -1;
    mark(s);
}

/* The newest mark that is `age` seconds old, or the oldest one. */
static int mark_of(const XferStat *s, double age) {
    int k = 0;
    for (int i = 1; i <= s->marks; i++) {
        k = (s->at - i + MARKS) % MARKS;
        if (s->last - s->mark[k].t >= age) break;
    }
    return k;
}

/* Puts bytes in the points from the time a to the time b (seconds since the start). */
static void spread(XferStat *s, double a, double b, double bytes) {
    while (b > s->step * XFER_POINTS) {
        for (int i = 0; i < XFER_POINTS; i++) s->sum[i] = i < XFER_POINTS / 2 ? s->sum[2 * i] + s->sum[2 * i + 1] : 0;
        s->step *= 2;
    }
    int first = (int)(a / s->step), end = (int)ceil(b / s->step);
    if (end > XFER_POINTS) end = XFER_POINTS;
    for (int i = first; i < end; i++) {
        double from = fmax(a, i * s->step), to = fmin(b, (i + 1) * s->step);
        if (to > from) s->sum[i] += bytes * (to - from) / (b - a);
    }
    s->points = end;
}

void xferstat_feed(XferStat *s, double t, double fraction, uint64_t bytes) {
    if (t <= s->last) return;                                      /* the next one brings it */
    double more = bytes > s->bytes ? (double)(bytes - s->bytes) : 0;   /* a failed file takes its bytes back */
    spread(s, s->last - s->begun, t - s->begun, more);
    s->last = t;
    s->bytes = bytes;
    if (fraction > s->fraction) s->fraction = fraction > 1 ? 1 : fraction;
    int newest = (s->at - 1 + MARKS) % MARKS;
    if (t - s->mark[newest].t >= 0.25) {
        mark(s);
        float v[XFER_POINTS];
        for (int i = 0, n = xferstat_graph(s, v); i < n; i++) s->peak = fmax(s->peak, v[i]);
    }
    if (t - s->begun >= 2 && t - s->left_at >= 1) {
        /* not the first part: Windows takes that into memory, much faster than the disk goes later */
        int k = mark_of(s, fmin(10, fmax(1, (t - s->begun) * 0.6)));
        double did = s->fraction - s->mark[k].fraction, time = t - s->mark[k].t;
        s->left = did > 1e-9 && time > 0 ? (1 - s->fraction) * time / did : -1;
        s->left_at = t;
    }
}

double xferstat_speed(const XferStat *s) {
    int k = mark_of(s, 2);
    double time = s->last - s->mark[k].t;
    return time < 0.5 || s->bytes <= s->mark[k].bytes ? 0 : (double)(s->bytes - s->mark[k].bytes) / time;
}

void xferstat_bytes_end(XferStat *s) { if (!s->bytes_end) s->bytes_end = s->last; }
double xferstat_average(const XferStat *s) {
    double time = (s->bytes_end ? s->bytes_end : s->last) - s->begun;
    return time < 0.05 || s->bytes <= s->bytes_begun ? 0 : (double)(s->bytes - s->bytes_begun) / time;
}
double xferstat_peak(const XferStat *s) { return s->peak; }
double xferstat_left(const XferStat *s) { return s->left; }

int xferstat_graph(const XferStat *s, float speed[XFER_POINTS]) {
    double all = s->last - s->begun;
    float v[XFER_POINTS];
    int n = s->points;
    for (int i = 0; i < n; i++) {
        double time = fmin(s->step, all - i * s->step);
        double rest = 0;                                           /* of the last point: as the points before it */
        for (int k = i; time < s->step && k > 0 && k > i - 4; k--) rest += v[k - 1] / (i < 4 ? i : 4);
        if (i) v[i] = (float)((s->sum[i] + rest * (s->step - time)) / s->step);
        else v[i] = time > 0.02 ? (float)(s->sum[i] / time) : 0;
    }
    for (int i = 0; i < n; i++) {                                  /* smooth, with the points next to it */
        int a = i ? i - 1 : 0, b = i + 1 < n ? i + 1 : i;
        float sum = 0;
        for (int k = a; k <= b; k++) sum += v[k];
        speed[i] = sum / (float)(b - a + 1);
    }
    return n;
}

void xferstat_left_text(char *out, int cap, double seconds) {
    int min = (int)((seconds + 30) / 60);
    if (seconds < 0) snprintf(out, (size_t)cap, "%s", "");
    else if (seconds < 10) snprintf(out, (size_t)cap, "A few seconds left");
    else if (seconds <= 55) snprintf(out, (size_t)cap, "About %d seconds left", (int)ceil(seconds / 5) * 5);
    else if (min < 60) snprintf(out, (size_t)cap, "About %d min left", min);
    else if (min >= 24 * 60) snprintf(out, (size_t)cap, "More than a day left");
    else if (min % 60) snprintf(out, (size_t)cap, "About %d h %d min left", min / 60, min % 60);
    else snprintf(out, (size_t)cap, "About %d h left", min / 60);
}

void xferstat_clock(char *out, int cap, double seconds) {
    long s = seconds > 0 ? (long)seconds : 0;
    if (s < 3600) snprintf(out, (size_t)cap, "%ld:%02ld", s / 60, s % 60);
    else snprintf(out, (size_t)cap, "%ld:%02ld:%02ld", s / 3600, s / 60 % 60, s % 60);
}
