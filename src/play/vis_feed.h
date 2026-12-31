/* vis_feed.h: the sample reader of the visualiser (docs/plans/m4-audio-visualiser.md, decision 3 and section 2.3).
 *
 * A worker thread reads mono signed 16-bit samples from a source (the bundled ffmpeg, or a test source) into a ring
 * buffer of VIS_FEED_RING samples. It reads only until the ring holds VIS_FEED_AHEAD seconds after the play
 * position. A play position before the ring, or more than VIS_FEED_RESTART seconds after its end, starts the source
 * again at the position minus VIS_FEED_LEAD seconds, at most one time in VIS_FEED_GAP_MS. The UI thread never waits
 * for the source: vis_feed_set_time and vis_feed_window only take the lock for a copy. */
#ifndef CONQUEROR_VIS_FEED_H
#define CONQUEROR_VIS_FEED_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

#define VIS_FEED_RING 524288          /* samples (11.9 s at 44,100 Hz, 1 MB) */
#define VIS_FEED_CHUNK 4096           /* samples in one read */
#define VIS_FEED_AHEAD 6.0            /* seconds after the play position */
#define VIS_FEED_RESTART 8.0          /* seconds after the end of the ring */
#define VIS_FEED_LEAD 0.25            /* a start begins this many seconds before the position */
#define VIS_FEED_GAP_MS 150           /* the shortest time between two starts */

/* Where the samples come from: ffmpeg, or a test. All functions run on the worker thread, except cancel. The feed
 * calls close after each open, also after an open that failed. */
typedef struct VisSource {
    bool (*open)(void *self, double start_seconds);   /* the samples from this time on */
    int  (*read)(void *self, int16_t *out, int max);   /* blocks. >0: samples, 0: the end, <0: an error or cancel */
    void (*cancel)(void *self);                        /* from another thread: read returns soon */
    void (*close)(void *self);
    void (*free)(void *self);
    void *self;
} VisSource;

typedef enum VisFeedState {
    VIS_FEED_NONE,       /* no source */
    VIS_FEED_STARTING,   /* a start is asked for or runs, and no samples came yet */
    VIS_FEED_RUNNING,
    VIS_FEED_ENDED,      /* the source came to its end: the ring stays */
    VIS_FEED_FAILED,     /* the open or a read failed: the feed tries again after vis_feed_open or a seek */
} VisFeedState;

typedef struct VisFeedInfo {
    VisFeedState state;
    int opens, closes;          /* the calls of the source's open and close */
    int restarts;               /* the starts that a play position asked for */
    int64_t samples_read;       /* all samples from the source (also the dropped ones) */
    int ring_size;              /* VIS_FEED_RING */
    double ring_start, ring_end;   /* the seconds that the ring holds */
    int64_t max_ahead;          /* the most samples after the play position, after a read */
    bool paused;
} VisFeedInfo;

typedef struct VisFeed VisFeed;

VisFeed    *vis_feed_new(int rate);                      /* starts the worker. NULL when it cannot */
/* A new file: the feed owns src. A zero src (no read function): no file. Call vis_feed_set_time first when the start
 * position is known. */
void        vis_feed_open(VisFeed *f, VisSource src);
void        vis_feed_set_time(VisFeed *f, double t);     /* the play position, each frame (never blocks) */
/* n samples (-1 to 1) with t in the middle, zeros where the ring has none. Returns the number of real samples. */
int         vis_feed_window(VisFeed *f, double t, float *out, int n);
void        vis_feed_pause(VisFeed *f, bool paused);     /* a hidden window: no reads, no starts */
/* For the tests and vis_demo: waits until the window of VIS_FFT_N samples at t is in the ring, or the source ended
 * before it. False on a timeout, a failure or no source. */
bool        vis_feed_wait(VisFeed *f, double t, uint32_t ms);
VisFeedInfo vis_feed_info(VisFeed *f);
/* Cancels the source, joins the worker (1.5 s at most) and frees. When the source does not return from a read, the
 * worker frees the feed itself when it ends. */
void        vis_feed_free(VisFeed *f);

/* The ffmpeg source: mono s16le at rate from the stream stream_index of file (-1: the first audio stream). file is
 * an absolute path of a local file. False when no ffmpeg is found or there is no memory. */
bool vis_ffmpeg_source(const wchar_t *file, int stream_index, int rate, VisSource *out);
/* ffmpeg.exe: CONQUEROR_FFMPEG, the folder ffmpeg next to this program, the folder of this program, the same for its parent when that folder has the name "player",
 * then the absolute folders of PATH. Never the current folder. */
bool vis_arg_append(wchar_t *cmd, int cap, int *n, const wchar_t *arg);   /* one argument of a command line. n: its length */
bool vis_find_ffmpeg(wchar_t *out, int cap);
/* For the tests and the statistics: fn gets the process id of each ffmpeg that the source starts. Set it before any
 * source starts. */
void vis_ffmpeg_on_start(void (*fn)(void *user, uint32_t pid), void *user);

#endif
