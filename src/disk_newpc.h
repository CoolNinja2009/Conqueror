/* disk_newpc.h: a restored Windows for other hardware (docs/plans/m24-disk-suite.md, feature 234). No Bare and no system calls. The request
 * goes to `write_plan` (op `newpc` of docs/notes/disks-write-protocol.md, disk/src/write/newpc.rs). The screen is ui_disks_newpc.c. */
#ifndef CONQUEROR_DISK_NEWPC_H
#define CONQUEROR_DISK_NEWPC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "disks.h"
#include "json.h"

typedef struct NewPcAsk {
    DiskInfo *disk;              /* the disk with the Windows */
    int part; uint64_t start;    /* its partition */
    char drivers[1024];          /* a folder with drivers, "": none */
    char undo[2300];             /* the new file for the copy of the old registry */
    bool restore;                /* take back: the files of `undo` go back */
} NewPcAsk;

/* This partition of this disk is the one that the user chose. Two disks can have the same partitions, for example a clone and its source. */
bool newpc_chosen(const NewPcAsk *a, const DiskInfo *d, const DiskPartInfo *p);
bool newpc_wrong(const NewPcAsk *a, char *why, size_t cap);
char *newpc_json(const NewPcAsk *a);                                                   /* malloc */
/* false: it can't run, and out tells why. true: out has what changes, one on each line */
bool newpc_plan_text(const JsonNode *done, int *write, char *out, size_t cap);
const char *newpc_fail_text(const char *code, const char *message);

#endif
