/* pc_start.h: how a PC starts (docs/plans/m24-disk-suite.md, features 168 and 197): the start entries of UEFI, their changes, and new start files
 * for Windows. No Bare and no system calls. The rows come from the read `start_entries`, the requests go to `write_plan` (op `start_entries` and
 * `win_start` of docs/notes/disks-write-protocol.md). The screen is ui_disks_start.c. */
#ifndef CONQUEROR_PC_START_H
#define CONQUEROR_PC_START_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "disks.h"
#include "json.h"

enum { START_ENTRIES = 128 };

typedef struct StartEntry {
    int number, order;                      /* order: the place in the start order, -1: not in it */
    bool active, next, current, readable;   /* current: this PC started with it. next: only the next start */
    char name[256], partition[40], file[300];
} StartEntry;
typedef struct StartList { StartEntry e[START_ENTRIES]; int n; bool uefi; int timeout; } StartList;      /* in the start order, then the others. timeout -1: not known */

void start_row(StartList *l, const JsonNode *row);
bool start_done(StartList *l, const JsonNode *done);

typedef enum StartDo { START_UP = 0, START_DOWN, START_ONCE, START_NOT_ONCE, START_ON, START_OFF, START_RENAME, START_REMOVE, START_ADD, START_BACK, START_FILES } StartDo;

typedef struct StartAsk {
    StartDo what;
    int number;                             /* the entry */
    char name[128];                         /* START_RENAME and START_ADD */
    char partition[40], file[300];          /* START_ADD */
    char undo[2300];                        /* the file (START_FILES: the folder) for the old values. START_BACK: optional */
    char saved[2300];                       /* START_BACK: the file of an earlier change */
    DiskInfo *disk;                         /* START_FILES: the disk with the start partition */
    int part; uint64_t place;               /* START_FILES: that partition */
    char windows[1024];                     /* START_FILES: "D:\\Windows" */
} StartAsk;
void start_ask_free(StartAsk *a);
/* The start partition for the Windows on partition p of this disk: the EFI partition of a GPT disk, the active one of an MBR disk. NULL: none. */
const DiskPartInfo *start_part(const DiskInfo *d);
bool start_ask_files(StartAsk *a, const DiskInfo *d, const char *windows);   /* false: this disk has no start partition */

const char *start_no(StartDo what, const StartList *l, int sel);              /* why the user can't do this with e[sel], NULL: they can */
bool start_wrong(const StartAsk *a, char *why, size_t cap);
char *start_ask_json(const StartAsk *a, const StartList *l);                   /* malloc */
void start_ask_text(const StartAsk *a, const StartList *l, char *out, size_t cap);      /* what will change, for the last question */
bool start_plan_text(const JsonNode *done, int *write, char *out, size_t cap);          /* false: it can't run, and out tells why. true: out has the warnings, one on each line */
void start_end_text(const StartAsk *a, char *out, size_t cap);
const char *start_fail_text(const char *code, const char *message);

#endif
