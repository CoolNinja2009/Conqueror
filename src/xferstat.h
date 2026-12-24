/* xferstat.h: the speed and the time left of a transfer, for the detailed view (src/ui_xfer_detail.c). No UI and no clock:
 * the caller gives the time in seconds. */
#ifndef CONQUEROR_XFERSTAT_H
#define CONQUEROR_XFERSTAT_H

#include <stdbool.h>
#include <stdint.h>

#define XFER_POINTS 160           /* the most points of the graph */

typedef struct XferStat {
    double begun, last;           /* seconds */
    double fraction;              /* 0 to 1 */
    uint64_t bytes, bytes_begun;
    double step;                  /* the seconds of one point. It doubles when the points are full, so all of the time fits */
    double sum[XFER_POINTS];      /* the bytes of each point */
    int points;
    struct { double t, fraction; uint64_t bytes; } mark[48];     /* the last 12 seconds */
    int marks, at;                /* at: the place of the next one */
    double peak, left, left_at;
    double bytes_end;             /* the time of xferstat_bytes_end, or 0 */
} XferStat;

void xferstat_begin(XferStat *s, double t);
/* A job that already has a part of its work and its bytes. They are not a part of the speed. */
void xferstat_begin_at(XferStat *s, double t, double fraction, uint64_t bytes);
/* fraction: the part of the work that is done. bytes: all bytes until now, 0 when they are not known. */
void xferstat_feed(XferStat *s, double t, double fraction, uint64_t bytes);

/* All known bytes are done, but the job goes on (the shell engine does the rest). The first call counts. */
void xferstat_bytes_end(XferStat *s);

double xferstat_speed(const XferStat *s);      /* bytes in a second, in the last 2 seconds. 0 in the first half second */
double xferstat_average(const XferStat *s);    /* since the start, until xferstat_bytes_end */
double xferstat_peak(const XferStat *s);       /* the highest point that the graph had until now */
/* Seconds, or -1 when nobody can know it: in the first 2 seconds, and when nothing moves. It uses the last 10 seconds and
 * changes at most one time each second. */
double xferstat_left(const XferStat *s);
/* The speed at each point of the graph, as the mean of three points, because a disk writes in bursts. The last one can be shorter than a step. Returns how many. */
int xferstat_graph(const XferStat *s, float speed[XFER_POINTS]);

void xferstat_left_text(char *out, int cap, double seconds);    /* "About 4 min left". "" for less than 0 */
void xferstat_clock(char *out, int cap, double seconds);        /* "0:07", "12:05", "1:02:03" */

#endif
