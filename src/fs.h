/* fs.h: folder listings, loaded and sorted on a worker thread.
 *
 * fs_open starts reading a folder at once and returns; the UI takes a
 * snapshot each frame (fs_snap) and reads entries through it. Entries never
 * move once published, so the UI reads them without locks while the worker
 * appends more. Small folders publish once, sorted; big ones publish batches
 * as they arrive and are sorted when complete. Re-sorting runs on the same
 * worker and publishes a new order. */
#ifndef SPLORER_FS_H
#define SPLORER_FS_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

#define FS_ATTR_READONLY  0x0001u
#define FS_ATTR_HIDDEN    0x0002u
#define FS_ATTR_SYSTEM    0x0004u
#define FS_ATTR_DIR       0x0010u
#define FS_ATTR_REPARSE   0x0400u
#define FS_ATTR_OFFLINE   0x1000u   /* cloud placeholders and offline files */
#define FS_ATTR_RECALL    0x400000u /* FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS */

typedef struct FsEntry {
    const char *name;       /* UTF-8, NUL-terminated */
    const uint8_t *key;     /* locale sort key (digits as numbers), NUL-terminated */
    uint64_t size;          /* bytes; 0 for folders */
    uint64_t mtime;         /* FILETIME (UTC) */
    uint64_t id;            /* the row in its list: the file ID, or a name hash where there is none */
    uint64_t file;          /* the file on its volume, for saved data. As id, but the names of one file (hard links) in a folder have
                             * the same file and each its own id */
    uint32_t attrs;
    uint16_t name_len;      /* bytes */
    uint16_t ext;           /* offset of the extension (after the dot) in name; name_len if none */
    const char *dir;        /* searches: the parent folder below the search root ("" for the root
                             * itself, "src\ui"); NULL in a folder listing */
    const char *snippet;    /* content searches: the first matching line, trimmed (UTF-8); NULL otherwise */
    uint32_t line;          /* its line number, 0 for a document */
    const char *place;      /* documents: "Page 3", "Slide 2", a sheet; "" when the format has none. NULL for a text file */
    uint16_t hit, hit_len;  /* the match within snippet, in bytes */
    uint16_t hits;          /* matching lines in the file, at most FS_CONTENT_HITS */
    uint8_t rank;           /* searches: how well the name matches (QUERY_RANK_*, lower is better) */
} FsEntry;

static inline bool fs_is_dir(const FsEntry *e) { return (e->attrs & FS_ATTR_DIR) != 0; }

typedef enum FsStatus {
    FS_LOADING = 0,
    FS_READY,               /* complete (possibly empty) */
    FS_NOT_FOUND,           /* the folder doesn't exist (any more) */
    FS_DENIED,
    FS_NOT_READY,           /* a drive with no disc or card, a disconnected share */
    FS_FAILED               /* anything else: see the error code */
} FsStatus;

typedef enum FsSort { FS_SORT_NAME = 0, FS_SORT_DATE, FS_SORT_TYPE, FS_SORT_SIZE, FS_SORT_RELEVANCE, FS_SORT_FOLDER,
               FS_SORT_RATING, FS_SORT_DIMS, FS_SORT_TAKEN   /* by name here: tabs.c puts them in order (photo.h) */
} FsSort;

typedef struct FsOptions {
    bool hidden;            /* include hidden and system items */
    FsSort sort;
    bool desc;
    bool local_index;       /* for configured global roots, try the per-user index */
    bool name_index;        /* name searches: read only the folders that the index of the drive gives (nameindex.h) */
    bool goz;               /* several roots: ask goz for each one, and walk only the roots that it can't answer */
    bool include_cloud;     /* content searches: read online-only files too, which downloads them */
    bool documents;         /* content searches: find the text of PDF, Office and OpenDocument files (docsearch.h) */
    bool document_cache;    /* ... and keep that text for the next search (doccache.h) */
    void (*wake)(void);     /* called (on the worker) when there's something new to show */
} FsOptions;

typedef struct FsListing FsListing;

/* What the UI reads this frame: entries 0..count-1 through fs_at. */
typedef struct FsSnap {
    int count;
    FsStatus status;
    uint32_t error;         /* Win32 error for the failure states */
    bool sorted;            /* count entries are in the requested order */
    uint64_t version;       /* changes whenever count, order or status change */
    const int32_t *order;   /* internal */
} FsSnap;

FsListing     *fs_open(const wchar_t *dir, const FsOptions *options);
void           fs_release(FsListing *l);           /* cancels if still loading */
FsSnap         fs_snap(FsListing *l);
const FsEntry *fs_at(FsListing *l, const FsSnap *s, int i);
void           fs_sort(FsListing *l, FsSort sort, bool desc);
uint32_t       fs_volume(FsListing *l);            /* volume serial number (0 until known) */
bool           fs_ids_stable(FsListing *l);        /* the file IDs of the volume stay with their items (not FAT, exFAT) */
/* Milliseconds from fs_open to the first published entries and to completion (-1 until then). */
void           fs_timing(FsListing *l, double *first_ms, double *done_ms);

/* A listing of given items, such as the items of a folder in an archive. The names are copied; the listing is
 * sorted and re-sorted on its own thread, like a folder. error != 0: a failed listing with that Windows error.
 * n < 0: a listing that stays FS_LOADING (until the caller replaces it). id 0: made from the name. */
typedef struct FsItem {
    const wchar_t *name;
    int len;
    uint32_t attrs;
    uint64_t size, mtime, id;
} FsItem;
FsListing *fs_items(const wchar_t *dir, const FsItem *items, int n, uint32_t error, const FsOptions *options);

/* Searches: everything below root (root itself excluded) that matches q, as a listing. It walks the
 * tree breadth first on its own worker, so shallow matches arrive first, and skips folders it can't
 * read, reparse points (junctions, links) and, unless options->hidden, hidden items. Takes ownership
 * of q. Release it like a listing; that cancels the walk. */
struct Query;
FsListing *fs_search(const wchar_t *root, struct Query *q, const FsOptions *options);

/* The same search answered by goz (goz.h) when it's running and has every volume indexed: no walk, so a whole
 * drive takes as long as a folder. The first 100 matches arrive in a page of their own. Results are filtered
 * and ranked exactly as the walk's are, hidden folders and links included. If goz isn't there, fails before
 * any result or has no item at all below root (a drive that it doesn't index), the folders are walked instead. */
FsListing *fs_search_indexed(const wchar_t *root, struct Query *q, const FsOptions *options);

/* A search of several folders and everything below each (Ctrl+Shift+F). Results carry their folder's full
 * path in FsEntry.dir rather than a relative one. A root that's missing or unreadable counts as a skipped
 * folder; the search fails only if none can be read. Takes q, as fs_search does. */
FsListing *fs_search_roots(const wchar_t *const *roots, int count, struct Query *q, const FsOptions *options);
/* The same, never walking into a folder that is one of the roots (it is searched as its own root, so a drive
 * and a folder on it list nothing twice) or one of the excluded folders (full paths). */
FsListing *fs_search_roots_except(const wchar_t *const *roots, int count, const wchar_t *const *exclude,
                                  int exclude_count, struct Query *q, const FsOptions *options);

/* A search that the caller walks (remote locations). fn runs on the listing's worker. For each folder below root
 * (root itself first, as ""), it calls fs_walk_folder with the folder's path below root ("a\\b"), then
 * fs_walk_item for each item in it; both return false when the walk must stop (released, or the result limit).
 * fn returns 0, or the error when root itself could not be read. mtime is a FILETIME. ctx_free(ctx) runs when the
 * listing is freed. Takes q, as fs_search does. */
typedef uint32_t (*FsWalkFn)(FsListing *l, void *ctx);
FsListing *fs_search_walk(const wchar_t *root, struct Query *q, const FsOptions *options, FsWalkFn fn, void *ctx,
                          void (*ctx_free)(void *ctx));
bool fs_walk_folder(FsListing *l, const wchar_t *rel);
bool fs_walk_item(FsListing *l, const wchar_t *name, uint32_t attrs, uint64_t size, uint64_t mtime);
bool fs_walk_stopped(FsListing *l);
void fs_walk_skipped(FsListing *l);   /* a folder below root that could not be read */

/* Content searches: files below root whose text contains pattern (case-insensitive; a regular expression
 * when regex), found by ripgrep (rg, at the path given). A metadata-only walk first lists what rg must
 * leave alone: online-only cloud files (reading them would download them), reparse points and, unless
 * options->hidden, hidden items. Results carry the first matching line. A pattern rg rejects ends the
 * search with no results and the reason in FsSearchProgress.error. With options->documents, the walk also gives the
 * documents to docsearch.h, which works at the same time as rg. */
FsListing *fs_content_search(const wchar_t *root, const char *pattern, bool regex, const wchar_t *rg,
                             const FsOptions *options);
#define FS_CONTENT_HITS 100   /* matching lines counted per file */
bool fs_is_content(const FsListing *l);   /* made by fs_content_search: rows carry snippets */

/* Finds rg.exe: %CONQUEROR_RG%, then beside Conqueror.exe, then the absolute folders on PATH (never the
 * current folder). */
bool fs_find_rg(wchar_t *out, int cap);
bool fs_find_tool(const wchar_t *setting, const wchar_t *name, wchar_t *out, int cap);
/* The part of fs_find_tool for the folder of the program. ffmpeg and ffprobe come from its folder ffmpeg first (docs/plans/m33-small-setup.md). */
bool fs_tool_beside(const wchar_t *dir, const wchar_t *name, wchar_t *out, int cap);
/* Adds the folder ffmpeg to the end of PATH of this process, so "ffmpeg -i clip.mp4" works in the address bar and the terminal pane.
 * An ffmpeg that the user installed stays first there. */
void fs_tools_on_path(void);

typedef struct FsSearchProgress {
    int folders;            /* folders read so far */
    int skipped;            /* folders that couldn't be read (denied, gone, not ready) */
    int cloud;              /* content searches: online-only files left out */
    int documents;          /* content searches: documents found by the walk, */
    int documents_read;     /* ... done so far, */
    int documents_unread;   /* ... and not read, or read in part (damaged, protected or too large) */
    int documents_cached;   /* ... and taken from the cache */
    bool truncated;         /* stopped at FS_SEARCH_MAX results */
    bool indexed;           /* answered by an index (goz.h, catalog.h, nameindex.h) rather than a walk */
    bool index_incomplete;  /* ... while goz was still indexing a volume, so some matches may be missing */
    char error[200];        /* content searches: why rg refused the pattern */
} FsSearchProgress;
#define FS_SEARCH_MAX 250000
FsSearchProgress fs_search_progress(FsListing *l);

/* Change notifications for one folder: fs_watch_changed is true (once) after
 * something in it was created, deleted, renamed or written. */
typedef struct FsWatch FsWatch;
FsWatch *fs_watch_start(const wchar_t *dir, void (*wake)(void));
bool     fs_watch_changed(FsWatch *w);
void     fs_watch_stop(FsWatch *w);

/* Quick checks for the address bar and navigation (don't enumerate). */
typedef enum FsKind { FS_KIND_NONE = 0, FS_KIND_FILE, FS_KIND_DIR } FsKind;
FsKind fs_kind(const wchar_t *path, uint32_t *error);

#endif
