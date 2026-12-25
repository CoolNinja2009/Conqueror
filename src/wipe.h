/* wipe.h: the model of the erase of files and of free space (docs/plans/m24-disk-suite.md, features 177 and 178): what the user chose, its
 * JSON for ConquerorDisk (docs/notes/disks-copy-protocol.md), the plan and the end. No Bare and no system calls. */
#ifndef CONQUEROR_WIPE_H
#define CONQUEROR_WIPE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "json.h"

#define WIPE_MOST 100000
#define WIPE_WORD "erase"                  /* the user enters it before files go away */

typedef struct WipeAsk {
    char **path; int n, cap;               /* full paths of files and folders */
    char root[2048];                       /* the drive of an erase of free space */
    bool random;                           /* random data in place of zeros */
    int passes;                            /* 1, 3 or 7: only for files */
    bool links;                            /* also files with more names, so their data goes under each name */
    bool anyway;                           /* files that can't be overwritten at their place: only delete them */
} WipeAsk;

bool wipe_add(WipeAsk *a, const char *path);         /* false: it is there, or there is no room */
void wipe_drop(WipeAsk *a, int i);
void wipe_free(WipeAsk *a);
char *wipe_files_args(const WipeAsk *a, const char *plan);     /* plan NULL: the request of the plan. malloc */
char *wipe_space_args(const WipeAsk *a);                       /* malloc */

typedef struct WipePlan {
    char plan[80];
    bool can_run;
    uint64_t files, folders, links, bytes, only, skipped, refused, hard, moved, errors;
} WipePlan;
bool wipe_plan_read(WipePlan *p, const JsonNode *done);
void wipe_plan_text(const WipePlan *p, char *out, size_t cap);     /* "12 files in 3 folders. 48 MB." */

typedef struct WipeEnd {
    char result[16];                       /* "complete", "not_complete", "stopped" */
    uint64_t files, folders, only, skipped, left, errors, written, seconds;
    bool space, removed;                   /* removed: the files that filled the drive are gone */
    char folder[1024], code[24], message[300];
} WipeEnd;
bool wipe_end_read(WipeEnd *e, const JsonNode *done, bool space);
/* The result as one or two sentences. True: all of it is done. */
bool wipe_end_text(const WipeEnd *e, char *out, size_t cap);
/* Why this file or folder has a problem, in a few words. */
void wipe_row_text(const JsonNode *row, char *out, size_t cap);

#endif
