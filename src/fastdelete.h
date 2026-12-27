/* fastdelete.h: removes files and folders for good, without the Recycle Bin, with several threads (docs/plans/m30-fast-start.md).
 *
 * Only for items on local drives. What it does not take, and what it cannot remove, stays on the disk: the caller gives these
 * items to the shell engine, which has the messages of Windows and can ask for more rights. */
#ifndef CONQUEROR_FASTDELETE_H
#define CONQUEROR_FASTDELETE_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>
#include "plat/plat.h"

typedef struct FastDeleteHost {
    void *user;
    PlatAtomic *cancel;                                            /* not 0: stop after the files in work */
    void (*progress)(void *user, uint64_t done, uint64_t total);   /* from one of the threads, one call at a time */
} FastDeleteHost;

/* An item that only the shell engine handles as Windows does: a drive, a web page with its folder, a folder that Windows knows.
 * attrs: those of the item. */
bool fastdelete_leaves(const wchar_t *path, uint32_t attrs);

/* Returns at the end. Look at the disk to know which items are gone. */
void fastdelete_run(const wchar_t *const *paths, int n, const FastDeleteHost *host);

#endif
