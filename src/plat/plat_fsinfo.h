/* plat_fsinfo.h: file identity by handle and fast folder reads with file ids (see plat_base.h).
 *
 * plat_file_info (plat_file.h) gives one identity for an item. Some callers keep identities that they stored
 * earlier, in the older 64-bit form or in the 128-bit form, so these functions give each form as the system
 * gives it. */
#ifndef CONQUEROR_PLAT_FSINFO_H
#define CONQUEROR_PLAT_FSINFO_H

#include "plat_file.h"

/* The 64-bit identity of an open item and its basic data (Windows: GetFileInformationByHandle). */
typedef struct PlatFileIndex {
    uint32_t volume;                  /* the 32-bit volume serial number */
    uint64_t index;                   /* the 64-bit file index */
    uint32_t attrs;
    uint64_t size;
    uint64_t written;                 /* file time */
} PlatFileIndex;
bool plat_file_index(PlatFile *f, PlatFileIndex *out);

/* True when the index of an item stays with that item on the volume of f (NTFS, ReFS, the usual Linux file systems).
 * FAT and exFAT make it from the place of the entry, so a new file can get the index of a deleted or moved one. */
bool plat_file_ids_stable(PlatFile *f);

/* The 128-bit identity of an open item (Windows: FileIdInfo). False when the file system does not give it. */
bool plat_file_id128(PlatFile *f, uint64_t *volume, uint8_t id[16]);

/* The attributes and the reparse tag of an open item (Windows: FileAttributeTagInfo). Open it with
 * PLAT_OPEN_NO_FOLLOW to get the tag of a link itself. */
bool plat_file_attr_tag(PlatFile *f, uint32_t *attrs, uint32_t *tag);

/* ---- fast folder reads ----------------------------------------------------------------------------------------- */

/* One item of a folder read with plat_dir_read_ids. name is not terminated: use name_len. */
typedef struct PlatDirIdEntry {
    const PlatChar *name;
    int name_len;
    uint32_t attrs;
    uint64_t size;
    uint64_t written;                 /* file time */
    uint64_t id;                      /* the 64-bit file id */
    uint32_t reparse_tag;             /* when attrs has PLAT_ATTR_REPARSE_POINT */
} PlatDirIdEntry;

/* Reads the next items of folder dir (opened with PLAT_OPEN_LIST and PLAT_OPEN_DIR) into buf. restart: start at
 * the first item. False at the end (last error PLAT_ERR_NO_MORE_FILES) or on an error. A file system that cannot
 * do this read fails with PLAT_ERR_INVALID_PARAMETER, PLAT_ERR_NOT_SUPPORTED, PLAT_ERR_INVALID_FUNCTION or
 * PLAT_ERR_INVALID_LEVEL: use plat_dir_open then. buf keeps what the next read of this folder needs in its first bytes, so give a
 * copy of them (PLAT_DIR_HEAD) to another buffer. (Windows: FileIdExtdDirectoryInfo, or FileIdBothDirectoryInfo.) */
#define PLAT_DIR_HEAD 16
bool plat_dir_read_ids(PlatFile *dir, void *buf, uint32_t size, bool restart);
/* The items in buf after a read, one at a time. Set *pos to 0 after each read. False after the last item. */
bool plat_dir_next_id(const void *buf, size_t *pos, PlatDirIdEntry *out);

/* All bytes that the drive with this root (plat_drive_root) read and wrote since the PC started. False when the system
 * does not count them (a network drive). A sleeping disk can block the call, so do not use it on the UI thread. */
bool plat_drive_bytes(const PlatChar *root, uint64_t *read, uint64_t *written);

#endif
