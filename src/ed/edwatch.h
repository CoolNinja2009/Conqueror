/* edwatch.h: the watch of the open files of the editor (docs/plans/m10-safe-saving.md, section 2.6).
 *
 * One thread watches the folders of the files. The UI gives each file a key and a path. The thread tells the UI
 * when the state of a file on the disk changes: it was written, it was deleted, or it was renamed or moved.
 *
 * - The thread groups the keys by folder. It watches each folder (not the folders below it) for changes of names,
 *   sizes, written times and attributes, for 62 folders at most. It polls the other folders, and the folders where
 *   the watch fails (for example on some network drives), every 2 seconds.
 * - After a change in a folder, it waits until the folder is quiet for 100 ms. Then it reads the identity, the size
 *   and the written time of each file of that folder (plat_path_info). It posts an event only when the result is not
 *   the same as the last result for that key. The first result for a new key is always posted.
 * - When the path no longer names the file, the thread looks for the same file id: first in the new names of the
 *   renames of the same batch, then with plat_path_from_id. A path in "\$Recycle.Bin\" counts as deleted.
 * - The thread never reads file data and never keeps a handle open on a watched file.
 *
 * This module has no Bare and no Windows header. Paths are PlatChar paths, as the platform layer takes them. */
#ifndef CONQUEROR_EDWATCH_H
#define CONQUEROR_EDWATCH_H

#include "plat/plat.h"

#include <stdbool.h>
#include <stdint.h>

#define EDWATCH_FOLDERS_MAX 62         /* folders with a watch; the thread polls the others */
#define EDWATCH_POLL_MS     2000       /* the poll interval */
#define EDWATCH_QUIET_MS    100        /* a folder must be quiet this long before the thread reads the files */

typedef struct EdWatch EdWatch;

/* Starts the thread. wake is called on the thread after it posts events (it can be NULL). NULL on failure. */
EdWatch *edwatch_start(void (*wake)(void *user), void *user);
/* Stops the thread (it joins it) and frees everything. The events that the UI did not take are lost. */
void     edwatch_stop(EdWatch *w);
/* Watches path for key (it replaces the path of the key). path NULL: forget the key and its events. */
void     edwatch_set(EdWatch *w, uint32_t key, const PlatChar *path);
/* Reads the state of every key now (for example when the window becomes active again). */
void     edwatch_check_all(EdWatch *w);

typedef struct EdWatchEvent {
    uint32_t key;
    bool exists;                       /* the path still names a file */
    PlatFileInfo now;                  /* when exists */
    PlatChar *moved_to;                /* heap or NULL, when !exists: the same file id has this path now */
} EdWatchEvent;
/* Takes at most cap events, the oldest first. There is at most one event for a key: a newer state replaces an
 * older one that the UI did not take. Free moved_to with free(). Returns the number of events. */
int      edwatch_take(EdWatch *w, EdWatchEvent *out, int cap);

#endif
