/* disks_hist.h: the saved history of the disks, and the decisions from it (docs/plans/m24-disk-suite.md, features 15, 16, 25 to 29
 * and 40). No Bare and no system calls. The tables are in docs/notes/schema.md.
 *
 * The functions that save and read post a job to the db thread and do not wait. All times are db_now(): milliseconds since 1970.
 * -1 is a value that is not known. */
#ifndef CONQUEROR_DISKS_HIST_H
#define CONQUEROR_DISKS_HIST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "plat/plat_disks.h"

#define DISK_KEY_CAP 320
/* A key that stays the same when the layout changes. False: the disk has no identity (or cap is too small), and nothing is
 * saved for it. */
bool disk_key(const DiskInfo *d, char *out, size_t cap);

/* ---- the layout ---- */

/* The partition layout as JSON, also the export file. A malloc string, NULL on failure. */
char *disk_layout_json(const DiskInfo *d);

typedef enum DiskLayoutKind {
    DISK_LAYOUT_ADDED, DISK_LAYOUT_REMOVED, DISK_LAYOUT_MOVED, DISK_LAYOUT_LARGER, DISK_LAYOUT_SMALLER, DISK_LAYOUT_RENAMED,
    DISK_LAYOUT_OTHER_FS, DISK_LAYOUT_OTHER_TYPE,
    DISK_LAYOUT_NEW_STYLE          /* the only change of the list: all old partitions went, and all the others are new */
} DiskLayoutKind;

typedef struct DiskLayoutChange {
    DiskLayoutKind kind;
    int number;                    /* the new number; REMOVED: the old one; NEW_STYLE: 0 */
    uint64_t old_start, new_start, old_length, new_length;
    char old_label[128], new_label[128];   /* RENAMED with the same label: the GPT names */
    char old_fs[24], new_fs[24];   /* NEW_STYLE: the old and new style ("mbr", "gpt") */
} DiskLayoutChange;

/* The number of changes written to out (cap at most), or -1 when a text is not a layout. */
int disks_layout_diff(const char *old_json, const char *new_json, DiskLayoutChange *out, int cap);

/* After each good read of the list. A row is added only when the layout of a disk differs from its last saved one. */
void disks_hist_seen(const DiskList *l);

/* ---- health and speed ---- */

typedef struct DiskHealthPoint {
    int64_t time;                  /* 0 when saved: now */
    DiskLevel level;               /* DISK_HEALTH_NONE: not known */
    int celsius, wear_percent, life_left_percent;
    int64_t hours, starts, bad_sectors, media_errors, cable_errors, unsafe_stops, bytes_written, bytes_read;
} DiskHealthPoint;

/* One row for each 10 minutes; a change of level or of an error count always has its own row. */
void disks_hist_health(const DiskInfo *d, const DiskHealthPoint *p);

typedef struct DiskSpeedPoint {
    int64_t time;                  /* 0 when saved: now */
    char kind[16];
    uint32_t block, depth;
    uint64_t rate, iops;           /* bytes each second, operations each second */
    uint32_t us_avg, us_99;
    char model[128];               /* set on a read; a save takes it from the disk */
} DiskSpeedPoint;

void disks_hist_speed(const DiskInfo *d, const DiskSpeedPoint *p);

/* ---- the log of the disk jobs (feature 222) ---- */

/* A row before the first change, and its end. at: the time that disks_hist_job_begin gave. steps: one step in each line. */
int64_t disks_hist_job_begin(const char *disk, const char *title, const char *steps);
void disks_hist_job_end(int64_t at, const char *result, const char *detail);      /* result: "done", "stopped", "failed" */
typedef struct DiskHistJob { int64_t at, ended; char *disk, *title, *steps, *result, *detail; } DiskHistJob;

typedef struct DiskHistLayout { int64_t time; char *json; } DiskHistLayout;
typedef struct DiskHistData {
    DiskHistLayout *layouts; int n_layouts;    /* newest first */
    DiskHealthPoint *health; int n_health;     /* oldest first */
    DiskSpeedPoint *speed; int n_speed;        /* all disks, newest first, at most 500 */
    DiskHistJob *jobs; int n_jobs;             /* all disks, newest first, at most 500 */
} DiskHistData;

typedef struct DiskHist DiskHist;
/* key NULL: only the speed points. wake (or NULL) runs on the db thread when the data is ready. NULL: no memory. */
DiskHist *disks_hist_ask(const char *key, void (*wake)(void));
const DiskHistData *disks_hist_take(DiskHist *h);      /* NULL while the read is not complete. Valid until disks_hist_free */
void disks_hist_free(DiskHist *h);                     /* at any time */

/* ---- decisions ---- */

typedef enum DiskWorseKind {
    DISK_WORSE_LEVEL, DISK_WORSE_BAD_SECTORS, DISK_WORSE_MEDIA_ERRORS, DISK_WORSE_CABLE_ERRORS,
    DISK_WORSE_WEAR,               /* wear passed 80, 90 or 100 percent */
    DISK_WORSE_LIFE_LOW,           /* life left fell to 10 percent or less */
    DISK_WORSE_HOT                 /* 70 C or more */
} DiskWorseKind;
#define DISK_WORSE_KINDS 7
typedef struct DiskWorse { DiskWorseKind kind; int64_t old_value, new_value; } DiskWorse;
/* What became worse from old to now. A value that was not known before is not a change. The number written to out. */
int disk_health_worse(const DiskHealthPoint *old, const DiskHealthPoint *now, DiskWorse *out, int cap);

#define DISK_LIFE_MAX_DAYS 7305    /* 20 years */
typedef struct DiskLife {
    int days_low, days, days_high; /* each at most DISK_LIFE_MAX_DAYS */
    bool over;                     /* days_high reached the limit: the high end is open */
    bool from_history;             /* true: calendar days. false: average since new, in days of power-on time */
} DiskLife;
/* The remaining life of an SSD from its points (oldest first). False: no estimate. */
bool disk_life(const DiskHealthPoint *p, int n, DiskLife *out);

/* ---- what changed between two reads ---- */

typedef enum DiskChangeKind { DISK_CHANGE_ARRIVED, DISK_CHANGE_GONE, DISK_CHANGE_FULL } DiskChangeKind;
typedef struct DiskChange {
    DiskChangeKind kind;
    const DiskInfo *disk;          /* in now; GONE: in before */
    const DiskPartInfo *part;      /* FULL, else NULL */
} DiskChange;
/* before NULL (the first read): no changes. The number written to out. */
int disks_changes(const DiskList *before, const DiskList *now, DiskChange *out, int cap);

#endif
