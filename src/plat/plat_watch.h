/* plat_watch.h: watch a folder for changes (see plat_base.h).
 *
 * A PlatWatch can be waited for (plat_sync.h): it is ready when a change came. After each change, call
 * plat_watch_next to watch for the next one. Two kinds:
 *   - plat_watch_start only tells that something changed.
 *   - plat_watch_items_start also tells which items changed (Windows: ReadDirectoryChangesW).
 * Windows: a watch does not block a rename or a delete of the folder or of a folder above it. It is ready then, and its result is
 * PLAT_WATCH_OVERFLOW. It becomes ready again after about 100 ms, and it stopped when no folder is at its path for about 300 ms. */
#ifndef CONQUEROR_PLAT_WATCH_H
#define CONQUEROR_PLAT_WATCH_H

#include "plat_base.h"

typedef struct PlatWatch PlatWatch;

/* What to watch. On Windows the values are the FILE_NOTIFY_CHANGE_ values. */
enum {
    PLAT_WATCH_FILE_NAME  = 0x001u,   /* a file was added, removed or renamed */
    PLAT_WATCH_DIR_NAME   = 0x002u,   /* a folder was added, removed or renamed */
    PLAT_WATCH_ATTRIBUTES = 0x004u,
    PLAT_WATCH_SIZE       = 0x008u,
    PLAT_WATCH_WRITE      = 0x010u,   /* the last write time */
    PLAT_WATCH_SECURITY   = 0x100u,
};

/* Watches folder path (a long path in the form path_for_api gives). subtree: also all folders below it. NULL and
 * the last error on failure. */
PlatWatch *plat_watch_start(const PlatChar *path, bool subtree, uint32_t what);
/* The same, and keeps the names of the items that changed in a buffer of buffer_bytes. */
PlatWatch *plat_watch_items_start(const PlatChar *path, bool subtree, uint32_t what, uint32_t buffer_bytes);
/* Watches for the next change. False when the watch stopped working (the folder went away, the drive was
 * removed): close it then. */
bool plat_watch_next(PlatWatch *w);
/* Stops the watch and frees it. */
void plat_watch_close(PlatWatch *w);

/* After a watch of items is ready, and before plat_watch_next: what changed. */
typedef enum PlatWatchResult {
    PLAT_WATCH_FAILED,                /* the read failed: nothing is known */
    PLAT_WATCH_OVERFLOW,              /* too many changes: anything below the folder can have changed */
    PLAT_WATCH_ITEMS,                 /* plat_watch_item gives each item */
} PlatWatchResult;
PlatWatchResult plat_watch_result(PlatWatch *w);
/* After PLAT_WATCH_ITEMS, the items one at a time: the path relative to the folder, not terminated (len
 * characters). Set *pos to 0 first. False after the last item. */
bool plat_watch_item(PlatWatch *w, size_t *pos, const PlatChar **name, int *len);

/* What happened to an item. On Windows the values are the FILE_ACTION_ values. */
typedef enum PlatWatchAction {
    PLAT_WATCH_ADDED       = 1,       /* the item was made, or moved into the folder */
    PLAT_WATCH_REMOVED     = 2,       /* the item was deleted, or moved out of the folder */
    PLAT_WATCH_MODIFIED    = 3,       /* the data, the size, the time or the attributes changed */
    PLAT_WATCH_RENAMED_OLD = 4,       /* a rename: the old name */
    PLAT_WATCH_RENAMED_NEW = 5,       /* a rename: the new name */
} PlatWatchAction;
/* The same as plat_watch_item, and also gives what happened to the item. action can be NULL. */
bool plat_watch_item_ex(PlatWatch *w, size_t *pos, const PlatChar **name, int *len, PlatWatchAction *action);

#endif
