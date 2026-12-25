/* disks.h: the model of the Disks view (docs/plans/m23-disk-manager.md), and the client of a disk session. No Bare and no system calls.
 *
 * Part 1 (disks.c) is pure: the segments of a bar, free space, what a user can do with a part, the layout after a change, the
 * texts of sizes. It has no thread and no lock.
 * Part 2 (disks_job.c) is one job: it opens a session on a worker, sends the requests of docs/notes/disks-protocol.md and keeps the
 * newest state for the UI thread. One DisksJob exists for one sheet. */
#ifndef CONQUEROR_DISKS_H
#define CONQUEROR_DISKS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "plat/plat_disks.h"

/* ---- 1. the model ---- */

typedef enum DiskOp {
    DISK_OP_FORMAT = 0, DISK_OP_LABEL, DISK_OP_LETTER, DISK_OP_CREATE, DISK_OP_DELETE, DISK_OP_RESIZE, DISK_OP_SETUP,
    DISK_OP_ALLOCATE, DISK_OP_CLONE, DISK_OP_BACKUP, DISK_OP_RESTORE, DISK_OP_RESUME,
    DISK_OP_MOVE, DISK_OP_SPLIT, DISK_OP_MERGE, DISK_OP_CLUSTER, DISK_OP_CONVERT, DISK_OP_CONVERT_FS, DISK_OP_REPAIR
} DiskOp;
#define DISK_OPS 19
const char *disk_op_word(DiskOp op);           /* the word of the protocol */
int disk_op_of(const char *word);              /* -1: unknown */

/* One segment of a bar: a partition or free space (part NULL). */
typedef struct DiskSeg { const DiskPartInfo *part; uint64_t start, length; float x, w; } DiskSeg;
#define DISK_FREE_MIN (1024u * 1024u)          /* smaller gaps do not show */
/* The segments of a disk in a bar of this width. Each has at least min_w; the rest of the width follows the sizes. When the bar is too
 * narrow for all, each gets the same width. A malloc array, or NULL with *n 0 (also for a blank disk: one free segment, not NULL). */
DiskSeg *disk_segments(const DiskInfo *d, float width, float min_w, float gap, int *n);

/* Why the user cannot do this. DISK_CAN: they can. The view has one text for each. */
typedef enum DiskWhyNot {
    DISK_CAN = 0, DISK_NOT_SYSTEM, DISK_NOT_BOOT, DISK_NOT_LOCKED, DISK_NOT_STYLE, DISK_NOT_FS, DISK_NOT_KIND, DISK_NOT_ROOM,
    DISK_NOT_READONLY, DISK_NOT_IDENTITY, DISK_NOT_MOVING, DISK_NOT_ENGINE, DISK_NOT_HERE,
    DISK_NOT_HEALTH,           /* a failing disk: each write can be its last work */
    DISK_NOT_ENCRYPTED,        /* BitLocker encrypts it, also when it is open now */
    DISK_NOT_RELEASED          /* a build that only looks at disks (disks_release.h) */
} DiskWhyNot;
/* seg NULL: the full disk. The rules of docs/notes/disks-protocol.md; the engine examines all of them again. DISK_OP_MERGE: the
 * partition gets the files and the place of the one after it. DISK_OP_CONVERT: the disk gets the other partition style. */
DiskWhyNot disk_can(const DiskInfo *d, const DiskSeg *seg, DiskOp op);
bool disk_is_dynamic(const DiskInfo *d);                                /* a dynamic disk of Windows (its `style` is DISK_OTHER) */

/* The same disk in a newer list (serial number, size, GUID; without them the path, model and size), or -1. */
int disk_find(const DiskList *list, const DiskInfo *like);
bool disk_same(const DiskInfo *a, const DiskInfo *b);          /* also the same partitions: number, start, length, GUID */
/* What the user types to confirm: the last four characters of the serial number, else the model. */
void disk_confirm_word(const DiskInfo *d, char *out, int cap);
bool disk_confirm_ok(const DiskInfo *d, const char *typed);    /* no case, no spaces at the ends */

#define DISK_FOLDERS 16                        /* the most folders of a split */
typedef struct DiskRequest {
    DiskOp op;
    const DiskInfo *disk;
    const DiskPartInfo *part;  /* NULL: the full disk or free space */
    const DiskInfo *target;    /* clone */
    char fs[24], label[128];
    char letter[8];            /* "E", "auto", "none", "" (no value) */
    char style[8];             /* setup, convert: "gpt", "mbr" */
    char file[1024];           /* backup, restore */
    uint64_t offset, size;     /* size 0 for a resize: only the range. split: the bytes in the folders, only for the picture; 0: not known */
    int from;                  /* allocate: the partition that gives the space. merge: the one whose files go into `part` */
    uint32_t cluster;          /* format: 0 Windows selects it. cluster: the new size */
    char stage[1024];          /* cluster, convert_fs to FAT32: an empty folder on another volume. The job removes it at its end */
    char folders[DISK_FOLDERS][256];   /* split: names in the root of the volume */
    int n_folders;
    bool full, grow, mount;
    bool accept_loss;          /* convert_fs to FAT32: things that FAT32 can't hold go away */
    bool encrypt;              /* format, Linux: the partition gets LUKS2 with `password`, and the file system is in it */
    const char *password;      /* with encrypt. The caller keeps it, and wipes it */
} DiskRequest;
/* A copy of the disk as it is after the request, for the bar "after". It can be the disk of the next request, so a list of changes that
 * did not start yet has a picture too. NULL when the request is not valid, or has no picture (backup, resume, only the range of a resize).
 * What nobody knows before the job is empty: a new GUID, a letter "auto", the space of a new file system. */
DiskInfo *disk_after(const DiskRequest *r);
void disk_info_free(DiskInfo *d);
DiskInfo *disk_info_copy(const DiskInfo *d);
/* The JSON line of a plan request. A malloc string, NULL when the request is not valid. */
char *disk_request_json(const DiskRequest *r, int id);
/* The JSON line of a health request (the client of the job uses it). A malloc string, NULL on failure. */
char *disk_health_json(const DiskInfo *d, int id);
char *disk_ref_json(const DiskInfo *d);                       /* the `disk` object of a request, for a read (disks_read.c) */

bool disk_label_ok(const char *fs, const char *label);         /* the length and the characters that this file system permits */
bool disk_password_ok(const char *password);                   /* for a new encryption: 8 characters or more, up to 255 bytes */
bool disk_fs_fits(const char *fs, uint64_t size);              /* for example FAT32: 32 MB to 2 TB */
bool disk_cluster_ok(const char *fs, uint64_t size, uint32_t sector, uint32_t cluster);   /* cluster 0: always */
bool disk_op_continues(DiskOp op);                             /* a stop leaves a journal, and the job goes on later */
bool disk_op_counts_steps(DiskOp op);                          /* its journal counts steps, not bytes */
bool disk_root_folder(const char *mount, const char *path, char *name, int cap);     /* path is a folder in the root of the drive "D:" that a split can move */
bool disk_folder_ok(const char *name);                         /* a folder that a split can move: a name in the root, not one of Windows */
int disk_filesystems(const char **out, int max);               /* that this system can make; the usual one first */
void disk_size_text(uint64_t bytes, char *out, int cap);       /* "1.8 TB", as in the file list */
void disk_title(const DiskInfo *d, char *out, size_t cap);              /* the model, or "Disk 2" */
void disk_part_title(const DiskPartInfo *p, char *out, size_t cap);     /* "Data (D:)", "Recovery" */
const char *disk_bus_name(DiskBus b);                          /* "" when not known */
const char *disk_level_name(DiskLevel l);

/* ---- 2. a job ---- */

typedef enum DiskJobState {
    DISK_JOB_IDLE = 0, DISK_JOB_STARTING, DISK_JOB_PLANNING, DISK_JOB_PLANNED, DISK_JOB_RUNNING, DISK_JOB_STOPPING,
    DISK_JOB_DONE, DISK_JOB_STOPPED, DISK_JOB_FAILED
} DiskJobState;

typedef enum DiskCheckStatus { DISK_CHECK_OK = 0, DISK_CHECK_WARN, DISK_CHECK_FAIL } DiskCheckStatus;
typedef struct DiskCheck { char id[40]; DiskCheckStatus status; char *detail, *fix; } DiskCheck;
typedef struct DiskStep { char kind[24]; int partition; uint64_t from, to, length; } DiskStep;

/* A copy of the state for the UI thread. Free with disk_view_free. */
typedef struct DiskJobView {
    DiskJobState state;
    DiskOp op;
    int plan;                  /* the number of the plan, 0: none */
    bool loses_data, can_apply, resumable;
    DiskCheck *checks; int n_checks;
    DiskStep *steps; int n_steps;
    uint64_t min, max;         /* the range of a resize, 0: not known */
    char phase[24];
    int step;                  /* from 1 */
    uint64_t done, total, rate;
    char code[24];             /* the code of an error of the protocol; "cancelled": no to the UAC prompt */
    char check[24];            /* the check that refused the job before its first change, or "" */
    char *message;             /* the text of the engine, for "More details" */
    char *warnings;            /* one in each line, or NULL */
} DiskJobView;

typedef struct DisksJob DisksJob;
DisksJob *disks_job_new(void (*wake)(void));                   /* wake: called from the worker when the state changes */
/* Each call returns at once. False: the state does not permit it. The session opens with the first plan and stays open for the next one. */
bool disks_job_plan(DisksJob *j, const DiskRequest *r, void *owner);
bool disks_job_apply(DisksJob *j);                             /* only in DISK_JOB_PLANNED with can_apply */
bool disks_job_stop(DisksJob *j);
bool disks_job_health(DisksJob *j, const DiskInfo *d, void *owner);
bool disks_job_health_result(DisksJob *j, DiskHealth *out);    /* true one time, when a new answer is there */
uint32_t disks_job_revision(DisksJob *j);                      /* changes with each new state */
void disks_job_view(DisksJob *j, DiskJobView *out);
void disk_view_free(DiskJobView *v);
bool disks_job_busy(DisksJob *j);                              /* a write is in work */
/* Closes the session. A job in work stops at a safe place first. wait_ms 0: do not wait (the worker frees the job later). */
void disks_job_free(DisksJob *j, uint32_t wait_ms);

/* An interrupted job that the journal of this PC shows, read without administrator rights. False: none. */
typedef struct DiskLeft { DiskOp op; int disk; char disk_guid[40]; uint64_t done, total; bool unreadable; } DiskLeft;
bool disks_left(DiskLeft *out);

#endif
