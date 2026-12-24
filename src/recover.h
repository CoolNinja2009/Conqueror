/* recover.h: the Recycle Bin list, the previous versions of an item and the cloud state of an item
 * (docs/plans/m14-locked-files.md). No window: the UI calls these on a worker thread. */
#ifndef CONQUEROR_RECOVER_H
#define CONQUEROR_RECOVER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

/* ---- the Recycle Bin ------------------------------------------------------------------------------------------- */

typedef struct RbItem {
    wchar_t *recycled;        /* the item in the Recycle Bin: "<drive>\$Recycle.Bin\<SID>\$R..." */
    wchar_t *original;        /* where it was before the delete */
    uint64_t size;            /* bytes, from the record (a folder: all its items) */
    uint64_t deleted;         /* the time of the delete (FILETIME, UTC) */
    bool dir;
} RbItem;

typedef struct RbList { RbItem *items; int count; } RbList;

/* Reads a "$I" record: version 1 (a path of 260 characters) or version 2 (the length of the path, then the
 * path). False when the bytes are not a record. */
bool rb_parse_info(const void *data, size_t n, wchar_t *original, int cap, uint64_t *size, uint64_t *deleted);
/* Writes a version 2 record for a test. Returns the length (0: cap is too small). */
size_t rb_make_info(void *out, size_t cap, const wchar_t *original, uint64_t size, uint64_t deleted);

/* The items in the Recycle Bin folders bins (each "<drive>\$Recycle.Bin\<SID>"), the newest delete first. under:
 * NULL, or only the items that came from this folder or from a folder in it. A record with no "$R" item is not
 * listed. Returns the count, or -1 when there is no memory. */
int  rb_list_bins(const wchar_t *const *bins, int nbins, const wchar_t *under, RbList *out);
/* The same for the Recycle Bin folders of this user (plat_recycle_bins). */
int  rb_list(const wchar_t *under, RbList *out);
void rb_free(RbList *l);

/* True when path is the folder or an item in it (the case is ignored). */
bool rb_under(const wchar_t *path, const wchar_t *folder);

/* ---- previous versions --------------------------------------------------------------------------------------- */

typedef enum VerSource { VER_SNAPSHOT = 0, VER_FILE_HISTORY } VerSource;

typedef struct VerItem {
    wchar_t *path;            /* the version, a path that can be read */
    uint64_t time;            /* its last write time (FILETIME, UTC) */
    uint64_t size;
    uint64_t taken;           /* File History: the time of the copy, from its name; a snapshot: 0 */
    bool dir;
    VerSource source;
} VerItem;

typedef struct VerList { VerItem *items; int count; } VerList;

/* Reads the name of a File History copy, "report (2026_12_18 10_00_00 UTC).docx": the name of the item
 * ("report.docx") and the time of the copy (FILETIME, UTC). False for other names. */
bool ver_fh_name(const wchar_t *name, wchar_t *item, int cap, uint64_t *when);

/* The versions of path (a file or a folder) in the snapshot roots (each the root of a copy of the volume, with a
 * separator at the end) and in the File History data folder fh_data ("<target>\Data", NULL: none). volume: the
 * root of the volume of path ("C:\"). A version with the same time and size as the item now, or as a newer
 * version, is left out. The newest first. Returns the count, or -1 when there is no memory. */
int  ver_list_roots(const wchar_t *path, const wchar_t *volume, const wchar_t *const *roots, int nroots,
                    const wchar_t *fh_data, VerList *out);
/* The same with the snapshots of the system (plat_snapshot_roots), the File History of this user, and each
 * subfolder of the folder in CONQUEROR_TEST_SNAPSHOTS (for tests and recordings, only with CONQUEROR_DEV_TOOLS). */
int  ver_list(const wchar_t *path, VerList *out);
void ver_free(VerList *l);

/* The File History data folder ("<target>\Data") from the text of a File History configuration file
 * (Config1.xml): the <TargetUrl> value, then "\Data". user and pc: the names to try below the target (NULL:
 * none). The first folder that exists. False when there is none. */
bool ver_fh_data(const char *xml, const wchar_t *user, const wchar_t *pc, wchar_t *out, int cap);

/* ---- cloud files --------------------------------------------------------------------------------------------- */

typedef enum CloudState {
    CLOUD_NONE = 0,           /* not a cloud file */
    CLOUD_ONLINE,             /* online only: it downloads when it opens */
    CLOUD_LOCAL,              /* on this PC */
    CLOUD_PINNED,             /* always keep on this device */
    CLOUD_FREEING,            /* "Free up space" was asked; the local copy is not removed yet */
    CLOUD_WAITING             /* in the cloud folder, but not synced yet */
} CloudState;

/* The state from the attributes (PLAT_ATTR_*). in_root: the item is in a cloud folder (plat_cloud_root). */
CloudState cloud_state(uint32_t attrs, bool in_root);
const char *cloud_state_name(CloudState s);   /* "Online only", ... ("" for CLOUD_NONE) */

#endif
