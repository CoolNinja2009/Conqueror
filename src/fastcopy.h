/* fastcopy.h: the fast copy engine for new files on local drives (docs/plans/m29-fast-copy.md). No UI.
 *
 * It copies with several threads when the disks are fast for that. It only makes new items: it never replaces, merges, moves
 * or deletes one. Each item that needs more than that (a taken name, a link, an encrypted or cloud file, a network drive, a
 * web page with its folder) is left for the shell engine (plat_fileop_run). */
#ifndef CONQUEROR_FASTCOPY_H
#define CONQUEROR_FASTCOPY_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>
#include "plat/plat.h"

#define FASTCOPY_LARGE (64ull << 20)       /* files of this size or more go one at a time */
#define FASTCOPY_THREADS 16                /* the most files at the same time, from an SSD to an SSD */
#define FASTCOPY_LANES 4                   /* ... to a hard disk, and the files that a window shows */
/* The work of a file or a folder in the progress, on top of its bytes, so that the bar moves with the time. A small file takes as
 * long as 1 MB of a large file between two SSDs, and as long as 128 KB when a disk is slow (section 1 of the plan). */
#define FASTCOPY_ITEM_WORK_SSD (1u << 20)
#define FASTCOPY_ITEM_WORK (128u << 10)

typedef enum FastEnd { FAST_LEFT = 0,      /* nothing was made: the shell engine must do it */
                       FAST_DONE,          /* it is there. Files inside a folder can be missing */
                       FAST_STOPPED        /* a cancel came after the first write: a part of the folder is there */
} FastEnd;

typedef struct FastItem {
    const wchar_t *from, *to;              /* full paths. The parent of `to` exists */
    FastEnd end;                           /* out */
    bool folder;                           /* out, known at finish */
    int missing;                           /* out: the files and folders inside it that failed */
    wchar_t *miss_path;                    /* out: the source of the first one. free() */
    uint32_t miss_error;
} FastItem;

/* What a window shows during the copy. fastcopy_stats reads it from any thread. */
typedef struct FastFile { bool busy; wchar_t name[96]; uint64_t size, done; } FastFile;
typedef struct FastFigures {
    bool counted;                          /* the totals are known */
    int items;                             /* the items that the engine takes */
    uint64_t bytes, bytes_total;
    uint32_t files, files_total;           /* without the files that failed */
    uint32_t failed;
    wchar_t failed_name[96];               /* the first one */
    FastFile now[FASTCOPY_LANES];
} FastFigures;
typedef struct FastStats { PlatLock lock; FastFigures f; } FastStats;   /* zeroed: ready */
void fastcopy_stats(FastStats *s, FastFigures *out);
/* The rows of a window. A file keeps its row, and a new one takes the first free row. */
void fastcopy_rows(FastFile rows[FASTCOPY_LANES], const FastFile now[FASTCOPY_LANES]);

/* The callbacks come from the threads of the engine. start and finish can come at the same time for different items. */
typedef struct FastHost {
    void *user;
    PlatAtomic *cancel;
    bool (*start)(void *user, int i);                              /* directly before the first write of item i. false: leave it */
    void (*finish)(void *user, int i);                             /* item i is complete. Not for an item that is left or stopped */
    void (*progress)(void *user, uint64_t done, uint64_t total);   /* the work: bytes, and more for each item. One call at a time, and done never goes back */
    FastStats *stats;                                              /* may be NULL */
} FastHost;

/* How many files at the same time, from plat_copy_seeks of the source and of the target. */
int  fastcopy_lanes(int from_seeks, int to_seeks);
/* Copies the items on the calling thread and on threads of its own. Returns at the end. */
void fastcopy_run(FastItem *items, int n, const FastHost *host);
/* At the start of the app: the engine keeps its notes in this folder (plat_copy_notes_open), and a thread removes the blank files
 * of copies whose process ended. Without this call, the engine keeps no notes. */
void fastcopy_notes_in(const wchar_t *dir);

#endif
