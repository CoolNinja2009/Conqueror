/* storescan.h: the storage graph, below the UI (docs/plans/m25-storage-graph.md): the scan of a folder, the samples of the
 * drives, the saved points and the watch. The model is storehist.h.
 *
 * Two threads. The scan thread reads one folder or drive at a time. The state thread owns the places: it reads and writes the
 * database, keeps the samples of the drives and joins a finished scan. The UI thread only gets finished data (StoreData), and
 * it never waits for a disk. Each sample of a drive comes from a short thread of its own, because a disk that sleeps or a volume
 * that is mounted again can hold a call for many seconds. */
#ifndef CONQUEROR_STORESCAN_H
#define CONQUEROR_STORESCAN_H

#include "storehist.h"

typedef enum StoreKind { STORE_NONE, STORE_FOLDER, STORE_DRIVE, STORE_PC } StoreKind;

typedef struct StoreData {              /* never changes: store_data_free gives the reference back */
    PlatAtomic refs;
    StoreKind kind;
    wchar_t *path;                      /* "" for This PC */
    StPoint *pts;                       /* the estimate and the recorded points, by time. The last one is "now" */
    int n;
    int64_t recorded_from;              /* the first recorded point */
    uint64_t used, total;               /* now. total is 0 for a folder */
    StScan *scan;                       /* the files by date, or NULL. This PC: the drives are its parts */
    StChange *changes;                  /* the subfolders that changed between recorded scans, by time */
    int change_n;
    StNote *notes;                      /* by time */
    int note_n;
    uint64_t limit;                     /* 0: none */
    bool tracked;                       /* a daily record */
} StoreData;

typedef struct StoreInfo {
    StoreData *data;                    /* a reference, or NULL */
    bool loading;                       /* the saved state is not read yet */
    bool slow;                          /* the scan runs for more than a second: worth a word to the user */
    bool scanning, queued;              /* a scan runs, or waits for its turn */
    bool manual;                        /* no automatic scan here (network, removable, cloud): the user can start one */
    bool failed;                        /* the folder can't be read */
    uint64_t files, bytes;              /* the progress of the scan */
} StoreInfo;

/* Call store_load after db_open, and store_free before db_close. wake can be NULL. It runs on other threads. */
void store_load(void (*wake)(void));
void store_free(void);

/* What the window shows now: slot 0 is the strip, slot 1 the large view. It stays until the next call. STORE_NONE: nothing.
 * detail: the files by date are necessary (the large view). */
void store_show(int slot, StoreKind kind, const wchar_t *path, bool detail);
/* Memory only. False when the place was never shown. The caller frees out->data. */
bool store_get(StoreKind kind, const wchar_t *path, StoreInfo *out);
void store_data_free(StoreData *d);
uint64_t store_revision(void);          /* changes with each change that a window can show */

void store_calculate(StoreKind kind, const wchar_t *path);     /* a new scan, and a new estimate of the past */
void store_stop(void);                                          /* stops the scan that runs, and the queue */
void store_set_limit(StoreKind kind, const wchar_t *path, uint64_t limit);
void store_set_tracked(StoreKind kind, const wchar_t *path, bool on);
void store_note(StoreKind kind, const wchar_t *path, int64_t at, const char *text);   /* text "" removes the note at `at` */
void store_clear(void);                 /* removes all points. Limits, notes and the daily records stay */
int  store_count(void);                 /* the saved places with points, for the Clear history sheet */
bool store_past_on(void);               /* the setting storage.past: an estimate from the file dates */
void store_past_set(bool on);
/* A place that passed its limit since the last call. */
bool store_alert(wchar_t *path, int cap, StoreKind *kind, uint64_t *used, uint64_t *limit);

/* The scan itself (also for tests). cloud: count files that are only online. NULL when it was canceled or the root can't be
 * read (*denied). progress can be NULL. */
StScan *store_scan(const wchar_t *root, bool cloud, PlatAtomic *cancel, void (*progress)(void *, uint64_t files, uint64_t bytes),
                   void *ctx, bool *denied);
void store_scan_limit(int named);       /* tests: how many files keep their name (200,000) */
/* Several scans as one: each is a part with the name of its root. */
StScan *store_scan_merge(StScan *const *in, int n);
/* Tests: waits until nothing is queued or running. A drive that no window shows does not count. */
bool store_idle(uint32_t ms);
void store_tick_now(void);              /* tests: takes the samples of the drives now */
void store_slow_drives(uint32_t ms);    /* tests: each drive answers only after this time */

#endif
