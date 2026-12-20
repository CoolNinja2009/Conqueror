/* ui_tools.c: the tool views of a tab (docs/plans/m14-compare.md): Compare folders (with the sync preview), Duplicate
 * files and Disk map. A tool shows in place of the folder view of one tab; the tab keeps its folder.
 *
 * One worker thread runs the compare, the duplicate search or the sizes of the map (compare.c, dupes.c,
 * dirsize.c). The UI thread never waits for the disk. A sync and its undo run through the transfer engine (ops.h)
 * on the UI thread's frame, one step after the other: first the Recycle Bin, then the copies. */
#include "app.h"
#include "compare.h"
#include "diskmap.h"
#include "dirsize.h"
#include "dupes.h"
#include "ops.h"
#include "sizes.h"
#include "ui_commands.h"
#include "ui_safety.h"
#include "util.h"
#include "plat/plat.h"
#include "plat/plat_fileop.h"
#include "plat/plat_ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ROW_H 30
#define MAP_MAX 300           /* the most rectangles of a map; the smaller items are one "Other items" rectangle */
#define DASH "\xE2\x80\x94"

typedef enum Tool { TOOL_NONE, TOOL_COMPARE, TOOL_DUPES, TOOL_MAP } Tool;

typedef struct MapItem {
    wchar_t *name;
    uint64_t size;
    bool dir, sized;
    uint8_t group;            /* the color: 0 folder, then the kinds of file */
} MapItem;

/* One run of the worker. The worker owns it until done is set; then the UI thread takes it. A map run publishes
 * its items early (under lock) and fills in the sizes of the folders one by one. */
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
    PlatLock lock;
    MapItem *items;
    int nitems;
    volatile long rev;
} Work;

/* The undo of a sync: the copies go to the Recycle Bin, then the old items come back. */
typedef struct SyncUndo {
    wchar_t **copies;
    OpsId *ids;
    int ncopies;
    wchar_t **from, **recycled;
    int nrec;
} SyncUndo;

enum { SH_NONE, SH_SYNC };
enum { PH_IDLE, PH_RECYCLE, PH_COPY, PH_UNDO_RECYCLE };

static struct {
    Tool tool;
    uint32_t tab;
    wchar_t *tab_path;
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
    /* map */
    wchar_t *map_dir;
    int hover;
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

static uint8_t group_of(const wchar_t *name) {
    static const struct { uint8_t g; const wchar_t *ext; } kinds[] = {
        { 1, L"mp4 mkv webm mov avi m4v ts wmv mpg mpeg flv" },
        { 2, L"mp3 m4a flac wav ogg opus aac wma" },
        { 3, L"jpg jpeg png gif webp avif bmp tif tiff heic raw cr2 nef arw dng psd" },
        { 4, L"zip 7z rar tar gz tgz xz bz2 zst iso img cab vhd vhdx" },
        { 5, L"pdf epub doc docx xls xlsx ppt pptx odt ods txt csv rtf md" },
        { 6, L"exe msi dll sys msix appx apk" },
    };
    const wchar_t *dot = wcsrchr(name, L'.');
    if (!dot || !dot[1] || wcslen(dot + 1) > 8) return 7;
    wchar_t ext[12];
    size_t n = 0;
    for (const wchar_t *p = dot + 1; *p && n < 10; p++) ext[n++] = (wchar_t)towlower(*p);
    ext[n] = 0;
    for (size_t k = 0; k < countof(kinds); k++) {
        const wchar_t *s = kinds[k].ext;
        while (*s) {
            const wchar_t *e = wcschr(s, L' ');
            size_t len = e ? (size_t)(e - s) : wcslen(s);
            if (len == n && !wcsncmp(s, ext, n)) return kinds[k].g;
            s += len;
            while (*s == L' ') s++;
        }
    }
    return 7;
}

static wchar_t *join2(const wchar_t *dir, const wchar_t *name) {
    size_t a = wcslen(dir), b = wcslen(name);
    wchar_t *p = malloc((a + b + 2) * sizeof *p);
    if (!p) return NULL;
    wmemcpy(p, dir, a);
    size_t k = a;
    if (k && p[k - 1] != L'\\') p[k++] = L'\\';
    wmemcpy(p + k, name, b + 1);
    return p;
}

static void map_run(Work *w) {
    wchar_t *api = malloc(32768 * sizeof *api);
    if (!api) return;
    path_for_api(api, 32768, w->a);
    PlatDir *d = plat_dir_open(api, PLAT_DIR_LARGE_FETCH);
    free(api);
    if (!d) return;
    MapItem *items = NULL;
    int n = 0, cap = 0;
    PlatDirEntry e;
    while (plat_dir_next(d, &e)) {
        if (!wcscmp(e.name, L".") || !wcscmp(e.name, L"..")) continue;
        bool dir = (e.attrs & PLAT_ATTR_DIRECTORY) != 0;
        if ((e.attrs & PLAT_ATTR_REPARSE_POINT) && plat_reparse_is_name_surrogate(e.reparse_tag)) continue;
        if (n == cap) {
            int nc = cap ? cap * 2 : 64;
            MapItem *ni = realloc(items, (size_t)nc * sizeof *ni);
            if (!ni) break;
            items = ni;
            cap = nc;
        }
        MapItem *m = &items[n];
        memset(m, 0, sizeof *m);
        m->name = w_dup(e.name);
        if (!m->name) break;
        m->dir = dir;
        m->size = dir ? 0 : e.size;
        m->sized = !dir;
        m->group = dir ? 0 : group_of(e.name);
        if (dir) {
            wchar_t *p = join2(w->a, e.name);
            SizeInfo si;
            if (p && sizes_get_path(p, &si) && si.has_total && (si.state == SIZE_COMPLETE || si.state == SIZE_PARTIAL)) {
                m->size = si.bytes;
                m->sized = true;
            }
            free(p);
        }
        n++;
    }
    plat_dir_close(d);
    plat_lock(&w->lock);
    w->items = items;
    w->nitems = n;
    w->ok = true;
    plat_unlock(&w->lock);
    plat_atomic_inc(&w->rev);
    app_wake();
    /* the folders without a total: the folder-size scanner, one after the other */
    for (int i = 0; i < n && !plat_atomic_get(&w->cancel); i++) {
        plat_lock_shared(&w->lock);
        bool need = !items[i].sized;
        wchar_t *p = need ? join2(w->a, items[i].name) : NULL;
        plat_unlock_shared(&w->lock);
        if (!need || !p) { free(p); continue; }
        DirSize ds;
        DirSizeStatus st = dirsize_scan(p, &w->cancel, NULL, NULL, &ds);
        free(p);
        if (st == DIRSIZE_CANCELLED) break;
        plat_lock(&w->lock);
        items[i].size = st == DIRSIZE_OK ? ds.bytes : 0;
        items[i].sized = true;
        plat_unlock(&w->lock);
        w->n1 = (uint64_t)i + 1;
        plat_atomic_inc(&w->rev);
        app_wake();
    }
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
    case TOOL_MAP: map_run(w); break;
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
    for (int i = 0; i < w->nitems; i++) free(w->items[i].name);
    free(w->items);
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
    plat_lock_init(&w->lock);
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

static void close_tool(void) {
    if (T.phase != PH_IDLE) return;   /* a sync runs: the view stays until it ends */
    work_stop();
    clear_results();
    T.tool = TOOL_NONE;
    T.tab = 0;
    free(T.tab_path);
    T.tab_path = NULL;
    T.sheet = SH_NONE;
}

static bool open_tool(Tab *t, Tool kind) {
    if (!t || t->kind != LOC_DIR || !t->path) { app_toast("Open a folder first."); return false; }
    if (T.phase != PH_IDLE) { app_toast("Wait for the sync to end."); return false; }
    close_tool();
    ui_clean_close();   /* the Clean screen would hide the tool */
    T.tool = kind;
    T.tab = t->uid;
    T.tab_path = w_dup(t->path);
    T.sel = -1;
    T.hover = -1;
    app_end_edit();
    return true;
}

bool ui_tools_shown(void) {
    if (ui_safety_shown()) return true;   /* the Recycle Bin and Previous Versions views (ui_safety.c) */
    if (ui_clean_shown()) return true;    /* the Clean screen (ui_clean.c) */
    Tab *t = active_tab();
    return T.tool != TOOL_NONE && t && t->uid == T.tab;
}

static void set_str(wchar_t **dst, const wchar_t *src) {
    wchar_t *n = w_dup(src);
    if (!n) return;
    free(*dst);
    *dst = n;
}

static void run_compare(void) {
    clear_results();
    if (!work_start(TOOL_COMPARE, T.left, T.right, T.content ? CMP_CONTENT : 0)) app_toast("Conqueror could not start the compare.");
}

static void run_dupes(void) {
    clear_results();
    if (!work_start(TOOL_DUPES, T.root, NULL, 0)) app_toast("Conqueror could not start the search.");
}

static void run_map(void) {
    T.hover = -1;
    if (!work_start(TOOL_MAP, T.map_dir, NULL, 0)) app_toast("Conqueror could not read the folder.");
}

bool ui_tools_compare(Tab *t, const wchar_t *left, const wchar_t *right) {
    if (!_wcsicmp(left, right)) { app_toast("Select two different folders."); return false; }
    uint32_t la = plat_attrs(left), ra = plat_attrs(right);
    if (la == PLAT_ATTR_INVALID || !(la & PLAT_ATTR_DIRECTORY) || ra == PLAT_ATTR_INVALID || !(ra & PLAT_ATTR_DIRECTORY)) {
        app_toast("Conqueror can compare two folders only. One of them does not exist.");
        return false;
    }
    if (!open_tool(t, TOOL_COMPARE)) return false;
    set_str(&T.left, left);
    set_str(&T.right, right);
    T.mode = CMP_UPDATE_RIGHT;
    run_compare();
    return true;
}

bool ui_tools_dupes(Tab *t, const wchar_t *root) {
    if (!open_tool(t, TOOL_DUPES)) return false;
    set_str(&T.root, root);
    run_dupes();
    return true;
}

bool ui_tools_map(Tab *t, const wchar_t *root) {
    if (!open_tool(t, TOOL_MAP)) return false;
    set_str(&T.map_dir, root);
    run_map();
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
            if (plat_attrs(T.dup.files[i].path) == PLAT_ATTR_INVALID) { free(T.dup.files[i].path); continue; }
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
        if (!w->ok) app_toast("Conqueror could not read one of the folders.");
        T.cmp = w->cmp;
        memset(&w->cmp, 0, sizeof w->cmp);
        T.have = w->ok;
        cmp_set_mode(&T.cmp, T.mode);
        filter_rows();
    } else if (w->kind == TOOL_DUPES) {
        if (!w->ok) app_toast("Conqueror could not read the folder.");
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

static void su_run(void *ctx) {
    if (T.undo) { su_free(ctx); app_toast("An undo runs now. Try again when it ends."); return; }
    T.undo = ctx;   /* the frame starts it when nothing else runs */
}

static void after_sync(void) {
    sizes_invalidate_path(T.left);
    sizes_invalidate_path(T.right);
    for (int i = 0; i < app.tab_count; i++) {
        Tab *t = app.tabs[i];
        if (t && t->kind == LOC_DIR && t->path && t->uid != T.tab) tab_reload(t, true);
    }
    if (T.tool == TOOL_COMPARE) run_compare();
}

static void sync_finish(void) {
    SyncUndo *u = T.su;
    T.su = NULL;
    int copied = u ? u->ncopies : 0, recycled = u ? u->nrec : 0, wanted = T.plan.n_copy;
    cmp_plan_free(&T.plan);
    T.phase = PH_IDLE;
    if (u && (u->ncopies || u->nrec)) ui_undo_custom("the sync", su_run, su_drop, u);
    else su_free(u);
    if (copied < wanted)
        app_toast("Sync: %d of %d items copied, %d to the Recycle Bin. Items that were in the way stayed. Ctrl+Z undoes it.",
                  copied, wanted, recycled);
    else app_toast("Sync done: %d items copied, %d to the Recycle Bin. Ctrl+Z undoes it.", copied, recycled);
    after_sync();
}

static void sync_copy(void) {
    if (!T.plan.n_copy) { sync_finish(); return; }
    for (int i = 0; i < T.plan.n_copy; i++) plat_make_dirs(T.plan.dst_dir[i]);   /* a folder of the other side */
    T.job = ops_transfer((const wchar_t *const *)T.plan.src, (const wchar_t *const *)T.plan.dst_dir,
                         (const wchar_t *const *)T.plan.dst_name, T.plan.n_copy, false, OPS_SKIP, plat_ui_owner(), wake_ui);
    if (!T.job) { app_toast("Conqueror could not start the copy."); sync_finish(); return; }
    T.phase = PH_COPY;
}

static void sync_start(void) {
    if (T.phase != PH_IDLE || !T.have) return;
    if (!cmp_plan(&T.cmp, T.left, T.right, &T.plan)) { app_toast("Conqueror could not make the plan of the sync."); return; }
    if (!T.plan.n_copy && !T.plan.n_recycle) { cmp_plan_free(&T.plan); app_toast("Nothing to sync."); return; }
    T.su = calloc(1, sizeof *T.su);
    if (!T.su) { cmp_plan_free(&T.plan); return; }
    if (!T.plan.n_recycle) { sync_copy(); return; }
    T.job = ops_delete((const wchar_t *const *)T.plan.recycle, T.plan.n_recycle, true, plat_ui_owner(), wake_ui);
    if (!T.job) { app_toast("Conqueror could not start the sync."); su_free(T.su); T.su = NULL; cmp_plan_free(&T.plan); return; }
    T.phase = PH_RECYCLE;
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
    int removed = u->ncopies;
    su_free(u);
    T.undo = NULL;
    T.phase = PH_IDLE;
    if (!left) app_toast("Undid the sync: %d copies to the Recycle Bin, %d items back.", removed, back);
    else app_toast("Undid the sync: %d items back. %d stay in the Recycle Bin (their names are in use, or they are not there).",
                   back, left);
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
        ops_free(T.job);
        T.job = NULL;
        if (aborted) { sync_finish(); return; }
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
        sync_finish();
    }
}

/* ---- the frame ----------------------------------------------------------------------------------------------- */

void ui_tools_frame(void) {
    ui_safety_frame();
    step_sync();
    if (T.tool == TOOL_NONE) return;
    Tab *t = app_tab_by_uid(T.tab);
    if (!t || t->kind != LOC_DIR || !t->path || !T.tab_path || _wcsicmp(t->path, T.tab_path)) { close_tool(); return; }
    take_result();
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
    free(T.tab_path);
    free(T.left);
    free(T.right);
    free(T.root);
    free(T.map_dir);
    memset(&T, 0, sizeof T);
}

/* ---- drawing helpers ----------------------------------------------------------------------------------------- */

static void text(const char *s, BareColor c, float w) {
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
        if (ui_icon_button(BARE_ID("tool_close"), IC_CLOSE, T.phase == PH_IDLE, "Close (Esc)").clicked) close_tool();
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
    snprintf(sub, sizeof sub, "Left: %s    Right: %s", l, r);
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
        snprintf(line, sizeof line, "Comparing... %llu items", (unsigned long long)T.w->n1);
        progress_line(line, -1, true);
    } else if (syncing) {
        OpsProgress p = { 0 };
        if (T.job) ops_progress(T.job, &p);
        progress_line(T.phase == PH_COPY ? "Copying..." : T.phase == PH_RECYCLE ? "Moving the old items to the Recycle Bin..."
                                                                                  : "Undoing the sync...",
                      (float)p.fraction, T.phase != PH_UNDO_RECYCLE);
    } else if (T.have) {
        char line[400];
        snprintf(line, sizeof line, "%d same, %d left only, %d right only, %d newer on the left, %d newer on the right, %d different%s",
                 T.cmp.counts[CMP_SAME], T.cmp.counts[CMP_LEFT_ONLY], T.cmp.counts[CMP_RIGHT_ONLY], T.cmp.counts[CMP_LEFT_NEWER],
                 T.cmp.counts[CMP_RIGHT_NEWER], T.cmp.counts[CMP_DIFFERENT] + T.cmp.counts[CMP_TYPE],
                 T.cmp.skipped ? ". Some folders could not be read." : "");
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
                if (T.cmp.count) small("Select \"Show same items\" to see them.", L.muted);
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
    if (!_wcsnicmp(path, root, n)) { p = path + n; while (*p == L'\\') p++; }
    u8_from_w(out, sizeof out, p, -1);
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
        static const char *stage[] = { "Listing the files...", "Reading the start of the files...", "Reading the files...",
                                       "Checking the bytes..." };
        long s = T.w->stage;
        char line[128];
        if (s == DUP_LIST) snprintf(line, sizeof line, "%s %llu", stage[0], (unsigned long long)T.w->n1);
        else snprintf(line, sizeof line, "%s", stage[s >= 0 && s <= 3 ? s : 0]);
        float f = T.w->n2 ? (float)((double)T.w->n1 / (double)T.w->n2) : -1.0f;
        progress_line(line, s == DUP_HEAD ? f : -1.0f, true);
    } else if (T.have) {
        char w[32], line[256];
        fmt_size(w, sizeof w, T.dup.waste);
        snprintf(line, sizeof line, "%d groups, %d files. Deleting all but one of each frees %s. %llu files searched.%s",
                 T.dup.ngroups, T.dup.nfiles, w, (unsigned long long)T.dup.scanned,
                 T.dup.skipped ? " Some files or folders could not be read." : "");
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
                    if (ui_icon_button(BARE_IDI("dup_show", v), IC_FOLDER, true, "Show in its folder").clicked) {
                        const wchar_t *p = f->path;
                        ui_cmd_on(UC_LOCATE, active_tab(), &p, 1);
                    }
                }
            }
        }
    }
}

/* ---- disk map ------------------------------------------------------------------------------------------------ */

static BareColor group_color(uint8_t g, bool hot) {
    static const uint8_t c[8][3] = { { 74, 128, 214 }, { 150, 95, 210 }, { 214, 92, 140 }, { 70, 170, 110 },
                                     { 222, 140, 60 }, { 50, 160, 170 }, { 200, 80, 70 }, { 120, 126, 138 } };
    const uint8_t *k = c[g < 8 ? g : 7];
    int add = hot ? 30 : 0;
    return BARE_RGBA((uint8_t)(k[0] + add > 255 ? 255 : k[0] + add), (uint8_t)(k[1] + add > 255 ? 255 : k[1] + add),
                     (uint8_t)(k[2] + add > 255 ? 255 : k[2] + add), 255);
}

typedef struct Cell { int item; uint64_t size; } Cell;
static int by_cell(const void *a, const void *b) {
    const Cell *x = a, *y = b;
    return x->size < y->size ? 1 : x->size > y->size ? -1 : 0;
}

static void map_go(const wchar_t *dir) {
    set_str(&T.map_dir, dir);
    run_map();
}

static void map_view(void) {
    char dir[1024];
    path_u8(T.map_dir, dir, sizeof dir);
    title_bar(IC_TILES, "Disk map", dir);
    Work *w = T.w;
    bool busy = work_busy();
    /* the items, the largest first; the smallest are one "Other items" cell */
    int n = 0, pending = 0;
    uint64_t total = 0;
    Cell *cells = NULL;
    if (w) {
        plat_lock_shared(&w->lock);
        cells = w->nitems ? malloc((size_t)(w->nitems + 1) * sizeof *cells) : NULL;
        for (int i = 0; cells && i < w->nitems; i++) {
            cells[n++] = (Cell){ i, w->items[i].size };
            total += w->items[i].size;
            if (!w->items[i].sized) pending++;
        }
        plat_unlock_shared(&w->lock);
    }
    if (n) qsort(cells, (size_t)n, sizeof *cells, by_cell);
    int shown = n;
    if (n > MAP_MAX) {
        uint64_t rest = 0;
        for (int i = MAP_MAX; i < n; i++) rest += cells[i].size;
        cells[MAP_MAX] = (Cell){ -1, rest };
        shown = MAP_MAX + 1;
    }
    /* clicks act after the drawing (a return inside a box would leave the box open) */
    wchar_t *go = NULL;       /* a folder for the map */
    wchar_t *open = NULL;     /* a folder to open in the tab */
    bare_row(.width = BARE_GROW, .gap = 6, .align = BARE_CENTER, .pad = { 2, 14, 6, 14 }) {
        wchar_t parent[PLAT_PATH_MAX];
        bool up = T.map_dir && path_parent(T.map_dir, parent, PLAT_PATH_MAX);
        if (ui_button(BARE_ID("map_up"), IC_UP, "Up", up, false).clicked && up) go = w_dup(parent);
        if (ui_button(BARE_ID("map_open"), IC_OPEN, "Open this folder in the tab", T.map_dir != NULL, false).clicked)
            open = w_dup(T.map_dir);
        char sz[32], line[200];
        fmt_size(sz, sizeof sz, total);
        if (pending) snprintf(line, sizeof line, "%s so far. %d folders to measure.", sz, pending);
        else snprintf(line, sizeof line, "%s in %d items.", sz, n);
        bare_box(.width = 8);
        small(line, L.muted);
        bare_box(.width = BARE_GROW);
        if (ui_icon_button(BARE_ID("map_again"), IC_REFRESH, !busy, "Measure again (F5)").clicked) run_map();
    }
    /* the hover line */
    char hover[1200] = "Select a folder to see its map. Double-click a folder to open it in the tab.";
    if (w && T.hover >= 0) {
        plat_lock_shared(&w->lock);
        if (T.hover < w->nitems) {
            char nm[1024], sz[32];
            u8_from_w(nm, sizeof nm, w->items[T.hover].name, -1);
            fmt_size(sz, sizeof sz, w->items[T.hover].size);
            snprintf(hover, sizeof hover, "%s: %s%s", nm, sz, w->items[T.hover].sized ? "" : " (measuring)");
            if (total) {
                char pc[32];
                snprintf(pc, sizeof pc, " (%.1f%%)", 100.0 * (double)w->items[T.hover].size / (double)total);
                strncat(hover, pc, sizeof hover - strlen(hover) - 1);
            }
        }
        plat_unlock_shared(&w->lock);
    }
    bare_row(.width = BARE_GROW, .pad = { 0, 14, 6, 14 }) { small(hover, L.muted); }
    int new_hover = -1;
    bare_column(.width = BARE_GROW, .height = BARE_GROW, .pad = { 0, 14, 12, 14 })
    bare_stack(.id = BARE_ID("map_area"), .width = BARE_GROW, .height = BARE_GROW, .clip = true, .radius = 6,
               .color = L.field, .a11y = { .role = BARE_ROLE_GROUP, .label = "Disk map" }) {
        BareRect area = bare_this().rect;
        if (shown && total && area.w > 20 && area.h > 20) {
            uint64_t *sizes = malloc((size_t)shown * sizeof *sizes);
            MapRect *rects = malloc((size_t)shown * sizeof *rects);
            if (sizes && rects) {
                for (int i = 0; i < shown; i++) sizes[i] = cells[i].size;
                diskmap_layout(sizes, shown, (MapRect){ 0, 0, area.w, area.h }, rects);
                plat_lock_shared(&w->lock);
                for (int i = 0; i < shown; i++) {
                    MapRect r = rects[i];
                    if (r.w < 1 || r.h < 1) continue;
                    int item = cells[i].item;
                    const MapItem *m = item >= 0 && item < w->nitems ? &w->items[item] : NULL;
                    char nm[512];
                    if (m) u8_from_w(nm, sizeof nm, m->name, -1);
                    else snprintf(nm, sizeof nm, "Other items");
                    bool hot = T.hover == item && item >= 0;
                    bare_stack(.id = BARE_IDI("map_cell", item + 1), .position = BARE_ABSOLUTE, .x = r.x + 1, .y = r.y + 1,
                               .width = r.w - 2 > 0 ? r.w - 2 : 1, .height = r.h - 2 > 0 ? r.h - 2 : 1, .radius = 3, .clip = true,
                               .color = group_color(m ? m->group : 7, hot), .pad = { 4, 6, 4, 6 },
                               .a11y = { .role = BARE_ROLE_BUTTON, .label = nm }) {
                        BareState s = bare_this();
                        if (s.hovered && item >= 0) new_hover = item;
                        if (m && m->dir && s.double_clicked && !open) { free(go); go = NULL; open = join2(T.map_dir, m->name); }
                        else if (m && m->dir && s.clicked && !go && !open) go = join2(T.map_dir, m->name);
                        if (r.w > 44 && r.h > 32) {
                            char sz[32];
                            fmt_size(sz, sizeof sz, cells[i].size);
                            bare_column(.gap = 0) {
                                bare_text(nm, .font = app.font, .size = 12.0f, .color = BARE_RGBA(255, 255, 255, 240), .nowrap = true,
                                          .ellipsis = true);
                                bare_text(sz, .font = app.font, .size = 11.0f, .color = BARE_RGBA(255, 255, 255, 190), .nowrap = true);
                            }
                        }
                    }
                }
                plat_unlock_shared(&w->lock);
            }
            free(sizes);
            free(rects);
        } else if (!busy && w && w->ok && !n) {
            bare_column(.width = BARE_GROW, .height = BARE_GROW, .align = BARE_CENTER, .justify = BARE_CENTER) {
                text("This folder is empty.", L.muted, 0);
            }
        }
    }
    T.hover = new_hover;
    free(cells);
    if (open) {
        Tab *t = app_tab_by_uid(T.tab);
        close_tool();
        if (t) tab_go(t, LOC_DIR, open, NULL);
    } else if (go) {
        map_go(go);
    }
    free(open);
    free(go);
}

/* ---- the view, the keys and the sheet ------------------------------------------------------------------------ */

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
    const char *label = T.tool == TOOL_COMPARE ? "Compare folders" : T.tool == TOOL_DUPES ? "Duplicate files" : "Disk map";
    if (!L.liquid) {
        bare_column(.id = BARE_ID("tool_ws"), .width = BARE_GROW, .height = BARE_GROW, .color = L.panel,
                    .a11y = { .role = BARE_ROLE_PANE, .label = label }) {
            view_body();
        }
        return;
    }
    bare_column(.id = BARE_ID("tool_ws"), .width = BARE_GROW, .height = BARE_GROW, .radius = L.radius, .clip = true,
                .glass = L.glass_panel, .color = L.panel, .border = 1, .border_color = L.hairline,
                .shadow = L.float_shadow, .animate = L.panel_anim, .pad = { 6, 4, 4, 4 },
                .a11y = { .role = BARE_ROLE_PANE, .label = label }) {
        view_body();
    }
}

/* The keys while a tool shows (no field has the focus). True when one was used. */
bool ui_tools_keys(void) {
    if (ui_safety_keys()) return true;
    if (ui_safety_shown()) return false;
    if (ui_clean_shown()) return ui_clean_keys();
    if (!ui_tools_shown() || T.sheet != SH_NONE) return false;
    if (bare_key_pressed(BARE_KEY_ESCAPE)) { close_tool(); return true; }
    if (bare_key_pressed(BARE_KEY_F5) && !work_busy() && T.phase == PH_IDLE) {
        if (T.tool == TOOL_COMPARE) run_compare();
        else if (T.tool == TOOL_DUPES) run_dupes();
        else run_map();
        return true;
    }
    if (T.tool == TOOL_MAP && bare_key_pressed(BARE_KEY_BACKSPACE)) {
        wchar_t parent[PLAT_PATH_MAX];
        if (T.map_dir && path_parent(T.map_dir, parent, PLAT_PATH_MAX)) map_go(parent);
        return true;
    }
    return false;
}

bool ui_tools_sheet_open(void) { return T.sheet != SH_NONE || ui_safety_sheet_open() || ui_clean_sheet_open(); }

#define SHEET(idv, lbl, w)                                                                                          \
    bare_stack(.id = BARE_ID(idv "_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,       \
               .a11y = { .role = BARE_ROLE_DIALOG, .label = (lbl) }, .align = BARE_CENTER,                          \
               .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110))                                                     \
        bare_column(.id = BARE_ID(idv), .width = (w), .padding = 22, .gap = 10, .radius = L.liquid ? 26.0f : 8.0f,   \
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },                                            \
                    .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar, .border = 1, .border_color = L.hairline,      \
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
        if (tt.to_right) { snprintf(line, sizeof line, "Copy %d items (%s) to the right.", tt.to_right, a); para(line, L.text); }
        if (tt.to_left) { snprintf(line, sizeof line, "Copy %d items (%s) to the left.", tt.to_left, b); para(line, L.text); }
        if (tt.del_right || tt.del_left) {
            snprintf(line, sizeof line, "Delete %d items on the right and %d on the left.", tt.del_right, tt.del_left);
            para(line, L.text);
        }
        para("Items that the sync replaces or deletes go to the Recycle Bin first. Ctrl+Z undoes all of the sync.", L.muted);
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
    default: return false;
    }
}
