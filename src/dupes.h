/* dupes.h: files with the same content under one or more folders (docs/plans/m14-compare.md, section 3). No window,
 * no Windows headers. A worker thread calls dup_run. */
#ifndef CONQUEROR_DUPES_H
#define CONQUEROR_DUPES_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>
#include "plat/plat_sync.h"

typedef struct DupFile {
    wchar_t *path;
    uint64_t size, time;      /* time: the last write (file time) */
} DupFile;

typedef struct DupGroup {
    int first, count;         /* files[first .. first + count - 1], the oldest first */
    uint64_t size;            /* of each file */
} DupGroup;

typedef struct DupResult {
    DupFile *files;           /* the files of the groups only */
    int nfiles;
    DupGroup *groups;         /* the largest waste (size * (count - 1)) first */
    int ngroups;
    uint64_t waste;           /* the bytes that one file of each group would keep */
    uint64_t scanned;         /* files listed */
    int skipped;              /* folders that could not be read, and files that could not be read */
    bool cancelled;
} DupResult;

/* The stages for progress: 0 list, 1 the start of the files, 2 the full files, 3 the byte check. */
enum { DUP_LIST, DUP_HEAD, DUP_FULL, DUP_CHECK };

/* Finds the files with the same bytes under the roots. Files smaller than min_size (at least 1 byte) are not read.
 * Links, junctions and cloud files that are not on the disk are left out. Two names of one file (hard links) are
 * one file. cancel (may be NULL) stops the work; the result then has the groups found so far (none before the last
 * stage). progress (may be NULL): the stage, the work done and the total, not more than once in 100 ms. False when
 * no root can be read. */
bool dup_run(const wchar_t *const *roots, int nroots, uint64_t min_size, PlatAtomic *cancel,
             void (*progress)(int stage, uint64_t done, uint64_t total, void *ctx), void *ctx, DupResult *out);
void dup_free(DupResult *r);

/* True when the folder name in dir holds deleted items (the Recycle Bin or a trash folder at the root of a volume) or
 * data of the system there. A walk that can delete files must not go into it. A folder that the user names as a root
 * is not such an item. compare.c uses this also. */
bool dupes_is_bin(const wchar_t *dir, const wchar_t *name);

/* A 128-bit hash of the bytes, for tests (the two halves have different seeds). */
void dup_hash(const void *data, size_t n, uint64_t out[2]);

#endif
