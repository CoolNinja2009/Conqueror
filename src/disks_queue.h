/* disks_queue.h: the list of planned changes of one disk. Each change has the disk as it is before it and after it, so the view can show
 * each state, and a change can use what an earlier one makes. It writes nothing: the UI sends each change to the engine, one after
 * another, and compares the real disk with the planned one before each of them. Without Bare and without a system. */
#ifndef CONQUEROR_DISKS_QUEUE_H
#define CONQUEROR_DISKS_QUEUE_H

#include "disks.h"

#define DISK_QUEUE_MAX 32

typedef struct DiskPlanned {
    DiskRequest r;             /* its disk and its part are in `before` */
    DiskInfo *before, *after;
    uint64_t from_start;       /* DISK_OP_ALLOCATE: the place of the partition that gives the space */
    char from_guid[40];
} DiskPlanned;

typedef struct DiskQueue { DiskPlanned *v; int n; } DiskQueue;

bool disk_queue_takes(DiskOp op);                                  /* a change that can wait in the list */
/* The newest state of the disk of the list, or NULL for an empty list. */
const DiskInfo *disk_queue_last(const DiskQueue *q);
bool disk_queue_is(const DiskQueue *q, const DiskInfo *d);         /* the list is for this disk */
/* r->disk is the newest state (or the real disk for an empty list). False: the change is not possible there, and the list stays. */
bool disk_queue_add(DiskQueue *q, const DiskRequest *r);
/* Without the change i, or with it at another place. The later changes get their new states. False: *bad is the change that is not
 * possible then (an index of the list as it is), and the list stays. */
bool disk_queue_remove(DiskQueue *q, int i, int *bad);
bool disk_queue_move(DiskQueue *q, int i, int to, int *bad);
void disk_queue_clear(DiskQueue *q);
/* The real disk is as the change i expects it: the same disk, and the same partitions to within 2 MiB. */
bool disk_queue_fits(const DiskQueue *q, int i, const DiskInfo *real);
/* The change i for the real disk. out points into real. False: it does not fit. */
bool disk_queue_bind(const DiskQueue *q, int i, const DiskInfo *real, DiskRequest *out);
/* The first n changes are done: they go, and the others start from the real disk. False: the others are not possible, and the list is empty. */
bool disk_queue_done(DiskQueue *q, int n, const DiskInfo *real);
/* A partition of the real disk (not one that the list makes) loses its files in the list. */
bool disk_queue_erases(const DiskQueue *q, const DiskPartInfo *p);
bool disk_queue_loses(const DiskQueue *q);
void disk_planned_text(const DiskPlanned *p, char *out, size_t cap);      /* "Format Games (F:) as NTFS" */

#endif
