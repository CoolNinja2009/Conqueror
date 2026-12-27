/* nameindex.h: the names of all items on all NTFS drives, so that a search opens only the folders that can have a result.
 *
 * It is off until the user turns it on (search.name_index). A worker reads each drive one time and writes one file for each
 * drive below the state folder. After that, the change journal of the drive (plat_journal.h) tells which folders changed, also
 * while Conqueror did not run. Each search reads the journal first, so nothing watches the drives.
 *
 * The index gives folders and no results: the search (fs.c) reads these folders as always. So size, date, tags, hidden
 * items and permissions are those of the disk, and a result cannot be out of date. A drive without a journal, and a query
 * without a name (size:>1gb), give false: the search walks the folders. */
#ifndef CONQUEROR_NAMEINDEX_H
#define CONQUEROR_NAMEINDEX_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

#include "query.h"
#include "plat/plat_sync.h"

/* folder: where the index files go. wake: something changed for nameindex_state (any thread). roots: what to index
 * (tests), or NULL for all drives. Then nameindex_enable starts it. */
void nameindex_start(const wchar_t *folder, const wchar_t *const *roots, int count, void (*wake)(void));
void nameindex_enable(bool on);      /* off: deletes the index files */
void nameindex_rebuild(void);
void nameindex_stop(void);
bool nameindex_available(void);      /* this system has drives that it can index */

typedef struct NameIndexState {
    bool on;
    int  drives, ready;              /* drives that it can index, and those with a complete index */
    wchar_t reading;                 /* the letter of the drive that the worker reads now, or 0 */
    int64_t names;                   /* names in the complete indexes, and those read so far */
} NameIndexState;
NameIndexState nameindex_state(void);

typedef struct NameIndexFolders {
    wchar_t **rel;                   /* paths below the root of the search, "" for the root itself */
    int count;
    int unread;                      /* folders below the root that the user cannot read */
} NameIndexFolders;
/* The folders below root (root too) that hold a name which can match q. skip: folders to leave out, with all below them.
 * Runs on the search worker. False: no complete answer, so walk. Free out with nameindex_folders_free. */
bool nameindex_find(const wchar_t *root, const Query *q, bool hidden, wchar_t *const *skip, int skip_count, PlatAtomic *stop,
                    NameIndexFolders *out);
void nameindex_folders_free(NameIndexFolders *f);

#endif
