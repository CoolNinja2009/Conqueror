/* plat_file.h: files, attributes, file identity, folder listing and volumes (see plat_base.h).
 *
 * Paths: pass the form the system accepts for long paths (path_for_api in util.h gives "\\?\" on Windows when a
 * path is long). These functions do not change a path. Times are file times (plat_time.h). */
#ifndef CONQUEROR_PLAT_FILE_H
#define CONQUEROR_PLAT_FILE_H

#include "plat_base.h"

/* ---- attributes ------------------------------------------------------------------------------------------------ */

/* File attributes. On Windows they are the FILE_ATTRIBUTE_ values (src/plat/win/base.c checks this). */
#define PLAT_ATTR_READONLY              0x00000001u
#define PLAT_ATTR_HIDDEN                0x00000002u
#define PLAT_ATTR_SYSTEM                0x00000004u
#define PLAT_ATTR_DIRECTORY             0x00000010u
#define PLAT_ATTR_ARCHIVE               0x00000020u
#define PLAT_ATTR_NORMAL                0x00000080u
#define PLAT_ATTR_TEMPORARY             0x00000100u
#define PLAT_ATTR_SPARSE                0x00000200u
#define PLAT_ATTR_REPARSE_POINT         0x00000400u
#define PLAT_ATTR_COMPRESSED            0x00000800u
#define PLAT_ATTR_OFFLINE               0x00001000u
#define PLAT_ATTR_NOT_CONTENT_INDEXED   0x00002000u
#define PLAT_ATTR_ENCRYPTED             0x00004000u
#define PLAT_ATTR_RECALL_ON_OPEN        0x00040000u
#define PLAT_ATTR_PINNED                0x00080000u
#define PLAT_ATTR_UNPINNED              0x00100000u
#define PLAT_ATTR_RECALL_ON_DATA_ACCESS 0x00400000u
#define PLAT_ATTR_INVALID               0xFFFFFFFFu   /* plat_attrs: the path does not exist or cannot be read */

/* Reparse tags (FILE_ATTRIBUTE_REPARSE_POINT items). */
#define PLAT_REPARSE_MOUNT_POINT 0xA0000003u   /* a junction or a mounted volume */
#define PLAT_REPARSE_SYMLINK     0xA000000Cu
#define PLAT_REPARSE_CLOUD_MASK  0x9000001Au   /* (tag & 0xFFFF0FFF) == this: a cloud file (OneDrive) */
bool plat_reparse_is_name_surrogate(uint32_t tag);   /* points to another name (junction, link) */

/* The bytes that a file uses on the disk, at most `size`: less for a sparse or compressed file. `size` on failure. */
uint64_t plat_file_disk_size(const PlatChar *path, uint64_t size);
uint32_t plat_attrs(const PlatChar *path);           /* PLAT_ATTR_INVALID and the last error on failure */
bool     plat_set_attrs(const PlatChar *path, uint32_t attrs);

typedef struct PlatStat {
    uint32_t attrs;
    uint64_t size;
    uint64_t created, accessed, written;
} PlatStat;
/* One item's attributes, size and times, without opening it (it does not follow a link at the end). */
bool plat_stat(const PlatChar *path, PlatStat *out);

/* ---- open files ------------------------------------------------------------------------------------------------ */

typedef struct PlatFile PlatFile;

enum {
    /* access */
    PLAT_OPEN_READ          = 1u << 0,     /* read the data */
    PLAT_OPEN_WRITE         = 1u << 1,     /* write the data */
    PLAT_OPEN_ATTRS         = 1u << 2,     /* read attributes only (FILE_READ_ATTRIBUTES) */
    PLAT_OPEN_LIST          = 1u << 3,     /* list a folder (FILE_LIST_DIRECTORY), with PLAT_OPEN_DIR */
    PLAT_OPEN_DELETE        = 1u << 4,     /* delete or rename through the handle (DELETE) */
    PLAT_OPEN_SYNC          = 1u << 5,     /* can be waited for (SYNCHRONIZE) */
    /* what other openers may do; with none of these, the open is exclusive */
    PLAT_SHARE_READ         = 1u << 8,
    PLAT_SHARE_WRITE        = 1u << 9,
    PLAT_SHARE_DELETE       = 1u << 10,
    PLAT_SHARE_ALL          = PLAT_SHARE_READ | PLAT_SHARE_WRITE | PLAT_SHARE_DELETE,
    /* create; with none of these the item must exist */
    PLAT_CREATE_NEW         = 1u << 12,    /* fail if it exists */
    PLAT_CREATE_ALWAYS      = 1u << 13,    /* make it, or empty the existing file */
    PLAT_OPEN_ALWAYS        = 1u << 14,    /* open it, or make it */
    /* options */
    PLAT_OPEN_DIR           = 1u << 16,    /* the path can be a folder (FILE_FLAG_BACKUP_SEMANTICS) */
    PLAT_OPEN_NO_FOLLOW     = 1u << 17,    /* open a link or junction itself (FILE_FLAG_OPEN_REPARSE_POINT) */
    PLAT_OPEN_SEQUENTIAL    = 1u << 18,
    PLAT_OPEN_WRITE_THROUGH = 1u << 19,
    PLAT_OPEN_DELETE_ON_CLOSE = 1u << 20,
    PLAT_OPEN_ASYNC         = 1u << 21,    /* overlapped I/O, for the subsystems that do it */
    PLAT_OPEN_INHERIT       = 1u << 22,    /* a child process can get the handle */
    PLAT_OPEN_ANONYMOUS     = 1u << 23,    /* a pipe client that does not let the server act as this user */
    /* attributes of a new file */
    PLAT_NEW_HIDDEN         = 1u << 26,
    PLAT_NEW_TEMPORARY      = 1u << 27,
};
/* NULL and the last error on failure. */
PlatFile *plat_file_open(const PlatChar *path, uint32_t flags);
void      plat_file_close(PlatFile *f);
/* got/put may be NULL. A read at the end returns true with got 0. */
bool      plat_file_read(PlatFile *f, void *buf, uint32_t n, uint32_t *got);
bool      plat_file_write(PlatFile *f, const void *buf, uint32_t n, uint32_t *put);
/* Reads or writes all n bytes (loops on short counts). */
bool      plat_file_read_all(PlatFile *f, void *buf, size_t n);
bool      plat_file_write_all(PlatFile *f, const void *buf, size_t n);
/* Reads at an offset. Several threads can do this with one file. At the end it returns true with got 0. The position of
 * the other calls can change. */
bool      plat_file_read_at(PlatFile *f, uint64_t offset, void *buf, uint32_t n, uint32_t *got);
bool      plat_file_size(PlatFile *f, uint64_t *size);
typedef enum PlatSeek { PLAT_SEEK_SET, PLAT_SEEK_CUR, PLAT_SEEK_END } PlatSeek;
bool      plat_file_seek(PlatFile *f, int64_t offset, PlatSeek from, uint64_t *pos);
bool      plat_file_flush(PlatFile *f);
bool      plat_file_truncate(PlatFile *f);       /* the end of the file is the current position */
/* Times to set; 0 keeps a time. */
bool      plat_file_set_times(PlatFile *f, uint64_t created, uint64_t accessed, uint64_t written);
/* Ends a read or write that another thread waits on for this file (Windows: CancelIoEx). */
void      plat_file_cancel_io(PlatFile *f);
/* The attributes of the open file (opened with PLAT_OPEN_WRITE), as plat_set_attrs sets them. */
bool      plat_file_set_attrs(PlatFile *f, uint32_t attrs);
/* Renames the open item (opened with PLAT_OPEN_DELETE). replace: replace an existing item. */
bool      plat_file_rename(PlatFile *f, const PlatChar *new_path, bool replace);
/* Marks the open item to go when it closes (opened with PLAT_OPEN_DELETE). */
bool      plat_file_delete_on_close(PlatFile *f, bool del);
/* The path of the open item as the disk names it (GetFinalPathNameByHandleW, FILE_NAME_NORMALIZED: "\\?\C:\x"). */
bool      plat_file_final_path(PlatFile *f, PlatChar *out, int cap);
/* The same with the names as they were opened (FILE_NAME_OPENED): links are followed, but a short or differently cased name stays.
 * Much faster, because the system does not look up each folder. Compare it only with another path from this function. */
bool      plat_file_opened_path(PlatFile *f, PlatChar *out, int cap);

/* The identity of an item: two paths with the same volume and id are the same item (hard links, other spellings). */
typedef struct PlatFileInfo {
    uint64_t volume;                  /* volume serial number */
    uint8_t  id[16];                  /* the file id (128 bits; NTFS uses the first 8) */
    uint32_t links;                   /* hard link count */
    uint32_t attrs;
    uint32_t reparse_tag;             /* 0 unless attrs has PLAT_ATTR_REPARSE_POINT and the open used NO_FOLLOW */
    uint64_t size;
    uint64_t created, accessed, written;
} PlatFileInfo;
bool plat_file_info(PlatFile *f, PlatFileInfo *out);
/* Opens path with attribute access (folders too, links not followed when no_follow) and reads its info. */
bool plat_path_info(const PlatChar *path, bool no_follow, PlatFileInfo *out);
bool plat_same_file(const PlatFileInfo *a, const PlatFileInfo *b);
/* The present path of the file with this 128-bit id (PlatFileInfo.id) on the volume that holds on_volume (a folder
 * or a volume root). Windows: OpenFileById with ExtendedFileIdType and attribute access only, then
 * GetFinalPathNameByHandleW ("\\?\C:\x"). False when there is no such file, the file is about to be deleted, or
 * the volume cannot open files by id (FAT). */
bool plat_path_from_id(const PlatChar *on_volume, const uint8_t id[16], PlatChar *out, int cap);
/* The Mark of the Web of a file: the ZoneId in the stream path:Zone.Identifier (3 is the Internet). It reads 4 KB
 * of the stream at most. -1 when the file has no such stream (or it cannot be opened). A stream with no ZoneId
 * line gives 3, because something marked the file. */
int  plat_zone_id(const PlatChar *path);

/* ---- items by path --------------------------------------------------------------------------------------------- */

bool plat_delete_file(const PlatChar *path);
/* Only this user can read the file (mode 0600). Windows: the folders of the user do this already. */
bool plat_make_private(const PlatChar *path);
bool plat_make_dir(const PlatChar *path);
bool plat_remove_dir(const PlatChar *path);        /* an empty folder */
enum { PLAT_MOVE_REPLACE = 1, PLAT_MOVE_COPY_ALLOWED = 2, PLAT_MOVE_WRITE_THROUGH = 4 };
bool plat_move(const PlatChar *from, const PlatChar *to, uint32_t flags);
/* Replaces the file target with the file replacement, and makes no backup. The target keeps its identity data: the
 * ACL, the attributes, the creation time and the alternate data streams (the Mark of the Web). Windows: the
 * replacement gets these data, then one rename with POSIX semantics replaces the target, so that a crash leaves
 * the old file or the new file at the path, never no file. When that rename fails, ReplaceFileW does the work. The
 * replacement no longer exists after success. Returns PLAT_ERR_SUCCESS or the error. On failure the target does
 * not change. PLAT_ERR_INVALID_FUNCTION or PLAT_ERR_NOT_SUPPORTED: the volume cannot do this. */
PlatErr plat_replace_file(const PlatChar *target, const PlatChar *replacement);
/* Makes a folder and the missing folders above it (SHCreateDirectoryExW, and for a long path CreateDirectoryW). Returns PLAT_ERR_SUCCESS, or the error
 * (PLAT_ERR_ALREADY_EXISTS when it is there). */
PlatErr plat_make_dirs(const PlatChar *path);
/* Deletes a folder and all its items without a dialog and without the Recycle Bin. A link or a junction goes, and
 * what it points to stays. An item that is open in another program stays. */
void plat_delete_tree_quiet(const PlatChar *path);
/* The full path (no disk access). Returns the length, 0 on failure. */
int  plat_full_path(const PlatChar *path, PlatChar *out, int cap);
/* The current folder of the process. */
int  plat_current_dir(PlatChar *out, int cap);

/* ---- folder listing -------------------------------------------------------------------------------------------- */

typedef struct PlatDir PlatDir;
typedef struct PlatDirEntry {
    const PlatChar *name;             /* valid until the next plat_dir_next */
    const PlatChar *short_name;       /* the 8.3 name, "" when none or not asked for */
    uint32_t attrs;
    uint32_t reparse_tag;             /* when attrs has PLAT_ATTR_REPARSE_POINT */
    uint64_t size;
    uint64_t created, accessed, written;
} PlatDirEntry;
enum {
    PLAT_DIR_LARGE_FETCH = 1,         /* larger reads from the disk (big folders, a local disk) */
    PLAT_DIR_SHORT_NAMES = 2,         /* fill short_name */
    PLAT_DIR_PATTERN     = 4,         /* path is a pattern ("C:\x\*.txt", or one exact name) instead of a folder */
};
/* Lists folder `path` (every item, "." and ".." included). NULL and the last error when it cannot (an empty
 * folder still opens). */
PlatDir *plat_dir_open(const PlatChar *path, uint32_t flags);
/* The next item. false at the end (last error PLAT_ERR_NO_MORE_FILES) or on an error. */
bool     plat_dir_next(PlatDir *d, PlatDirEntry *out);
void     plat_dir_close(PlatDir *d);

/* ---- volumes --------------------------------------------------------------------------------------------------- */

typedef enum PlatDriveType {
    PLAT_DRIVE_UNKNOWN, PLAT_DRIVE_NONE, PLAT_DRIVE_REMOVABLE, PLAT_DRIVE_FIXED, PLAT_DRIVE_REMOTE,
    PLAT_DRIVE_CDROM, PLAT_DRIVE_RAMDISK
} PlatDriveType;
PlatDriveType plat_drive_type(const PlatChar *root);   /* root: "C:\" */
/* Free space for this user, total size and total free space. Any pointer may be NULL. */
bool     plat_disk_space(const PlatChar *path, uint64_t *avail, uint64_t *total, uint64_t *free_bytes);
uint32_t plat_drive_mask(void);                       /* bit 0: A:, bit 2: C:, ... */
/* The root of the volume that holds path ("C:\", "\\server\share\", a mounted folder). */
bool     plat_volume_root(const PlatChar *path, PlatChar *out, int cap);
/* The root of the drive that holds path, with no access to the disk. Windows: "C:\\" from the letter in the path, and
 * false for a network share or a mounted folder. Linux: the folder where the volume is mounted, from the mount table. */
bool     plat_drive_root(const PlatChar *path, PlatChar *out, int cap);
/* The roots of all drives that the user can open, with cap characters for each root in out. Returns how many (max at
 * most). Windows: "C:\\" and the others. Linux: "/" and the mounted disks, not the system's own mounts. */
int      plat_drive_roots(PlatChar *out, int cap, int max);
/* While on, the system shows no dialog for a missing disk (Windows: SEM_FAILCRITICALERRORS). Returns the earlier
 * mode, to give back to plat_quiet_errors_end. */
uint32_t plat_quiet_errors_begin(void);
void     plat_quiet_errors_end(uint32_t earlier);
/* For a helper process: no dialog for a missing disk or a crash, for the life of the process. */
void     plat_quiet_all_errors(void);

#endif
