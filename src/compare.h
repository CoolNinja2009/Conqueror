/* compare.h: the compare of two folder trees, and the plan of a sync (docs/plans/m14-compare.md). No window, no
 * Windows headers: it lists folders and reads files through the plat_* interface. A worker thread calls cmp_run. */
#ifndef CONQUEROR_COMPARE_H
#define CONQUEROR_COMPARE_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>
#include "plat/plat_sync.h"

typedef enum CmpState {
    CMP_SAME = 0,         /* same size and time (2 s tolerance); with CMP_CONTENT, the same bytes */
    CMP_LEFT_ONLY,
    CMP_RIGHT_ONLY,
    CMP_LEFT_NEWER,       /* different, and the left time is later */
    CMP_RIGHT_NEWER,
    CMP_DIFFERENT,        /* different, with the same time */
    CMP_TYPE,             /* a file on one side, a folder on the other side */
    CMP_STATE_COUNT
} CmpState;

typedef enum CmpAction {
    CMP_NONE = 0,
    CMP_TO_RIGHT,         /* copy the left item to the right (the right item goes to the Recycle Bin first) */
    CMP_TO_LEFT,
    CMP_DEL_RIGHT,        /* the right item goes to the Recycle Bin */
    CMP_DEL_LEFT,
    CMP_ACTION_COUNT
} CmpAction;

typedef enum CmpMode {
    CMP_UPDATE_RIGHT = 0, /* new and newer items of the left go to the right; nothing is deleted */
    CMP_MIRROR_RIGHT,     /* the right becomes the same as the left */
    CMP_TWO_WAYS,         /* new and newer items go to the other side */
    CMP_UPDATE_LEFT,
    CMP_MIRROR_LEFT,
    CMP_MODE_COUNT
} CmpMode;

enum { CMP_CONTENT = 1 };   /* cmp_run flags: compare the bytes of files with the same size */

typedef struct CmpItem {
    wchar_t *rel;             /* the path under the two roots, "a\b.txt" */
    uint8_t state, action;    /* CmpState, CmpAction */
    bool ldir, rdir;          /* a folder on that side */
    uint64_t lsize, rsize;    /* files only */
    uint64_t ltime, rtime;    /* the time of the last write (file time), 0 when the side has no item */
} CmpItem;

typedef struct CmpResult {
    CmpItem *items;           /* in the order of a walk: a folder, then its items, by name */
    int count, cap;
    int counts[CMP_STATE_COUNT];
    int skipped;              /* folders that could not be read (their items are not in the list) */
    bool cancelled;
} CmpResult;

/* Compares the trees left and right (absolute folder paths). Links and junctions are not followed: they are not
 * in the list. A cloud file that is not on the disk is compared by size and time only, so that it is not
 * downloaded. cancel (may be NULL) stops the walk. progress (may be NULL) gets the number of items so far, not more
 * than once in 100 ms. False when a root can not be read (out is then empty). The actions are those of
 * CMP_UPDATE_RIGHT. */
bool cmp_run(const wchar_t *left, const wchar_t *right, uint32_t flags, PlatAtomic *cancel,
             void (*progress)(uint64_t items, void *ctx), void *ctx, CmpResult *out);
void cmp_free(CmpResult *r);

/* The first action of an item for a direction. */
CmpAction cmp_default(const CmpItem *it, CmpMode mode);
void      cmp_set_mode(CmpResult *r, CmpMode mode);
/* Whether the action can apply to the item (a copy needs an item on its side, a delete needs one there). */
bool      cmp_allowed(const CmpItem *it, CmpAction a);

/* The work of a sync, from the actions. Full paths. */
typedef struct CmpPlan {
    wchar_t **recycle;        /* to the Recycle Bin first: deletes, and the items that copies replace */
    int n_recycle;
    wchar_t **src, **dst_dir, **dst_name;   /* copies: src goes into dst_dir as dst_name */
    int n_copy;
    uint64_t copy_bytes;      /* the files of the copies (a folder counts 0) */
    int deletes;              /* items that the plan deletes (not counting the replaced ones) */
} CmpPlan;
bool cmp_plan(const CmpResult *r, const wchar_t *left, const wchar_t *right, CmpPlan *p);
void cmp_plan_free(CmpPlan *p);

#endif
