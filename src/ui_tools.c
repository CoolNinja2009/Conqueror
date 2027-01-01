/* ui_tools.c: the tool views of a tab (docs/plans/m14-compare.md): Compare folders (with the sync preview), Duplicate
 * files and Disk map. A tool shows in place of the folder view of one tab; the tab keeps its folder.
 *
 * One worker thread runs the compare, the duplicate search or the sizes of the map (compare.c, dupes.c,
 * dirsize.c). The UI thread never waits for the disk. A sync and its undo run through the transfer engine (ops.h)
 * on the UI thread's frame, one step after the other: first the Recycle Bin, then the copies. */
#include "app.h"
#include "cleanmap.h"
#include "compare.h"
#include "db.h"
#include "diskmap.h"
#include "dirsize.h"
#include "dupes.h"
#include "git.h"
#include "ops.h"
#include "sizes.h"
#include "tags.h"
#include "treecache.h"
#include "ui_commands.h"
#include "ui_git.h"
#include "ui_safety.h"
#include "ui_seeds.h"
#include "ui_tags.h"
#include "util.h"
#include "plat/plat.h"
#include "plat/plat_fileop.h"
#include "plat/plat_ui.h"
#include "ui_library.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ROW_H 30
#define MAP_TILES 12000
#define DASH "\xE2\x80\x94"

typedef enum Tool { TOOL_NONE, TOOL_COMPARE, TOOL_DUPES, TOOL_MAP } Tool;

typedef struct MapTile {
    uint32_t idx;
    MapRect r;
    int depth;
} MapTile;

typedef struct Work {
    Tool kind;
    wchar_t *a, *b;
    uint32_t flags;
    PlatAtomic cancel, done;
    volatile uint64_t n1, n2, n3;
    volatile long stage;
    bool ok;
    CmpResult cmp;
    DupResult dup;
} Work;

/* The undo of a sync: the copies go to the Recycle Bin, then the old items come back. */
typedef struct SyncUndo {
    wchar_t **copies;
    OpsId *ids;
    int ncopies;
    wchar_t **from, **recycled;
    int nrec;
    int removed;              /* by an undo: the copies that went to the Recycle Bin */
} SyncUndo;

enum { SH_NONE, SH_SYNC };
enum { PH_IDLE, PH_ASK, PH_RECYCLE, PH_COPY, PH_UNDO_RECYCLE };

static struct {
    Tool tool;
    uint32_t tab, nav;
    Work *w;
    PlatThread *th;
    /* compare */
    wchar_t *left, *right;
    bool content, show_same;
    CmpMode mode;
    CmpResult cmp;
    bool have;
    int *shown, nshown, sel;
    /* duplicates */
    wchar_t *root;
    DupResult dup;
    bool *mark;
    int *rows, nrows;
    uint64_t ops_seq;
    /* map (backed by treecache.c) */
    wchar_t *map_dir;
    bool map_from_view;
    TreeSnap *snap;
    TreeState tc_state;
    uint64_t tc_rev;
    bool tc_from_disk, tc_verifying, tc_updating, tc_watched;
    uint64_t tc_prog_files, tc_prog_dirs, tc_prog_bytes;
    uint32_t tc_err;
    uint32_t zoom_idx, pick_idx, pressed_idx;
    uint32_t *filtered;
    int filtered_cap;
    MapTile *tiles;
    int ntile, filter, depth;
    float width, height;
    bool labels, file_view;
    int matches, cursor;
    uint64_t match_bytes;
    BareImage sheen[2][10];
    /* "Space to clean": a scan of Ravager for the folder of the map. It only reads. */
    bool clean_on, clean_fresh, clean_have;
    CleanRun *clean;
    wchar_t *clean_dir;       /* the folder of the scan that runs or ended */
    long clean_ended;
    CleanRunResult clean_res;
    CleanMap cmap;
    /* sync and its undo */
    int phase;
    OpsJob *job;
    CmpPlan plan;
    SyncUndo *su;             /* the undo record that the sync builds */
    SyncUndo *undo;           /* an undo that runs, or waits for the end of the work */
    int sheet;
    bool escape;
} T;

static void wake_ui(void) { app_wake(); }

/* ---- the worker ---------------------------------------------------------------------------------------------- */

static void cmp_progress(uint64_t items, void *ctx) {
    Work *w = ctx;
    w->n1 = items;
    app_wake();
}

static void dup_progress(int stage, uint64_t done, uint64_t total, void *ctx) {
    Work *w = ctx;
    w->stage = stage;
    w->n1 = done;
    w->n2 = total;
    app_wake();
}

static unsigned work_main(void *arg) {
    Work *w = arg;
    switch (w->kind) {
    case TOOL_COMPARE: w->ok = cmp_run(w->a, w->b, w->flags, &w->cancel, cmp_progress, w, &w->cmp); break;
    case TOOL_DUPES: {
        const wchar_t *roots[] = { w->a };
        w->ok = dup_run(roots, 1, 1, &w->cancel, dup_progress, w, &w->dup);
        break;
    }
    default: break;
    }
    plat_atomic_set(&w->done, 1);
    app_wake();
    return 0;
}

static void work_free(Work *w) {
    if (!w) return;
    free(w->a);
    free(w->b);
    cmp_free(&w->cmp);
    dup_free(&w->dup);
    free(w);
}

/* Stops the run (and waits up to 3 s). A run that does not stop is left to end on its own. */
static void work_stop(void) {
    if (!T.w) return;
    plat_atomic_set(&T.w->cancel, 1);
    if (T.th) {
        if (plat_thread_join(T.th, 3000)) work_free(T.w);
        plat_thread_free(T.th);
    } else {
        work_free(T.w);
    }
    T.w = NULL;
    T.th = NULL;
}

static bool work_start(Tool kind, const wchar_t *a, const wchar_t *b, uint32_t flags) {
    work_stop();
    Work *w = calloc(1, sizeof *w);
    if (!w) return false;
    w->kind = kind;
    w->a = w_dup(a);
    w->b = b ? w_dup(b) : NULL;
    w->flags = flags;
    if (!w->a || (b && !w->b)) { work_free(w); return false; }
    T.w = w;
    T.th = plat_thread_start(work_main, w);
    if (!T.th) { work_free(w); T.w = NULL; return false; }
    return true;
}

static bool work_busy(void) { return T.w && !plat_atomic_get(&T.w->done); }

/* ---- open and close ------------------------------------------------------------------------------------------ */

static void clear_results(void) {
    cmp_free(&T.cmp);
    T.have = false;
    free(T.shown);
    T.shown = NULL;
    T.nshown = 0;
    dup_free(&T.dup);
    free(T.mark);
    T.mark = NULL;
    free(T.rows);
    T.rows = NULL;
    T.nrows = 0;
}

static void drop_snap(void) {
    cleanmap_free(&T.cmap);
    T.clean_fresh = false;
    treecache_snap_release(T.snap);
    T.snap = NULL;
    T.tc_rev = 0;
    T.zoom_idx = T.pick_idx = T.pressed_idx = TREE_NONE;
    T.ntile = 0;
    T.width = 0;
    T.matches = 0;
    T.cursor = -1;
    T.match_bytes = 0;
}

static void close_tool(void) {
    if (T.phase != PH_IDLE) return;   /* a sync runs: the view stays until it ends */
    work_stop();
    clear_results();
    drop_snap();
    /* The watch of the folder must not stop a rename or delete of a parent folder. */
    if (T.tool == TOOL_MAP && T.map_dir) treecache_release(T.map_dir);
    T.tool = TOOL_NONE;
    T.map_from_view = false;
    T.tab = 0;
    T.sheet = SH_NONE;
}

/* Closing via Esc or the Close button also leaves saved VIEW_TREE so the next frame does not reopen it. */
static void close_tool_user(void) {
    bool was_view = T.tool == TOOL_MAP && T.map_from_view;
    uint32_t tab_id = T.tab;
    if (T.tool == TOOL_MAP && !T.snap && T.map_dir) treecache_cancel(T.map_dir);
    close_tool();
    if (was_view) {
        Tab *t = app_tab_by_uid(tab_id);
        if (t && t->mode == VIEW_TREE) {
            t->tree_bypass = false;
            views_set_mode(t, look_part(TP_TILES) == 1 ? VIEW_TILES : VIEW_DETAILS);
        }
    }
}

static bool open_tool(Tab *t, Tool kind) {
    if (!t || t->kind != LOC_DIR || !t->path) { app_toast("Open a folder first."); return false; }
    if (T.phase != PH_IDLE) { app_toast("Wait until the sync finishes."); return false; }
    close_tool();
    ui_clean_close(t);   /* the Clean screen would hide the tool */
    ui_library_close(t);
    ui_games_close(t);
    ui_disks_close(t);
    ui_seeds_close(t);
    T.tool = kind;
    T.tab = t->uid;
    T.nav = t->nav;
    T.sel = -1;
    T.zoom_idx = T.pick_idx = T.pressed_idx = TREE_NONE;
    app_end_edit();
    return true;
}

bool ui_tools_shown(void) {
    if (ui_safety_shown()) return true;   /* the Recycle Bin and Previous Versions views (ui_safety.c) */
    if (ui_clean_shown()) return true;    /* the Clean screen (ui_clean.c) */
    if (ui_library_shown()) return true;  /* the media library (ui_library.c) */
    if (ui_games_shown()) return true;    /* the Games view (ui_games.c) */
    if (ui_disks_shown()) return true;    /* the Disks view (ui_disks.c) */
    if (ui_seeds_shown()) return true;    /* the Seeds view (ui_seeds.c) */
    Tab *t = active_tab();
    return T.tool != TOOL_NONE && t && t->uid == T.tab && t->nav == T.nav;
}

const char *ui_tools_tab_title(const Tab *t, uint32_t *glyph) {
    if (ui_safety_on(t)) {
        *glyph = ui_safety_bin_on(t) ? IC_DELETE : IC_HISTORY;
        return ui_safety_bin_on(t) ? W_BIN : "Previous versions";
    }
    if (ui_clean_on(t)) { *glyph = 0xEA99; return "Clean"; }        /* the icons of the command table */
    if (ui_library_on(t)) { *glyph = 0xE8F1; return "Library"; }
    if (ui_games_on(t)) { *glyph = 0xE7FC; return "Games"; }
    if (ui_disks_on(t)) { *glyph = IC_DRIVE; return "Disks"; }
    if (ui_seeds_on(t)) { *glyph = IC_SEED; return "Seeds"; }
    if (!t || t->uid != T.tab || t->nav != T.nav) return NULL;
    if (T.tool == TOOL_COMPARE) { *glyph = IC_VIEW; return "Compare folders"; }
    if (T.tool == TOOL_DUPES) { *glyph = IC_COPY; return "Duplicate files"; }
    return NULL;   /* the Tree keeps the header of its folder, and the name of the folder in the tab */
}

bool ui_tools_dupes_shown(void) {
    if (ui_safety_shown() || ui_clean_shown() || ui_library_shown() || ui_games_shown() || ui_seeds_shown()) return false;
    Tab *t = active_tab();
    return T.tool == TOOL_DUPES && t && t->uid == T.tab && t->nav == T.nav;
}

bool ui_tools_map_shown(void) {
    if (ui_safety_shown() || ui_clean_shown() || ui_library_shown() || ui_games_shown() || ui_seeds_shown() || ui_disks_shown()) return false;
    Tab *t = active_tab();
    return T.tool == TOOL_MAP && t && t->uid == T.tab && t->nav == T.nav;
}

/* The Tree is open for this tab, also in a pane without the focus. */
bool ui_tools_map_on(const Tab *t) {
    return T.tool == TOOL_MAP && t && t->uid == T.tab && t->nav == T.nav && (t != active_tab() || ui_tools_map_shown());
}

const wchar_t *ui_tools_map_dir(void) {
    return ui_tools_map_shown() ? T.map_dir : NULL;
}

bool ui_tools_map_zoomed_dir(wchar_t *out, int cap) {
    if (!out || cap <= 0) return false;
    out[0] = 0;
    if (!ui_tools_map_shown()) return false;
    static const TreeSnap *last_snap;
    static uint32_t last_zoom = TREE_NONE;
    static wchar_t last_dir[ADDR_MAX];
    static bool last_ok;
    if (!T.snap || T.zoom_idx >= T.snap->node_count) {
        if (!T.map_dir || (int)wcslen(T.map_dir) >= cap) return false;
        wcscpy(out, T.map_dir);
        return true;
    }
    if (T.snap != last_snap || T.zoom_idx != last_zoom) {
        last_snap = T.snap;
        last_zoom = T.zoom_idx;
        last_ok = false;
        last_dir[0] = 0;
        wchar_t *full = treecache_node_path_dup(T.snap, T.zoom_idx);
        if (full) {
            if (wcslen(full) < countof(last_dir)) {
                wcscpy(last_dir, full);
                last_ok = true;
            }
            free(full);
        }
    }
    if (!last_ok || (int)wcslen(last_dir) >= cap) return false;
    wcscpy(out, last_dir);
    return true;
}

static void set_str(wchar_t **dst, const wchar_t *src) {
    wchar_t *n = w_dup(src);
    if (!n) return;
    free(*dst);
    *dst = n;
}

static void run_compare(void) {
    clear_results();
    if (!work_start(TOOL_COMPARE, T.left, T.right, T.content ? CMP_CONTENT : 0)) app_toast("Couldn't start the comparison. Try again.");
}

static void run_dupes(void) {
    clear_results();
    if (!work_start(TOOL_DUPES, T.root, NULL, 0)) app_toast("Couldn't start the search. Try again.");
}

void ui_tree_changed_path(const wchar_t *path) {
    if (path && path[0]) treecache_invalidate_path(path);
    else treecache_invalidate_all_unwatched();
}

void ui_tree_changed(void) {
    if (T.tool == TOOL_MAP && T.map_dir) treecache_invalidate_path(T.map_dir);
    else treecache_invalidate_all_unwatched();
}

static void run_map_mode(bool force_rescan) {
    if (!T.map_dir) { close_tool(); app_toast("Couldn't read that folder."); return; }
    T.pressed_idx = TREE_NONE;
    if (force_rescan) {
        T.tc_rev = 0;
        treecache_request(T.map_dir, true);
    } else {
        drop_snap();
        T.tc_state = TREE_IDLE;
        T.tc_from_disk = T.tc_verifying = T.tc_updating = T.tc_watched = false;
        T.tc_err = 0;
        treecache_request(T.map_dir, false);
    }
}

static void run_map(void) { run_map_mode(true); }

/* A tool that the user opens comes to the front of its tab: each other full view of that tab would hide it. */
static void to_front(Tab *t) {
    if (t == active_tab()) app_show_files();
    ui_safety_close(t);
    ui_clean_close(t);
    ui_library_close(t);
    ui_games_close(t);
    ui_disks_close(t);
}

/* The attributes, also of a path of 260 characters or more. */
static uint32_t attrs_long(const wchar_t *path) {
    int cap = (int)wcslen(path) + 16;                  /* room for "\\?\UNC\" */
    wchar_t *api = malloc((size_t)cap * sizeof *api);
    if (!api) return PLAT_ATTR_INVALID;
    path_for_api(api, cap, path);
    uint32_t a = plat_attrs(api);
    free(api);
    return a;
}

/* p is below the folder dir. */
static bool is_inside(const wchar_t *dir, const wchar_t *p) {
    size_t n = wcslen(dir);
    if (n && dir[n - 1] == PLAT_SEP) n--;
    return !plat_path_ncmp(dir, p, n) && p[n] == PLAT_SEP && p[n + 1];
}

bool ui_tools_compare(Tab *t, const wchar_t *left, const wchar_t *right) {
    if (!plat_path_cmp(left, right)) { app_toast("Select two different folders."); return false; }
    if (is_inside(left, right) || is_inside(right, left)) {   /* a mirror would delete its own source */
        app_toast("Select two folders that aren't inside each other.");
        return false;
    }
    uint32_t la = attrs_long(left), ra = attrs_long(right);
    if (la == PLAT_ATTR_INVALID || !(la & PLAT_ATTR_DIRECTORY) || ra == PLAT_ATTR_INVALID || !(ra & PLAT_ATTR_DIRECTORY)) {
        app_toast("Couldn't compare. One of the folders doesn't exist.");
        return false;
    }
    if (!open_tool(t, TOOL_COMPARE)) return false;
    to_front(t);
    set_str(&T.left, left);
    set_str(&T.right, right);
    T.mode = CMP_UPDATE_RIGHT;
    run_compare();
    return true;
}

bool ui_tools_dupes(Tab *t, const wchar_t *root) {
    if (!open_tool(t, TOOL_DUPES)) return false;
    to_front(t);
    set_str(&T.root, root);
    run_dupes();
    return true;
}

static bool open_map_internal(Tab *t, const wchar_t *root, bool from_view) {
    if (!root || !t || t->arc || t->remote) { app_toast("Choose a local folder for Tree view."); return false; }
    if (T.tool == TOOL_MAP && T.tab == t->uid && T.map_dir && !plat_path_cmp(T.map_dir, root)) {
        T.map_from_view = from_view;
        treecache_request(T.map_dir, false);
        return true;
    }
    if (!open_tool(t, TOOL_MAP)) return false;
    T.map_from_view = from_view;
    T.labels = true;
    T.file_view = false;
    if (T.depth < 1 || T.depth > TREE_MAX_DEPTH) T.depth = 7;
    T.filter = 0;
    set_str(&T.map_dir, root);
    run_map_mode(false);
    return true;
}

bool ui_tools_map(Tab *t, const wchar_t *root) {
    bool from_view = t && t->mode == VIEW_TREE && !t->tree_bypass && t->path && root && !plat_path_cmp(t->path, root);
    if (!open_map_internal(t, root, from_view)) return false;
    to_front(t);
    return true;
}

/* ---- compare results ----------------------------------------------------------------------------------------- */

static void filter_rows(void) {
    free(T.shown);
    T.shown = T.cmp.count ? malloc((size_t)T.cmp.count * sizeof *T.shown) : NULL;
    T.nshown = 0;
    for (int i = 0; T.shown && i < T.cmp.count; i++)
        if (T.show_same || T.cmp.items[i].state != CMP_SAME) T.shown[T.nshown++] = i;
}

static void dupe_rows(void) {
    free(T.rows);
    T.nrows = 0;
    T.rows = T.dup.ngroups ? malloc((size_t)(T.dup.ngroups + T.dup.nfiles) * sizeof *T.rows) : NULL;
    for (int g = 0; T.rows && g < T.dup.ngroups; g++) {
        T.rows[T.nrows++] = -(g + 1);
        for (int k = 0; k < T.dup.groups[g].count; k++) T.rows[T.nrows++] = T.dup.groups[g].first + k;
    }
}

static void keep_one(bool oldest) {
    if (!T.mark) return;
    for (int g = 0; g < T.dup.ngroups; g++) {
        DupGroup *dg = &T.dup.groups[g];
        int keep = oldest ? dg->first : dg->first + dg->count - 1;
        for (int k = 0; k < dg->count; k++) T.mark[dg->first + k] = dg->first + k != keep;
    }
}

/* After a delete: the files that are gone leave the groups, and a group of one file goes. */
static void dupes_prune(void) {
    int nf = 0, ng = 0;
    for (int g = 0; g < T.dup.ngroups; g++) {
        DupGroup dg = T.dup.groups[g];
        int first = nf, count = 0;
        for (int k = 0; k < dg.count; k++) {
            int i = dg.first + k;
            if (attrs_long(T.dup.files[i].path) == PLAT_ATTR_INVALID) { free(T.dup.files[i].path); continue; }
            T.dup.files[nf] = T.dup.files[i];
            T.mark[nf] = T.mark[i];
            nf++;
            count++;
        }
        if (count >= 2) {
            T.dup.groups[ng++] = (DupGroup){ first, count, dg.size };
        } else {
            for (int k = first; k < first + count; k++) free(T.dup.files[k].path);
            nf = first;
        }
    }
    T.dup.nfiles = nf;
    T.dup.ngroups = ng;
    T.dup.waste = 0;
    for (int g = 0; g < ng; g++) T.dup.waste += T.dup.groups[g].size * (uint64_t)(T.dup.groups[g].count - 1);
    dupe_rows();
}

static void take_result(void) {
    Work *w = T.w;
    if (!w || !plat_atomic_get(&w->done) || w->kind == TOOL_MAP) return;
    if (w->kind == TOOL_COMPARE) {
        if (!w->ok) app_toast("Couldn't read one of the folders.");
        T.cmp = w->cmp;
        memset(&w->cmp, 0, sizeof w->cmp);
        T.have = w->ok;
        cmp_set_mode(&T.cmp, T.mode);
        filter_rows();
    } else if (w->kind == TOOL_DUPES) {
        if (!w->ok) app_toast("Couldn't read that folder.");
        T.dup = w->dup;
        memset(&w->dup, 0, sizeof w->dup);
        T.have = w->ok;
        T.mark = T.dup.nfiles ? calloc((size_t)T.dup.nfiles, sizeof *T.mark) : NULL;
        keep_one(true);
        dupe_rows();
        UiJobOutcome o;
        T.ops_seq = ui_ops_last(&o) ? o.seq : 0;
    }
    if (T.th) { plat_thread_join(T.th, 1000); plat_thread_free(T.th); }
    T.th = NULL;
    work_free(w);
    T.w = NULL;
}

/* ---- the sync ------------------------------------------------------------------------------------------------ */

static void su_free(SyncUndo *u) {
    if (!u) return;
    for (int i = 0; i < u->ncopies; i++) free(u->copies[i]);
    for (int i = 0; i < u->nrec; i++) { free(u->from[i]); free(u->recycled[i]); }
    free(u->copies);
    free(u->ids);
    free(u->from);
    free(u->recycled);
    free(u);
}

static void su_drop(void *ctx) { su_free(ctx); }

static void su_go(void *ctx) {
    if (T.undo) { su_free(ctx); app_toast("An undo is running. Try again when it finishes."); return; }
    T.undo = ctx;   /* the frame starts it when nothing else runs */
}
static void su_run(void *ctx) {
    SyncUndo *u = ctx;
    if (ui_seeds_asks((const wchar_t *const *)u->copies, u->ncopies, UI_SEEDS_DELETE, su_go, su_drop, u)) return;
    ui_seeds_let_go((const wchar_t *const *)u->copies, u->ncopies);
    su_go(u);
}

static void after_sync(void) {
    sizes_invalidate_path(T.left);
    sizes_invalidate_path(T.right);
    treecache_invalidate_path(T.left);
    treecache_invalidate_path(T.right);
    for (int i = 0; i < app.tab_count; i++) {
        Tab *t = app.tabs[i];
        if (t && t->kind == LOC_DIR && t->path && t->uid != T.tab) tab_reload(t, true);
    }
    if (T.tool == TOOL_COMPARE) run_compare();
}

static void sync_finish(int missing) {   /* missing: items inside copied folders that failed */
    SyncUndo *u = T.su;
    T.su = NULL;
    int copied = u ? u->ncopies : 0, recycled = u ? u->nrec : 0, wanted = T.plan.n_copy;
    cmp_plan_free(&T.plan);
    T.phase = PH_IDLE;
    if (u && (u->ncopies || u->nrec)) ui_undo_custom("the sync", su_run, su_drop, u);
    else su_free(u);
    if (missing)
        app_toast(missing == 1 ? "The sync couldn't copy %d item inside a folder. Compare the folders again to see it. Ctrl+Z undoes the sync."
                               : "The sync couldn't copy %d items inside folders. Compare the folders again to see them. Ctrl+Z undoes the sync.", missing);
    else if (copied < wanted)
        app_toast(wanted == 1 ? "Sync copied %d of %d item and moved %d to the " W_BIN ". Items in the way stayed. Ctrl+Z undoes the sync."
                              : "Sync copied %d of %d items and moved %d to the " W_BIN ". Items in the way stayed. Ctrl+Z undoes the sync.",
                  copied, wanted, recycled);
    else app_toast(copied == 1 ? "Sync done: %d item copied, %d to the " W_BIN ". Ctrl+Z undoes it."
                               : "Sync done: %d items copied, %d to the " W_BIN ". Ctrl+Z undoes it.", copied, recycled);
    after_sync();
}

static void sync_copy(void) {
    if (!T.plan.n_copy) { sync_finish(0); return; }
    for (int i = 0; i < T.plan.n_copy; i++) plat_make_dirs(T.plan.dst_dir[i]);   /* a folder of the other side */
    T.job = ops_transfer((const wchar_t *const *)T.plan.src, (const wchar_t *const *)T.plan.dst_dir,
                         (const wchar_t *const *)T.plan.dst_name, T.plan.n_copy, false, OPS_SKIP, plat_ui_owner(), wake_ui);
    if (!T.job) { app_toast("Couldn't start the copy. Try again."); sync_finish(0); return; }
    T.phase = PH_COPY;
}

static void sync_drop(void *ctx) {
    (void)ctx;
    su_free(T.su);
    T.su = NULL;
    cmp_plan_free(&T.plan);
    T.phase = PH_IDLE;
}
static void sync_recycle(void *ctx) {
    (void)ctx;
    T.job = ops_delete((const wchar_t *const *)T.plan.recycle, T.plan.n_recycle, true, plat_ui_owner(), wake_ui);
    if (!T.job) { app_toast("Couldn't start the sync. Try again."); sync_drop(NULL); return; }
    T.phase = PH_RECYCLE;
}

static void sync_start(void) {
    if (T.phase != PH_IDLE || !T.have) return;
    if (!cmp_plan(&T.cmp, T.left, T.right, &T.plan)) { app_toast("Couldn't plan the sync. Refresh both folders, then try again."); return; }
    if (!T.plan.n_copy && !T.plan.n_recycle) { cmp_plan_free(&T.plan); app_toast("Nothing to sync."); return; }
    T.su = calloc(1, sizeof *T.su);
    if (!T.su) { cmp_plan_free(&T.plan); return; }
    if (!T.plan.n_recycle) { sync_copy(); return; }
    T.phase = PH_ASK;                          /* the items can be sources of seeds */
    if (ui_seeds_asks((const wchar_t *const *)T.plan.recycle, T.plan.n_recycle, UI_SEEDS_DELETE, sync_recycle, sync_drop, NULL)) return;
    ui_seeds_let_go((const wchar_t *const *)T.plan.recycle, T.plan.n_recycle);
    sync_recycle(NULL);
}

static void undo_start(void) {
    SyncUndo *u = T.undo;
    /* the copies that are still the same items go to the Recycle Bin */
    const wchar_t **list = calloc((size_t)(u->ncopies ? u->ncopies : 1), sizeof *list);
    int n = 0;
    for (int i = 0; list && i < u->ncopies; i++) {
        OpsId id;
        if (ops_identity(u->copies[i], &id) && ops_same(id, u->ids[i])) list[n++] = u->copies[i];
    }
    if (n) T.job = ops_delete(list, n, true, plat_ui_owner(), wake_ui);
    u->removed = T.job ? n : 0;
    free(list);
    T.phase = PH_UNDO_RECYCLE;
    if (!T.job) T.phase = PH_UNDO_RECYCLE;   /* nothing to remove: the restore runs next frame */
}

static void undo_finish(void) {
    SyncUndo *u = T.undo;
    int back = 0, left = 0;
    for (int i = u->nrec - 1; i >= 0; i--) {   /* the reverse order: a folder before the items in it */
        uint32_t e = plat_recycle_restore(u->recycled[i], u->from[i]);
        if (!e) back++;
        else left++;
    }
    int removed = u->removed;
    su_free(u);
    T.undo = NULL;
    T.phase = PH_IDLE;
    char first[96], second[128];
    if (!left) {
        snprintf(first, sizeof first, removed == 1 ? "%d copy" : "%d copies", removed);
        snprintf(second, sizeof second, back == 1 ? "%d item" : "%d items", back);
        app_toast("Undid the sync. Moved %s to the " W_BIN " and restored %s.", first, second);
    } else {
        snprintf(first, sizeof first, back == 1 ? "Restored %d item from the sync." : "Restored %d items from the sync.", back);
        snprintf(second, sizeof second, left == 1 ? "Couldn't restore %d, because its name is taken or it's gone."
                                                  : "Couldn't restore %d, because their names are taken or they're gone.", left);
        app_toast("%s %s", first, second);
    }
    after_sync();
}

static void step_sync(void) {
    if (T.phase == PH_IDLE && T.undo && !work_busy()) undo_start();
    if (T.phase == PH_UNDO_RECYCLE) {
        OpsResult r;
        if (T.job && !ops_finished(T.job, &r)) return;
        if (T.job) { ops_free(T.job); T.job = NULL; }
        undo_finish();
        return;
    }
    if (!T.job) return;
    OpsResult r;
    if (!ops_finished(T.job, &r)) return;
    if (T.phase == PH_RECYCLE) {
        for (int i = 0; i < T.plan.n_recycle; i++) {
            const wchar_t *now = NULL;
            uint32_t err = 0;
            OpsId id;
            if (ops_item(T.job, i, &now, &err, &id) != OPS_ITEM_DONE || !now) continue;
            SyncUndo *u = T.su;
            wchar_t **nf = realloc(u->from, (size_t)(u->nrec + 1) * sizeof *nf);
            if (nf) u->from = nf;
            wchar_t **nr = realloc(u->recycled, (size_t)(u->nrec + 1) * sizeof *nr);
            if (nr) u->recycled = nr;
            if (!nf || !nr) continue;
            u->from[u->nrec] = w_dup(T.plan.recycle[i]);
            u->recycled[u->nrec] = w_dup(now);
            if (u->from[u->nrec] && u->recycled[u->nrec]) u->nrec++;
            else { free(u->from[u->nrec]); free(u->recycled[u->nrec]); }
        }
        bool aborted = r.aborted;
        ui_seeds_changed((const wchar_t *const *)T.plan.recycle, T.plan.n_recycle, false);
        ops_free(T.job);
        T.job = NULL;
        if (aborted) { sync_finish(0); return; }
        sync_copy();
    } else if (T.phase == PH_COPY) {
        SyncUndo *u = T.su;
        u->copies = calloc((size_t)T.plan.n_copy, sizeof *u->copies);
        u->ids = calloc((size_t)T.plan.n_copy, sizeof *u->ids);
        for (int i = 0; u->copies && u->ids && i < T.plan.n_copy; i++) {
            const wchar_t *now = NULL;
            uint32_t err = 0;
            OpsId id;
            if (ops_item(T.job, i, &now, &err, &id) != OPS_ITEM_DONE || !now) continue;
            u->copies[u->ncopies] = w_dup(now);
            u->ids[u->ncopies] = id;
            if (u->copies[u->ncopies]) u->ncopies++;
        }
        ops_free(T.job);
        T.job = NULL;
        sync_finish(r.missing);
    }
}

/* ---- the frame ----------------------------------------------------------------------------------------------- */

static void map_filter(void);

static void sync_map_cache(void) {
    if (!T.map_dir) return;
    TreeInfo info;
    if (!treecache_get(T.map_dir, &info)) return;
    T.tc_state = info.state;
    T.tc_from_disk = info.from_disk;
    T.tc_verifying = info.verifying;
    T.tc_updating = info.updating;
    T.tc_watched = info.watched;
    T.tc_prog_files = info.prog_files;
    T.tc_prog_dirs = info.prog_dirs;
    T.tc_prog_bytes = info.prog_bytes;
    T.tc_err = info.error;
    bool hold = ui_ctx_open() || app_sheet_open() || ui_dnd_active();
    if (info.snap && info.snap != T.snap && !hold) {
        wchar_t *zoom_rel = T.snap && T.zoom_idx < T.snap->node_count ? treecache_node_rel_dup(T.snap, T.zoom_idx) : NULL;
        wchar_t *pick_rel = T.snap && T.pick_idx < T.snap->node_count ? treecache_node_rel_dup(T.snap, T.pick_idx) : NULL;
        treecache_snap_release(T.snap);
        T.snap = info.snap;
        info.snap = NULL;
        T.tc_rev = info.revision;
        if (zoom_rel && zoom_rel[0]) {
            uint32_t nearest = 0;
            uint32_t z = treecache_find_rel(T.snap, zoom_rel, &nearest);
            T.zoom_idx = (z != TREE_NONE && T.snap->nodes[z].group == 0) ? z : nearest;
        } else {
            T.zoom_idx = 0;
        }
        if (pick_rel && pick_rel[0]) {
            uint32_t p = treecache_find_rel(T.snap, pick_rel, NULL);
            T.pick_idx = p;
        } else {
            T.pick_idx = TREE_NONE;
        }
        T.pressed_idx = TREE_NONE;
        cleanmap_free(&T.cmap);
        T.clean_fresh = false;
        free(zoom_rel);
        free(pick_rel);
        T.ntile = 0;
        T.width = 0;
        map_filter();
    } else if (!info.snap && info.state == TREE_FAILED && T.snap) {
        drop_snap();
        T.tc_rev = info.revision;
    } else {
        T.tc_rev = info.revision;
    }
    treecache_snap_release(info.snap);
}

/* "Space to clean": starts the scan for the folder of the map and puts its items on the snapshot. The level is the one of
 * the Clean screen, so the map marks what that screen shows. */
static void clean_map_frame(void) {
    CleanPoll p;
    if (T.clean) {
        clean_run_poll(T.clean, &p);
        if (p.ended != T.clean_ended) {
            T.clean_ended = p.ended;
            T.clean_res = p.result;
            T.clean_have = p.result == CLEAN_RES_OK;
            T.clean_fresh = false;
        }
        bool want = T.clean_on && T.tool == TOOL_MAP && T.map_dir;
        bool same = want && T.clean_dir && !plat_path_cmp(T.clean_dir, T.map_dir);
        if (p.state != CLEAN_IDLE) {
            if (!same && !p.stopping) clean_run_stop(T.clean);
            return;
        }
        if (!want) return;
        if (!same) {
            char dir[ADDR_MAX * 3];
            free(T.clean_dir);
            T.clean_dir = w_dup(T.map_dir);
            T.clean_have = T.clean_fresh = false;
            T.clean_res = CLEAN_RES_NONE;
            cleanmap_free(&T.cmap);
            u8_from_w(dir, sizeof dir, T.map_dir, -1);
            clean_run_scan(T.clean, dir);
            return;
        }
        if (T.clean_have && T.snap && !T.clean_fresh) {
            int64_t l = db_get_int("clean.level", CLEAN_LEVEL_ALL);
            CleanModel *m = clean_run_lock(T.clean);
            clean_set_level(m, l >= 0 && l < CLEAN_LEVELS ? (CleanLevel)l : CLEAN_LEVEL_ALL);
            cleanmap_build(&T.cmap, m, T.snap);
            clean_run_unlock(T.clean);
            T.clean_fresh = true;
        }
    } else if (T.clean_on && T.tool == TOOL_MAP && T.map_dir) {
        T.clean = clean_run_new(wake_ui);
        if (!T.clean) T.clean_on = false;
        app_wake();
    }
}

void ui_tools_frame(void) {
    ui_safety_frame();
    step_sync();
    clean_map_frame();
    Tab *active = active_tab();
    bool want_tree_view = !ui_safety_shown() && !ui_clean_shown() && !ui_library_shown() && !ui_games_shown() && !ui_disks_shown() && active && active->kind == LOC_DIR &&
                          active->path && !active->arc && !active->remote && !tab_searching(active) &&
                          active->mode == VIEW_TREE && !active->tree_bypass;
    if (T.tool == TOOL_NONE) {
        if (want_tree_view && T.phase == PH_IDLE) open_map_internal(active, active->path, true);
        return;
    }
    Tab *t = app_tab_by_uid(T.tab);
    if (!t || t->kind != LOC_DIR || !t->path || t->nav != T.nav) {
        close_tool();
        if (want_tree_view && T.phase == PH_IDLE) open_map_internal(active, active->path, true);
        return;
    }
    if (T.tool == TOOL_MAP && T.map_from_view && (t->mode != VIEW_TREE || t->tree_bypass || tab_searching(t))) {
        close_tool();
        return;
    }
    if (T.tool == TOOL_MAP && active && active->uid != T.tab && (want_tree_view || !app_tab_shown(t))) {   /* in another pane it stays */
        if (T.map_from_view || want_tree_view) {
            close_tool();
            if (want_tree_view && T.phase == PH_IDLE) open_map_internal(active, active->path, true);
            return;
        }
    }
    take_result();
    if (T.tool == TOOL_MAP) sync_map_cache();
    if (T.tool == TOOL_DUPES && T.have && T.mark) {
        UiJobOutcome o;
        if (ui_ops_last(&o) && o.seq != T.ops_seq) {
            T.ops_seq = o.seq;
            dupes_prune();
        }
    }
}

void ui_tools_quit(void) {
    ui_safety_quit();
    work_stop();
    if (T.job) { ops_cancel(T.job); ops_free(T.job); T.job = NULL; }
    cmp_plan_free(&T.plan);
    su_free(T.su);
    su_free(T.undo);
    T.su = T.undo = NULL;
    clear_results();
    drop_snap();
    clean_run_free(T.clean);
    free(T.clean_dir);
    free(T.filtered);
    T.filtered = NULL;
    T.filtered_cap = 0;
    free(T.left);
    free(T.right);
    free(T.root);
    free(T.map_dir);
    free(T.tiles);
    for (int theme = 0; theme < 2; theme++)
        for (int i = 0; i < 10; i++) if (T.sheen[theme][i]) bare_image_free(T.sheen[theme][i]);
    memset(&T, 0, sizeof T);
}

/* ---- drawing helpers ----------------------------------------------------------------------------------------- */

static void text(const char *s, BareColor c, float w) {
    char b[1024];
    s = name_for_view(s, b, sizeof b);
    if (w > 0) {
        bare_row(.width = w, .clip = true) {
            bare_text(s, .font = app.font, .size = L.font, .color = c, .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
        }
    } else {
        bare_text(s, .font = app.font, .size = L.font, .color = c, .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
    }
}

static void small(const char *s, BareColor c) {
    bare_text(s, .font = app.font, .size = 12.0f, .color = c, .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
}

static void check_box(bool on) {
    bare_stack(.width = 16, .height = 16, .radius = 4, .align = BARE_CENTER, .color = on ? L.accent : BARE_CLEAR,
               .border = 1, .border_color = on ? L.accent : L.muted) {
        if (on) ui_icon(IC_CHECK, 10, BARE_RGBA(255, 255, 255, 255));
    }
}

static bool check_row(BareId id, const char *label, bool *v) {
    bool changed = false;
    bare_row(.id = id, .gap = 8, .align = BARE_CENTER, .pad = { 4, 6, 4, 6 }, .radius = 6, .hover = { .color = L.hover },
             .a11y = { .role = BARE_ROLE_CHECKBOX, .label = label, .checked = *v }) {
        if (bare_this().clicked) { *v = !*v; changed = true; }
        check_box(*v);
        bare_text(label, .font = app.font, .size = L.font, .color = L.text, .shadow = L.text_shadow);
    }
    return changed;
}

static void path_u8(const wchar_t *w, char *out, int cap) { u8_from_w(out, cap, w ? w : L"", -1); }

static void title_bar(uint32_t glyph, const char *title, const char *sub) {
    bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER, .pad = { 8, 10, 4, 14 }) {
        ui_icon(glyph, 18, L.accent);
        bare_text(title, .font = app.font, .size = 16, .weight = BARE_SEMIBOLD, .color = L.text, .nowrap = true,
                  .shadow = L.text_shadow);
        bare_row(.width = BARE_GROW, .clip = true) { small(sub, L.muted); }
        if (ui_icon_button(BARE_ID("tool_close"), IC_CLOSE, T.phase == PH_IDLE, "Close (Esc)").clicked) close_tool_user();
    }
}

static void progress_line(const char *what, float f, bool cancel_job) {
    bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER, .pad = { 4, 14, 4, 14 }) {
        small(what, L.muted);
        if (f >= 0) {
            if (f > 1) f = 1;
            bare_row(.width = 200, .height = 6, .radius = 3, .color = L.field) {
                bare_box(.width = 200 * f, .height = 6, .radius = 3, .color = L.accent);
            }
        }
        bare_box(.width = BARE_GROW);
        if (cancel_job) {
            if (ui_button(BARE_ID("tool_cancel"), 0, "Cancel", true, false).clicked) {
                if (T.job) ops_cancel(T.job);
                else if (T.w) plat_atomic_set(&T.w->cancel, 1);
            }
        }
    }
}

/* ---- compare view -------------------------------------------------------------------------------------------- */

static const char *state_text(CmpState s) {
    switch (s) {
    case CMP_SAME: return "Same";
    case CMP_LEFT_ONLY: return "Left only";
    case CMP_RIGHT_ONLY: return "Right only";
    case CMP_LEFT_NEWER: return "Left newer";
    case CMP_RIGHT_NEWER: return "Right newer";
    case CMP_DIFFERENT: return "Different";
    case CMP_TYPE: return "File and folder";
    default: return "";
    }
}

static const char *action_text(CmpAction a) {
    switch (a) {
    case CMP_TO_RIGHT: return "Copy \xE2\x86\x92";
    case CMP_TO_LEFT: return "\xE2\x86\x90 Copy";
    case CMP_DEL_RIGHT: return "Delete right";
    case CMP_DEL_LEFT: return "Delete left";
    default: return DASH;
    }
}

static CmpAction next_action(const CmpItem *it) {
    CmpAction a = (CmpAction)it->action;
    for (int k = 0; k < CMP_ACTION_COUNT; k++) {
        a = (CmpAction)((a + 1) % CMP_ACTION_COUNT);
        if (cmp_allowed(it, a)) return a;
    }
    return CMP_NONE;
}

static void side_cells(bool here, bool dir, uint64_t size, uint64_t time) {
    char s[32], d[64];
    if (!here) { s[0] = 0; d[0] = 0; }
    else if (dir) { snprintf(s, sizeof s, "Folder"); fmt_time(d, sizeof d, time); }
    else { fmt_size(s, sizeof s, size); fmt_time(d, sizeof d, time); }
    text(s, L.muted, 80);
    text(d, L.muted, 140);
}

typedef struct Totals { int to_right, to_left, del_right, del_left; uint64_t bytes_right, bytes_left; } Totals;

static Totals totals(void) {
    Totals t = { 0 };
    for (int i = 0; i < T.cmp.count; i++) {
        const CmpItem *it = &T.cmp.items[i];
        switch ((CmpAction)it->action) {
        case CMP_TO_RIGHT: t.to_right++; if (!it->ldir) t.bytes_right += it->lsize; break;
        case CMP_TO_LEFT: t.to_left++; if (!it->rdir) t.bytes_left += it->rsize; break;
        case CMP_DEL_RIGHT: t.del_right++; break;
        case CMP_DEL_LEFT: t.del_left++; break;
        default: break;
        }
    }
    return t;
}

static void compare_view(void) {
    char l[1024], r[1024], sub[2200];
    path_u8(T.left, l, sizeof l);
    path_u8(T.right, r, sizeof r);
    snprintf(sub, sizeof sub, "Left: %s  \xC2\xB7  Right: %s", l, r);
    title_bar(IC_VIEW, "Compare folders", sub);
    bool busy = work_busy(), syncing = T.phase != PH_IDLE;
    /* the direction and the options */
    bare_row(.width = BARE_GROW, .gap = 6, .align = BARE_CENTER, .pad = { 2, 14, 6, 14 }) {
        static const char *names[CMP_MODE_COUNT] = { "Update right", "Mirror right", "Two ways", "Update left", "Mirror left" };
        for (int m = 0; m < CMP_MODE_COUNT; m++) {
            bool on = T.mode == (CmpMode)m;
            if (ui_button(BARE_IDI("cmp_mode", m), 0, names[m], !busy && !syncing, on).clicked && !on) {
                T.mode = (CmpMode)m;
                cmp_set_mode(&T.cmp, T.mode);
            }
        }
        bare_box(.width = 12);
        if (check_row(BARE_ID("cmp_content"), "Compare content", &T.content) && !syncing) run_compare();
        if (check_row(BARE_ID("cmp_same"), "Show same items", &T.show_same)) filter_rows();
        bare_box(.width = BARE_GROW);
        if (ui_icon_button(BARE_ID("cmp_swap"), IC_SORT, !busy && !syncing, "Swap the sides").clicked) {
            wchar_t *x = T.left;
            T.left = T.right;
            T.right = x;
            run_compare();
        }
        if (ui_icon_button(BARE_ID("cmp_again"), IC_REFRESH, !busy && !syncing, "Compare again (F5)").clicked) run_compare();
    }
    if (busy) {
        char line[96];
        snprintf(line, sizeof line, T.w->n1 == 1 ? "Comparing\xE2\x80\xA6 %llu item" : "Comparing\xE2\x80\xA6 %llu items",
                 (unsigned long long)T.w->n1);
        progress_line(line, -1, true);
    } else if (syncing) {
        OpsProgress p = { 0 };
        if (T.job) ops_progress(T.job, &p);
        progress_line(T.phase == PH_ASK ? "Waiting for your answer\xE2\x80\xA6" : T.phase == PH_COPY ? "Copying\xE2\x80\xA6" : T.phase == PH_RECYCLE ? "Moving the old items to the " W_BIN "\xE2\x80\xA6"
                                                                                  : "Undoing the sync\xE2\x80\xA6",
                      (float)p.fraction, T.phase != PH_UNDO_RECYCLE);
    } else if (T.have) {
        char line[400];
        snprintf(line, sizeof line, "%d same, %d left only, %d right only, %d newer on the left, %d newer on the right, %d different%s",
                 T.cmp.counts[CMP_SAME], T.cmp.counts[CMP_LEFT_ONLY], T.cmp.counts[CMP_RIGHT_ONLY], T.cmp.counts[CMP_LEFT_NEWER],
                 T.cmp.counts[CMP_RIGHT_NEWER], T.cmp.counts[CMP_DIFFERENT] + T.cmp.counts[CMP_TYPE],
                 T.cmp.skipped ? ". Some folders couldn't be read." : "");
        bare_row(.width = BARE_GROW, .pad = { 2, 14, 6, 14 }) { small(line, L.muted); }
    }
    /* the header */
    bare_row(.width = BARE_GROW, .height = 24, .gap = 10, .align = BARE_CENTER, .pad = { 0, 14, 0, 14 }) {
        bare_row(.width = BARE_GROW) { small("Name", L.muted); }
        bare_row(.width = 230) { small("Left", L.muted); }
        bare_row(.width = 110) { small("State", L.muted); }
        bare_row(.width = 100) { small("Action", L.muted); }
        bare_row(.width = 230) { small("Right", L.muted); }
    }
    bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
    bare_column(.id = BARE_ID("cmp_list"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .pad = { 2, 4, 2, 4 }) {
        if (!busy && T.have && !T.nshown) {
            bare_column(.width = BARE_GROW, .pad = { 40, 0, 0, 0 }, .align = BARE_CENTER, .gap = 6) {
                ui_icon(IC_CHECK, 28, L.muted);
                text(T.cmp.count ? "The folders are the same." : "The folders are empty.", L.muted, 0);
                if (T.cmp.count) small("Select Show same items to see them.", L.muted);
            }
        }
        bare_visible(k, T.nshown, ROW_H) {
            int i = T.shown[k];
            CmpItem *it = &T.cmp.items[i];
            char name[1024];
            path_u8(it->rel, name, sizeof name);
            bool sel = i == T.sel;
            bare_row(.id = BARE_IDI("cmp_row", i), .width = BARE_GROW, .height = ROW_H, .gap = 10, .align = BARE_CENTER,
                     .pad = { 0, 10, 0, 10 }, .radius = L.liquid ? 8.0f : 3.0f, .color = sel ? L.accent_soft : BARE_CLEAR,
                     .hover = { .color = sel ? L.accent_soft : L.hover },
                     .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = name, .selected = sel }) {
                if (bare_this().clicked) T.sel = i;
                bool dir = it->ldir || it->rdir;
                bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER, .clip = true) {
                    ui_icon(dir ? IC_FOLDER : IC_DOC, 14, L.muted);
                    text(name, L.text, 0);
                }
                bare_row(.width = 230, .gap = 10) { side_cells(it->state != CMP_RIGHT_ONLY, it->ldir, it->lsize, it->ltime); }
                BareColor sc = it->state == CMP_SAME ? L.muted : it->state == CMP_DIFFERENT || it->state == CMP_TYPE ? L.danger : L.accent;
                text(state_text((CmpState)it->state), sc, 110);
                bare_row(.id = BARE_IDI("cmp_act", i), .width = 100, .height = 24, .align = BARE_CENTER, .pad = { 0, 8, 0, 8 },
                         .radius = 12, .color = it->action ? L.accent_soft : L.field, .hover = { .color = L.hover },
                         .a11y = { .role = BARE_ROLE_BUTTON, .label = action_text((CmpAction)it->action) }) {
                    if (bare_this().clicked && !syncing) it->action = (uint8_t)next_action(it);
                    small(action_text((CmpAction)it->action), it->action ? L.text : L.muted);
                }
                bare_row(.width = 230, .gap = 10) { side_cells(it->state != CMP_LEFT_ONLY, it->rdir, it->rsize, it->rtime); }
            }
        }
    }
    /* the bottom: the totals and Sync */
    Totals tt = totals();
    bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
    bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER, .pad = { 8, 14, 8, 14 }) {
        char a[32], b[32], line[300];
        fmt_size(a, sizeof a, tt.bytes_right);
        fmt_size(b, sizeof b, tt.bytes_left);
        snprintf(line, sizeof line, "Copy %d to the right (%s), %d to the left (%s). Delete %d on the right, %d on the left.",
                 tt.to_right, a, tt.to_left, b, tt.del_right, tt.del_left);
        bare_row(.width = BARE_GROW, .clip = true) { small(line, L.muted); }
        bool any = tt.to_right || tt.to_left || tt.del_right || tt.del_left;
        if (ui_button(BARE_ID("cmp_sync"), IC_REFRESH, "Sync", any && T.have && !busy && !syncing, true).clicked) T.sheet = SH_SYNC;
    }
}

/* ---- duplicates view ----------------------------------------------------------------------------------------- */

static const char *rel_of(const wchar_t *path, const wchar_t *root) {
    size_t n = wcslen(root);
    static char out[1024];
    const wchar_t *p = path;
    if (!plat_path_ncmp(path, root, n)) { p = path + n; while (*p == PLAT_SEP) p++; }
    u8_for_view(out, sizeof out, p);
    return out;
}

static void dupes_view(void) {
    char root[1024];
    path_u8(T.root, root, sizeof root);
    title_bar(IC_COPY, "Duplicate files", root);
    bool busy = work_busy();
    int marked = 0;
    uint64_t marked_bytes = 0;
    for (int i = 0; T.mark && i < T.dup.nfiles; i++)
        if (T.mark[i]) { marked++; marked_bytes += T.dup.files[i].size; }
    bare_row(.width = BARE_GROW, .gap = 6, .align = BARE_CENTER, .pad = { 2, 14, 6, 14 }) {
        bool can = !busy && T.dup.ngroups > 0;
        if (ui_button(BARE_ID("dup_oldest"), 0, "Keep the oldest", can, false).clicked) keep_one(true);
        if (ui_button(BARE_ID("dup_newest"), 0, "Keep the newest", can, false).clicked) keep_one(false);
        if (ui_button(BARE_ID("dup_clear"), 0, "Clear the selection", can && marked, false).clicked)
            memset(T.mark, 0, (size_t)T.dup.nfiles * sizeof *T.mark);
        bare_box(.width = BARE_GROW);
        if (ui_icon_button(BARE_ID("dup_again"), IC_REFRESH, !busy, "Search again (F5)").clicked) run_dupes();
        char lab[64], sz[32];
        fmt_size(sz, sizeof sz, marked_bytes);
        snprintf(lab, sizeof lab, "Delete %d (%s)", marked, sz);
        if (ui_button(BARE_ID("dup_delete"), IC_DELETE, lab, can && marked > 0, true).clicked) {
            const wchar_t **paths = malloc((size_t)marked * sizeof *paths);
            int n = 0;
            for (int i = 0; paths && i < T.dup.nfiles; i++)
                if (T.mark[i]) paths[n++] = T.dup.files[i].path;
            if (n) ui_cmd_on(UC_DELETE, active_tab(), paths, n);   /* the Recycle Bin, with Undo */
            free(paths);
        }
    }
    if (busy) {
        static const char *stage[] = { "Listing the files\xE2\x80\xA6", "Reading the start of the files\xE2\x80\xA6", "Reading the files\xE2\x80\xA6",
                                       "Checking the bytes\xE2\x80\xA6" };
        long s = T.w->stage;
        char line[128];
        if (s == DUP_LIST) snprintf(line, sizeof line, "%s %llu", stage[0], (unsigned long long)T.w->n1);
        else snprintf(line, sizeof line, "%s", stage[s >= 0 && s <= 3 ? s : 0]);
        float f = T.w->n2 ? (float)((double)T.w->n1 / (double)T.w->n2) : -1.0f;
        progress_line(line, s == DUP_HEAD ? f : -1.0f, true);
    } else if (T.have) {
        char w[32], line[256], searched[48];
        fmt_size(w, sizeof w, T.dup.waste);
        snprintf(searched, sizeof searched, T.dup.scanned == 1 ? "%llu file searched" : "%llu files searched",
                 (unsigned long long)T.dup.scanned);
        snprintf(line, sizeof line, "%d %s, %d files. Deleting all but one of each frees %s. %s.%s",
                 T.dup.ngroups, T.dup.ngroups == 1 ? "group" : "groups", T.dup.nfiles, w, searched,
                 T.dup.skipped ? " Some files or folders couldn't be read." : "");
        bare_row(.width = BARE_GROW, .pad = { 2, 14, 6, 14 }) { small(line, L.muted); }
    }
    bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
    bare_column(.id = BARE_ID("dup_list"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .pad = { 2, 4, 2, 4 }) {
        if (!busy && T.have && !T.nrows) {
            bare_column(.width = BARE_GROW, .pad = { 40, 0, 0, 0 }, .align = BARE_CENTER, .gap = 6) {
                ui_icon(IC_CHECK, 28, L.muted);
                text("No duplicate files.", L.muted, 0);
            }
        }
        bare_visible(k, T.nrows, ROW_H) {
            int v = T.rows[k];
            if (v < 0) {
                DupGroup *g = &T.dup.groups[-v - 1];
                char sz[32], line[200];
                fmt_size(sz, sizeof sz, g->size);
                snprintf(line, sizeof line, "%d files of %s", g->count, sz);
                bare_row(.id = BARE_IDI("dup_g", k), .width = BARE_GROW, .height = ROW_H, .align = BARE_END, .pad = { 0, 10, 4, 10 }) {
                    bare_text(line, .font = app.font, .size = L.font, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
                }
            } else {
                DupFile *f = &T.dup.files[v];
                const char *rel = rel_of(f->path, T.root);
                bare_row(.id = BARE_IDI("dup_f", v), .width = BARE_GROW, .height = ROW_H, .gap = 10, .align = BARE_CENTER,
                         .pad = { 0, 10, 0, 22 }, .radius = L.liquid ? 8.0f : 3.0f, .hover = { .color = L.hover },
                         .a11y = { .role = BARE_ROLE_CHECKBOX, .label = rel, .checked = T.mark[v] }) {
                    BareState s = bare_this();
                    if (s.clicked) T.mark[v] = !T.mark[v];
                    if (s.double_clicked) { const wchar_t *p = f->path; ui_cmd_on(UC_OPEN, active_tab(), &p, 1); }
                    check_box(T.mark[v]);
                    bare_row(.width = BARE_GROW, .clip = true) { text(rel, T.mark[v] ? L.muted : L.text, 0); }
                    char d[64];
                    fmt_time(d, sizeof d, f->time);
                    text(d, L.muted, 150);
                    if (ui_icon_button(BARE_IDI("dup_show", v), IC_FOLDER, true, "Show in folder").clicked) {
                        const wchar_t *p = f->path;
                        ui_cmd_on(UC_LOCATE, active_tab(), &p, 1);
                    }
                }
            }
        }
    }
}

/* ---- disk map (Tree view) ------------------------------------------------------------------------------------ */

static const char *const groups[] = { "Folders", "Video", "Audio", "Pictures", "Archives", "Documents", "Apps", "Other", "Code", "Combined" };

/* High-contrast, WCAG-checked palettes: dark fills with crisp white ink; light tints with deep ink. */
static const BareColor file_fill_dark[10] = {
    {24,29,38,255},   {34,92,166,255},  {118,56,162,255}, {22,116,86,255},  {156,88,18,255},
    {20,108,130,255}, {154,44,62,255},  {70,80,96,255},   {122,104,22,255}, {48,56,70,255}
};
static const BareColor file_edge_dark[10] = {
    {72,83,102,255},  {96,165,250,255}, {192,132,252,255},{74,212,158,255}, {245,166,66,255},
    {72,198,224,255}, {244,114,132,255},{138,152,174,255},{222,196,78,255}, {94,106,128,255}
};
static const BareColor file_fill_light[10] = {
    {250,252,255,255},{194,220,252,255},{226,200,252,255},{184,236,216,255},{252,218,178,255},
    {184,232,244,255},{250,198,206,255},{216,223,232,255},{242,230,166,255},{204,212,224,255}
};
static const BareColor file_edge_light[10] = {
    {158,169,186,255},{48,118,214,255}, {132,70,206,255}, {26,142,104,255}, {196,110,22,255},
    {20,132,158,255}, {194,58,76,255},  {96,110,130,255}, {152,128,18,255}, {100,112,130,255}
};

static BareColor group_swatch(int g) {
    return L.dark ? file_edge_dark[g] : file_edge_light[g];
}

/* Subtle top-to-bottom sheen (no pillow hotspot) so adjacent tiles read cleanly with sharp borders. */
static BareImage tile_sheen(int g) {
    int th = L.dark ? 1 : 0;
    BareImage *image = &T.sheen[th][g];
    if (!*image) {
        BareColor c = th ? file_fill_dark[g] : file_fill_light[g];
        BareColor pixels[16 * 16];
        for (int y = 0; y < 16; y++) {
            float t = (float)y / 15.0f;
            float mul = th ? (1.08f - 0.14f * t) : (1.03f - 0.06f * t);
            int r = (int)(c.r * mul), gr = (int)(c.g * mul), b = (int)(c.b * mul);
            if (r > 255) r = 255;
            if (gr > 255) gr = 255;
            if (b > 255) b = 255;
            BareColor px = BARE_RGBA((uint8_t)r, (uint8_t)gr, (uint8_t)b, 255);
            for (int x = 0; x < 16; x++) pixels[y * 16 + x] = px;
        }
        *image = bare_image_from_pixels(16, 16, pixels);
    }
    return *image;
}

static uint32_t node_attrs(const TreeNode *n) {
    uint32_t a = n->group == 0 ? FS_ATTR_DIR : 0;
    if (n->flags & TNODE_READONLY) a |= FS_ATTR_READONLY;
    if (n->flags & TNODE_HIDDEN)   a |= FS_ATTR_HIDDEN;
    if (n->flags & TNODE_SYSTEM)   a |= FS_ATTR_SYSTEM;
    if (n->flags & TNODE_CLOUD)    a |= FS_ATTR_OFFLINE | FS_ATTR_RECALL;
    return a;
}

bool ui_tools_map_preview(wchar_t *path, int cap, FsEntry *entry_out, bool *is_combined, double *pct_out) {
    if (path && cap > 0) path[0] = 0;
    if (entry_out) memset(entry_out, 0, sizeof *entry_out);
    if (is_combined) *is_combined = false;
    if (pct_out) *pct_out = 0;
    if (!ui_tools_map_shown() || !T.snap || T.pick_idx == TREE_NONE || T.pick_idx >= T.snap->node_count)
        return false;
    const TreeNode *n = &T.snap->nodes[T.pick_idx];
    const TreeNode *z = (T.zoom_idx < T.snap->node_count) ? &T.snap->nodes[T.zoom_idx] : &T.snap->nodes[0];
    static char name_buf[NAME_MAX_U8];
    const wchar_t *wn = treecache_node_name(T.snap, T.pick_idx);
    u8_from_w(name_buf, sizeof name_buf, wn, -1);
    uint16_t nlen = (uint16_t)strlen(name_buf);
    uint16_t ext = nlen;
    if (n->group != 0 && n->group != 9) {
        const char *dot = strrchr(name_buf, '.');
        if (dot && dot > name_buf && dot[1]) ext = (uint16_t)(dot + 1 - name_buf);
    }
    if (is_combined) *is_combined = (n->group == 9);
    if (pct_out) *pct_out = z->size ? (100.0 * (double)n->size / (double)z->size) : 0.0;
    if (path && cap > 0 && n->group != 9) {
        wchar_t *full = treecache_node_path_dup(T.snap, T.pick_idx);
        if (full) {
            if ((int)wcslen(full) < cap) wcscpy(path, full);
            free(full);
        }
    }
    if (entry_out) {
        entry_out->name = name_buf;
        entry_out->name_len = nlen;
        entry_out->ext = ext;
        entry_out->size = n->size;
        entry_out->mtime = n->mtime;
        entry_out->attrs = node_attrs(n);
        entry_out->id = n->id ? n->id : (uint64_t)(T.pick_idx + 1);
    }
    return true;
}

static wchar_t *action_path(uint32_t idx) {
    if (!T.snap || idx == TREE_NONE || idx >= T.snap->node_count) return NULL;
    if (T.snap->nodes[idx].group == 9) return NULL;
    wchar_t *path = treecache_node_path_dup(T.snap, idx);
    if (path && wcslen(path) >= ADDR_MAX) {
        free(path);
        app_toast("The path is too long for this action.");
        return NULL;
    }
    return path;
}

static void map_item_action(uint32_t idx, int cmd) {
    wchar_t *path = action_path(idx);
    if (!path) return;
    const wchar_t *one[] = { path };
    if (cmd) ui_cmd_on(cmd, active_tab(), one, 1);
    else ui_ctx_tree(path, T.snap->nodes[idx].group == 0);
    free(path);
}

static void map_drag(uint32_t idx, BareId id, BareState s) {
    if (!s.pressed && !s.right_pressed) T.pressed_idx = TREE_NONE;
    else if (T.pressed_idx == TREE_NONE) T.pressed_idx = idx;
    if (!ui_dnd_press(id, s.pressed || s.right_pressed, s.rect) || T.pressed_idx == TREE_NONE) return;
    wchar_t *path = action_path(T.pressed_idx);
    if (path) { T.pick_idx = T.pressed_idx; ui_dnd_start_path(path, s.right_pressed); free(path); }
}

/* The DFS interval filters the ranked index without another sort. */
static void map_filter(void) {
    T.matches = 0;
    T.cursor = -1;
    T.match_bytes = 0;
    if (!T.snap || T.zoom_idx >= T.snap->node_count || !T.snap->file_count) return;
    if (T.filtered_cap < (int)T.snap->file_count) {
        uint32_t *nf = realloc(T.filtered, (size_t)T.snap->file_count * sizeof *nf);
        if (!nf) return;
        T.filtered = nf;
        T.filtered_cap = (int)T.snap->file_count;
    }
    const TreeNode *z = &T.snap->nodes[T.zoom_idx];
    for (uint32_t i = 0; i < T.snap->file_count; i++) {
        uint32_t fi = T.snap->files[i];
        const TreeNode *f = &T.snap->nodes[fi];
        if (f->file_first < z->file_first || f->file_first >= z->file_end || (T.filter && f->group != T.filter))
            continue;
        if (fi == T.pick_idx) T.cursor = T.matches;
        T.match_bytes += f->size;
        T.filtered[T.matches++] = fi;
    }
    bare_scroll_to(BARE_ID("map_files"), -1, (float)(T.cursor > 0 ? T.cursor : 0) * ROW_H, true);
}

static void map_zoom(uint32_t idx) {
    if (!T.snap || idx >= T.snap->node_count) return;
    T.pressed_idx = TREE_NONE;
    T.zoom_idx = idx;
    T.pick_idx = TREE_NONE;
    map_filter();
    T.width = 0;
    T.ntile = 0;
    bare_wake_in(0);
}

static void map_go(const wchar_t *dir) {
    if (!dir) return;
    if (T.map_dir && plat_path_cmp(T.map_dir, dir)) treecache_release(T.map_dir);
    set_str(&T.map_dir, dir);
    run_map_mode(false);
}

static void map_action(int id) {
    if (!T.snap || T.zoom_idx >= T.snap->node_count) return;
    uint32_t m = T.pick_idx != TREE_NONE && T.pick_idx < T.snap->node_count ? T.pick_idx : T.zoom_idx;
    const TreeNode *mn = &T.snap->nodes[m];
    const TreeNode *zn = &T.snap->nodes[T.zoom_idx];
    if (id == UC_MAP_LESS || id == UC_MAP_MORE) {
        if (id == UC_MAP_MORE && T.depth < TREE_MAX_DEPTH) T.depth++;
        if (id == UC_MAP_LESS && T.depth > 1) T.depth--;
        T.width = 0;
    } else if (id == UC_MAP_FILES) {
        T.file_view = !T.file_view;
        map_filter();
    } else if (id == UC_MAP_CLEAN) {
        T.clean_on = !T.clean_on;
        if (T.clean_on && T.clean_res != CLEAN_RES_OK) {   /* also after a failure or a stop: scan again */
            free(T.clean_dir);
            T.clean_dir = NULL;
        }
        T.clean_fresh = false;   /* the level can be different now */
    } else if (id == UC_MAP_RESET) map_zoom(0);
    else if (id == UC_MAP_UP) {
        if (zn->parent != TREE_NONE) map_zoom(zn->parent);
        else {
            wchar_t parent[ADDR_MAX];
            if (T.map_dir && path_parent(T.map_dir, parent, countof(parent))) map_go(parent);
        }
    } else if (id == UC_MAP_ZOOM) {
        T.file_view = false;
        if (mn->group != 0) m = mn->parent;
        if (m == TREE_NONE) return;
        mn = &T.snap->nodes[m];
        if (mn->kid_count > 0 || !(mn->flags & TNODE_COMBINED)) map_zoom(m);
        else {
            wchar_t *path = treecache_node_path_dup(T.snap, m);
            if (path) map_go(path);
            free(path);
        }
    } else if (id == UC_MAP_REVEAL) {
        char focus[NAME_MAX_U8] = "";
        if (mn->group != 0) {
            if (mn->group != 9) path_u8(treecache_node_name(T.snap, m), focus, sizeof focus);
            m = mn->parent;
        }
        if (m == TREE_NONE) return;
        wchar_t *path = treecache_node_path_dup(T.snap, m);
        if (path && wcslen(path) < ADDR_MAX) {
            Tab *t = app_tab_by_uid(T.tab);
            close_tool();
            if (t) {
                tab_go(t, LOC_DIR, path, focus[0] ? focus : NULL);
                /* Keep saved VIEW_TREE intact while showing the revealed item in the folder list. */
                if (t->mode == VIEW_TREE) t->tree_bypass = true;
            }
        } else app_toast("The path is too long to open here.");
        free(path);
    }
}

static void map_activate(uint32_t idx) {
    if (!T.snap || idx == TREE_NONE || idx >= T.snap->node_count) return;
    const TreeNode *n = &T.snap->nodes[idx];
    T.pick_idx = idx;
    if (n->group == 9) return;
    if (n->group != 0) {
        map_item_action(idx, UC_OPEN);
    } else {
        map_action(UC_MAP_ZOOM);
    }
}

/* Flatten only the visible rectangles when the viewport or zoom changes. Reserve
 * sibling slots before descending so a large first branch never hides its peers. */
static void map_layout(uint32_t idx, MapRect area, int depth) {
    const TreeNode *m = &T.snap->nodes[idx];
    if (!m->kid_count || T.ntile >= MAP_TILES || area.w < 2 || area.h < 2) return;
    int n = (int)m->kid_count;
    if (n > MAP_TILES - T.ntile) n = MAP_TILES - T.ntile;
    uint64_t *sizes = malloc(sizeof *sizes * (size_t)n);
    MapRect *rects = malloc(sizeof *rects * (size_t)n);
    if (!sizes || !rects) { free(sizes); free(rects); return; }
    uint64_t sum = 0;
    for (int i = 0; i < n; i++) { sizes[i] = T.snap->nodes[m->first_kid + (uint32_t)i].size; sum += sizes[i]; }
    if (sum < m->size && m->size > 0) {
        area.h *= (float)((double)sum / (double)m->size);
    }
    diskmap_layout(sizes, n, area, rects);
    int first = T.ntile;
    for (int i = 0; i < n; i++) {
        MapRect r = rects[i];
        if (r.w < 1 || r.h < 1) continue;
        T.tiles[T.ntile++] = (MapTile){ m->first_kid + (uint32_t)i, r, depth };
    }
    free(rects);
    free(sizes);
    int end = T.ntile;
    for (int i = first; i < end && depth < T.depth; i++) {
        MapTile tile = T.tiles[i];
        const TreeNode *kn = &T.snap->nodes[tile.idx];
        MapRect r = tile.r;
        if (!kn->kid_count || r.w < 10 || r.h < 10) continue;
        float top = T.labels && r.w >= 64 && r.h >= 38 ? 22.0f : 3.0f;
        map_layout(tile.idx, (MapRect){ r.x + 3, r.y + top, r.w - 6, r.h - top - 3 }, depth + 1);
    }
}

typedef struct TreeGitCtx {
    const GitStatus *st;
    uint32_t stop_idx;
    char prefix[1024];
    bool active;
    bool has_dirty;
} TreeGitCtx;

static void status_dot(BareColor c, float size) {
    BareColor ring = L.dark ? BARE_RGBA(9, 11, 16, 225) : BARE_RGBA(255, 255, 255, 235);
    bare_box(.width = size, .height = size, .radius = size * 0.5f, .color = c,
             .border = 1.0f, .border_color = ring, .passthrough = true);
}

static bool node_rel_u8(const TreeSnap *snap, uint32_t idx, const TreeGitCtx *gctx, char *out, int cap) {
    if (!snap || !gctx || !gctx->active || idx >= snap->node_count || cap <= 0) return false;
    if (snap->nodes[idx].group == 9) return false;
    uint32_t chain[64];
    int depth = 0;
    uint32_t cur = idx;
    while (cur != gctx->stop_idx) {
        if (cur == TREE_NONE || cur >= snap->node_count || depth >= (int)countof(chain)) return false;
        chain[depth++] = cur;
        cur = snap->nodes[cur].parent;
    }
    int pos = 0;
    out[0] = 0;
    if (gctx->prefix[0]) {
        int n = snprintf(out, (size_t)cap, "%s", gctx->prefix);
        if (n < 0 || n >= cap) return false;
        pos = n;
    }
    for (int i = depth - 1; i >= 0; i--) {
        char seg[NAME_MAX_U8];
        path_u8(treecache_node_name(snap, chain[i]), seg, sizeof seg);
        if (!seg[0]) continue;
        int n = snprintf(out + pos, (size_t)(cap - pos), pos ? "/%s" : "%s", seg);
        if (n < 0 || n >= cap - pos) return false;
        pos += n;
    }
    return true;
}

static GitState node_git_state(const TreeSnap *snap, uint32_t idx, const TreeGitCtx *gctx) {
    if (!gctx || !gctx->active || !gctx->has_dirty || !snap || idx >= snap->node_count) return GIT_CLEAN;
    const TreeNode *m = &snap->nodes[idx];
    if (m->group == 9) return GIT_CLEAN;
    char rel[1536];
    if (!node_rel_u8(snap, idx, gctx, rel, (int)sizeof rel)) return GIT_CLEAN;
    return git_state(gctx->st, rel, m->group == 0);
}

static bool node_tags_parent(const TreeSnap *snap, uint32_t idx, const wchar_t *parent, int *label_out,
                             char *tags_out, int tags_cap) {
    if (label_out) *label_out = TAG_LABEL_NONE;
    if (tags_out && tags_cap > 0) tags_out[0] = 0;
    if (!snap || !parent || idx >= snap->node_count) return false;
    const TreeNode *m = &snap->nodes[idx];
    if (m->group == 9) return false;
    const wchar_t *wn = treecache_node_name(snap, idx);
    if (!wn || !wn[0]) return false;
    int label = TAG_LABEL_NONE;
    wchar_t wtags[TAGS_TEXT];
    wtags[0] = 0;
    if (!tags_match_path(parent, (int)wcslen(parent), wn, (int)wcslen(wn), &label, wtags, (int)countof(wtags)))
        return false;
    if (label_out) *label_out = label;
    if (tags_out && tags_cap > 0 && wtags[0]) u8_from_w(tags_out, tags_cap, wtags, -1);
    return label > 0 || wtags[0] != 0;
}

static bool node_tags(const TreeSnap *snap, uint32_t idx, int *label_out, char *tags_out, int tags_cap) {
    if (label_out) *label_out = TAG_LABEL_NONE;
    if (tags_out && tags_cap > 0) tags_out[0] = 0;
    if (!snap || idx >= snap->node_count || tags_count() <= 0) return false;
    const TreeNode *m = &snap->nodes[idx];
    if (m->group == 9 || m->parent == TREE_NONE) return false;
    wchar_t *parent = treecache_node_path_dup(snap, m->parent);
    if (!parent) return false;
    bool hit = node_tags_parent(snap, idx, parent, label_out, tags_out, tags_cap);
    free(parent);
    return hit;
}

static void map_tile(const MapTile *tile, const TreeGitCtx *gctx, bool has_tags) {
    MapRect r = tile->r;
    const TreeNode *m = &T.snap->nodes[tile->idx];
    int g = m->group;
    bool dim = g && T.filter && T.filter != g;
    float gap = (r.w < 7 || r.h < 7) ? 0.0f : (r.w < 16 || r.h < 16) ? 1.0f : 2.0f;
    float bw = r.w - gap, bh = r.h - gap;
    if (bw < 1 || bh < 1) return;
    bool border = gap >= 1.0f && bw >= 8 && bh >= 8;

    static const BareColor dir_bg_dark[3]   = { {24,29,38,255},   {16,20,27,255},   {30,36,47,255} };
    static const BareColor dir_edge_dark[3] = { {72,83,102,255},  {56,65,82,255},   {82,94,116,255} };
    static const BareColor dir_hdr_dark[3]  = { {36,44,58,255},   {27,33,45,255},   {42,51,67,255} };
    static const BareColor dir_bg_light[3]  = { {250,252,255,255},{238,242,248,255},{245,247,251,255} };
    static const BareColor dir_edge_light[3]= { {158,169,186,255},{142,154,172,255},{150,161,178,255} };
    static const BareColor dir_hdr_light[3] = { {232,238,246,255},{219,226,237,255},{226,232,242,255} };

    int band = tile->depth % 3;
    BareColor bg, edge, hdr = BARE_CLEAR;
    if (app.high_contrast) {
        bg = L.panel;
        edge = g && !dim ? L.accent : L.hairline;
        hdr = L.panel;
    } else if (dim) {
        bg = L.dark ? BARE_RGBA(26,31,40,255) : BARE_RGBA(228,232,238,255);
        edge = L.dark ? BARE_RGBA(42,49,62,255) : BARE_RGBA(198,205,216,255);
    } else if (g == 0) {
        bg = L.dark ? dir_bg_dark[band] : dir_bg_light[band];
        edge = L.dark ? dir_edge_dark[band] : dir_edge_light[band];
        hdr = L.dark ? dir_hdr_dark[band] : dir_hdr_light[band];
    } else {
        bg = L.dark ? file_fill_dark[g] : file_fill_light[g];
        edge = L.dark ? file_edge_dark[g] : file_edge_light[g];
    }

    BareColor ink_hi = app.high_contrast ? L.text : L.dark ? BARE_RGBA(248,250,252,255) : BARE_RGBA(17,24,39,255);
    BareColor ink_lo = app.high_contrast ? L.text : L.dark ? BARE_RGBA(218,228,240,235) : BARE_RGBA(51,65,85,235);
    bool dir_label = !g && T.labels && bw >= 62 && bh >= 36;
    bool file_tall = g && !dim && T.labels && bw >= 82 && bh >= 48;
    bool file_short = g && !dim && T.labels && !file_tall && bw >= 82 && bh >= 22;
    bool any_label = dir_label || file_tall || file_short;
    GitState gs = (!dim && g != 9 && bw >= 18 && bh >= 18) ? node_git_state(T.snap, tile->idx, gctx) : GIT_CLEAN;
    bool show_git = gs >= GIT_UNTRACKED;
    int tlabel = TAG_LABEL_NONE;
    if (has_tags && !dim && g != 9 && bw >= 18 && bh >= 18)
        node_tags(T.snap, tile->idx, &tlabel, NULL, 0);
    bool show_tag = tlabel > 0;
    float radius = bw > 24 && bh > 24 ? 3.0f : 0.0f;

    bare_stack(.position = BARE_ABSOLUTE, .x = r.x, .y = r.y, .width = bw, .height = bh,
               .color = bg, .image = g && !dim && !app.high_contrast ? tile_sheen(g) : 0,
               .border = border ? 1.0f : 0.0f, .border_color = edge,
               .passthrough = true, .clip = any_label || show_git || show_tag, .radius = radius) {
        if (dir_label) {
            char name[NAME_MAX_U8], size[48];
            path_u8(treecache_node_name(T.snap, tile->idx), name, sizeof name);
            fmt_size(size, sizeof size, m->size);
            bare_row(.width = BARE_GROW, .height = 20, .align = BARE_CENTER, .gap = 5, .pad = {0, 6, 0, 6},
                     .color = hdr, .passthrough = true) {
                if (show_tag) status_dot(ui_tags_color(tlabel), 7);
                bare_row(.width = BARE_GROW, .clip = true, .passthrough = true) {
                    bare_text(name, .font = app.font, .size = 11.5f, .weight = BARE_SEMIBOLD,
                              .color = ink_hi, .nowrap = true, .ellipsis = true);
                }
                if (show_git) status_dot(ui_git_color(gs), 7);
                if (bw >= 112) {
                    bare_text(size, .font = app.font, .size = 10.5f, .color = ink_lo, .nowrap = true);
                }
            }
        } else if (file_tall) {
            char name[NAME_MAX_U8], size[48];
            path_u8(treecache_node_name(T.snap, tile->idx), name, sizeof name);
            fmt_size(size, sizeof size, m->size);
            bare_column(.width = BARE_GROW, .gap = 2, .pad = {5, 7, 4, 7}, .passthrough = true) {
                bare_row(.width = BARE_GROW, .align = BARE_CENTER, .gap = 5, .passthrough = true) {
                    if (show_tag) status_dot(ui_tags_color(tlabel), 7);
                    bare_row(.width = BARE_GROW, .clip = true, .passthrough = true) {
                        bare_text(name, .font = app.font, .size = 11.5f, .weight = BARE_SEMIBOLD,
                                  .color = ink_hi, .nowrap = true, .ellipsis = true);
                    }
                    if (show_git) status_dot(ui_git_color(gs), 7);
                }
                bare_text(size, .font = app.font, .size = 10.5f, .color = ink_lo, .nowrap = true);
            }
        } else if (file_short) {
            char name[NAME_MAX_U8], size[48];
            path_u8(treecache_node_name(T.snap, tile->idx), name, sizeof name);
            fmt_size(size, sizeof size, m->size);
            bare_row(.width = BARE_GROW, .height = BARE_GROW, .align = BARE_CENTER, .gap = 5, .pad = {0, 6, 0, 6},
                     .passthrough = true) {
                if (show_tag) status_dot(ui_tags_color(tlabel), 7);
                bare_row(.width = BARE_GROW, .clip = true, .passthrough = true) {
                    bare_text(name, .font = app.font, .size = 11.0f, .weight = BARE_SEMIBOLD,
                              .color = ink_hi, .nowrap = true, .ellipsis = true);
                }
                if (show_git) status_dot(ui_git_color(gs), 7);
                if (bw >= 128) {
                    bare_text(size, .font = app.font, .size = 10.0f, .color = ink_lo, .nowrap = true);
                }
            }
        } else {
            if (show_tag)
                bare_box(.position = BARE_ABSOLUTE, .x = 3, .y = 3, .width = 7, .height = 7, .radius = 3.5f,
                         .color = ui_tags_color(tlabel), .border = 1.0f,
                         .border_color = L.dark ? BARE_RGBA(9, 11, 16, 225) : BARE_RGBA(255, 255, 255, 235),
                         .passthrough = true);
            if (show_git)
                bare_box(.position = BARE_ABSOLUTE, .x = bw - 10, .y = 3, .width = 7, .height = 7, .radius = 3.5f,
                         .color = ui_git_color(gs), .border = 1.0f,
                         .border_color = L.dark ? BARE_RGBA(9, 11, 16, 225) : BARE_RGBA(255, 255, 255, 235),
                         .passthrough = true);
        }
    }
}

static bool clean_shown(void) { return T.clean_on && T.snap && T.cmap.kind && T.cmap.count == T.snap->node_count; }

/* The marks of "Space to clean" on top of the tiles: a frame, a light colour and, on a large tile, the words. A folder
 * that has such items deeper than the levels on the map gets a small mark. */
static void clean_tile(const MapTile *tile) {
    MapRect r = tile->r;
    int kind = T.cmap.kind[tile->idx];
    float gap = (r.w < 7 || r.h < 7) ? 0.0f : (r.w < 16 || r.h < 16) ? 1.0f : 2.0f;
    float bw = r.w - gap, bh = r.h - gap;
    if (bw < 3 || bh < 3) return;
    if (!kind) {
        const TreeNode *n = &T.snap->nodes[tile->idx];
        if (n->group || !T.cmap.bytes[tile->idx] || bw < 18 || bh < 18) return;
        if (n->kid_count && tile->depth < T.depth) return;   /* the tiles in it show it */
        bare_box(.position = BARE_ABSOLUTE, .x = r.x + 3, .y = r.y + bh - 9, .width = bw - 6, .height = 4, .radius = 2,
                 .color = L.good, .passthrough = true);
        return;
    }
    BareColor c = kind == CMAP_SAFE ? L.good : L.warn, fill = c;
    fill.a = app.high_contrast ? 0 : L.dark ? 60 : 48;
    const char *word = kind == CMAP_SAFE ? "Safe to clean" : "Review first";
    bare_stack(.position = BARE_ABSOLUTE, .x = r.x, .y = r.y, .width = bw, .height = bh, .color = fill,
               .border = bw > 12 && bh > 12 ? 2.0f : 1.0f, .border_color = c, .passthrough = true, .clip = true,
               .radius = bw > 24 && bh > 24 ? 3.0f : 0.0f) {
        if (bw >= 108 && bh >= 66)
            bare_row(.position = BARE_ABSOLUTE, .x = 6, .y = bh - 25, .height = 19, .pad = {0, 7, 0, 7}, .radius = 9.5f,
                     .align = BARE_CENTER, .color = L.dark ? BARE_RGBA(9,11,16,235) : BARE_RGBA(255,255,255,240),
                     .border = 1, .border_color = c, .passthrough = true) {
                bare_text(word, .font = app.font, .size = 10.5f, .weight = BARE_SEMIBOLD, .nowrap = true,
                          .color = L.dark ? BARE_RGBA(248,250,252,255) : BARE_RGBA(17,24,39,255));
            }
    }
}

static void map_info(uint32_t idx, const TreeGitCtx *gctx, char *out, int cap) {
    if (!T.snap || idx >= T.snap->node_count) { out[0] = 0; return; }
    const TreeNode *m = &T.snap->nodes[idx];
    const TreeNode *z = T.zoom_idx < T.snap->node_count ? &T.snap->nodes[T.zoom_idx] : &T.snap->nodes[0];
    wchar_t *path = treecache_node_path_dup(T.snap, idx);
    char name[ADDR_MAX * 3], size[48], extra[TAGS_TEXT + 96] = "";
    path_u8(path, name, sizeof name);
    free(path);
    fmt_size(size, sizeof size, m->size);
    double pct = z->size ? (100.0 * (double)m->size / (double)z->size) : 0.0;
    GitState gs = node_git_state(T.snap, idx, gctx);
    const char *gw = gs != GIT_CLEAN ? git_state_word(gs) : "";
    int tlabel = TAG_LABEL_NONE;
    char tags_u8[TAGS_TEXT] = "";
    bool has_tag = node_tags(T.snap, idx, &tlabel, tags_u8, (int)sizeof tags_u8);
    int ep = 0;
    if (gw[0]) ep += snprintf(extra + ep, (size_t)(sizeof extra - ep), "    %s", gw);
    if (has_tag && tlabel > 0 && ep < (int)sizeof extra - 1)
        ep += snprintf(extra + ep, (size_t)(sizeof extra - ep), "    %s", tags_label_title(tlabel));
    if (has_tag && tags_u8[0] && ep < (int)sizeof extra - 1)
        snprintf(extra + ep, (size_t)(sizeof extra - ep), "    %s", tags_u8);
    char clean[80] = "";
    if (clean_shown()) {
        int kind = cleanmap_kind(&T.cmap, T.snap, idx);
        char amount[48];
        fmt_size(amount, sizeof amount, T.cmap.bytes[idx]);
        if (kind) snprintf(clean, sizeof clean, "    %s", kind == CMAP_SAFE ? "Safe to clean" : "Review first");
        else if (T.cmap.bytes[idx]) snprintf(clean, sizeof clean, "    %s to clean", amount);
    }
    snprintf(out, (size_t)cap, "%s    %.2f%%    %s%s%s    %s", size, pct, m->group ? groups[m->group] : "Folder", clean, extra, name);
}

static void map_view(void) {
    char dir[ADDR_MAX * 3], line[512], size[48];
    if (T.snap && T.zoom_idx < T.snap->node_count) {
        wchar_t *path = treecache_node_path_dup(T.snap, T.zoom_idx);
        path_u8(path, dir, sizeof dir);
        free(path);
    } else {
        path_u8(T.map_dir, dir, sizeof dir);
    }
    if (L.liquid) {
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER, .pad = { 2, 12, 2, 16 }) {
            ui_icon(IC_TILES, 14, L.accent);
            bare_text("Tree", .font = app.font, .size = 13, .weight = BARE_SEMIBOLD, .color = L.text, .nowrap = true);
            bare_row(.width = BARE_GROW, .clip = true) { small(dir, L.muted); }
            if (ui_icon_button(BARE_ID("tool_close"), IC_CLOSE, T.phase == PH_IDLE, "Close (Esc)").clicked) close_tool_user();
        }
    } else {
        title_bar(IC_TILES, "Tree", dir);
    }
    if (T.tool != TOOL_MAP) return;
    if (!T.snap) {
        if (T.tc_state == TREE_FAILED) {
            small(T.tc_err == PLAT_ERR_ACCESS_DENIED ? "You don't have permission to read this folder."
                                                     : "Couldn't read this folder.", L.muted);
            if (ui_button(BARE_ID("map_retry"), IC_REFRESH, "Scan again", true, false).clicked) ui_cmd(UC_MAP_SCAN, active_tab());
            bare_box(.height = BARE_GROW);
            if (L.liquid) bare_box(.height = 66);
            return;
        }
        fmt_size(size, sizeof size, T.tc_prog_bytes);
        if (T.tc_state == TREE_LOADING_CACHE)
            snprintf(line, sizeof line, "Loading cached tree\xE2\x80\xA6");
        else
            snprintf(line, sizeof line, "Scanning\xE2\x80\xA6 %llu %s  \xC2\xB7  %llu %s  \xC2\xB7  %s",
                     (unsigned long long)T.tc_prog_files, T.tc_prog_files == 1 ? "file" : "files",
                     (unsigned long long)T.tc_prog_dirs, T.tc_prog_dirs == 1 ? "folder" : "folders", size);
        progress_line(line, -1, T.tc_state != TREE_LOADING_CACHE);
        bare_box(.height = BARE_GROW);
        if (L.liquid) bare_box(.height = 66);
        bare_wake_in(0.12f);
        return;
    }
    if (T.zoom_idx >= T.snap->node_count) T.zoom_idx = 0;
    const TreeNode *root = &T.snap->nodes[T.zoom_idx];
    TreeGitCtx gctx = { 0 };
    if (git_available()) {
        if (T.map_dir) {
            gctx.st = git_folder(T.map_dir, gctx.prefix, (int)sizeof gctx.prefix);
            gctx.stop_idx = 0;
        }
        if (!gctx.st && T.zoom_idx != 0 && T.zoom_idx < T.snap->node_count) {
            wchar_t *zdir = treecache_node_path_dup(T.snap, T.zoom_idx);
            if (zdir) {
                gctx.st = git_folder(zdir, gctx.prefix, (int)sizeof gctx.prefix);
                gctx.stop_idx = T.zoom_idx;
                free(zdir);
            }
        }
        if (gctx.st) {
            gctx.active = true;
            gctx.has_dirty = gctx.st->count > 0 || gctx.st->dir_count > 0;
        }
    }
    bool has_tags = tags_count() > 0;
    fmt_size(size, sizeof size, root->size);
    bool wide = app.win.x > 990;
    Tab *tab = active_tab();
    int action = 0;
    bool clean_here = false;
    uint32_t open_idx = TREE_NONE;
    bare_row(.width = BARE_GROW, .align = BARE_CENTER, .gap = 5, .pad = {2,12,5,12}) {
        if (ui_icon_button(BARE_ID("map_up"), IC_UP, root->parent != TREE_NONE || !path_is_root(T.map_dir), "Up (Backspace)").clicked)
            action = UC_MAP_UP;
        if (ui_button(BARE_ID("map_reset"), 0, "Reset", root->parent != TREE_NONE, false).clicked) action = UC_MAP_RESET;
        if (ui_button(BARE_ID("map_zoom"), IC_SEARCH, "Zoom", T.pick_idx != TREE_NONE, false).clicked) action = UC_MAP_ZOOM;
        if (ui_button(BARE_ID("map_open"), IC_OPEN, "Show in folder", true, false).clicked) action = UC_MAP_REVEAL;
        bare_box(.width = BARE_GROW);
        if (ui_button(BARE_ID("map_clean"), IC_DELETE, "Space to clean", true, T.clean_on).clicked) action = UC_MAP_CLEAN;
        if (ui_button(BARE_ID("map_files_toggle"), T.file_view ? IC_TILES : IC_LIST,
                      T.file_view ? "Tree" : "Files", T.snap->file_count > 0, T.file_view).clicked) action = UC_MAP_FILES;
        if (!T.file_view) {
            if (wide && check_row(BARE_ID("map_names"), "Labels", &T.labels)) T.width = 0;
            if (ui_icon_button(BARE_ID("map_less"), 0xE738, T.depth > 1, "Fewer levels").clicked) action = UC_MAP_LESS;
            snprintf(line, sizeof line, T.depth == 1 ? "%d level" : "%d levels", T.depth);
            small(line, L.muted);
            if (ui_icon_button(BARE_ID("map_more"), IC_ADD, T.depth < TREE_MAX_DEPTH, "More levels").clicked) action = UC_MAP_MORE;
        }
        if (ui_icon_button(BARE_ID("map_preview_btn"), IC_PREVIEW, true, "Preview pane (Alt+P)").clicked)
            ui_cmd(UC_SHOW_PREVIEW, tab);
        if (ui_icon_button(BARE_ID("map_again"), IC_REFRESH, true, "Scan again (F5)").clicked) action = UC_MAP_SCAN;
    }
    bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_CENTER, .pad = {3,16,7,16}) {
        bare_text(size, .font = app.font, .size = 18, .weight = BARE_SEMIBOLD, .color = L.text, .nowrap = true);
        if (T.filter) {
            char match[48];
            fmt_size(match, sizeof match, T.match_bytes);
            snprintf(line, sizeof line, T.matches == 1 ? "%s  \xC2\xB7  %s in %d file" : "%s  \xC2\xB7  %s in %d files",
                     groups[T.filter], match, T.matches);
        } else if (root->parent != TREE_NONE) {
            double pct = T.snap->nodes[0].size ? (100.0 * (double)root->size / (double)T.snap->nodes[0].size) : 0.0;
            snprintf(line, sizeof line, root->kid_count == 1 ? "%u item  \xC2\xB7  %.1f%% of scan" : "%u items  \xC2\xB7  %.1f%% of scan",
                     root->kid_count, pct);
        } else snprintf(line, sizeof line, "%llu %s  \xC2\xB7  %llu %s",
                        (unsigned long long)T.snap->total_files, T.snap->total_files == 1 ? "file" : "files",
                        (unsigned long long)T.snap->total_dirs, T.snap->total_dirs == 1 ? "folder" : "folders");
        small(line, L.muted);
        if (T.tc_verifying) {
            small("Cached  \xC2\xB7  Verifying\xE2\x80\xA6", L.accent);
            bare_wake_in(0.2f);
        } else if (T.tc_updating) {
            small("Updating\xE2\x80\xA6", L.accent);
            bare_wake_in(0.2f);
        } else if (T.tc_watched) {
            small("Live", L.good);
        } else if (T.tc_from_disk) {
            small("Cached", L.muted);
        }
        if (T.snap->skipped) small("Partial scan", L.warn);
        if (T.snap->combined || (!T.file_view && T.ntile == MAP_TILES)) small("Some items combined", L.muted);
        bare_box(.width = BARE_GROW);
        if (wide) {
            Drive drives[DRIVES_MAX];
            int count = shell_drives(drives, countof(drives));
            int here = shell_drive_of(drives, count, T.map_dir);
            for (int i = 0; i < count; i++) {
                Drive d = drives[i];
                if (i != here || !d.ready || !d.total) continue;
                char total[48], avail[48], tag[128];
                fmt_size(total, sizeof total, d.total);
                fmt_size(avail, sizeof avail, d.free);
                snprintf(line, sizeof line, "%s   %s free of %s", shell_drive_tag(&d, tag, sizeof tag), avail, total);
                small(line, L.muted);
                bare_row(.width = 105, .height = 6, .radius = 3, .color = L.hairline) {
                    bare_box(.width = 105.0f * (1.0f - (float)((double)d.free / (double)d.total)), .height = 6,
                             .radius = 3, .color = L.accent);
                }
                break;
            }
        }
    }
    bare_row(.width = BARE_GROW, .gap = 3, .pad = {0,12,7,12}, .scroll = BARE_SCROLL_X) {
        static const int order[] = { 1, 3, 2, 4, 5, 6, 8, 7 };
        for (int k = 0; k < 8; k++) {
            int g = order[k];
            bare_row(.id = BARE_IDI("map_key", g), .pad = {4,7,4,7}, .gap = 5, .align = BARE_CENTER,
                     .radius = 5, .color = T.filter == g ? L.sel : BARE_CLEAR, .hover = { .color = L.hover },
                     .a11y = { .role = BARE_ROLE_BUTTON, .label = groups[g], .selected = T.filter == g }) {
                if (bare_this().clicked) {
                    T.filter = T.filter == g ? 0 : g;
                    T.pick_idx = TREE_NONE;
                    map_filter();
                }
                bare_box(.width = 10, .height = 10, .radius = 3, .color = group_swatch(g));
                small(groups[g], T.filter == g ? L.text : L.muted);
            }
        }
    }
    if (T.clean_on) {
        bare_row(.id = BARE_ID("map_clean_bar"), .width = BARE_GROW, .gap = 10, .align = BARE_CENTER, .pad = {0,16,7,16}) {
            CleanPoll p = { 0 };
            if (T.clean) clean_run_poll(T.clean, &p);
            if (p.state != CLEAN_IDLE || !T.clean_dir) {
                small("Looking for space to clean\xE2\x80\xA6", L.accent);
                bare_wake_in(0.2f);
            } else if (T.clean_res == CLEAN_RES_NOT_FOUND) {
                small("Clean isn't installed. Install Conqueror again.", L.warn);
            } else if (T.clean_res != CLEAN_RES_OK) {
                small("Couldn't look for space to clean in this folder.", L.warn);
            } else if (clean_shown()) {
                char safe[48], review[48];
                uint64_t here = T.cmap.bytes[T.zoom_idx];
                fmt_size(safe, sizeof safe, T.cmap.safe);
                fmt_size(review, sizeof review, T.cmap.review);
                bare_box(.width = 10, .height = 10, .radius = 3, .color = L.good);
                snprintf(line, sizeof line, "Safe to clean: %s", safe);
                small(line, L.text);
                bare_box(.width = 10, .height = 10, .radius = 3, .color = L.warn);
                snprintf(line, sizeof line, "Review first: %s", review);
                small(line, L.text);
                if (cleanmap_kind(&T.cmap, T.snap, T.zoom_idx)) small("This folder is one of these items.", L.muted);
                bare_box(.width = BARE_GROW);
                if (ui_button(BARE_ID("map_clean_go"), IC_DELETE, "Open Clean here", here > 0, false).clicked) clean_here = true;
            }
        }
    }
    BareColor canvas = L.dark ? BARE_RGBA(9,11,16,255) : BARE_RGBA(214,220,230,255);
    uint32_t hover_idx = TREE_NONE;
    if (T.file_view) {
        uint64_t top_size = T.matches > 0 ? T.snap->nodes[T.filtered[0]].size : 0;
        bare_column(.id = BARE_ID("map_files"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y,
                    .pad = {0,12,0,12}, .a11y = { .role = BARE_ROLE_LIST, .label = "Files by size" }) {
            if (!T.matches) small(T.filter ? "No files of this type. Select the type again to clear it." : "No files to show.", L.muted);
            bare_visible(i, T.matches, ROW_H) {
                uint32_t fidx = T.filtered[i];
                const TreeNode *file = &T.snap->nodes[fidx];
                char name[NAME_MAX_U8], amount[48], folder[ADDR_MAX * 3];
                path_u8(treecache_node_name(T.snap, fidx), name, sizeof name);
                fmt_size(amount, sizeof amount, file->size);
                wchar_t *parent = file->parent != TREE_NONE ? treecache_node_path_dup(T.snap, file->parent) : NULL;
                path_u8(parent, folder, sizeof folder);
                GitState gs = gctx.active ? node_git_state(T.snap, fidx, &gctx) : GIT_CLEAN;
                int tlabel = TAG_LABEL_NONE;
                char tags_u8[TAGS_TEXT] = "";
                if (has_tags && parent) node_tags_parent(T.snap, fidx, parent, &tlabel, tags_u8, (int)sizeof tags_u8);
                free(parent);
                bare_row(.id = BARE_IDI("map_file", i), .width = BARE_GROW, .height = ROW_H, .align = BARE_CENTER,
                         .pad = {0,10,0,10}, .gap = 10, .radius = 5, .color = fidx == T.pick_idx ? L.sel : BARE_CLEAR,
                         .hover = { .color = L.hover }, .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = name,
                         .value = amount, .help = folder, .selected = fidx == T.pick_idx }) {
                    BareState row = bare_this();
                    if (row.hovered) hover_idx = fidx;
                    BareId rid = BARE_IDI("map_file", i);
                    if (ui_dnd_press(rid, row.pressed || row.right_pressed, row.rect)) {
                        T.pick_idx = fidx;
                        T.cursor = i;
                        wchar_t *src = action_path(fidx);
                        if (src) { ui_dnd_start_path(src, row.right_pressed); free(src); }
                    }
                    if (!ui_dnd_swallow() && !ui_dnd_active()) {
                        if (row.clicked || row.double_clicked || row.right_clicked) { T.pick_idx = fidx; T.cursor = i; }
                        if (row.right_clicked) map_item_action(fidx, 0);
                        if (row.double_clicked) open_idx = fidx;
                    }
                    bare_box(.width = 10, .height = 10, .radius = 3, .color = group_swatch(file->group));
                    if (tlabel > 0) ui_tags_dot(tlabel, 8);
                    text(name, L.text, wide ? 220.0f : 145.0f);
                    text(amount, L.text, 88);
                    if (gctx.active) ui_git_cell(gs, 104);
                    if (wide && has_tags) ui_tags_cell(tags_u8, 120);
                    if (wide) {
                        float ratio = top_size ? (float)((double)file->size / (double)top_size) : 0;
                        bare_row(.width = 85, .height = 5, .radius = 2, .color = L.hairline) {
                            if (ratio > 0) bare_box(.width = 85 * ratio, .height = 5, .radius = 2, .color = group_swatch(file->group));
                        }
                    }
                    bare_row(.width = BARE_GROW, .clip = true) { small(folder, L.muted); }
                }
            }
        }
    } else
    bare_column(.width = BARE_GROW, .height = BARE_GROW, .pad = {0,12,0,12})
    bare_stack(.id = BARE_ID("map_area"), .width = BARE_GROW, .height = BARE_GROW, .clip = true, .radius = 6,
               .color = app.high_contrast ? L.panel : canvas, .border = 1, .border_color = L.hairline,
               .a11y = { .role = BARE_ROLE_GROUP, .label = "Disk usage by size" }) {
        BareState s = bare_this();
        BareRect a = s.rect;
        if (!T.tiles) T.tiles = calloc(MAP_TILES, sizeof *T.tiles);
        if (!root->size || !T.tiles) {
            bare_column(.width = BARE_GROW, .height = BARE_GROW, .align = BARE_CENTER, .justify = BARE_CENTER) {
                small(!T.tiles ? "Not enough memory to draw the tree." : !root->kid_count ? "This folder is empty." :
                      "No files with a measurable size.", L.text);
            }
        } else if (a.w > 10 && a.h > 10) {
            if (a.w != T.width || a.h != T.height) {
                T.width = a.w;
                T.height = a.h;
                T.ntile = 0;
                map_layout(T.zoom_idx, (MapRect){2, 2, a.w - 4, a.h - 4}, 1);
            }
            BareVec2 mouse = bare_mouse();
            float x = mouse.x - a.x, y = mouse.y - a.y;
            int hot = -1, selected = -1, drop = -1;
            wchar_t *dest = treecache_node_path_dup(T.snap, T.zoom_idx);
            if (dest && wcslen(dest) < ADDR_MAX) ui_dnd_zone(BARE_ID("map_area"), a, dest);
            free(dest);
            for (int i = 0; i < T.ntile; i++) {
                uint32_t tidx = T.tiles[i].idx;
                MapRect r = T.tiles[i].r;
                if (s.hovered && x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h) hot = i;
                if (tidx == T.pick_idx) selected = i;
                if (!T.snap->nodes[tidx].group) {
                    BareId zone = BARE_IDI("tree_drop", i);
                    wchar_t *folder = treecache_node_path_dup(T.snap, tidx);
                    if (folder && wcslen(folder) < ADDR_MAX)
                        ui_dnd_zone(zone, (BareRect){ a.x + r.x, a.y + r.y, r.w, r.h }, folder);
                    free(folder);
                    if (ui_dnd_hot(zone)) drop = i;
                }
                map_tile(&T.tiles[i], &gctx, has_tags);
            }
            if (clean_shown())
                for (int i = 0; i < T.ntile; i++) clean_tile(&T.tiles[i]);
            map_drag(hot >= 0 ? T.tiles[hot].idx : TREE_NONE, BARE_ID("map_area"), s);
            if (ui_dnd_active()) hot = drop;
            if (hot >= 0 && !ui_dnd_swallow() && !ui_dnd_active()) {
                hover_idx = T.tiles[hot].idx;
                if (s.right_clicked && T.snap->nodes[hover_idx].group != 9) {
                    T.pick_idx = hover_idx;
                    selected = hot;
                    map_item_action(hover_idx, 0);
                }
                if (s.clicked || s.double_clicked) { T.pick_idx = hover_idx; selected = hot; }
                if (s.double_clicked) open_idx = hover_idx;
            }
            for (int j = 0; j < 2; j++) {
                int idx = j ? hot : selected;
                if (idx < 0) continue;
                MapRect r = T.tiles[idx].r;
                float gap = (r.w < 7 || r.h < 7) ? 0.0f : (r.w < 16 || r.h < 16) ? 1.0f : 2.0f;
                float bw = r.w - gap, bh = r.h - gap;
                if (j == 0) {
                    BareColor contrast_ring = L.dark ? BARE_RGBA(255,255,255,245) : BARE_RGBA(17,24,39,245);
                    bare_box(.position = BARE_ABSOLUTE, .x = r.x, .y = r.y, .width = bw, .height = bh,
                             .border = 2.0f, .border_color = contrast_ring, .passthrough = true,
                             .radius = bw > 24 && bh > 24 ? 3.0f : 0.0f);
                    if (bw > 8 && bh > 8)
                        bare_box(.position = BARE_ABSOLUTE, .x = r.x + 2, .y = r.y + 2, .width = bw - 4, .height = bh - 4,
                                 .border = 2.0f, .border_color = L.accent, .passthrough = true);
                } else {
                    BareColor hover_ring = L.dark ? BARE_RGBA(255,255,255,200) : BARE_RGBA(17,24,39,180);
                    bare_box(.position = BARE_ABSOLUTE, .x = r.x, .y = r.y, .width = bw, .height = bh,
                             .border = 1.5f, .border_color = hover_ring, .passthrough = true,
                             .radius = bw > 24 && bh > 24 ? 3.0f : 0.0f);
                }
            }
        }
    }
    bare_row(.width = BARE_GROW, .height = 34, .align = BARE_CENTER, .pad = {0,14,0,14}) {
        uint32_t show_idx = hover_idx != TREE_NONE ? hover_idx : T.pick_idx;
        if (show_idx != TREE_NONE && root->size) {
            char info[ADDR_MAX * 3 + 384];
            map_info(show_idx, &gctx, info, sizeof info);
            small(info, L.text);
        } else if (T.file_view) {
            small("Largest files first.", L.muted);
        }
    }
    if (L.liquid) bare_box(.height = 66);   /* clear the floating dock */
    if (clean_here) {
        wchar_t *folder = treecache_node_path_dup(T.snap, T.zoom_idx);
        const wchar_t *one[] = { folder };
        if (folder) ui_cmd_on(UC_CLEAN, tab, one, 1);
        free(folder);
    } else if (open_idx != TREE_NONE) map_activate(open_idx);
    else if (action) ui_cmd(action, tab);
}

/* ---- the view, the keys and the sheet ------------------------------------------------------------------------ */

void ui_tools_map_body(void) {
    if (T.tool == TOOL_MAP) {
        ui_git_tick();
        map_view();
    }
}

static void view_body(void) {
    switch (T.tool) {
    case TOOL_COMPARE: compare_view(); break;
    case TOOL_DUPES: dupes_view(); break;
    case TOOL_MAP: map_view(); break;
    default: break;
    }
}

void ui_tools_view(void) {
    if (ui_safety_shown()) { ui_safety_view(); return; }
    if (ui_clean_shown()) { ui_clean_view(); return; }
    if (ui_library_shown()) { ui_library_view(); return; }
    if (ui_games_shown()) { ui_games_view(); return; }
    if (ui_disks_shown()) { ui_disks_view(); return; }
    if (ui_seeds_shown()) { ui_seeds_view(); return; }
    const char *label = T.tool == TOOL_COMPARE ? "Compare folders" : T.tool == TOOL_DUPES ? "Duplicate files" : "Disk map";
    if (!L.liquid) {
        bare_column(.id = BARE_ID("tool_ws"), .width = BARE_GROW, .height = BARE_GROW, .color = L.panel,
                    .a11y = { .role = BARE_ROLE_PANE, .label = label }) {
            view_body();
        }
        return;
    }
    bare_column(.id = BARE_ID("tool_ws"), .width = BARE_GROW, .height = BARE_GROW, .radius = L.radius, .clip = true,
                .glass = L.glass_panel, .color = L.panel, .border = 1, .border_color = L.panel_edge,
                .shadow = L.panel_shadow, .animate = L.panel_anim, .pad = { 6, 4, 4, 4 },
                .a11y = { .role = BARE_ROLE_PANE, .label = label }) {
        view_body();
    }
}

/* The keys while a tool shows (no field has the focus). True when one was used. */
bool ui_tools_keys(void) {
    if (ui_safety_keys()) return true;
    if (ui_safety_shown()) return false;
    if (ui_clean_shown()) return ui_clean_keys();
    if (ui_library_shown()) return ui_library_keys();
    if (ui_games_shown()) return ui_games_keys();
    if (ui_disks_shown()) return ui_disks_keys();
    if (ui_seeds_shown()) return ui_seeds_keys();
    if (!ui_tools_shown() || T.sheet != SH_NONE) return false;
    if (bare_key_pressed(BARE_KEY_ESCAPE)) { close_tool_user(); return true; }
    if (bare_key_pressed(BARE_KEY_F5) && !work_busy() && T.phase == PH_IDLE) {
        if (T.tool == TOOL_COMPARE) run_compare();
        else if (T.tool == TOOL_DUPES) run_dupes();
        else ui_cmd(UC_MAP_SCAN, active_tab());
        return true;
    }
    if (T.tool == TOOL_MAP) {
        if (!T.snap || T.zoom_idx >= T.snap->node_count) return false;
        if (ui_dnd_active()) return true;
        bool ctrl = bare_key_down(BARE_KEY_CTRL), shift = bare_key_down(BARE_KEY_SHIFT);
        if (ctrl && bare_key_pressed(BARE_KEY_V)) {
            uint32_t target = T.pick_idx != TREE_NONE && T.pick_idx < T.snap->node_count ? T.pick_idx : T.zoom_idx;
            if (T.snap->nodes[target].group != 0) target = T.snap->nodes[target].parent;
            if (target != TREE_NONE) map_item_action(target, UC_PASTE);
            return true;
        }
        if (T.pick_idx != TREE_NONE && T.pick_idx < T.snap->node_count && T.snap->nodes[T.pick_idx].group != 9) {
            const TreeNode *pn = &T.snap->nodes[T.pick_idx];
            if (!ctrl && !shift && bare_key_pressed(BARE_KEY_SPACE) && pn->group != 0) {
                map_item_action(T.pick_idx, UC_QUICK);
                return true;
            }
            int cmd = -1;
            if (ctrl && bare_key_pressed(BARE_KEY_C)) cmd = shift ? UC_COPY_PATH : UC_COPY;
            else if (ctrl && bare_key_pressed(BARE_KEY_X)) cmd = UC_CUT;
            else if (bare_key_pressed(BARE_KEY_F2)) cmd = UC_RENAME;
            else if (bare_key_pressed(BARE_KEY_DELETE)) cmd = shift ? UC_DELETE_PERMANENT : UC_DELETE;
            else if (bare_key_down(BARE_KEY_ALT) && bare_key_pressed(BARE_KEY_ENTER)) cmd = UC_PROPERTIES;
            else if ((shift && bare_key_pressed(BARE_KEY_F10)) || ui_menu_key()) cmd = 0;
            if (cmd >= 0) { map_item_action(T.pick_idx, cmd); return true; }
        }
        if (bare_key_pressed(BARE_KEY_BACKSPACE)) return ui_cmd(UC_MAP_UP, active_tab());
        if (bare_key_pressed(BARE_KEY_HOME)) return ui_cmd(UC_MAP_RESET, active_tab());
        if (bare_key_pressed(BARE_KEY_ENTER)) {
            if (ctrl) return ui_cmd(UC_MAP_REVEAL, active_tab());
            if (T.pick_idx != TREE_NONE && T.pick_idx < T.snap->node_count) {
                map_activate(T.pick_idx);
                return true;
            }
            return ui_cmd(UC_MAP_ZOOM, active_tab());
        }
        if (bare_key_down(BARE_KEY_ALT)) return false;   /* Alt and an arrow go through the history or open a pane */
        bool next = bare_key_pressed(BARE_KEY_RIGHT) || bare_key_pressed(BARE_KEY_DOWN);
        if (T.file_view) {
            if (T.matches && (next || bare_key_pressed(BARE_KEY_LEFT) || bare_key_pressed(BARE_KEY_UP))) {
                if (T.cursor < 0) T.cursor = next ? 0 : T.matches - 1;
                else T.cursor = (T.cursor + (next ? 1 : T.matches - 1)) % T.matches;
                T.pick_idx = T.filtered[T.cursor];
                bare_scroll_to(BARE_ID("map_files"), -1, (float)(T.cursor > 4 ? T.cursor - 4 : 0) * ROW_H, true);
                return true;
            }
            return false;
        }
        if (T.ntile && (next || bare_key_pressed(BARE_KEY_LEFT) || bare_key_pressed(BARE_KEY_UP))) {
            int i = 0;
            while (i < T.ntile && T.tiles[i].idx != T.pick_idx) i++;
            if (i == T.ntile) i = next ? 0 : T.ntile - 1;
            else i = (i + (next ? 1 : T.ntile - 1)) % T.ntile;
            T.pick_idx = T.tiles[i].idx;
            return true;
        }
    }
    return false;
}

bool ui_tools_sheet_open(void) { return T.sheet != SH_NONE || ui_safety_sheet_open() || ui_clean_sheet_open() || ui_library_sheet_open() || ui_games_sheet_open() ||
                                            ui_seeds_sheet_open() || ui_disks_sheet_open(); }

#define SHEET(idv, lbl, w)                                                                                          \
    bare_stack(.id = BARE_ID(idv "_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,       \
               .a11y = { .role = BARE_ROLE_DIALOG, .label = (lbl) }, .align = BARE_CENTER,                          \
               .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110))                                                     \
        bare_column(.id = BARE_ID(idv), .width = (w), .padding = 22, .gap = 10, .radius = L.liquid ? 26.0f : 8.0f,   \
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },                                            \
                    .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar, .border = 1, .border_color = L.edge,      \
                    .shadow = L.float_shadow, .animate = L.ui)

static void para(const char *s, BareColor c) {
    bare_text(s, .font = app.font, .size = L.font, .color = c, .shadow = L.text_shadow);
}

static void sync_sheet(void) {
    static bool was_down;
    bool down = bare_key_down(BARE_KEY_ESCAPE);
    bool esc = down && !was_down;
    was_down = down;
    if (esc) { T.sheet = SH_NONE; return; }
    Totals tt = totals();
    SHEET("cmp_sync_sheet", "Sync the folders", 520) {
        bare_row(.gap = 10, .align = BARE_CENTER) {
            ui_icon(IC_REFRESH, 18, L.accent);
            bare_text("Sync the folders", .font = app.font, .size = 17, .weight = BARE_SEMIBOLD, .color = L.text,
                      .shadow = L.text_shadow);
        }
        char a[32], b[32], line[300];
        fmt_size(a, sizeof a, tt.bytes_right);
        fmt_size(b, sizeof b, tt.bytes_left);
        if (tt.to_right) {
            snprintf(line, sizeof line, tt.to_right == 1 ? "Copy %d item (%s) to the right." : "Copy %d items (%s) to the right.", tt.to_right, a);
            para(line, L.text);
        }
        if (tt.to_left) {
            snprintf(line, sizeof line, tt.to_left == 1 ? "Copy %d item (%s) to the left." : "Copy %d items (%s) to the left.", tt.to_left, b);
            para(line, L.text);
        }
        if (tt.del_right || tt.del_left) {
            snprintf(line, sizeof line, tt.del_right == 1 ? "Delete %d item on the right and %d on the left."
                                                          : "Delete %d items on the right and %d on the left.", tt.del_right, tt.del_left);
            para(line, L.text);
        }
        para("Replaced and deleted items go to the " W_BIN " first, so you can undo the whole sync.", L.muted);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            bool cancel = ui_button(BARE_ID("cmp_sync_cancel"), 0, "Cancel", true, false).clicked;
            bool ok = ui_button(BARE_ID("cmp_sync_ok"), IC_REFRESH, "Sync", true, true).clicked;
            if (cancel) T.sheet = SH_NONE;
            else if (ok) { T.sheet = SH_NONE; sync_start(); }
        }
    }
}

void ui_tools_sheet(void) {
    ui_safety_sheet();
    ui_clean_sheet();
    ui_library_sheet();
    ui_games_sheet();
    ui_disks_sheet();
    ui_seeds_sheet();
    if (T.sheet == SH_SYNC) {
        if (!ui_tools_shown() || T.tool != TOOL_COMPARE) T.sheet = SH_NONE;
        else sync_sheet();
    }
}

/* ---- the commands -------------------------------------------------------------------------------------------- */

bool ui_tools_run(int id, Tab *t, const wchar_t *a, const wchar_t *b) {
    switch (id) {
    case UC_COMPARE: return a && b && ui_tools_compare(t, a, b);
    case UC_DUPLICATES: return a && ui_tools_dupes(t, a);
    case UC_DISKMAP: return a && ui_tools_map(t, a);
    case UC_MAP_FILES: case UC_MAP_LESS: case UC_MAP_MORE: case UC_MAP_CLEAN:
    case UC_MAP_UP: case UC_MAP_RESET: case UC_MAP_REVEAL: case UC_MAP_ZOOM: case UC_MAP_SCAN:
        if (T.tool != TOOL_MAP || !t || t->uid != T.tab) return false;
        if (id == UC_MAP_SCAN) {
            free(T.clean_dir);   /* scan for the space to clean again too */
            T.clean_dir = NULL;
            run_map();
        }
        else if (!T.snap) return false;
        else map_action(id);
        return true;
    default: return false;
    }
}
