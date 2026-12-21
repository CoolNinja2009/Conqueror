/* arcview.h: archives as folders. A path such as C:\a\b.zip\docs is the folder "docs" in the archive b.zip. Each
 * archive is listed once, by an ArcJob (arc.h), and the list stays in memory while a tab shows it. The tab reads
 * a folder of the list as an ordinary listing (fs_items). All calls are on the UI thread. */
#ifndef SPLORER_ARCVIEW_H
#define SPLORER_ARCVIEW_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

#include "arc.h"
#include "fs.h"

typedef enum AvState { AV_LISTING = 0, AV_READY, AV_LOCKED, AV_FAILED } AvState;

/* What can be done to an archive of this format. */
typedef enum AvFormat { AV_ZIP = 1, AV_7Z, AV_TGZ, AV_TAR, AV_RAR, AV_OTHER } AvFormat;

typedef struct AvEntry {
    wchar_t *path;                 /* checked, with backslashes: "docs\a.txt" */
    wchar_t *comment;              /* entry comment, or NULL */
    wchar_t *link_target;          /* link target if link, or NULL */
    wchar_t method[32];            /* compression method ("Deflate", "LZMA2:24", ...) */
    uint64_t id;                   /* the id of its row (from the path, so it stays the same after a change) */
    uint32_t index;                /* in the archive */
    uint32_t crc;
    bool is_dir, encrypted, has_crc, link, has_block;
    uint64_t size, pack_size, mtime, ctime, atime, block;
} AvEntry;

typedef struct AvUnsafe {
    wchar_t *path;                 /* raw unsafe path inside the archive */
    int check;                     /* ArcPath refusal code */
} AvUnsafe;

typedef struct AvStats {
    int files, dirs, encrypted;
    uint64_t total_size, pack_size;
} AvStats;

typedef struct ArcView {
    wchar_t *archive;              /* full path */
    AvFormat format;
    uint64_t size, mtime;          /* the file as it was listed */
    AvState state;
    ArcStatus status;              /* how the last list ended */
    uint32_t error;                /* AV_LOCKED and AV_FAILED: the Windows error the folder shows */
    ArcJob *job;                   /* the list job (the first list, or a new one after the file changed) */
    bool asking, wrong;            /* the job waits for a password; the last one was wrong */
    int vault_idx;                 /* next index in arc_vault to try before asking */
    bool names_hidden;             /* the list needed a password: the names are encrypted */
    bool any_encrypted;            /* some entries have encrypted data */
    int unsafe;                    /* entries not shown: arc_path_check refused their names */
    AvUnsafe *unsafe_list;         /* details of refused entries (up to 64 kept) */
    int unsafe_cap;
    ArcInfo info;                  /* archive-level metadata */
    bool has_info;
    wchar_t *password;             /* the password that opened it (memory only; cleared when the view goes) */
    wchar_t *trying;               /* the password given to the running list */
    AvEntry *ents;
    int count, cap;
    uint64_t gen;                  /* changes when the list or the state changes */
    uint64_t checked_at, used_at;  /* ms */
} ArcView;

/* An archive, by its name only: .zip, .7z, .rar, .tar, .tgz, .tar.gz, .tar.bz2, .tar.xz, .zip.001, .7z.001. */
bool arcview_is_archive_name(const wchar_t *name);
/* Whether path is the archive file itself or a folder in one: the archive's full path into archive and the part
 * after it into inner ("" for the root, "docs\a" for a folder). Touches the disk for archive names only. */
bool arcview_split(const wchar_t *path, wchar_t *archive, int archive_cap, wchar_t *inner, int inner_cap);

void arcview_init(void (*wake)(void));            /* before the first view: runs on a job's thread after a change */
ArcView *arcview_find(const wchar_t *archive, bool open);   /* open: starts the list when it isn't known */
FsListing *arcview_listing(const wchar_t *path, const FsOptions *o);   /* path in an archive (arcview_split) */
/* The view of an archive path, used now (each frame while a tab shows it): its gen, 0 if none. */
uint64_t arcview_touch(const wchar_t *path);
void arcview_retry(ArcView *v);                    /* lists it again (after a canceled password) */
void arcview_reload(ArcView *v);                   /* after a change made here: list it again, keep the password */
void arcview_answer(ArcView *v, const wchar_t *password);   /* NULL: cancel */
ArcView *arcview_asking(void);                     /* a list that waits for a password, or NULL */
void arcview_update(void);                         /* each frame */
void arcview_quit(void);

/* The archive indices for rows of a folder: files by id, folders with everything below them. ids and dirs are
 * the selected rows; folder names are UTF-8 (FsEntry names). Returns the count; *out is malloc'ed. */
int arcview_indices(ArcView *v, const wchar_t *inner, const uint64_t *file_ids, int nfiles, const char *const *dir_names,
                    int ndirs, uint32_t **out);
/* The id of the row for the folder path in the archive ("docs\a"), as fs_items made it. */
uint64_t arcview_dir_id(const wchar_t *path);
/* Summary stats for the archive (or one subfolder when inner is non-empty). */
void arcview_stats(const ArcView *v, const wchar_t *inner, AvStats *out);
/* True when extracting directly would create multiple top-level entries (smart extract creates a subfolder). */
bool arcview_smart_needs_dir(const ArcView *v);
/* Looks up the AvEntry for a row id in the current archive view (or NULL). */
const AvEntry *arcview_entry_by_id(const ArcView *v, uint64_t id);

#endif
