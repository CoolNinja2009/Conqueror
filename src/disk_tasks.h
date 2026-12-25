/* disk_tasks.h: the model of saved backup jobs (docs/plans/m24-disk-suite.md, features 107, 108, 223 to 225, 235, 242 to 244): what a job saves
 * and where, when it runs, what stays of the old backups, and what follows. A job never erases a disk, so a schedule or a rule can start it.
 * No Bare and no system calls, except for the time zone. The words are in docs/notes/m24-disks-wording.md. */
#ifndef CONQUEROR_DISK_TASKS_H
#define CONQUEROR_DISK_TASKS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "disks.h"
#include "json.h"

enum { TASK_MOST = 50, TASK_SOURCES = 200, TASK_PARTS = 32, TASK_CHECKED = 100 };
typedef enum TaskKind { TASK_FILES = 0, TASK_IMAGE, TASK_KINDS } TaskKind;
typedef enum TaskWhen { TASK_BY_HAND = 0, TASK_DAILY, TASK_WEEKLY, TASK_MONTHLY, TASK_SHUTDOWN, TASK_WHENS } TaskWhen;
typedef enum TaskResult { TASK_NEVER = 0, TASK_GOOD, TASK_PART, TASK_FAILED, TASK_RESULTS } TaskResult;    /* PART: some files are missing in it */

typedef struct TaskKeep { int last, days, weeks, months, years; } TaskKeep;      /* all 0: each backup stays */

typedef struct DiskTask {
    char id[17];                       /* 16 hexadecimal digits */
    char name[100];
    TaskKind kind;
    char **source; int n_sources;      /* TASK_FILES: full paths */
    char only[200], leave[200];        /* masks, as in a copy */
    struct { char name[128], serial[80], guid[48]; uint64_t size, start[TASK_PARTS]; int n; } disk;     /* TASK_IMAGE. n 0: the full disk */
    int full_every;                    /* TASK_IMAGE: a full image after so many small ones. 0: each image is full */
    char to[2048];                     /* the folder. The backup is in the folder <to>/<name> */
    bool locked;                       /* it has a password. The password is not in this structure */
    TaskKeep keep;
    TaskWhen when;
    unsigned days;                     /* TASK_WEEKLY: bit 0 is Sunday */
    int day, hour, minute;             /* day: TASK_MONTHLY, 1 to 28 */
    bool connect;                      /* also when the drive of `to` connects, once a day at most */
    bool off;                          /* turn off the PC at the end */
    char program[1024];                /* it starts after a good end */
    char program_mark[80];             /* what the user confirmed: another program at this path does not start */
    char web[500];                     /* an https address that gets the result */
    int64_t made, last;                /* Unix ms */
    TaskResult result;
    char note[300];                    /* the result in words */
    char store[33];                    /* TASK_FILES: the ID of the backup from the last run. A planned run goes only to this one, because another stick can have the same letter */
    char base[2300]; int small;        /* TASK_IMAGE: the last image, and the number of images since the last full one */
    char checked[TASK_CHECKED][37]; int n_checked;      /* TASK_IMAGE: the UUIDs of the images that a check found good, the newest first. The newest one never goes */
} DiskTask;

typedef struct DiskTasks { DiskTask *v; int n; } DiskTasks;

void task_init(DiskTask *t, TaskKind kind, const char *id, int64_t now);
void task_free(DiskTask *t);
bool task_copy(DiskTask *to, const DiskTask *from);
bool task_source(DiskTask *t, const char *path);               /* false: it is there, or there is no room */
void task_no_source(DiskTask *t, int i);
void task_disk(DiskTask *t, const DiskInfo *d, const DiskPartInfo *p);   /* p NULL: the full disk */
/* The disk of the job in this list, and its partitions as places in disk->parts. -1: it is not connected. -2: its partitions changed. */
int task_find(const DiskTask *t, const DiskList *l, bool part[TASK_PARTS * 4]);

/* What stops the job, as one sentence. False: nothing. */
bool task_wrong(const DiskTask *t, const DiskTasks *all, char *out, size_t cap);
bool task_folder(const DiskTask *t, char *out, size_t cap);    /* <to>/<name> */

/* The next time after the last run (or after the job was made), Unix ms. 0: no schedule. It can be in the past: then the job is due. */
int64_t task_next(const DiskTask *t);
bool task_due(const DiskTask *t, int64_t now);
bool task_due_connect(const DiskTask *t, int64_t now);         /* its drive connected now */
/* TASK_SHUTDOWN: it runs before the PC turns off, unless a good run ended less than one hour ago. */
bool task_due_off(const DiskTask *t, int64_t now);

/* The args of backup_run, malloc. planned: with the ID of the store, so it makes no new store. A run by hand can start one on an empty drive. */
char *task_args(const DiskTask *t, const char *password, bool planned);
/* backup_prune, or image_prune_plan (plan NULL) and image_prune. NULL: each backup stays. offset: minutes from UTC, for images. malloc */
char *task_prune_args(const DiskTask *t, const char *password, const char *plan, int offset);
void task_checked(DiskTask *t, const char *uuid);
bool task_image_name(const DiskTask *t, int64_t now, char *out, size_t cap);  /* "Windows 2026-12-24 031500" */
bool task_image_full(const DiskTask *t);                       /* the next image is a full one */
void task_end(DiskTask *t, const JsonNode *done, int64_t now); /* the result of backup_run */
void task_failed(DiskTask *t, const char *why, int64_t now);

/* The list as text for the settings, and a list for a file: without the state and the confirmation of a program. malloc */
char *tasks_write(const DiskTasks *l, bool share);
bool tasks_read(DiskTasks *l, const char *text);               /* false: not a list. Damaged jobs are left out */
int tasks_import(DiskTasks *l, const char *text, void (*id)(char out[17]), int64_t now);     /* the number of new jobs, -1: not a list */
void tasks_free(DiskTasks *l);
void tasks_drop(DiskTasks *l, int i);
DiskTask *tasks_of(DiskTasks *l, const char *name);            /* by the name (upper and lower case are the same) or the id */

void task_what_text(const DiskTask *t, char *out, size_t cap);     /* "Photos and 2 more" */
void task_when_text(const DiskTask *t, char *out, size_t cap);     /* "Every Monday and Friday at 20:00" */
void task_keep_text(const DiskTask *t, char *out, size_t cap);     /* "Keeps the last 5, and one for each of 12 months" */
char *task_web_text(const DiskTask *t, const char *machine);       /* the JSON that `web` gets. malloc */

/* The message about a finished job for a paired device (docs/notes/network-protocol.md, "Notices"): `Backup "Photos" is done`.
 * It has no path, serial number or error detail. `name` is the name of a backup job, and NULL for the other kinds. False, with an
 * empty `out`: there is nothing to tell. */
enum { TASK_NOTICE_MAX = 500 };
typedef enum TaskNotice { NOTICE_BACKUP = 0, NOTICE_CLONE, NOTICE_RESTORE, NOTICE_ERASE, NOTICE_KINDS } TaskNotice;
bool task_notice_text(TaskNotice kind, const char *name, TaskResult result, char *out, size_t cap);

#endif
