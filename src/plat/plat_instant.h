/* plat_instant.h: files that are in a folder before their bytes are there (see plat_base.h).
 *
 * The engine (src/instant.c) knows the items, their sources and the order of the work. This layer makes the system show
 * the items of one folder (a "root") at once, asks the engine for bytes when a program reads them, and makes ordinary
 * files of them at the end. It never changes a source.
 *
 * - Windows (win/instant.c): placeholders of the Cloud Files API on NTFS. No administrator rights and no own driver.
 * - Linux (linux/instant.c): a FUSE file system over the folder. The files that are complete are real files below it.
 * - A system without a backend: plat_instant_can says PLAT_ERR_NOT_SUPPORTED, and the caller makes an ordinary copy.
 *
 * Two rules keep the files of the user safe on each system. A file that is not complete never looks like a complete
 * file after a crash. And plat_instant_settle ends only when a walk of the folder finds no item without its bytes. */
#ifndef CONQUEROR_PLAT_INSTANT_H
#define CONQUEROR_PLAT_INSTANT_H

#include "plat_base.h"
#include "plat_sync.h"

#ifndef PLAT_SEPW                      /* PLAT_SEP as text. The Linux branch has it in plat_base.h */
#define PLAT_SEPW L"\\"
#endif

/* One item of a root. The strings stay valid until plat_instant_close. */
typedef struct PlatInstantItem {
    const PlatChar *rel;      /* the path below the root, with PLAT_SEP between the parts */
    uint32_t attrs;           /* PLAT_ATTR_: DIRECTORY, READONLY, HIDDEN, SYSTEM and ARCHIVE count */
    uint64_t size, created, written;
    bool done;                /* complete before (a job that continues): do not make it again */
} PlatInstantItem;

/* What the layer asks of the engine. The calls come from many threads. */
typedef struct PlatInstantHost {
    void *user;
    /* Bytes [offset, offset + n) of an item into buf. urgent: a program waits for them. Returns PLAT_ERR_SUCCESS only
     * when all n bytes are in buf. It can wait: an ordinary read lets urgent reads go first. */
    PlatErr (*read)(void *user, uint32_t item, uint64_t offset, void *buf, uint32_t n, bool urgent);
    /* The source file of an item, for the data that is not in its bytes: named streams (Windows), the mode and the
     * extended attributes (Linux). False when the source is not a file of the system. */
    bool (*from)(void *user, uint32_t item, PlatChar *out, int cap);
    /* A program renamed or moved an item that has no bytes yet, inside its root. Only Linux calls it. */
    void (*moved)(void *user, uint32_t item, const PlatChar *rel);
    /* The user deleted an item before it was complete. */
    void (*removed)(void *user, uint32_t item);
} PlatInstantHost;

/* Whether a root can be here: the file system, the volume and other owners of the folder. dir exists. new_root: the root
 * will be a new folder in dir, else dir itself is the root. PLAT_ERR_SUCCESS or the reason. It changes nothing. */
PlatErr plat_instant_can(const PlatChar *dir, bool new_root);

/* True: a root that is not a new folder holds only loose files, and each folder beside them gets a root of its own. */
bool plat_instant_files_only(void);

/* A helper that ended without plat_instant_close can leave the folder in a state that no program can read. This makes it an
 * ordinary folder again, so that the engine can look at it before plat_instant_open. */
void plat_instant_recover(const PlatChar *root, uint64_t id);

typedef struct PlatInstant PlatInstant;

typedef enum PlatInstantStart {
    PLAT_INSTANT_NEW,        /* makes all items */
    PLAT_INSTANT_PARTIAL,    /* a crash stopped NEW: some of the items are there */
    PLAT_INSTANT_READY,      /* a job that continues: makes no items, so that an item that the user deleted stays away */
} PlatInstantStart;

/* Takes the folder root (it must exist) and shows the items that are not done. id names the root in the system and
 * must be the same when a job continues. new_root: the root is a new folder of the job. NULL and the last error on failure. After a failure of NEW no item without its
 * bytes is left. The items stay valid until plat_instant_close. */
PlatInstant *plat_instant_open(const PlatChar *root, uint64_t id, const PlatInstantItem *items, uint32_t count,
                               PlatInstantStart start, bool new_root, const PlatInstantHost *host);

/* Gets all bytes of one item and makes it an ordinary file. PLAT_ERR_FILE_NOT_FOUND: the user removed or moved it
 * (plat_instant_left finds a moved one). An error of host->read comes back as it is. */
PlatErr plat_instant_fill(PlatInstant *p, uint32_t item);

/* Looks through the folder for items that are still without all their bytes, also at another place in the root. Up to cap
 * of their numbers go into out, and fill, drop and renew then find them. Returns how many there are, or -1 when a part of
 * the folder could not be read. */
int plat_instant_left(PlatInstant *p, uint32_t *out, int cap);

/* Removes one item that can never be complete (its source is gone). It leaves an item that a program changed. */
void plat_instant_drop(PlatInstant *p, uint32_t item);

/* Ends an item that a program changed and that can never be complete: the bytes that are not there become zeros, and the
 * file is an ordinary one with the data of the program. It does nothing for an item that no program changed. */
void plat_instant_keep(PlatInstant *p, uint32_t item);

/* The source of an item changed before the item was complete: shows it again with its new size and times and no bytes.
 * PLAT_ERR_SHARING_VIOLATION when a program has it open. PLAT_ERR_LOCK_VIOLATION when a program changed it: the item stays
 * as it is, because the data of the program would go away. The host changes its data in the same call order: first the
 * host, then this function. */
PlatErr plat_instant_renew(PlatInstant *p, uint32_t item, const PlatInstantItem *now);

/* Gives the folder back to the user as ordinary files. PLAT_ERR_BUSY: items without their bytes are left, or a part of
 * the folder could not be read; nothing changed then. */
PlatErr plat_instant_settle(PlatInstant *p);

/* Frees p. The items that are not complete stay as they are, for a job that continues. */
void plat_instant_close(PlatInstant *p);

/* Whether the item at a path still waits for its bytes. It reads no bytes. */
bool plat_instant_waits(const PlatChar *path);

/* Waits until all files of an item (a file, or a folder with all that is in it) have their bytes, or until *cancel is set. It reads
 * them to their end, so that they come first. For a copy by the system: CopyFile of Windows can fail with error 379 at a file that
 * is there in part. Files of other cloud programs stay as they are. An item that cannot be read is no error here: the copy tells. */
void plat_instant_finish(const PlatChar *path, PlatAtomic *cancel);

/* Whether a folder is in a root that a helper serves now, where the attributes of the items do not tell it (Linux). A helper
 * must not read its sources from there: it could wait for itself. */
bool plat_instant_covers(const PlatChar *dir);

/* Whether an item of size 0 is not a file: a named pipe, a socket or a device (Linux). */
bool plat_instant_no_file(const PlatChar *path);

/* A program still has a file open through a root that is settled and closed (Linux). The process must live until this is
 * false, else that program gets an error. */
bool plat_instant_in_use(void);

/* Sets quit when the system asks this process to end (Linux: SIGTERM at the end of the session). */
void plat_instant_watch_end(PlatAtomic *quit);

/* Starts this program with these arguments each time the user signs in (on), or no longer. The helper sets it while a copy
 * is not complete. label: the name that the system shows for it. */
bool plat_instant_at_sign_in(const PlatChar *label, const PlatChar *exe, const PlatChar *args, bool on);

/* Only one helper works on a state folder. NULL when another one has the lock. The lock goes with the process. */
void *plat_instant_lock(const PlatChar *lock_file);
void  plat_instant_unlock(void *lock);

#endif
