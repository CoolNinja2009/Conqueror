/* recheck.h: is a saved video there now? For Continue watching on Home (docs/plans/m23-media-library.md).
 *
 * The watch history has the path of a video in lower case, and the file can be gone, moved or on a drive that is not
 * connected. One worker opens each file (attributes only) and gives its present path, spelled as the disk has it, and
 * its identity. Local drives come first and network drives last. A read that hangs (a network drive that does not
 * answer) holds the worker only: the UI thread reads finished results, and recheck_stop does not wait for it. */
#ifndef CONQUEROR_RECHECK_H
#define CONQUEROR_RECHECK_H

#include <stdbool.h>
#include <stdint.h>

#include "watch.h"

#define RECHECK_MAX 24

typedef enum RecheckState { RECHECK_WAITS, RECHECK_THERE, RECHECK_GONE } RecheckState;

typedef struct RecheckResult {
    int64_t id;                 /* WatchItem.id */
    RecheckState state;
    WatchKey key;               /* RECHECK_THERE: the file now */
    uint32_t attrs;
} RecheckResult;

/* The check itself, on the calling thread. A file that moved on its volume is found by its ID, but not in the Recycle Bin. */
bool recheck_file(const WatchKey *saved, WatchKey *now, uint32_t *attrs);

/* wake: called on the worker after each result. */
void recheck_set_wake(void (*wake)(void));
/* Checks these videos (it replaces the last list). An item that was in the last list keeps its result until the new one. */
void recheck_ask(const WatchItem *items, int n);
/* The results in the order of the list. Returns how many. */
int  recheck_results(RecheckResult *out, int max);
/* Changes with each result, so that the caller copies only new results. */
uint32_t recheck_version(void);

/* One file before it plays, on a thread of its own: recheck_one starts it and drops an earlier one. recheck_one_done
 * is true one time, when the answer is there: *there tells whether the file exists. */
bool recheck_one(const WatchKey *k);
bool recheck_one_done(WatchKey *k, bool *there);

void recheck_stop(void);

#endif
