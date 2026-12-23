/* plat_care.h: the care of disks that needs no administrator (docs/plans/m24-disk-suite.md, stage 4): what Windows says about a disk and
 * about its weekly optimization, the space that Windows keeps, and the compression of a folder (Windows: the WOF driver). The work with
 * rights is in ConquerorAdmin.exe (win/disks_care.c). Linux: nothing of this is there (linux/care.c). */
#ifndef CONQUEROR_PLAT_CARE_H
#define CONQUEROR_PLAT_CARE_H

#include "plat_base.h"

#include <stddef.h>

/* 1: a hard disk (a seek takes time), 0: no seek time (an SSD or a stick), -1: the system does not tell. Call it on a worker. */
int plat_disk_seek(int number);

/* The weekly optimization of the system for the drive of mount ("D:"). Call it on a worker. */
typedef enum PlatWeekly { PLAT_WEEKLY_UNKNOWN = -1, PLAT_WEEKLY_OFF = 0, PLAT_WEEKLY_ON = 1, PLAT_WEEKLY_NOT_THIS_DRIVE = 2 } PlatWeekly;
PlatWeekly plat_weekly_optimize(const char *mount);

typedef struct PlatKept {
    uint64_t hibernation, page, swap;      /* bytes of the three files on the system drive. 0: not there */
    int hibernate_on;                      /* 1, 0, -1: not known */
} PlatKept;
void plat_kept_space(PlatKept *out);

/* The minutes without work after which Windows stops the motor of all hard disks (the power plan, with the power cable). 0: never. -1: not known or not
 * there. The change is for cable and battery, and it needs no administrator. */
int plat_disks_sleep(void);
bool plat_disks_sleep_set(int minutes);

typedef enum PlatCarePage { PLAT_PAGE_OPTIMIZE, PLAT_PAGE_RESTORE, PLAT_PAGE_PERFORMANCE } PlatCarePage;
bool plat_care_page(PlatCarePage page);    /* opens the window of the system */

/* ---- the compression of a folder ---------------------------------------------------------------------------------------- */

typedef enum PlatPack { PLAT_PACK_UNDO = 0, PLAT_PACK_XPRESS4K, PLAT_PACK_XPRESS8K, PLAT_PACK_XPRESS16K, PLAT_PACK_LZX } PlatPack;
typedef enum PlatPackState { PLAT_PACK_COUNTING, PLAT_PACK_RUNNING, PLAT_PACK_DONE, PLAT_PACK_STOPPED, PLAT_PACK_FAILED } PlatPackState;

typedef struct PlatPackInfo {
    PlatPackState state;
    uint64_t files, total;                 /* files that are done, and all files of the folder */
    uint64_t changed, in_use, linked;      /* compressed or expanded; open for writing; with a second name */
    uint64_t before, after;                /* the space that the done files take on the drive */
    char file[600];                        /* the file in work, UTF-8 */
    char error[900];                       /* FAILED: one or two sentences for the user */
} PlatPackInfo;

typedef struct PlatPackJob PlatPackJob;
/* False with one sentence: this folder is not for compression (the folder of the system, a drive, not NTFS, not there). */
bool plat_pack_can(const PlatChar *folder, char *why, size_t cap);
/* Works on its own thread. Each file is read before and after, and its SHA-256 has to be the same: else the file is expanded again and the
 * job ends with FAILED. wake: called from the thread when there is news, or NULL. NULL: the folder is not for this, or no memory. */
PlatPackJob *plat_pack_start(const PlatChar *folder, PlatPack how, void (*wake)(void));
void plat_pack_info(PlatPackJob *j, PlatPackInfo *out);
void plat_pack_stop(PlatPackJob *j);       /* after the file in work */
void plat_pack_free(PlatPackJob *j);       /* stops and waits */
#ifdef CONQUEROR_DEV_TOOLS
/* Tests: the check of a file with this name sees another content after the change. NULL: none. */
void plat_pack_test_fault(const PlatChar *name);
#endif

#endif
