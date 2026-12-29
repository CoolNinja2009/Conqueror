/* treecache.h: smart persistent cache for Tree view (disk usage map). Pure core: no Bare, no Win32.
 *
 * Snapshots (TreeSnap) are immutable and reference-counted. The UI thread never waits on the disk:
 * treecache_get reads memory only. One worker thread loads disk snapshots (.ctree under db_state_dir()\treecache),
 * runs full scans, runs background reconciliation (verifying disk snapshots against live folder metadata without
 * opening any file), and runs incremental subtree refreshes using dirty paths from PlatWatch and file ops. */
#ifndef CONQUEROR_TREECACHE_H
#define CONQUEROR_TREECACHE_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>
#include "plat/plat_sync.h"

#define TREE_MAX_NODES 750000
#define TREE_MAX_DEPTH 24
#define TREE_NONE      0xFFFFFFFFu

enum {
    TNODE_COMBINED = 1u << 0,   /* "Other items", or a folder totalled by dirsize_scan at depth/node limit */
    TNODE_PARTIAL  = 1u << 1,   /* folder had skipped children */
    TNODE_CLOUD    = 1u << 2,   /* offline or recall-on-access placeholder: never open/download */
    TNODE_HIDDEN   = 1u << 3,
    TNODE_READONLY = 1u << 4,
    TNODE_SYSTEM   = 1u << 5,
};

typedef struct TreeNode {
    uint32_t name_off;          /* offset in TreeSnap.names (UTF-16, NUL-terminated) */
    uint32_t first_kid;         /* first child index in TreeSnap.nodes (folders with kid_count > 0) */
    uint32_t kid_count;
    uint32_t parent;            /* TREE_NONE for root */
    uint32_t file_first;        /* DFS interval [file_first, file_end) in unranked file order */
    uint32_t file_end;
    uint64_t id;                /* 64-bit file ID (0 when unavailable) */
    uint64_t size;
    uint64_t mtime;             /* FILETIME */
    uint8_t  group;             /* 0 folder, 1..8 file category, 9 combined ("Other items") */
    uint8_t  flags;             /* TNODE_* */
    uint16_t pad;
} TreeNode;

typedef struct TreeSnap {
    PlatAtomic refs;
    wchar_t   *root_path;       /* normalized display path of root */
    uint32_t   volume;          /* 32-bit volume serial number (0 if unavailable) */
    uint64_t   folder_id;       /* 64-bit root folder ID (0 if unavailable) */
    uint64_t   saved_at;        /* Unix ms when scanned or last refreshed */
    uint64_t   total_files;
    uint64_t   total_dirs;
    uint64_t   total_bytes;
    TreeNode  *nodes;
    uint32_t   node_count;
    uint32_t  *files;           /* ranked largest-first indices into nodes[] (non-folder, group != 9) */
    uint32_t   file_count;
    wchar_t   *names;
    uint32_t   name_len;        /* wchar_t count including NULs */
    uint32_t   skipped;
    uint32_t   combined;
    bool       complete;
} TreeSnap;

typedef enum TreeState {
    TREE_IDLE = 0,
    TREE_LOADING_CACHE,         /* reading .ctree from disk on worker */
    TREE_SCANNING,              /* initial full scan in progress (no snapshot yet) */
    TREE_READY,                 /* snap is non-NULL and usable */
    TREE_FAILED,                /* scan failed and no snapshot is available */
} TreeState;

typedef struct TreeInfo {
    TreeState state;
    uint64_t  revision;
    bool      from_disk;        /* snap originated from disk cache */
    bool      verifying;        /* reconciling cached snapshot against disk */
    bool      updating;         /* incremental patch or manual rescan running while snap stays visible */
    bool      watched;          /* live subtree watcher attached */
    uint64_t  prog_files;
    uint64_t  prog_dirs;
    uint64_t  prog_bytes;
    uint32_t  error;            /* PLAT_ERR_* when TREE_FAILED */
    TreeSnap *snap;             /* retained reference: release with treecache_snap_release */
} TreeInfo;

typedef struct TreeStats {
    uint64_t full_scans;
    uint64_t patch_scans;
    uint64_t verify_runs;
    uint64_t verify_clean;
    uint64_t verify_dirty;
    uint64_t disk_loads;
    uint64_t disk_saves;
    uint64_t mem_hits;
} TreeStats;

/* Call treecache_load after db_open, and treecache_free before db_close. wake (may be NULL) must be thread-safe. */
void treecache_load(void (*wake)(void));
void treecache_free(void);

/* Ask the cache to provide a snapshot for root. force_rescan runs a fresh full scan while keeping the current
 * snapshot visible until the new one finishes. */
void treecache_request(const wchar_t *root, bool force_rescan);

/* Memory only. Never waits on disk. Fills *out and retains out->snap if non-NULL.
 * Returns false if root has not been requested or is evicted. */
bool treecache_get(const wchar_t *root, TreeInfo *out);

/* Cancel an active scan for root (used when closing Tree view before an initial scan completes). */
void treecache_cancel(const wchar_t *root);

/* The Tree view of root closed: close its folder watch, so that a parent folder can be renamed or deleted. The
 * snapshot stays in memory, and the next request verifies it and watches again. */
void treecache_release(const wchar_t *root);

/* Mark path (file or folder) dirty in any overlapping cached tree. Watched/active trees schedule a debounced
 * incremental refresh; unwatched cached trees are marked unverified and reconciled when opened next. */
void treecache_invalidate_path(const wchar_t *path);

/* Mark cached trees without an active live watch as unverified (called after file operations without exact paths).
 * A tree that was not released is verified at once. */
void treecache_invalidate_all_unwatched(void);

/* Release a snapshot reference obtained from treecache_get. Safe on NULL. */
void treecache_snap_release(TreeSnap *s);

/* Helpers on an immutable TreeSnap. */
uint8_t        treecache_group_of(const wchar_t *name);
const wchar_t *treecache_node_name(const TreeSnap *s, uint32_t idx);
wchar_t       *treecache_node_path_dup(const TreeSnap *s, uint32_t idx);   /* caller free()s */
wchar_t       *treecache_node_rel_dup(const TreeSnap *s, uint32_t idx);    /* "" for root; caller free()s */
/* Resolves relative path rel ("" for root) in s. Returns TREE_NONE if missing; *nearest_dir (optional) gets the
 * deepest existing folder node along rel. */
uint32_t       treecache_find_rel(const TreeSnap *s, const wchar_t *rel, uint32_t *nearest_dir);

/* Diagnostics (used by tests). */
TreeStats treecache_stats(void);
void      treecache_clear_disk(void);

#endif
