/* storehist.h: the model of the storage graph (docs/plans/m25-storage-graph.md). No disk, no database, no UI.
 *
 * A place (a folder, a drive or This PC) has points: the used space at a time. Recorded points are real values. The dates
 * of the files that are there now (StScan) give an estimate for the time before the first recorded point and for the gaps
 * between recorded points. All times are unix seconds. */
#ifndef CONQUEROR_STOREHIST_H
#define CONQUEROR_STOREHIST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>
#include "plat/plat_sync.h"

#define ST_NONE 0xFFFFFFFFu
#define ST_TYPES 10                     /* the file types of treecache_group_of (1 to 8). 0 and 9 are not used */

enum { ST_ESTIMATE = 0, ST_RECORDED = 1 };
typedef struct StPoint {
    int64_t at;
    uint64_t used, total;               /* total: the size of the disks, 0 for a folder */
    uint64_t files;                     /* 0: not known */
    uint8_t src;
} StPoint;

/* One file with its name, or a cell: `count` small files of one hour, one part and one type. */
typedef struct StItem {
    int64_t at;                         /* when the file came to this disk */
    uint64_t size;
    uint32_t count;
    uint32_t dir;                       /* StScan.dirs */
    uint32_t name;                      /* offset in StScan.names, ST_NONE for a cell */
    uint16_t part;                      /* StScan.parts */
    uint8_t type;
} StItem;
typedef struct StDir { uint32_t parent, name; } StDir;            /* dirs[0] is the root: parent ST_NONE */
typedef struct StPart { uint32_t name; uint32_t files; uint64_t bytes; } StPart;   /* parts[0]: the files directly in the root */

typedef struct StScan {                 /* never changes after the scan: st_scan_ref, st_scan_free */
    PlatAtomic refs;
    wchar_t *root;
    int64_t at;                         /* when the scan ended */
    uint64_t bytes, files, folders, skipped;
    uint32_t ms;
    StItem *items;                      /* sorted by at */
    int n;
    StDir *dirs;
    int dir_n;
    StPart *parts;
    int part_n;
    wchar_t *names;
    size_t name_n;
} StScan;
StScan *st_scan_ref(StScan *s);
void    st_scan_free(StScan *s);        /* gives one reference back. NULL is fine */
/* The full path of an item with a name, or the folder of a cell. False when it does not fit. */
bool    st_item_path(const StScan *s, const StItem *it, wchar_t *out, int cap);
/* The first item with at > t. */
int     st_item_after(const StScan *s, int64_t t);

/* The size of a subfolder when it changed, between two recorded scans. */
typedef struct StChange { int64_t at; int64_t delta; uint64_t bytes; char *name; } StChange;
typedef struct StNote { int64_t at; char *text; } StNote;

/* ---- points ---- */

/* The used space at t: linear between points, the first value before them and the last one after them. */
double st_value(const StPoint *p, int n, double t);
/* A new sample is worth a row: a change that a person can see, or a long time since the last row. */
bool   st_keep(const StPoint *last, const StPoint *now);
/* The points of a graph: the estimate before rec[0], the recorded points, and the shape of the gaps between them from the
 * file dates. scan can be NULL. steps: how fine the estimate is (a step of peak / steps gives a point). rec can be empty:
 * then the estimate ends at now_at with now_used. *out is malloc'd. */
int    st_build(const StPoint *rec, int n, const StScan *scan, const StPoint *now, int steps, StPoint **out);
/* Several places as one (This PC). Each place gives its first value before its first point. */
int    st_combine(const StPoint *const *in, const int *n, int places, StPoint **out);
/* The two series have the same shape: at each point of a, b is within `share` of the peak of a. */
bool   st_close(const StPoint *a, int an, const StPoint *b, int bn, double share);

/* ---- periods ---- */

typedef enum StStep { ST_HOUR, ST_DAY, ST_WEEK, ST_MONTH, ST_STEPS } StStep;
StStep  st_step_for(double span);       /* the step of a list for a view of span seconds */
/* The start of the step that holds t, and of the step after it. The calendar is UTC after a shift by utc_off seconds. */
int64_t st_step_start(int64_t t, StStep step, int utc_off);
int64_t st_step_next(int64_t start, StStep step, int utc_off);

typedef struct StBucket {
    int64_t t0, t1;
    double start, end;                  /* the used space at t0 and t1 */
    uint64_t added;                     /* the files that came in this period and are still there */
    uint32_t files;
    int item;                           /* the largest file with a name (an index of StScan.items), or -1 */
    int part;                           /* the part that got the most, or -1 */
} StBucket;
/* The steps from t0 to t1, the oldest first. When cap is too small, the newest ones win. */
int  st_buckets(const StPoint *p, int n, const StScan *scan, double t0, double t1, StStep step, int utc_off,
                StBucket *out, int cap);
/* What went away in a period: the files that came, minus the change. 0 when nothing did. */
uint64_t st_removed(const StBucket *b);

typedef struct StStats {
    double start, end, high, low;
    uint64_t added, removed;
    uint32_t files;
    double per_day;                     /* the change for each day */
    StBucket best;                      /* the day with the largest change. t1 is 0 without one */
} StStats;
void st_stats(const StPoint *p, int n, const StScan *scan, double t0, double t1, int utc_off, StStats *out);

typedef struct StJump { int64_t t0, t1; double delta; } StJump;
/* The largest steps up or down of a view, by time. */
int  st_jumps(const StPoint *p, int n, double t0, double t1, int utc_off, StJump *out, int max);

/* The usual growth from the last 90 days (the median of the slopes, so one jump does not change it). False with less than
 * 3 days. full_at: when total is reached, 0 for never (or in more than 20 years). */
bool st_forecast(const StPoint *p, int n, double now, uint64_t total, double *per_day, double *full_at);

/* ---- who ---- */

typedef struct StGroup { int id; uint64_t bytes, added; uint32_t files, added_files; } StGroup;
/* By part (by_type false) or by file type. bytes and files: all of them. added: those that came from t0 to t1. The largest
 * of `added` first when by_added, else of `bytes`. */
int st_groups(const StScan *s, bool by_type, double t0, double t1, bool by_added, StGroup *out, int cap);
/* The largest files with a name from t0 to t1, the largest first. part, type: -1 for all. */
int st_files(const StScan *s, double t0, double t1, int part, int type, int *out, int cap);

/* The bytes of k groups (parts or file types) at `samples` times from t0 to t1, from the dates of the files that are there
 * now. out has (k + 1) rows of `samples` values: the last row has all other files. */
void st_stack(const StScan *s, bool by_type, const int *ids, int k, double t0, double t1, int samples, float *out);

/* ---- text ---- */

/* "500 GB", "1.5tb", "200" (GB). False for other text and for 0. */
bool st_parse_size(const char *text, bool binary, uint64_t *out);
/* A table for a spreadsheet: a row for each step with the used space, the change, added, removed and the files.
 * UTF-8 with a BOM. The caller frees the result. */
char *st_csv(const StPoint *p, int n, const StScan *scan, double t0, double t1, StStep step, int utc_off, size_t *len);
/* "2026-12-23" or "2026-12-23 14:00" (hours), in the calendar of utc_off. */
void st_date(char *out, int cap, int64_t t, bool hours, int utc_off);

#endif
