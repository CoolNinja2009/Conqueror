/* dlopts.h: the model behind the download sheets: the options of a download as text for ConquerorRemote.exe
 * (remote/src/dl/opts.rs), the hours of the slow speed, the start time, and the order of the list. No Bare, no Win32. */
#ifndef CONQUEROR_DLOPTS_H
#define CONQUEROR_DLOPTS_H

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#include "remote.h"

typedef struct DlForm {
    /* video pages */
    char quality[8];                  /* the height at most, or "" for the best */
    char container[8];                /* mp4, mkv, webm or "" */
    char sound[8];                    /* mp3, m4a, opus, flac, wav or "" (sound only) */
    char subs[96], items[64], cut[40];
    char browser[12];                 /* the browser with the cookies, or "" */
    char cookies[1024];               /* the path of a cookies.txt file, or "" */
    bool audio, autosubs, meta, sponsor, playlist;
    /* files */
    char name[240], hash[160], user[128], pass[128], header[600];
    /* torrents */
    char ratio[12];
    char trackers[1024];
    bool pick;
} DlForm;

/* The lines key=value of the values that are set. False when they do not fit. */
bool dlopts_build(const DlForm *f, char *out, int cap);

/* Minutes after midnight of "HH:MM", or -1. */
int dlopts_minutes(const char *s);
/* True when the slow hours are now. `to` before `from` goes over midnight. Equal values: all day. */
bool dlopts_slow_now(int now, int from, int to);

/* Unix ms of "HH:MM" (the next one), "YYYY-MM-DD HH:MM" or "+90" (minutes from now). 0 for "". -1: not a time in the future. */
int64_t dlopts_start(const char *s, time_t now);

/* The order of the list. DL_BY_QUEUE: the order in which the downloads run. */
typedef enum DlSort { DL_BY_QUEUE, DL_BY_NAME, DL_BY_SIZE, DL_BY_PROGRESS, DL_BY_STATE, DL_BY_DOWN, DL_BY_UP, DL_BY_LEFT, DL_BY_PEERS, DL_BY_ADDED } DlSort;
/* Writes the indexes of rows in this order to out (n). Equal rows keep the order of the queue. */
void dlopts_order(const RemoteDlEvent *rows, int n, DlSort by, bool down, int *out);

/* A link with one pattern such as [001-100] is that many links. n: the number of links (1 without a pattern, 1000 at most). Writes link i
 * (0 is the first) to out. False when it does not fit. */
int dlopts_batch(const char *link);
bool dlopts_batch_link(const char *link, int i, char *out, int cap);

/* True when the text is only links that Conqueror can download (one or more, with space between them). */
bool dlopts_links(const char *s);

#endif
