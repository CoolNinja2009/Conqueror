/* dirsize.h: recursive logical folder size without opening files. Sums each named file entry's size from
 * the folder listing (hard links count once per name, zero-byte files count), skips folders that are links
 * (junctions, directory symlinks, mount points: name-surrogate reparse points) but counts cloud placeholder
 * folders, uses an explicit stack and \\?\ paths, and reports folders it
 * could not read instead of stopping. No file is opened, so online-only placeholders are never downloaded. */
#ifndef SPLORER_DIRSIZE_H
#define SPLORER_DIRSIZE_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>
#include "plat/plat_sync.h"

typedef struct DirSize {
    uint64_t bytes;     /* sum of logical file sizes */
    uint64_t files;     /* named non-directory entries (hard links and 0-byte files included) */
    uint64_t folders;   /* subfolders read, including empty ones; not the root, links or skipped ones */
    uint64_t skipped;   /* subfolders that couldn't be read */
    bool complete;      /* true only when nothing was skipped and the scan wasn't cancelled */
} DirSize;

typedef enum DirSizeStatus {
    DIRSIZE_OK = 0,
    DIRSIZE_CANCELLED,
    DIRSIZE_NOT_FOUND,
    DIRSIZE_NOT_A_FOLDER,
    DIRSIZE_DENIED     /* the root itself couldn't be read */
} DirSizeStatus;

/* Scans root (an absolute path, possibly longer than PLAT_PATH_MAX; relative paths are normalized).
 * cancel (may be NULL): polled at least every 1,000 entries (every 256 here) and at folder boundaries; non-zero
 * stops the scan with DIRSIZE_CANCELLED and out.complete false.
 * progress (may be NULL): called once at the start and then no more than once per 100 ms with the running totals
 * (complete is false in these snapshots).
 * out receives the totals, even on cancellation; on NOT_FOUND, NOT_A_FOLDER and DENIED it is zeroed. */
DirSizeStatus dirsize_scan(const wchar_t *root, PlatAtomic *cancel, void (*progress)(const DirSize *, void *),
                           void *ctx, DirSize *out);

/* How long an automatic scan rests now, in ms. ran: since its start; burst: since its last rest. A short scan does not rest.
 * After half a second, a scan works for one part of the time in `parts`, so the processor stays cool and quiet. */
static inline uint32_t dirsize_rest(uint64_t ran, uint64_t burst, uint32_t parts) {
    uint64_t rest = burst * (parts - 1);
    return ran < 500 ? 0 : rest > 1200 ? 1200 : (uint32_t)rest;
}

#endif
