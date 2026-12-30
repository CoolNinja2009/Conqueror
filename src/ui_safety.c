/* ui_safety.c: safety and recovery (ui_safety.h, docs/plans/m14-locked-files.md).
 *
 * - The "couldn't" sheet: items that failed because a program uses them (the Restart Manager names the programs,
 *   with Switch to and Close) or because of their permissions ("Try as administrator": ConquerorAdmin.exe does that
 *   one operation as an administrator). Retry runs the operation again for the failed items only.
 * - The Recycle Bin view (:recycle) and the Previous Versions view (:versions), in place of the folder of a tab.
 * - The cloud state glyph in the file list, and Always keep on this device / Free up space.
 *
 * Workers read the Recycle Bin and the versions, delete for good, close a program and run the elevated helper.
 * The UI thread never waits for them. A restore of a version runs through the transfer engine (ops.h): first the
 * item goes to the Recycle Bin, then the version is copied into its place, and Ctrl+Z undoes both. */
#include "ui_safety.h"
#include "ui_seeds.h"
#include "elevate.h"
#include "icons.h"
#include "ops.h"
#include "recover.h"
#include "ui_commands.h"
#include "util.h"
#include "plat/plat.h"
#include "plat/plat_fileop.h"
#include "plat/plat_safety.h"
#include "plat/plat_ui.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ROW_H 32
#define LISTED 8
#define MAX_LOCKERS 24
#define BIN_PAD_TOP    2.0f
#define BIN_PAD_BOTTOM 2.0f
#define BIN_PAD_LEFT   4.0f
#define BIN_PAD_RIGHT  4.0f
#define BIN_ROW_PAD_X  10.0f
#define BIN_CHECK_STRIP_W (BIN_PAD_LEFT + BIN_ROW_PAD_X + 16.0f + 6.0f) /* left gutter + checkbox + cushion */

enum { IC_CLOUD = 0xE753, IC_CLOUD_OK = 0xE930, IC_CLOUD_PIN = 0xEC61, IC_SYNC = 0xE895, IC_SHIELD = 0xEA18,
       IC_RESTORE_ITEM = 0xE7A7 };

typedef enum View { V_NONE, V_BIN, V_VER } View;
typedef enum Sheet { SH_NONE, SH_FAILED, SH_CLOSE, SH_PURGE, SH_EMPTY, SH_RESTORE } Sheet;
typedef enum WorkKind { WK_BIN, W_VER, W_PURGE, W_ADMIN, W_CLOSE, W_OPEN } WorkKind;
/* the steps of a restore of a version, and of the undos */
typedef enum Phase { PH_IDLE, PH_RV_RECYCLE, PH_RV_COPY, PH_UNDO_RV, PH_UNDO_BIN } Phase;

typedef struct Work {
    WorkKind kind;
    PlatAtomic done;
    PlatThread *th;
    wchar_t *a, *b;               /* bin: the folder (NULL: all); versions: the item; open: from, to */
    wchar_t *exe, *params;        /* admin */
    wchar_t **list;               /* purge: the items in the Recycle Bin */
    int n;
    uint32_t pid;                 /* close */
    uint64_t started;
    RbList bin;
    VerList ver;
    int failed;
    uint32_t error, code;
    /* W_ADMIN of ui_safety_restore_admin: list has the original paths */
    bool restore;
    void (*after)(void *ctx, const wchar_t *const *restored, int n);
    void (*drop)(void *ctx);
    void *ctx;
} Work;

/* The undo of a restore of a version: the restored file goes to the Recycle Bin, then the item comes back. */
typedef struct RvUndo { wchar_t *path, *recycled; char name[NAME_MAX_U8]; } RvUndo;
/* The undo of a restore from the Recycle Bin: the items go back to the Recycle Bin. */
typedef struct BinUndo { wchar_t **paths; int n; } BinUndo;

typedef enum BinDragMode { BD_NONE = 0, BD_CHECK, BD_BAND, BD_SWALLOW } BinDragMode;

typedef struct BinDrag {
    BinDragMode mode;
    bool active;          /* BD_BAND: moved far enough, the marquee box shows and selects */
    bool swallow;         /* suppress bin_row's .clicked on release */
    bool paint_val;       /* BD_CHECK: true checks swept rows, false unchecks them */
    bool ctrl, shift;     /* modifiers captured when the press began */
    bool pressed_empty;   /* BD_BAND: press began below the last row */
    int last_row;         /* BD_CHECK: last row painted */
    BareVec2 from;        /* BD_BAND: start point in content coordinates */
    bool *base;           /* BD_BAND: selection snapshot when Ctrl/Shift was held */
    int base_n;
} BinDrag;

static struct {
    View view;
    uint32_t tab, nav;
    wchar_t *under;               /* bin: the folder of the items shown, NULL: all */
    wchar_t *item;                /* versions: the file or folder */
    RbList bin;
    bool *mark;
    int anchor;                   /* bin: row anchor for Shift+click range selection (-1: none) */
    BinDrag drag;                 /* bin: checkbox paint-drag and marquee box state */
    VerList ver;
    bool loaded;
    Work *load, *act;
    /* the "couldn't" sheet */
    Sheet sheet;
    bool up;                      /* the Enter that opened the sheet is up, so the next one is an answer */
    UiSafeOp op;
    wchar_t **paths;
    uint32_t *errors;
    int n;
    wchar_t *target;
    ElevHow how;                  /* copy, move: when the name is taken */
    bool locked, denied, info_only;
    PlatLocker lockers[MAX_LOCKERS];
    int nlockers;
    int close_i;
    int ver_i;                    /* the version that the restore sheet asks about */
    /* a restore of a version, or an undo */
    Phase phase;
    OpsJob *job;
    wchar_t *rv_path, *rv_version, *rv_recycled;
    char rv_name[NAME_MAX_U8], rv_when[64];
    BinUndo *bu;
    /* the cloud folder of the last folder asked about */
    wchar_t *cloud_dir;
    bool cloud_in;
} S;

static void free_list(wchar_t **l, int n) {
    for (int i = 0; l && i < n; i++) free(l[i]);
    free(l);
}

/* The attributes of a path of any length, and an item back from the Recycle Bin to one. */
static uint32_t attrs_of(const wchar_t *path) {
    wchar_t api[ADDR_MAX + 16];
    path_for_api(api, countof(api), path);
    return plat_attrs(api);
}
static uint32_t put_back(const wchar_t *recycled, const wchar_t *to) {
    wchar_t api[ADDR_MAX + 16];
    path_for_api(api, countof(api), to);
    return plat_recycle_restore(recycled, api);
}

static void leaf8(char *out, int cap, const wchar_t *path) { u8_from_w(out, cap, path ? path_leaf(path) : L"", -1); }

static void path8(char *out, int cap, const wchar_t *path) { u8_from_w(out, cap, path ? path : L"", -1); }

/* ---- workers ------------------------------------------------------------------------------------------------- */

static unsigned work_main(void *arg) {
    Work *w = arg;
    switch (w->kind) {
    case WK_BIN: if (rb_list(w->a, &w->bin) < 0) w->error = PLAT_ERR_NOT_ENOUGH_MEMORY; break;
    case W_VER: if (ver_list(w->a, &w->ver) < 0) w->error = PLAT_ERR_NOT_ENOUGH_MEMORY; break;
    case W_PURGE:
        for (int i = 0; i < w->n; i++) {
            uint32_t e = plat_recycle_purge(w->list[i]);
            if (e && e != PLAT_ERR_FILE_NOT_FOUND) { w->failed++; if (!w->error) w->error = e; }
        }
        plat_recycle_changed();
        break;
    case W_ADMIN: w->error = plat_run_elevated(w->exe, w->params, plat_ui_owner(), &w->code); break;
    case W_CLOSE: w->error = plat_locker_close(w->pid, w->started); break;
    case W_OPEN: w->error = plat_copy_version(w->a, w->b); break;
    }
    plat_atomic_set(&w->done, 1);
    app_wake();
    return 0;
}

static void work_free(Work *w) {
    if (!w) return;
    if (w->th) { plat_thread_join(w->th, PLAT_FOREVER); plat_thread_free(w->th); }
    free(w->a);
    free(w->b);
    free(w->exe);
    free(w->params);
    free_list(w->list, w->n);
    if (w->ctx && w->drop) w->drop(w->ctx);
    rb_free(&w->bin);
    ver_free(&w->ver);
    free(w);
}

static Work *work_start(WorkKind kind, Work *w) {
    w->kind = kind;
    w->th = plat_thread_start(work_main, w);
    if (!w->th) { work_free(w); return NULL; }
    return w;
}

static bool work_ready(Work *w) { return w && plat_atomic_get(&w->done); }

/* ---- the views ----------------------------------------------------------------------------------------------- */

static void bin_drag_clear(void) {
    free(S.drag.base);
    memset(&S.drag, 0, sizeof S.drag);
}

static void close_view(void) {
    if (S.load) { work_free(S.load); S.load = NULL; }   /* the list worker ends on its own; waits for it */
    bin_drag_clear();
    rb_free(&S.bin);
    ver_free(&S.ver);
    free(S.mark);
    S.mark = NULL;
    S.anchor = -1;
    free(S.under);
    S.under = NULL;
    free(S.item);
    S.item = NULL;
    S.view = V_NONE;
    S.loaded = false;
    S.tab = 0;
}

bool ui_safety_on(const Tab *t) { return S.view != V_NONE && t && t->uid == S.tab; }
void ui_safety_close(const Tab *t) { if (ui_safety_on(t)) close_view(); }
bool ui_safety_shown(void) { return ui_safety_on(active_tab()); }

bool ui_safety_bin_on(const Tab *t) { return ui_safety_on(t) && S.view == V_BIN; }
bool ui_safety_recycle_shown(void) { return ui_safety_bin_on(active_tab()); }

static void load(void) {
    if (S.load) return;
    Work *w = calloc(1, sizeof *w);
    if (!w) return;
    const wchar_t *a = S.view == V_BIN ? S.under : S.item;
    if (a && !(w->a = w_dup(a))) { free(w); return; }
    S.load = work_start(S.view == V_BIN ? WK_BIN : W_VER, w);
}

static void open_view(Tab *t, View v, const wchar_t *path) {
    close_view();
    if (t == active_tab()) app_show_files();   /* the Editor, the Video editor or Downloads would hide the view */
    S.view = v;
    S.tab = t->uid;
    S.nav = t->nav;
    if (path) {
        if (v == V_BIN) S.under = w_dup(path);
        else S.item = w_dup(path);
    }
    app_end_edit();
    load();
}

static void take_load(void) {
    if (!work_ready(S.load)) return;
    Work *w = S.load;
    S.load = NULL;
    if (S.view == V_BIN) {
        bin_drag_clear();
        rb_free(&S.bin);
        S.bin = w->bin;
        memset(&w->bin, 0, sizeof w->bin);
        free(S.mark);
        S.mark = calloc((size_t)(S.bin.count ? S.bin.count : 1), sizeof *S.mark);
        S.anchor = -1;
    } else if (S.view == V_VER) {
        ver_free(&S.ver);
        S.ver = w->ver;
        memset(&w->ver, 0, sizeof w->ver);
    }
    S.loaded = true;
    work_free(w);
}

/* ---- the "couldn't" sheet ---------------------------------------------------------------------------------- */

static bool is_locked(uint32_t e) { return e == PLAT_ERR_SHARING_VIOLATION || e == PLAT_ERR_LOCK_VIOLATION; }

static void failed_clear(void) {
    free_list(S.paths, S.n);
    free(S.errors);
    free(S.target);
    S.paths = NULL;
    S.errors = NULL;
    S.target = NULL;
    S.n = 0;
    S.op = UI_SAFE_NONE;
    S.locked = S.denied = S.info_only = false;
    S.nlockers = 0;
}

static void find_lockers(void) {
    S.nlockers = 0;
    const wchar_t **locked = calloc((size_t)(S.n ? S.n : 1), sizeof *locked);
    int k = 0;
    for (int i = 0; locked && i < S.n; i++)
        if (S.info_only || is_locked(S.errors[i])) locked[k++] = S.paths[i];
    int found = k ? plat_lockers(locked, k, S.lockers, MAX_LOCKERS) : 0;
    free(locked);
    S.nlockers = found < 0 ? 0 : found > MAX_LOCKERS ? MAX_LOCKERS : found;
}

/* Keeps the failed items (errors[i] != 0) for the sheet. */
static bool keep_failed(UiSafeOp op, const wchar_t *const *paths, const uint32_t *errors, int n, const wchar_t *target) {
    failed_clear();
    S.paths = calloc((size_t)(n ? n : 1), sizeof *S.paths);
    S.errors = calloc((size_t)(n ? n : 1), sizeof *S.errors);
    if (!S.paths || !S.errors) { failed_clear(); return false; }
    for (int i = 0; i < n; i++) {
        if (!errors[i] || !paths[i]) continue;
        if (!(S.paths[S.n] = w_dup(paths[i]))) continue;
        S.errors[S.n++] = errors[i];
        if (is_locked(errors[i])) S.locked = true;
        if (errors[i] == PLAT_ERR_ACCESS_DENIED) S.denied = true;
    }
    S.op = op;
    S.how = ELEV_KEEP_BOTH;
    if (target) S.target = w_dup(target);
    return S.n > 0;
}

bool ui_safety_failed(UiSafeOp op, const wchar_t *const *paths, const uint32_t *errors, int n, const wchar_t *target) {
    if (!paths || !errors || n <= 0) return false;
    bool want = false;
    for (int i = 0; i < n; i++) want = want || is_locked(errors[i]) || errors[i] == PLAT_ERR_ACCESS_DENIED;
    if (!want || S.sheet != SH_NONE) return false;
    if (!keep_failed(op, paths, errors, n, target)) return false;
    if (S.locked) find_lockers();
    S.sheet = SH_FAILED;
    return true;
}

void ui_safety_conflict(OpsConflict how) { S.how = (ElevHow)how; }

static void show_in_use(const wchar_t *path) {
    if (S.sheet != SH_NONE) return;
    uint32_t e = PLAT_ERR_SHARING_VIOLATION;
    if (!keep_failed(UI_SAFE_NONE, &path, &e, 1, NULL)) return;
    S.info_only = true;
    find_lockers();
    S.sheet = SH_FAILED;
}

static const char *verb_of(UiSafeOp op) {
    switch (op) {
    case UI_SAFE_COPY: return "copied";
    case UI_SAFE_MOVE: return "moved";
    case UI_SAFE_RECYCLE: return "moved to the " W_BIN;
    case UI_SAFE_DELETE: return "deleted";
    case UI_SAFE_RENAME: return "renamed";
    default: return "changed";
    }
}

static const char *reason_of(uint32_t e) {
    if (is_locked(e)) return "an app is using it";
    if (e == PLAT_ERR_ACCESS_DENIED) return "you don't have permission";
    if (e == PLAT_ERR_FILE_NOT_FOUND || e == PLAT_ERR_PATH_NOT_FOUND) return "it was moved or removed";
    if (e == PLAT_ERR_ALREADY_EXISTS || e == PLAT_ERR_FILE_EXISTS) return "the name is taken";
    return NULL;
}

/* Retry: the same operation again, for the failed items only. */
static void retry(void) {
    const wchar_t *const *p = (const wchar_t *const *)S.paths;
    if (S.op != UI_SAFE_RENAME && (ui_xfer_busy() || ui_ops_busy())) {
        app_toast("Wait for the current transfer to finish.");
        return;   /* the sheet stays, with the items */
    }
    switch (S.op) {
    case UI_SAFE_COPY: case UI_SAFE_MOVE:
        if (S.target) ui_xfer_drop(p, S.n, S.op == UI_SAFE_MOVE, S.target);
        break;
    case UI_SAFE_RECYCLE: case UI_SAFE_DELETE:
        ui_ops_delete_confirmed(p, S.n, S.op == UI_SAFE_DELETE);
        break;
    case UI_SAFE_RENAME: {
        if (!S.target) break;
        ui_seeds_let_go(p, 1);
        uint32_t e = ops_rename(S.paths[0], S.target);
        char name[NAME_MAX_U8];
        u8_from_w(name, sizeof name, S.target, -1);
        if (is_locked(e) || e == PLAT_ERR_ACCESS_DENIED) {
            S.errors[0] = e;
            S.locked = is_locked(e);
            S.denied = e == PLAT_ERR_ACCESS_DENIED;
            if (S.locked) find_lockers();
            app_toast("It still couldn't be renamed.");
            return;   /* the sheet stays */
        }
        if (e) { app_toast("Couldn't rename to \"%s\" (" W_ERR_TEXT ").", name, W_ERR_ARG(e)); break; }
        wchar_t parent[ADDR_MAX], now[ADDR_MAX];
        app_toast("Renamed to \"%s\"", name);   /* first: a new message removes the Undo button */
        if (path_parent(S.paths[0], parent, ADDR_MAX) && path_join(now, ADDR_MAX, parent, S.target)) {
            icons_moved(S.paths[0], now);   /* a folder keeps the icon it was given */
            ui_seeds_moved(S.paths[0], now);
            const wchar_t *place = now;
            ui_xfer_tags_moved(p, &place, 1);
            uint32_t mark = ui_undo_mark();
            ui_undo_rename(now, path_leaf(S.paths[0]));
            app.toast_undo = ui_undo_mark() != mark;
            if (app.toast_undo) bare_wake_in(6.2f);
        }
        Tab *t = active_tab();
        if (t) { tab_select_soon(t, name); tab_reload(t, true); }
        break;
    }
    default: break;
    }
    S.sheet = SH_NONE;
    failed_clear();
}

/* On Linux the helper refuses the Trash, because it would be the Trash of root. And root cannot read the files of an AppImage. */
static bool admin_possible(void) {
#ifdef _WIN32
    return S.denied;
#else
    wchar_t v[8];
    return S.denied && S.op != UI_SAFE_RECYCLE && plat_env_get(L"APPIMAGE", v, 8) == 0;
#endif
}

/* "Try as administrator": ConquerorAdmin.exe does the operation for the items that were denied. */
static void run_as_admin(void) {
    if (S.act) { app_toast("Wait for the last action to finish."); return; }
    ElevJob j = { 0 };
    j.op = S.op == UI_SAFE_COPY ? ELEV_COPY : S.op == UI_SAFE_MOVE ? ELEV_MOVE : S.op == UI_SAFE_RECYCLE ? ELEV_RECYCLE
         : S.op == UI_SAFE_DELETE ? ELEV_DELETE : ELEV_RENAME;
    j.how = S.how;
    j.target = S.target;
    j.paths = calloc((size_t)S.n, sizeof *j.paths);
    for (int i = 0; j.paths && i < S.n; i++)
        if (S.errors[i] == PLAT_ERR_ACCESS_DENIED) j.paths[j.count++] = S.paths[i];
    wchar_t *params = j.paths ? elev_build(&j) : NULL;
    free(j.paths);
    wchar_t exe[ADDR_MAX];
    int len = plat_exe_path(exe, ADDR_MAX);
    wchar_t *slash = len ? wcsrchr(exe, PLAT_SEP) : NULL;
    Work *w = calloc(1, sizeof *w);
    if (!params || !slash || !w || (size_t)(slash - exe) + 24 >= ADDR_MAX) {
        free(params);
        free(w);
        app_toast("Couldn't start the administrator step.");
        return;
    }
    wcscpy(slash + 1, L"ConquerorAdmin" PLAT_EXE);
    w->exe = w_dup(exe);
    w->params = params;
    w->n = 0;
    S.act = work_start(W_ADMIN, w);
    if (S.act) { S.sheet = SH_NONE; failed_clear(); }
}

bool ui_safety_restore_admin(const wchar_t *const *bins, const wchar_t *const *to, int n,
                             void (*after)(void *ctx, const wchar_t *const *restored, int n), void (*drop)(void *ctx), void *ctx) {
    if (S.act || n <= 0) return false;
    Work *w = calloc(1, sizeof *w);
    wchar_t **pairs = calloc((size_t)n * 2, sizeof *pairs);
    wchar_t exe[ADDR_MAX];
    int len = plat_exe_path(exe, ADDR_MAX);
    wchar_t *slash = len ? wcsrchr(exe, PLAT_SEP) : NULL;
    bool ok = w && pairs && slash && (size_t)(slash - exe) + 24 < ADDR_MAX && (w->list = calloc((size_t)n, sizeof *w->list)) != NULL;
    for (int i = 0; ok && i < n; i++) {
        pairs[i * 2] = (wchar_t *)bins[i];
        pairs[i * 2 + 1] = (wchar_t *)to[i];
        w->list[i] = w_dup(to[i]);
        w->n = i + 1;
        ok = w->list[i] != NULL;
    }
    if (ok) {
        ElevJob j = { .op = ELEV_RESTORE, .paths = pairs, .count = n * 2 };
        wcscpy(slash + 1, L"ConquerorAdmin" PLAT_EXE);
        w->exe = w_dup(exe);
        w->params = elev_build(&j);
        ok = w->exe && w->params;
    }
    free(pairs);
    if (!ok) { if (w) work_free(w); return false; }
    w->restore = true;
    S.act = work_start(W_ADMIN, w);   /* a start that fails frees w; ctx is still with the caller */
    if (!S.act) return false;
    w->after = after;                 /* only the UI thread reads these three */
    w->drop = drop;
    w->ctx = ctx;
    return true;
}

/* The end of ui_safety_restore_admin. */
static void restore_admin_end(Work *w) {
    const wchar_t **back = calloc((size_t)(w->n ? w->n : 1), sizeof *back);
    int n = 0;
    for (int i = 0; back && !w->error && i < w->n; i++)
        if (attrs_of(w->list[i]) != PLAT_ATTR_INVALID) back[n++] = w->list[i];
    if (w->error == PLAT_ERR_CANCELLED) app_toast("The administrator step was canceled. The items stay in the " W_BIN ".");
    else if (w->error) app_toast("Couldn't start the administrator step (" W_ERR_TEXT ").", W_ERR_ARG(w->error));
    else if (n == w->n) app_toast(n == 1 ? "Restored 1 item as an administrator." : "Restored %d items as an administrator.", n);
    else if (w->n == 1) app_toast("The item wasn't restored. It stays in the " W_BIN ".");
    else app_toast("Restored %d of %d items as an administrator. The others stay in the " W_BIN ".", n, w->n);
    if (n && w->after) w->after(w->ctx, back, n);
    free(back);
}

/* ---- the Recycle Bin actions ------------------------------------------------------------------------------- */

static int marked(void) {
    int k = 0;
    for (int i = 0; S.mark && i < S.bin.count; i++) k += S.mark[i];
    return k;
}

static void bin_undo_free(void *ctx) {
    BinUndo *u = ctx;
    if (!u) return;
    free_list(u->paths, u->n);
    free(u);
}

static void bin_undo_run(void *ctx) {
    BinUndo *u = ctx;
    if (S.phase != PH_IDLE || !u) { app_toast("Wait for the last restore to finish."); bin_undo_free(u); return; }
    if (!ui_seeds_free_or_say((const wchar_t *const *)u->paths, u->n)) { bin_undo_free(u); return; }
    S.job = ops_delete((const wchar_t *const *)u->paths, u->n, true, plat_ui_owner(), app_wake);
    if (!S.job) { app_toast("Nothing could be undone."); bin_undo_free(u); return; }
    S.bu = u;
    S.phase = PH_UNDO_BIN;
}

static void restore_marked(void) {
    int n = marked(), done = 0, failed = 0;
    if (!n) { app_toast("Select the items to restore."); return; }
    BinUndo *u = calloc(1, sizeof *u);
    if (u) u->paths = calloc((size_t)n, sizeof *u->paths);
    char first[NAME_MAX_U8] = "", why[NAME_MAX_U8 + 96] = "";
    for (int i = 0; i < S.bin.count; i++) {
        if (!S.mark[i]) continue;
        RbItem *it = &S.bin.items[i];
        wchar_t parent[ADDR_MAX], to[ADDR_MAX];
        wcsncpy(to, it->original, ADDR_MAX - 1);
        to[ADDR_MAX - 1] = 0;
        if (path_parent(it->original, parent, ADDR_MAX)) {
            uint32_t a = plat_attrs(parent);
            if (a == PLAT_ATTR_INVALID) plat_make_dirs(parent);   /* the folder was deleted too: it comes back */
            if (ops_taken(parent, path_leaf(it->original))) {   /* the name is taken: a free name, so nothing is lost */
                wchar_t free_name[300];
                if (ops_free_name(parent, path_leaf(it->original), free_name, 300)) path_join(to, ADDR_MAX, parent, free_name);
            }
        }
        wchar_t api[ADDR_MAX + 16];
        path_for_api(api, countof(api), to);
        uint32_t e = plat_recycle_restore(it->recycled, api);
        if (e) {
            failed++;
            if (!why[0]) {
                char name[NAME_MAX_U8];
                leaf8(name, sizeof name, it->original);
                const char *r = reason_of(e);
                if (r) snprintf(why, sizeof why, "\"%s\": %s.", name, r);
                else snprintf(why, sizeof why, "\"%s\": " W_OS " refused (" W_ERR_TEXT ").", name, W_ERR_ARG(e));
            }
            continue;
        }
        if (!first[0]) leaf8(first, sizeof first, to);
        if (u && u->paths && (u->paths[u->n] = w_dup(to)) != NULL) u->n++;
        done++;
    }
    plat_recycle_changed();
    if (done && u && u->n) {
        char what[NAME_MAX_U8 + 32];
        if (done == 1) snprintf(what, sizeof what, "the restore of \"%s\"", first);
        else snprintf(what, sizeof what, "the restore of %d items", done);
        ui_undo_custom(what, bin_undo_run, bin_undo_free, u);
        u = NULL;
    }
    bin_undo_free(u);
    if (!failed) {
        if (done == 1) app_toast("Restored \"%s\"", first);
        else app_toast("Restored %d items", done);
        app.toast_undo = true;
        bare_wake_in(6.2f);
    } else if (done) {
        app_toast("Restored %d of %d items. %s", done, done + failed, why);
    } else {
        app_toast("Nothing was restored. %s", why);
    }
    load();
}

static void purge(bool all) {
    if (S.act) { app_toast("Wait for the last action to finish."); return; }
    Work *w = calloc(1, sizeof *w);
    int n = all ? S.bin.count : marked();
    if (!w || !n || !(w->list = calloc((size_t)n, sizeof *w->list))) { free(w); return; }
    for (int i = 0; i < S.bin.count; i++)
        if ((all || S.mark[i]) && (w->list[w->n] = w_dup(S.bin.items[i].recycled)) != NULL) w->n++;
    S.act = work_start(W_PURGE, w);
}

/* ---- the versions actions ------------------------------------------------------------------------------------ */

static void when_text(char *out, int cap, const VerItem *v) {
    fmt_time(out, cap, v->time);
}

static void open_version(const VerItem *v) {
    if (v->dir) {   /* a folder: browse the copy in a new tab */
        app_new_tab(LOC_DIR, v->path, true);
        return;
    }
    if (S.act) { app_toast("Wait for the last action to finish."); return; }
    /* a file: a read-only copy in the temp folder, so every app can open it */
    wchar_t tmp[ADDR_MAX], dir[ADDR_MAX], name[300], to[ADDR_MAX];
    if (!plat_temp_dir(tmp, ADDR_MAX)) return;
    _snwprintf(dir, ADDR_MAX, L"%lsConqueror versions" PLAT_SEPW L"%llu", tmp, (unsigned long long)now_ms());
    dir[ADDR_MAX - 1] = 0;
    wchar_t item_name[300];
    uint64_t when;
    const wchar_t *leaf = path_leaf(v->path);
    if (v->source == VER_FILE_HISTORY && ver_fh_name(leaf, item_name, 300, &when)) leaf = item_name;
    wcsncpy(name, leaf, 299);
    name[299] = 0;
    if (plat_make_dirs(dir) != PLAT_ERR_SUCCESS || !path_join(to, ADDR_MAX, dir, name)) {
        app_toast("Couldn't make a copy to open.");
        return;
    }
    Work *w = calloc(1, sizeof *w);
    if (!w || !(w->a = w_dup(v->path)) || !(w->b = w_dup(to))) { work_free(w); return; }
    S.act = work_start(W_OPEN, w);
}

static void copy_version(const VerItem *v) {
    wchar_t dest[ADDR_MAX], start[ADDR_MAX] = L"";
    if (S.item) path_parent(S.item, start, ADDR_MAX);
    if (!shell_pick_folder(start, dest, ADDR_MAX)) return;
    const wchar_t *one[1] = { v->path };
    ui_xfer_drop(one, 1, false, dest);   /* the transfer engine: the name check, progress and Undo */
}

static void rv_undo_free(void *ctx) {
    RvUndo *u = ctx;
    if (!u) return;
    free(u->path);
    free(u->recycled);
    free(u);
}

static void rv_clear(void) {
    free(S.rv_path);
    free(S.rv_version);
    free(S.rv_recycled);
    S.rv_path = S.rv_version = S.rv_recycled = NULL;
}

static void rv_undo_run(void *ctx) {
    RvUndo *u = ctx;
    if (S.phase != PH_IDLE || !u) { app_toast("Wait for the last restore to finish."); rv_undo_free(u); return; }
    const wchar_t *one[1] = { u->path };
    if (!ui_seeds_free_or_say(one, 1)) { rv_undo_free(u); return; }
    S.job = ops_delete(one, 1, true, plat_ui_owner(), app_wake);
    if (!S.job) { app_toast("Nothing could be undone."); rv_undo_free(u); return; }
    rv_clear();
    S.rv_path = w_dup(u->path);
    S.rv_recycled = w_dup(u->recycled);
    snprintf(S.rv_name, sizeof S.rv_name, "%s", u->name);
    rv_undo_free(u);
    S.phase = PH_UNDO_RV;
}

static void rv_copy(void) {
    wchar_t parent[ADDR_MAX];
    if (!path_parent(S.rv_path, parent, ADDR_MAX)) { S.phase = PH_IDLE; return; }
    const wchar_t *paths[1] = { S.rv_version }, *dirs[1] = { parent }, *names[1] = { path_leaf(S.rv_path) };
    S.job = ops_transfer(paths, dirs, names, 1, false, OPS_SKIP, plat_ui_owner(), app_wake);
    S.phase = S.job ? PH_RV_COPY : PH_IDLE;
    if (!S.job) app_toast("Couldn't start the copy of the version.");
}

static void restore_version(const VerItem *v) {
    if (S.phase != PH_IDLE || !S.item) { app_toast("Wait for the last restore to finish."); return; }
    rv_clear();
    S.rv_path = w_dup(S.item);
    S.rv_version = w_dup(v->path);
    leaf8(S.rv_name, sizeof S.rv_name, S.item);
    when_text(S.rv_when, sizeof S.rv_when, v);
    if (!S.rv_path || !S.rv_version) { rv_clear(); return; }
    if (attrs_of(S.item) == PLAT_ATTR_INVALID) { rv_copy(); return; }   /* the item is gone: only the copy */
    const wchar_t *one[1] = { S.item };
    if (!ui_seeds_free_or_say(one, 1)) { rv_clear(); return; }
    S.job = ops_delete(one, 1, true, plat_ui_owner(), app_wake);
    if (!S.job) { app_toast("Couldn't start the restore. Nothing was changed."); rv_clear(); return; }
    S.phase = PH_RV_RECYCLE;
}

/* The steps of a restore and of the undos, one job after the other. */
static void step(void) {
    if (S.phase == PH_IDLE || !S.job) return;
    OpsResult r;
    if (!ops_finished(S.job, &r)) { bare_wake_in(0.1f); return; }
    const wchar_t *now = NULL;
    uint32_t err = 0;
    OpsItemState st = ops_item(S.job, 0, &now, &err, NULL);
    switch (S.phase) {
    case PH_RV_RECYCLE:
        if (st != OPS_ITEM_DONE || !now) {
            ops_free(S.job);
            S.job = NULL;
            S.phase = PH_IDLE;
            app_toast(st == OPS_ITEM_DONE ? "The item was permanently deleted, so the restore stopped."
                                          : "Couldn't move \"%s\" to the " W_BIN ". Nothing was changed.", S.rv_name);
            rv_clear();
            return;
        }
        S.rv_recycled = w_dup(now);
        ops_free(S.job);
        S.job = NULL;
        rv_copy();
        return;
    case PH_RV_COPY: {
        ops_free(S.job);
        S.job = NULL;
        S.phase = PH_IDLE;
        if (st != OPS_ITEM_DONE) {
            if (S.rv_recycled) put_back(S.rv_recycled, S.rv_path);   /* the item comes back */
            const char *w = reason_of(err);
            app_toast("Couldn't restore the version%s%s. Nothing was changed.", w ? " because " : "", w ? w : "");
            rv_clear();
            return;
        }
        app_toast("Restored \"%s\" from %s", S.rv_name, S.rv_when);   /* first: a new message removes the Undo button */
        RvUndo *u = calloc(1, sizeof *u);
        if (u && S.rv_recycled) {
            u->path = w_dup(S.rv_path);
            u->recycled = w_dup(S.rv_recycled);
            snprintf(u->name, sizeof u->name, "%s", S.rv_name);
            char what[NAME_MAX_U8 + 32];
            snprintf(what, sizeof what, "the restore of \"%s\"", S.rv_name);
            ui_undo_custom(what, rv_undo_run, rv_undo_free, u);
            app.toast_undo = true;
            bare_wake_in(6.2f);
        } else {
            free(u);
        }
        rv_clear();
        if (S.view == V_VER) load();
        return;
    }
    case PH_UNDO_RV: {
        ops_free(S.job);
        S.job = NULL;
        S.phase = PH_IDLE;
        uint32_t e = st == OPS_ITEM_DONE && S.rv_recycled ? put_back(S.rv_recycled, S.rv_path) : 1;
        if (!e) app_toast("Undid the restore of \"%s\"", S.rv_name);
        else app_toast("Couldn't undo the restore of \"%s\". The earlier item is in the " W_BIN ".", S.rv_name);
        rv_clear();
        if (S.view == V_VER) load();
        return;
    }
    case PH_UNDO_BIN:
        ops_free(S.job);
        S.job = NULL;
        S.phase = PH_IDLE;
        if (r.done == r.count) app_toast(r.done == 1 ? "Moved 1 item back to the " W_BIN : "Moved %d items back to the " W_BIN, r.done);
        else app_toast(r.count == 1 ? "Moved %d of %d item back to the " W_BIN : "Moved %d of %d items back to the " W_BIN,
                       r.done, r.count);
        bin_undo_free(S.bu);
        S.bu = NULL;
        if (S.view == V_BIN) load();
        return;
    default:
        return;
    }
}

/* The end of a worker action. */
static void take_act(void) {
    if (!work_ready(S.act)) return;
    Work *w = S.act;
    S.act = NULL;
    switch (w->kind) {
    case W_PURGE:
        if (!w->failed) app_toast(w->n == 1 ? "Deleted 1 item permanently" : "Deleted %d items permanently", w->n);
        else if (w->n == 1) app_toast("Couldn't delete the item permanently (" W_ERR_TEXT ").", W_ERR_ARG(w->error));
        else app_toast("Deleted %d of %d items permanently. The rest couldn't be deleted (" W_ERR_TEXT ").",
                       w->n - w->failed, w->n, W_ERR_ARG(w->error));
        if (S.view == V_BIN) load();
        break;
    case W_ADMIN: {
        if (w->restore) restore_admin_end(w);
        else if (w->error == PLAT_ERR_CANCELLED) app_toast("The administrator step was canceled. Nothing was changed.");
        else if (w->error) app_toast("Couldn't start the administrator step (" W_ERR_TEXT ").", W_ERR_ARG(w->error));
        else if (w->code) {
            const char *r = reason_of(w->code);
            if (r) app_toast("It didn't work as an administrator either because %s.", r);
            else app_toast("It didn't work as an administrator either (" W_ERR_TEXT ").", W_ERR_ARG(w->code));
        } else app_toast("Done as an administrator.");
        Tab *t = active_tab();
        if (t && t->kind == LOC_DIR) tab_reload(t, true);
        break;
    }
    case W_CLOSE: {
        char name[256];
        snprintf(name, sizeof name, "%s", S.close_i >= 0 && S.close_i < S.nlockers ? S.lockers[S.close_i].name : "The app");
        if (!w->error) app_toast("%s closed.", name);
        else app_toast("%s didn't close. Close it yourself, then select Retry.", name);
        if (S.sheet == SH_FAILED) find_lockers();
        break;
    }
    case W_OPEN:
        if (w->error) app_toast("Couldn't make a copy to open (" W_ERR_TEXT ").", W_ERR_ARG(w->error));
        else {
            plat_set_attrs(w->b, PLAT_ATTR_READONLY);
            const wchar_t *one[1] = { w->b };
            ui_cmd_on(UC_OPEN, active_tab(), one, 1);
        }
        break;
    default: break;
    }
    work_free(w);
}

void ui_safety_frame(void) {
    step();
    take_act();
    if (S.view == V_NONE) return;
    Tab *t = app_tab_by_uid(S.tab);
    if (!t || t->nav != S.nav) { close_view(); return; }
    take_load();
}

void ui_safety_quit(void) {
    if (S.job) { ops_cancel(S.job); ops_free(S.job); S.job = NULL; }
    close_view();
    work_free(S.act);   /* waits: a purge or an open copy is short; an administrator step waits for the user, and a
                         * request to close a program waits up to 30 seconds */
    S.act = NULL;
    failed_clear();
    rv_clear();
    bin_undo_free(S.bu);
    free(S.cloud_dir);
    memset(&S, 0, sizeof S);
}

/* ---- drawing helpers ------------------------------------------------------------------------------------------- */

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

static void para(const char *s, BareColor c) {
    bare_text(s, .font = app.font, .size = L.font, .color = c, .shadow = L.text_shadow);
}

static void check_box(bool on) {
    bare_stack(.width = 16, .height = 16, .radius = 4, .align = BARE_CENTER, .color = on ? L.accent : BARE_CLEAR,
               .border = 1, .border_color = on ? L.accent : L.muted) {
        if (on) ui_icon(IC_CHECK, 10, BARE_RGBA(255, 255, 255, 255));
    }
}

static void title_bar(uint32_t glyph, const char *title, const char *sub) {
    bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER, .pad = { 8, 10, 4, 14 }) {
        ui_icon(glyph, 18, L.accent);
        bare_text(title, .font = app.font, .size = 16, .weight = BARE_SEMIBOLD, .color = L.text, .nowrap = true,
                  .shadow = L.text_shadow);
        bare_row(.width = BARE_GROW, .clip = true) { small(sub, L.muted); }
        if (ui_icon_button(BARE_ID("safe_close"), IC_CLOSE, true, "Close (Esc)").clicked) close_view();
    }
}

static void empty_card(uint32_t glyph, const char *title, const char *detail) {
    bare_column(.width = BARE_GROW, .pad = { 48, 24, 0, 24 }, .align = BARE_CENTER, .gap = 6) {
        ui_icon(glyph, 28, L.muted);
        text(title, L.text, 0);
        if (detail) small(detail, L.muted);
    }
}

/* ---- the Recycle Bin view ------------------------------------------------------------------------------------ */

static void bin_select_all(bool on) {
    if (!S.mark) return;
    for (int i = 0; i < S.bin.count; i++) S.mark[i] = on;
}

static void bin_select_range(int k, bool additive) {
    if (!S.mark || k < 0 || k >= S.bin.count) return;
    if (!additive) bin_select_all(false);
    if (S.anchor < 0 || S.anchor >= S.bin.count) {
        S.mark[k] = true;
        S.anchor = k;
        return;
    }
    int lo = S.anchor < k ? S.anchor : k;
    int hi = S.anchor > k ? S.anchor : k;
    for (int i = lo; i <= hi; i++) S.mark[i] = true;
}

static void bin_row_click(int k) {
    if (!S.mark || k < 0 || k >= S.bin.count) return;
    bool shift = S.drag.mode == BD_BAND ? S.drag.shift : bare_key_down(BARE_KEY_SHIFT);
    bool ctrl = S.drag.mode == BD_BAND ? S.drag.ctrl : bare_key_down(BARE_KEY_CTRL);
    if (shift) {
        bin_select_range(k, ctrl);
    } else {
        S.mark[k] = !S.mark[k];
        S.anchor = k;
    }
}

static void bin_autoscroll(BareState s, float content_h, BareVec2 m) {
    float top = s.rect.y + 28.0f;
    float bottom = s.rect.y + s.rect.h - 28.0f;
    float step = 0.0f;
    if (m.y < top) step = -(top - m.y) * 0.4f - 4.0f;
    else if (m.y > bottom) step = (m.y - bottom) * 0.4f + 4.0f;
    if (step == 0.0f) return;
    float most = content_h - s.rect.h > 0.0f ? content_h - s.rect.h : 0.0f;
    float to = s.scroll.y + step;
    to = to < 0.0f ? 0.0f : to > most ? most : to;
    if (to != s.scroll.y) {
        bare_scroll_to(BARE_ID("bin_list"), -1, to, true);
        bare_wake_in(1.0f / 60.0f);
    }
}

static int bin_row_at(float content_y) {
    if (content_y < BIN_PAD_TOP) return -1;
    int r = (int)floorf((content_y - BIN_PAD_TOP) / ROW_H);
    if (r < 0 || r >= S.bin.count) return -1;
    return r;
}

/* Once a frame at the end of bin_list:
 * - Left-drag on the left checkbox strip paints checked/unchecked continuously (After Effects style).
 * - Left-drag elsewhere in the list draws a marquee (rubber-band) selection box.
 * - Ctrl toggles against the snapshot from mouse-down; Shift adds to it. */
static void bin_drag_update(BareState s) {
    BinDrag *d = &S.drag;
    if (!s.pressed) {
        if (d->mode == BD_BAND && !d->active && d->pressed_empty && !d->ctrl && !d->shift)
            bin_select_all(false);
        bin_drag_clear();
        return;
    }
    if (!S.loaded || !S.mark || S.bin.count <= 0) {
        bin_drag_clear();
        return;
    }
    BareVec2 m = bare_mouse();
    float content_h = BIN_PAD_TOP + BIN_PAD_BOTTOM + (float)S.bin.count * ROW_H;
    float right = s.rect.w - 1.0f;
    float bottom_c = content_h > s.rect.h ? content_h : s.rect.h;
    if (right < 0.0f) right = 0.0f;
    BareVec2 at = { m.x - s.rect.x + s.scroll.x, m.y - s.rect.y + s.scroll.y };
    at.x = at.x < 0.0f ? 0.0f : at.x > right ? right : at.x;
    at.y = at.y < 0.0f ? 0.0f : at.y > bottom_c - 1.0f ? bottom_c - 1.0f : at.y;

    if (d->mode == BD_NONE) {
        float sb_w = content_h > s.rect.h ? 14.0f : 0.0f;
        bool inside = m.x >= s.rect.x && m.y >= s.rect.y && m.x < s.rect.x + s.rect.w - sb_w &&
                      m.y < s.rect.y + s.rect.h;
        if (!inside) { d->mode = BD_SWALLOW; return; }
        bool ctrl = bare_key_down(BARE_KEY_CTRL);
        bool shift = bare_key_down(BARE_KEY_SHIFT);
        int hit = bin_row_at(at.y);
        if (hit >= 0 && m.x - s.rect.x < BIN_CHECK_STRIP_W) {
            if (shift) {
                bin_select_range(hit, ctrl);
                d->mode = BD_SWALLOW;
            } else {
                d->mode = BD_CHECK;
                d->paint_val = !S.mark[hit];
                S.mark[hit] = d->paint_val;
                S.anchor = hit;
                d->last_row = hit;
            }
            d->swallow = true;
            return;
        }
        d->mode = BD_BAND;
        d->active = false;
        d->swallow = false;
        d->ctrl = ctrl;
        d->shift = shift;
        d->pressed_empty = hit < 0;
        d->from = at;
        d->base_n = 0;
        if (ctrl || shift) {
            d->base = malloc((size_t)S.bin.count * sizeof *d->base);
            if (d->base) {
                memcpy(d->base, S.mark, (size_t)S.bin.count * sizeof *d->base);
                d->base_n = S.bin.count;
            }
        }
        return;
    }

    if (d->mode == BD_SWALLOW) return;

    if (d->mode == BD_CHECK) {
        bin_autoscroll(s, content_h, m);
        int row = (int)floorf((at.y - BIN_PAD_TOP) / ROW_H);
        if (row < 0) row = 0;
        if (row >= S.bin.count) row = S.bin.count - 1;
        int lo = d->last_row < row ? d->last_row : row;
        int hi = d->last_row > row ? d->last_row : row;
        for (int i = lo; i <= hi; i++) S.mark[i] = d->paint_val;
        d->last_row = row;
        S.anchor = row;
        return;
    }

    /* BD_BAND: marquee (rubber-band) selection */
    float dx = at.x - d->from.x, dy = at.y - d->from.y;
    if (!d->active) {
        if (dx * dx + dy * dy < 25.0f) return;
        d->active = true;
        d->swallow = true;
    }
    bin_autoscroll(s, content_h, m);
    BareRect r = { d->from.x < at.x ? d->from.x : at.x,
                   d->from.y < at.y ? d->from.y : at.y,
                   fabsf(dx), fabsf(dy) };
    bin_select_all(false);
    if (d->base) {
        for (int i = 0; i < d->base_n && i < S.bin.count; i++)
            if (d->base[i]) S.mark[i] = true;
    }
    int first = S.bin.count, last = -1;
    if (r.x + r.w >= BIN_PAD_LEFT && r.x <= s.rect.w - BIN_PAD_RIGHT) {
        int a = (int)floorf((r.y - BIN_PAD_TOP) / ROW_H);
        int b = (int)floorf((r.y + r.h - BIN_PAD_TOP) / ROW_H);
        if (a < 0) a = 0;
        if (b >= S.bin.count) b = S.bin.count - 1;
        for (int i = a; i <= b; i++) {
            float ry = BIN_PAD_TOP + (float)i * ROW_H;
            if (ry + ROW_H <= r.y || ry >= r.y + r.h) continue;
            bool base_on = d->base && i < d->base_n && d->base[i];
            S.mark[i] = d->ctrl ? !base_on : true;
            if (i < first) first = i;
            if (i > last) last = i;
        }
    }
    if (last >= 0) S.anchor = at.y < d->from.y ? last : first;
    bare_box(.id = BARE_ID("bin_band"), .position = BARE_ABSOLUTE, .x = r.x, .y = r.y, .width = r.w, .height = r.h,
             .radius = L.liquid ? 4.0f : 0.0f, .color = BARE_RGBA(L.accent.r, L.accent.g, L.accent.b, 46),
             .border = 1, .border_color = L.accent, .passthrough = true);
}

static void bin_view(void) {
    char sub[ADDR_MAX * 3 + 40];
    if (S.under) {
        char f[ADDR_MAX * 3];
        path8(f, sizeof f, S.under);
        snprintf(sub, sizeof sub, "The items deleted from %s", f);
    } else {
        snprintf(sub, sizeof sub, "The items deleted from all drives");
    }
    title_bar(IC_DELETE, W_BIN, sub);
    int m = marked();
    bool busy = S.load || S.act;
    Tab *t = active_tab();
    bare_row(.width = BARE_GROW, .gap = 6, .align = BARE_CENTER, .pad = { 2, 14, 6, 14 }) {
        char lab[48];
        snprintf(lab, sizeof lab, m ? "Restore (%d)" : "Restore", m);
        if (ui_button(BARE_ID("bin_restore"), IC_RESTORE_ITEM, lab, !busy && m > 0, true).clicked) ui_cmd(UC_RECYCLE_RESTORE, t);
        snprintf(lab, sizeof lab, m ? "Delete permanently (%d)" : "Delete permanently", m);
        if (ui_button(BARE_ID("bin_purge"), IC_DELETE, lab, !busy && m > 0, false).clicked) ui_cmd(UC_RECYCLE_PURGE, t);
        bool all = S.bin.count > 0 && m == S.bin.count;
        if (ui_button(BARE_ID("bin_all"), 0, all ? "Clear the selection" : "Select all", !busy && S.bin.count > 0, false).clicked)
            ui_cmd(all ? UC_SELECT_NONE : UC_SELECT_ALL, t);
        bare_box(.width = BARE_GROW);
        if (ui_icon_button(BARE_ID("bin_again"), IC_REFRESH, !busy, "Refresh (F5)").clicked) load();
        if (ui_button(BARE_ID("bin_empty"), IC_DELETE, S.under ? "Empty these" : "Empty", !busy && S.bin.count > 0, false).clicked)
            ui_cmd(UC_RECYCLE_EMPTY, t);
    }
    if (S.loaded) {
        uint64_t total = 0;
        for (int i = 0; i < S.bin.count; i++) total += S.bin.items[i].size;
        char sz[32], line[160];
        fmt_size(sz, sizeof sz, total);
        snprintf(line, sizeof line, S.bin.count == 1 ? "%d item, %s." : "%d items, %s.", S.bin.count, sz);
        bare_row(.width = BARE_GROW, .pad = { 0, 14, 6, 14 }) { small(line, L.muted); }
    }
    bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
    bare_column(.id = BARE_ID("bin_list"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y,
                .pad = { BIN_PAD_TOP, BIN_PAD_RIGHT, BIN_PAD_BOTTOM, BIN_PAD_LEFT }) {
        BareState ls = bare_this();
        if (!S.loaded) empty_card(IC_REFRESH, "Reading the " W_BIN "\xE2\x80\xA6", NULL);
        else if (!S.bin.count)
            empty_card(IC_DELETE, S.under ? "Nothing from this folder is in the " W_BIN "." : "The " W_BIN " is empty.", NULL);
        bare_visible(k, S.loaded ? S.bin.count : 0, ROW_H) {
            RbItem *it = &S.bin.items[k];
            char name[NAME_MAX_U8], folder[ADDR_MAX * 3], when[64], sz[32];
            leaf8(name, sizeof name, it->original);
            wchar_t parent[ADDR_MAX];
            if (path_parent(it->original, parent, ADDR_MAX)) path8(folder, sizeof folder, parent);
            else folder[0] = 0;
            fmt_time(when, sizeof when, it->deleted);
            fmt_size(sz, sizeof sz, it->size);
            bool on = S.mark && S.mark[k];
            bare_row(.id = BARE_IDI("bin_row", (uint32_t)k), .width = BARE_GROW, .height = ROW_H, .gap = 10,
                     .align = BARE_CENTER, .pad = { 0, BIN_ROW_PAD_X, 0, BIN_ROW_PAD_X }, .radius = L.liquid ? 8.0f : 3.0f,
                     .color = on ? L.sel : BARE_CLEAR, .hover = { .color = on ? L.sel_hover : L.hover },
                     .a11y = { .role = BARE_ROLE_CHECKBOX, .label = name, .value = folder, .checked = on }) {
                if (bare_this().clicked && !S.drag.swallow) bin_row_click(k);
                check_box(on);
                ui_icon(it->dir ? IC_FOLDER : IC_DOC, 16, L.muted);
                text(name, L.text, 220);
                bare_row(.width = BARE_GROW, .clip = true) { text(folder, L.muted, 0); }
                text(when, L.muted, 150);
                bare_row(.width = 80, .justify = BARE_END) { text(sz, L.muted, 0); }
            }
        }
        bin_drag_update(ls);
    }
}

/* ---- the Previous Versions view ------------------------------------------------------------------------------ */

static void ver_view(void) {
    char sub[ADDR_MAX * 3];
    path8(sub, sizeof sub, S.item);
    title_bar(IC_HISTORY, "Previous versions", sub);
    bool busy = S.load != NULL;
    bare_row(.width = BARE_GROW, .gap = 6, .align = BARE_CENTER, .pad = { 2, 14, 6, 14 }) {
        if (S.loaded) {
            char line[200];
            snprintf(line, sizeof line, S.ver.count == 1 ? "1 earlier version. Restore moves the current item to the " W_BIN " "
                                                           "first."
                                                         : "%d earlier versions. Restore moves the current item to the "
                                                           W_BIN " first.",
                     S.ver.count);
            small(line, L.muted);
        }
        bare_box(.width = BARE_GROW);
        if (ui_icon_button(BARE_ID("ver_again"), IC_REFRESH, !busy, "Refresh (F5)").clicked) load();
    }
    if (S.phase == PH_RV_RECYCLE || S.phase == PH_RV_COPY)
        bare_row(.width = BARE_GROW, .pad = { 0, 14, 6, 14 }) { small("Restoring\xE2\x80\xA6", L.accent); }
    bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
    bare_column(.id = BARE_ID("ver_list"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .pad = { 2, 4, 2, 4 }) {
        if (!S.loaded) empty_card(IC_REFRESH, "Looking for earlier versions\xE2\x80\xA6", NULL);
        else if (!S.ver.count)
            empty_card(IC_HISTORY, "There are no earlier versions.",
                       W_OS " keeps earlier versions only when restore points or File History are on.");
        bare_visible(k, S.loaded ? S.ver.count : 0, ROW_H) {
            VerItem *v = &S.ver.items[k];
            char when[64], sz[32], src[96];
            when_text(when, sizeof when, v);
            if (v->dir) snprintf(sz, sizeof sz, "Folder");
            else fmt_size(sz, sizeof sz, v->size);
            if (v->source == VER_FILE_HISTORY) {
                char saved[64];
                fmt_time(saved, sizeof saved, v->taken);
                snprintf(src, sizeof src, "File History, saved %s", saved);
            } else {
                snprintf(src, sizeof src, "Restore point");
            }
            bare_row(.id = BARE_IDI("ver_row", (uint32_t)k), .width = BARE_GROW, .height = ROW_H, .gap = 10,
                     .align = BARE_CENTER, .pad = { 0, 10, 0, 10 }, .radius = L.liquid ? 8.0f : 3.0f,
                     .hover = { .color = L.hover }, .a11y = { .role = BARE_ROLE_ROW, .label = when, .value = src }) {
                if (bare_this().double_clicked) open_version(v);
                ui_icon(v->dir ? IC_FOLDER : IC_DOC, 16, L.muted);
                text(when, L.text, 170);
                bare_row(.width = 90, .justify = BARE_END) { text(sz, L.muted, 0); }
                bare_row(.width = BARE_GROW, .clip = true, .pad = { 0, 0, 0, 12 }) { text(src, L.muted, 0); }
                bool idle = S.phase == PH_IDLE && !S.load;   /* a new list can change the places of the versions */
                if (ui_button(BARE_IDI("ver_open", (uint32_t)k), IC_OPEN, "Open", !S.act, false).clicked) open_version(v);
                if (ui_button(BARE_IDI("ver_copy", (uint32_t)k), IC_COPY, "Copy to", true, false).clicked) copy_version(v);
                if (ui_button(BARE_IDI("ver_restore", (uint32_t)k), IC_RESTORE_ITEM, "Restore", idle && !v->dir, false).clicked) {
                    S.ver_i = k;
                    S.sheet = SH_RESTORE;
                }
            }
        }
    }
}

static void view_body(void) {
    if (S.view == V_BIN) bin_view();
    else ver_view();
}

void ui_safety_view(void) {
    const char *label = S.view == V_BIN ? W_BIN : "Previous versions";
    if (!L.liquid) {
        bare_column(.id = BARE_ID("safe_ws"), .width = BARE_GROW, .height = BARE_GROW, .color = L.panel,
                    .a11y = { .role = BARE_ROLE_PANE, .label = label }) {
            view_body();
        }
        return;
    }
    bare_column(.id = BARE_ID("safe_ws"), .width = BARE_GROW, .height = BARE_GROW, .radius = L.radius, .clip = true,
                .glass = L.glass_panel, .color = L.panel, .border = 1, .border_color = L.panel_edge,
                .shadow = L.panel_shadow, .animate = L.panel_anim, .pad = { 6, 4, 4, 4 },
                .a11y = { .role = BARE_ROLE_PANE, .label = label }) {
        view_body();
    }
}

bool ui_safety_keys(void) {
    if (!ui_safety_shown() || S.sheet != SH_NONE) return false;
    if (bare_key_pressed(BARE_KEY_ESCAPE)) { close_view(); return true; }
    if (bare_key_pressed(BARE_KEY_F5)) { load(); return true; }
    if (S.view == V_BIN && bare_key_down(BARE_KEY_CTRL) && !bare_key_down(BARE_KEY_ALT) &&
        !bare_key_down(BARE_KEY_SHIFT) && bare_key_pressed(BARE_KEY_A)) {
        ui_cmd(UC_SELECT_ALL, active_tab());
        return true;
    }
    return false;
}

/* ---- the sheets ------------------------------------------------------------------------------------------------ */

bool ui_safety_sheet_open(void) { return S.sheet != SH_NONE; }

#define SHEET(idv, lbl, w)                                                                                          \
    bare_stack(.id = BARE_ID(idv "_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,       \
               .a11y = { .role = BARE_ROLE_DIALOG, .label = (lbl) }, .align = BARE_CENTER,                          \
               .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110))                                                     \
        bare_column(.id = BARE_ID(idv), .width = (w), .padding = 22, .gap = 10, .radius = L.liquid ? 26.0f : 8.0f,   \
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },                                            \
                    .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar, .border = 1, .border_color = L.edge,      \
                    .shadow = L.float_shadow, .animate = L.ui)

static void sheet_title(uint32_t glyph, const char *s, BareColor c) {
    bare_row(.gap = 10, .align = BARE_CENTER) {
        ui_icon(glyph, 18, c);
        bare_text(s, .font = app.font, .size = 17, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
    }
}

static bool escape_pressed(void) {
    static bool was_down;
    bool down = bare_key_down(BARE_KEY_ESCAPE);
    bool esc = down && !was_down;
    was_down = down;
    return esc;
}

static const char *kind_text(PlatLockerKind k) {
    switch (k) {
    case PLAT_LOCKER_SERVICE: return W_OS " service";
    case PLAT_LOCKER_EXPLORER: return W_FM;
    case PLAT_LOCKER_CONSOLE: return "Console app";
    case PLAT_LOCKER_CRITICAL: return "Part of " W_OS;
    case PLAT_LOCKER_WINDOW: return "App";
    default: return "App";
    }
}

static void lockers_box(void) {
    bare_column(.width = BARE_GROW, .padding = 10, .gap = 4, .radius = L.liquid ? 12.0f : 4.0f, .color = L.field,
                .border = 1, .border_color = L.hairline) {
        if (!S.nlockers) small(S.info_only ? "No app is using it." : "No app is using them. Select Retry.", L.muted);
        for (int i = 0; i < S.nlockers; i++) {
            PlatLocker *l = &S.lockers[i];
            char sub[96];
            snprintf(sub, sizeof sub, "%s, process %u%s", kind_text(l->kind), l->pid, l->self ? " (Conqueror)" : "");
            bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER, .a11y = { .role = BARE_ROLE_GROUP, .label = l->name }) {
                ui_icon(IC_LOCK, 14, L.muted);
                bare_column(.width = BARE_GROW, .gap = 1) {
                    text(l->name[0] ? l->name : "An app", L.text, 0);
                    small(sub, L.muted);
                }
                bool can = !l->self && l->kind != PLAT_LOCKER_CRITICAL;
                if (l->kind == PLAT_LOCKER_WINDOW || l->kind == PLAT_LOCKER_EXPLORER)
                    if (ui_button(BARE_IDI("lock_front", (uint32_t)i), IC_OPEN, "Switch to", true, false).clicked &&
                        !plat_locker_front(l->pid, l->started))
                        app_toast("%s has no window to show.", l->name);
                if (ui_button(BARE_IDI("lock_close", (uint32_t)i), IC_CLOSE, "Close", can && !S.act, false).clicked) {
                    S.close_i = i;
                    S.sheet = SH_CLOSE;
                }
            }
        }
        if (S.act && S.act->kind == W_CLOSE) {
            /* Windows waits for the answer of the program; a console program can take 30 seconds to refuse */
            para(W_OS " asked the app to close. This can take up to 30 seconds.", L.muted);
        }
    }
}

static void failed_sheet(bool enter) {
    if (escape_pressed()) { S.sheet = SH_NONE; failed_clear(); return; }
    char title[NAME_MAX_U8 + 96], name[NAME_MAX_U8];
    leaf8(name, sizeof name, S.n ? S.paths[0] : NULL);
    if (S.info_only) snprintf(title, sizeof title, "Apps using \"%s\"", name);
    else if (S.n == 1) snprintf(title, sizeof title, "\"%s\" couldn't be %s", name, verb_of(S.op));
    else snprintf(title, sizeof title, "%d items couldn't be %s", S.n, verb_of(S.op));
    SHEET("safe_failed", title, 560) {
        sheet_title(S.info_only ? IC_LOCK : IC_WARN, title, S.info_only ? L.accent : L.danger);
        if (!S.info_only) {
            bare_column(.width = BARE_GROW, .gap = 2) {
                for (int i = 0; i < S.n && i < LISTED; i++) {
                    char line[NAME_MAX_U8 + 96], nm[NAME_MAX_U8];
                    leaf8(nm, sizeof nm, S.paths[i]);
                    const char *r = reason_of(S.errors[i]);
                    if (r) snprintf(line, sizeof line, "%s: %s", nm, r);
                    else snprintf(line, sizeof line, "%s: " W_OS " refused (" W_ERR_TEXT ")", nm, W_ERR_ARG(S.errors[i]));
                    small(line, L.text);
                }
                if (S.n > LISTED) {
                    char more[48];
                    snprintf(more, sizeof more, "and %d more", S.n - LISTED);
                    small(more, L.muted);
                }
            }
        }
        if (S.locked || S.info_only) {
            para(S.info_only ? "Close the file in these apps, or close the apps." :
                 "These apps are using the items. Close the items there or close the apps, then select Retry.", L.muted);
            lockers_box();
        }
        if (S.denied && !admin_possible())
            para(W_OS " didn't give you permission. The owner of the items or an administrator can change the permissions.", L.muted);
        else if (S.denied)
            para(W_OS " didn't give you permission. You can run this one operation as an administrator. "
                 W_OS " asks you first.", L.muted);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            if (S.info_only) {
                bool again = ui_button(BARE_ID("safe_again"), IC_REFRESH, "Look again", true, false).clicked;
                bool done = ui_button(BARE_ID("safe_done"), 0, "Close", true, true).clicked || enter;
                if (again) find_lockers();
                else if (done) { S.sheet = SH_NONE; failed_clear(); }
            } else {
                bool skip = ui_button(BARE_ID("safe_skip"), 0, "Skip", true, false).clicked;
                bool admin = admin_possible() && ui_button(BARE_ID("safe_admin"), IC_SHIELD, "Try as administrator", !S.act, false).clicked;
                bool again = ui_button(BARE_ID("safe_retry"), IC_REFRESH, "Retry", true, true).clicked || enter;
                if (skip) { S.sheet = SH_NONE; failed_clear(); }
                else if (admin) run_as_admin();
                else if (again) retry();
            }
        }
    }
}

static void close_sheet(void) {
    if (S.close_i < 0 || S.close_i >= S.nlockers) { S.sheet = SH_FAILED; return; }
    PlatLocker *l = &S.lockers[S.close_i];
    if (escape_pressed()) { S.sheet = SH_FAILED; return; }
    char title[300];
    snprintf(title, sizeof title, "Close %s?", l->name[0] ? l->name : "the app");
    SHEET("safe_close_ask", title, 480) {
        sheet_title(IC_WARN, title, L.accent);
        para(W_OS " asks the app to close, as it does when you shut down. The app can ask you to save "
             "your work, or it can refuse to close. Conqueror never forces an app to close.", L.muted);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            bool cancel = ui_button(BARE_ID("safe_close_no"), 0, "Cancel", true, false).clicked;
            bool yes = ui_button(BARE_ID("safe_close_yes"), IC_CLOSE, "Close app", !S.act, true).clicked;
            if (cancel) S.sheet = SH_FAILED;
            else if (yes) {
                Work *w = calloc(1, sizeof *w);
                if (w) {
                    w->pid = l->pid;
                    w->started = l->started;
                    S.act = work_start(W_CLOSE, w);
                }
                S.sheet = SH_FAILED;
            }
        }
    }
}

static void purge_sheet(bool all) {
    if (escape_pressed()) { S.sheet = SH_NONE; return; }
    int n = all ? S.bin.count : marked();
    char title[160];
    if (all && !S.under) snprintf(title, sizeof title, "Empty the " W_BIN "?");
    else if (n == 1) snprintf(title, sizeof title, "Delete 1 item permanently?");
    else snprintf(title, sizeof title, "Delete %d items permanently?", n);
    SHEET("safe_purge", title, 480) {
        sheet_title(IC_DELETE, title, L.danger);
        char line[200];
        snprintf(line, sizeof line, "%s You cannot undo this.",
                 all && !S.under ? "All the items in the " W_BIN " are permanently deleted." :
                 n == 1 ? "The item is permanently deleted." : "These items are permanently deleted.");
        para(line, L.muted);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            bool cancel = ui_button(BARE_ID("safe_purge_no"), 0, "Cancel", true, true).clicked;
            bool yes = ui_button(BARE_ID("safe_purge_yes"), IC_DELETE, all && !S.under ? "Empty" : "Delete permanently",
                                 n > 0, false).clicked;
            if (cancel) S.sheet = SH_NONE;
            else if (yes) { S.sheet = SH_NONE; purge(all); }
        }
    }
}

static void restore_sheet(bool enter) {
    if (escape_pressed() || S.ver_i < 0 || S.ver_i >= S.ver.count) { S.sheet = SH_NONE; return; }
    VerItem *v = &S.ver.items[S.ver_i];
    char title[NAME_MAX_U8 + 64], name[NAME_MAX_U8], when[64], line[NAME_MAX_U8 + 200];
    leaf8(name, sizeof name, S.item);
    when_text(when, sizeof when, v);
    snprintf(title, sizeof title, "Restore \"%s\" from %s?", name, when);
    SHEET("safe_restore", title, 500) {
        sheet_title(IC_RESTORE_ITEM, title, L.accent);
        snprintf(line, sizeof line, "The current \"%s\" goes to the " W_BIN ", and this version takes its place. "
                 "Ctrl+Z undoes it.", name);
        para(line, L.muted);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            bool cancel = ui_button(BARE_ID("safe_restore_no"), 0, "Cancel", true, false).clicked;
            bool yes = ui_button(BARE_ID("safe_restore_yes"), IC_RESTORE_ITEM, "Restore", true, true).clicked || enter;
            if (cancel) S.sheet = SH_NONE;
            else if (yes) { S.sheet = SH_NONE; restore_version(v); }
        }
    }
}

void ui_safety_sheet(void) {
    bool pressed = bare_key_pressed(BARE_KEY_ENTER), enter = S.up && pressed;
    if (S.sheet != SH_NONE && !S.up) bare_focus(0);   /* the button behind the sheet must not get the next Enter */
    if (S.sheet == SH_NONE) S.up = false;
    else if (!pressed && !bare_key_down(BARE_KEY_ENTER)) S.up = true;
    switch (S.sheet) {
    case SH_FAILED: failed_sheet(enter); break;
    case SH_CLOSE: close_sheet(); break;
    case SH_PURGE: case SH_EMPTY:
        if (!ui_safety_shown() || S.view != V_BIN) S.sheet = SH_NONE;
        else purge_sheet(S.sheet == SH_EMPTY);
        break;
    case SH_RESTORE:
        if (!ui_safety_shown() || S.view != V_VER) S.sheet = SH_NONE;
        else restore_sheet(enter);
        break;
    default: break;
    }
}

/* ---- cloud files --------------------------------------------------------------------------------------------- */

bool ui_safety_cloud_here(const Tab *t) {
    if (!t || t->kind != LOC_DIR || !t->path || t->arc || t->remote) return false;
    if (ui_instant_covers(t->path) || ui_seeds_covers(t->path)) return false;   /* our own copy or our seeds, not a cloud */
    if (!S.cloud_dir || plat_path_cmp(S.cloud_dir, t->path)) {
        free(S.cloud_dir);
        S.cloud_dir = w_dup(t->path);
        S.cloud_in = plat_cloud_root(t->path);
    }
    return S.cloud_in;
}

void ui_safety_cloud_mark(const Tab *t, const FsEntry *e) {
    const uint32_t direct = PLAT_ATTR_PINNED | PLAT_ATTR_UNPINNED | PLAT_ATTR_RECALL_ON_DATA_ACCESS |
                            PLAT_ATTR_RECALL_ON_OPEN | PLAT_ATTR_OFFLINE;
    if (!t || t->arc || t->remote || ui_seeds_mark(t, e)) return;
    if (ui_instant_covers(t->path)) {   /* a file of a copy that waits for its bytes (ui_instant.c) */
        if (!(e->attrs & (PLAT_ATTR_RECALL_ON_DATA_ACCESS | PLAT_ATTR_RECALL_ON_OPEN | PLAT_ATTR_OFFLINE))) return;
        bare_stack(.width = 14, .height = 14, .align = BARE_CENTER, .a11y = { .role = BARE_ROLE_IMAGE, .label = "Still copying" }) {
            ui_icon(IC_SYNC, 12, L.muted);
        }
        return;
    }
    bool in_root = !(e->attrs & direct) && ui_safety_cloud_here(t);
    CloudState s = cloud_state(e->attrs, in_root);
    if (s == CLOUD_NONE) return;
    uint32_t glyph = s == CLOUD_ONLINE || s == CLOUD_FREEING ? IC_CLOUD : s == CLOUD_PINNED ? IC_CLOUD_PIN
                   : s == CLOUD_LOCAL ? IC_CLOUD_OK : IC_SYNC;
    BareColor green = L.dark ? BARE_RGBA(108, 203, 95, 255) : BARE_RGBA(16, 124, 16, 255);
    BareColor c = s == CLOUD_ONLINE ? L.accent : s == CLOUD_FREEING ? L.muted : s == CLOUD_WAITING ? L.muted : green;
    bare_stack(.width = 14, .height = 14, .align = BARE_CENTER, .a11y = { .role = BARE_ROLE_IMAGE, .label = cloud_state_name(s) }) {
        ui_icon(glyph, 12, c);
    }
}

static void pin(const wchar_t *const *items, int n, bool keep) {
    int done = 0, failed = 0;
    uint32_t first = 0;
    for (int i = 0; i < n; i++) {
        uint32_t e = plat_cloud_pin(items[i], keep);
        if (e) { failed++; if (!first) first = e; }
        else done++;
    }
    const char *what = keep ? "Always keep on this device" : "Free up space";
    if (!failed) app_toast(done == 1 ? "%s: 1 item" : "%s: %d items", what, done);
    else if (first == 376) app_toast("%s works only for files in a cloud folder, such as OneDrive.", what);
    else if (n == 1) app_toast("%s: the item failed (" W_ERR_TEXT ").", what, W_ERR_ARG(first));
    else app_toast("%s: %d of %d items. The rest failed (" W_ERR_TEXT ").", what, done, n, W_ERR_ARG(first));
    Tab *t = active_tab();
    if (t && done) tab_reload(t, true);
}

/* ---- the commands -------------------------------------------------------------------------------------------- */

bool ui_safety_run(int id, Tab *t, const wchar_t *const *items, int n, const wchar_t *folder) {
    switch (id) {
    case UC_IN_USE:
        if (!n) { app_toast("Select a file first."); return false; }
        show_in_use(items[0]);
        return true;
    case UC_VERSIONS: {
        const wchar_t *p = n ? items[0] : (t && t->kind == LOC_DIR && t->path && !t->arc && !t->remote ? t->path : NULL);
        if (!p || !t) { app_toast("Select a file or a folder first."); return false; }
        open_view(t, V_VER, p);
        return true;
    }
    case UC_RECYCLE:
        if (!t) return false;
        open_view(t, V_BIN, folder);
        return true;
    case UC_RECYCLE_RESTORE: case UC_RECYCLE_PURGE: case UC_RECYCLE_EMPTY:
        if (!ui_safety_recycle_shown() || !S.loaded) { app_toast("Open the " W_BIN " first (:recycle)."); return false; }
        if (S.act || S.load) { app_toast("Wait for the last action to finish."); return false; }
        if (id == UC_RECYCLE_RESTORE) restore_marked();
        else if (id == UC_RECYCLE_PURGE) {
            if (!marked()) { app_toast("Select the items to delete permanently."); return false; }
            S.sheet = SH_PURGE;
        } else {
            if (!S.bin.count) { app_toast("The " W_BIN " is empty."); return false; }
            S.sheet = SH_EMPTY;
        }
        return true;
    case UC_SELECT_ALL: case UC_SELECT_NONE:
        if (!ui_safety_recycle_shown()) return false;
        if (S.loaded && S.mark) bin_select_all(id == UC_SELECT_ALL);
        return true;
    case UC_KEEP: case UC_FREE:
        if (!n) { app_toast("Select the files first."); return false; }
        pin(items, n, id == UC_KEEP);
        return true;
    default:
        return false;
    }
}
