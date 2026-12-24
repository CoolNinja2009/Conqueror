/* disk_pools.h: RAID, volume groups (LVM), Btrfs, ZFS and drives in a folder on Linux (docs/plans/m24-disk-suite.md, features 149 and 205 to 208).
 * No Bare and no system calls, so the tests run on each system. The rows come from `pool_state`, the requests go to `pool_plan`
 * (docs/notes/disks-pools-protocol.md). The screen is ui_disks_pools.c. */
#ifndef CONQUEROR_DISK_POOLS_H
#define CONQUEROR_DISK_POOLS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "disks.h"
#include "json.h"

enum { POOL_MEMBERS = 32, POOL_ASK_DISKS = 16, POOL_TOOLS = 6 };
typedef enum PoolKind { POOL_MD = 0, POOL_VG, POOL_LV, POOL_BTRFS, POOL_SUB, POOL_ZFS, POOL_FOLDER, POOL_KINDS } PoolKind;
typedef enum PoolTool { POOL_T_MDADM = 0, POOL_T_LVM, POOL_T_BTRFS, POOL_T_ZFS, POOL_T_EXT4, POOL_T_XFS } PoolTool;

typedef struct PoolMember { char dev[64], slot[16], state[60]; bool can_fail; } PoolMember;
typedef struct PoolItem {
    PoolKind kind;
    char id[64], of[64];                    /* of: the ID of the group of a volume, or of the file system of a subvolume */
    char name[256];                         /* a subvolume: its path. A folder: the folder */
    char dev[300], level[24], fs[24], origin[64], action[24], point[300];      /* level: of a RAID, or the health of a ZFS pool. point: the first folder where it is open */
    char scrub[16], balance[16];            /* "", "running", "done" and others */
    uint64_t size, free, used, done, total, speed, sub, parent, errors;      /* speed: KiB in a second */
    double percent, balance_percent;
    int disks, degraded, missing, snapshots, n_points;
    bool system, snapshot, plain, broken, merging, read_only, standard, mounted, here;
    PoolMember m[POOL_MEMBERS]; int n_m;
} PoolItem;
typedef struct PoolList { PoolItem *v; int n, cap; bool tool[POOL_TOOLS]; char problems[600]; } PoolList;

void pool_free(PoolList *l);
void pool_row(PoolList *l, const JsonNode *row);
bool pool_done(PoolList *l, const JsonNode *done);       /* also the order: a volume after its group, a subvolume after its file system */
int pool_find(const PoolList *l, PoolKind kind, const char *id, uint64_t sub);
bool pool_works(const PoolList *l);                      /* a copy or a check is in work, so the values change */
float pool_part(const PoolItem *i);                      /* how much of this work is complete, -1: none */
void pool_line(const PoolItem *i, char *out, size_t cap);      /* its state in one line */
void pool_title(const PoolItem *i, char *out, size_t cap);

typedef enum PoolDo {
    POOL_NEW_RAID = 0, POOL_ADD_DISK, POOL_FAIL, POOL_TAKE, POOL_NEW_GROUP, POOL_GROUP_DISK, POOL_DROP_GROUP, POOL_NEW_VOLUME, POOL_GROW, POOL_SHRINK,
    POOL_SNAP, POOL_MERGE, POOL_DROP_VOLUME, POOL_NEW_SUB, POOL_SNAP_SUB, POOL_DROP_SUB, POOL_SCRUB, POOL_SCRUB_STOP, POOL_BALANCE, POOL_BALANCE_STOP,
    POOL_ZFS_SCRUB, POOL_ZFS_STOP, POOL_IN_FOLDER, POOL_OUT_FOLDER, POOL_DOS
} PoolDo;
typedef enum PoolNeed { POOL_NEED_NAME = 1, POOL_NEED_DISKS = 2, POOL_NEED_LEVEL = 4, POOL_NEED_FS = 8, POOL_NEED_SIZE = 16, POOL_NEED_FOLDER = 32, POOL_NEED_ONE = 64, POOL_NEED_USAGE = 128 } PoolNeed;

typedef struct PoolDisk { DiskInfo *disk; int part; } PoolDisk;      /* part: the place in disk->parts, -1: the full disk */
typedef struct PoolAsk {
    PoolDo what;
    PoolItem item; int member;              /* a copy of the selected item, and its disk (POOL_FAIL, POOL_TAKE) */
    PoolDisk d[POOL_ASK_DISKS]; int n;
    char name[64], fs[16], folder[1024];    /* fs "": none */
    int level, usage;                       /* usage: a balance moves the blocks that are filled less than this, in percent */
    uint64_t size;                          /* 0: all the free space */
    bool read_only;
} PoolAsk;
void pool_ask_free(PoolAsk *a);
void pool_ask_start(PoolAsk *a, PoolDo what, const PoolList *l, int sel, int member);      /* the first values */
int pool_need(PoolDo what);                 /* PoolNeed: what the user tells. 0: nothing */
bool pool_ask_has(const PoolAsk *a, const DiskInfo *d, int part);
bool pool_ask_disk(PoolAsk *a, const DiskInfo *d, int part);      /* adds it, or takes it away again. False: no more fit */
const char *pool_disk_no(const DiskInfo *d, int part, PoolDo what);      /* why it can't be a member (POOL_IN_FOLDER: be in a folder), NULL: it can */
bool pool_disk_shown(const DiskInfo *d, int part);

const char *pool_no(PoolDo what, const PoolList *l, int sel, int member);      /* why the user can't do this with the selected item, NULL: they can */
bool pool_fits(PoolDo what, const PoolItem *i);                  /* the item has this action at all */
bool pool_wrong(const PoolAsk *a, char *why, size_t cap);
char *pool_ask_json(const PoolAsk *a);                           /* malloc, NULL: not valid */
bool pool_loses(PoolDo what);                                    /* files go away, so the user types a word */
void pool_word(const PoolAsk *a, char *out, size_t cap);         /* the word, when no disk is in the request */
void pool_ask_text(const PoolAsk *a, char *out, size_t cap);     /* what will change, for the last question */
void pool_loss_text(const PoolAsk *a, char *out, size_t cap);
bool pool_plan_text(const JsonNode *done, int *pool, char *out, size_t cap);      /* false: it can't run, and out tells why. true: out has the warnings, one on each line */
void pool_end_text(const PoolAsk *a, const JsonNode *done, char *out, size_t cap);
void pool_fail_text(const char *code, const char *message, const char *check, char *out, size_t cap);      /* check "first": nothing changed, "later": a part of the work is done */
const char *pool_verb(PoolDo what);                              /* the button, and the title of the sheet */

#endif
