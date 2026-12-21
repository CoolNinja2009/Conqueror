/* arc.h: archive jobs for the UI. Each job runs in its own ConquerorArc.exe (src/arc/worker.c), which is next to
 * Conqueror.exe, talks through a private pipe and runs in a job object that ends it when Conqueror ends. The style
 * is the one of ops.h: start, poll, answer questions, cancel from any thread, free.
 * The request, result, entry and item types are the engine's (arc/engine.h). */
#ifndef SPLORER_ARC_H
#define SPLORER_ARC_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

#include "arc/engine.h"

typedef struct ArcJob ArcJob;

typedef enum ArcAsk { ARC_ASK_NONE = 0, ARC_ASK_PASSWORD, ARC_ASK_CONFLICT } ArcAsk;

typedef struct ArcQuestion {
    ArcAsk kind;
    bool wrong;                         /* password: the last one was wrong */
    wchar_t rel[1024];                  /* conflict: the path in the destination (cut for display) */
    uint64_t new_size, new_mtime, old_size, old_mtime;
} ArcQuestion;

typedef struct ArcProgress {
    ArcPhase phase;                     /* 0 before the first report */
    uint64_t done, total;               /* bytes, as 7-Zip counts them for this phase */
} ArcProgress;

typedef struct ArcItemResult {
    uint32_t index;
    ArcItemState state;                 /* SKIPPED, REFUSED or FAILED (done items are only counted) */
    ArcWhy why;
    uint32_t detail;
    const wchar_t *path;
} ArcItemResult;

/* Starts a job. The request is copied. wake (may be NULL) runs on the job's reader thread after each change; the UI
 * posts to its own thread from there. A job always starts: a failure to start ends it with a status. */
ArcJob *arc_start(const ArcRequest *r, void *owner, void (*wake)(void));
void *arc_owner(ArcJob *j);

/* A question that waits for an answer: true and *q filled when there is one. */
bool arc_question(ArcJob *j, ArcQuestion *q);
/* The password (NULL: no password, which cancels the job). The caller clears its own copy. */
void arc_answer_password(ArcJob *j, const wchar_t *password);
/* REPLACE, SKIP or KEEP_BOTH, once or for all; ASK cancels the job. */
void arc_answer_conflict(ArcJob *j, ArcRule rule, bool all);
void arc_cancel(ArcJob *j);   /* any thread; after 10 seconds without an end the worker is stopped */

void arc_progress(ArcJob *j, ArcProgress *p);
/* After arc_finished is true: the archive info, the list entries, and the items that were not done. */
const ArcInfo *arc_info(ArcJob *j);
const ArcEntry *arc_items(ArcJob *j, int *count);
const ArcItemResult *arc_item_results(ArcJob *j, int *count);

bool arc_finished(ArcJob *j, ArcResult *r);   /* true once done; r then holds the outcome */
void arc_free(ArcJob *j);                     /* cancels the job when it runs, and waits for its end */

/* Tests only. */
const wchar_t *arc_test_command_line(ArcJob *j);
void *arc_test_process(ArcJob *j);            /* the worker's process (a PlatProc, plat_proc.h) */
bool arc_test_send_header(ArcJob *j, uint32_t length, uint32_t type);

#endif
