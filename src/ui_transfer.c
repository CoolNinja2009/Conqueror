/* ui_transfer.c: Cut, Copy and Paste of files, with the Windows clipboard so they go to and from Explorer and
 * other apps; the sheet that asks what to do when pasted names are taken; the panel that shows a long transfer
 * and stops it; and Undo for New folder, Rename, Copy and Move. Engine: ops.c and clip.c.
 * Undo also handles Replace of the video editor (UNDO_REPLACE, docs/plans/m13-export.md, section 2.6). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app.h"
#include "plat/plat_ui.h"
#include "addr.h"
#include "clip.h"
#include "ui_xfer_detail.h"
#include "clipboard_files.h"
#include "icons.h"
#include "ops.h"
#include "rename.h"
#include "rules_engine.h"
#include "tags.h"
#include "ui_commands.h"
#include "plat/plat_fileop.h"
#include "vedit.h"
#include "ui_safety.h"
#include "ui_seeds.h"

#define LISTED 8   /* names shown in the conflict sheet and in a report of what failed */

static Tab *tab_by_uid(uint32_t uid) {
    return app_tab_by_uid(uid);
}

static void free_list(wchar_t **list, int n) {
    for (int i = 0; list && i < n; i++) free(list[i]);
    free(list);
}

static void leaf_u8(char *out, int cap, const wchar_t *path) { u8_for_view(out, cap, path_leaf(path)); }

static bool same_dir(const wchar_t *a, const wchar_t *b) {
    size_t na = wcslen(a), nb = wcslen(b);
    while (na > PLAT_ROOT_LEN && a[na - 1] == PLAT_SEP) na--;
    while (nb > PLAT_ROOT_LEN && b[nb - 1] == PLAT_SEP) nb--;
    return na == nb && !plat_path_ncmp(a, b, na);
}

static bool parent_is(const wchar_t *path, const wchar_t *dir) {
    wchar_t parent[ADDR_MAX];
    return path_parent(path, parent, ADDR_MAX) && same_dir(parent, dir);
}

static void *owner(void) { return plat_ui_owner(); }

/* The attributes of a path of any length. */
static uint32_t attrs_of(const wchar_t *path) {
    wchar_t api[ADDR_MAX + 16];
    path_for_api(api, countof(api), path);
    return plat_attrs(api);
}

/* True when Enter answers a sheet: not for the Enter that opened it and is still down. up: false when the sheet opens. */
static bool enter_answers(bool *up) {
    bool pressed = bare_key_pressed(BARE_KEY_ENTER), answers = *up && pressed;
    if (!*up) bare_focus(0);   /* the button behind the sheet that opened it must not get the next Enter */
    if (!pressed && !bare_key_down(BARE_KEY_ENTER)) *up = true;
    return answers;
}

/* ---- the tags of items that moved ---------------------------------------------------------------------------- */

static bool retagged;   /* the searches with a tag term start again in the next frame: the caller can still work on its tab */

void ui_xfer_tags_moved(const wchar_t *const *from, const wchar_t *const *to, int n) {
    if (!tags_moved(from, to, n)) return;   /* a folder filter sees tags_revision */
    retagged = true;
    app_wake();
}

static void retag_list(Tab *t) {
    if (t && tab_searching(t) && (strstr(t->search_q, "tag:") || strstr(t->search_q, "label:"))) tab_reload(t, true);
}

static void retag_update(void) {
    if (!retagged) return;
    retagged = false;
    for (int i = 0; i < app.tab_count; i++) retag_list(app.tabs[i]);
    retag_list(app.pane2);
}

/* A rule must not take an item that Undo puts back into its folder. */
static void undo_guard(const wchar_t *path) {
    char *p = path ? u8_dup_w(path) : NULL;
    if (p) rules_loop_guard_undo(p);
    free(p);
}

/* ---- Undo ------------------------------------------------------------------------------------------------- */

typedef enum UndoKind { UNDO_NEW, UNDO_RENAME, UNDO_RENAMES, UNDO_COPY, UNDO_MOVE, UNDO_REPLACE, UNDO_RECYCLE,
                        UNDO_CUSTOM } UndoKind;

typedef struct Undo {
    UndoKind kind;
    int count;
    wchar_t **now;        /* where each item is now */
    wchar_t **back_dir;   /* move: the folder it came from; recycle: the full path it came from */
    wchar_t **back_name;  /* move: its name there; rename: the old name */
    OpsId *ids;           /* each item's identity when it got there: Undo leaves alone what has changed since */
    wchar_t *group_path;
    OpsId group_id;
    wchar_t *recycled;    /* replace: the original in the Recycle Bin */
    void (*run)(void *ctx), (*drop)(void *ctx), *ctx;   /* custom: the undo of a tool (ui_undo_custom) */
    /* recycle (ui_undo_recycle_then): called after the restore with the original paths that came back. drop(ctx)
     * frees ctx when the record goes. */
    void (*after)(void *ctx, const wchar_t *const *restored, int n);
    char what[NAME_MAX_U8 + 64];
} Undo;

#define UNDO_MAX 16
static Undo undo[UNDO_MAX];
static int undo_count;
static uint32_t undo_mark;    /* the number of records that were made */

static void undo_free(Undo *u) {
    free_list(u->now, u->count);
    free_list(u->back_dir, u->count);
    free_list(u->back_name, u->count);
    free(u->ids);
    free(u->group_path);
    free(u->recycled);
    if ((u->kind == UNDO_CUSTOM || u->kind == UNDO_RECYCLE) && u->ctx && u->drop) u->drop(u->ctx);
    memset(u, 0, sizeof *u);
}

static Undo *undo_push(UndoKind kind, int count) {
    if (undo_count == UNDO_MAX) {
        undo_free(&undo[0]);
        memmove(undo, undo + 1, sizeof(Undo) * (UNDO_MAX - 1));
        undo_count--;
    }
    Undo *u = &undo[undo_count];
    memset(u, 0, sizeof *u);
    u->kind = kind;
    u->now = calloc((size_t)count, sizeof *u->now);
    u->back_dir = calloc((size_t)count, sizeof *u->back_dir);
    u->back_name = calloc((size_t)count, sizeof *u->back_name);
    u->ids = calloc((size_t)count, sizeof *u->ids);
    if (!u->now || !u->back_dir || !u->back_name || !u->ids) { undo_free(u); return NULL; }
    undo_count++;
    undo_mark++;
    return u;
}

uint32_t ui_undo_mark(void) { return undo_mark; }

bool ui_undo_available(void) { return undo_count > 0; }

static void undo_new(const wchar_t *path, const char *name, UndoKind kind) {
    OpsId id;
    if (!ops_identity(path, &id)) return;
    Undo *u = undo_push(kind, 1);
    if (!u) return;
    u->count = 1;
    u->now[0] = w_dup(path);
    u->ids[0] = id;
    snprintf(u->what, sizeof u->what, "%s", name);
}

void ui_undo_new_folder(const wchar_t *path, const char *name) { undo_new(path, name, UNDO_NEW); }
void ui_undo_new_file(const wchar_t *path, const char *name) { undo_new(path, name, UNDO_COPY); }

bool ui_undo_copies(const wchar_t *const *to, int n, const char *what) {
    Undo *u = n > 0 ? undo_push(UNDO_COPY, n) : NULL;
    if (!u) return false;
    for (int i = 0; i < n; i++) {
        if (!ops_identity(to[i], &u->ids[u->count])) continue;
        u->now[u->count++] = w_dup(to[i]);
    }
    if (!u->count) { undo_free(u); undo_count--; return false; }
    snprintf(u->what, sizeof u->what, "%s", what);
    return true;
}

void ui_undo_renames(const wchar_t *const *now, const wchar_t *const *old_names, int n) {
    if (n <= 0) return;
    Undo *u = undo_push(UNDO_RENAMES, n);
    if (!u) return;
    for (int i = 0; i < n; i++) {
        if (!now[i] || !ops_identity(now[i], &u->ids[i])) continue;
        u->now[u->count] = w_dup(now[i]);
        u->back_name[u->count] = w_dup(old_names[i]);
        u->ids[u->count] = u->ids[i];
        u->count++;
    }
    if (!u->count) { undo_free(u); undo_count--; undo_mark--; return; }
    snprintf(u->what, sizeof u->what, u->count == 1 ? "%d item" : "%d items", u->count);
}

void ui_undo_rename(const wchar_t *now, const wchar_t *old_name) {
    OpsId id;
    if (!ops_identity(now, &id)) return;
    Undo *u = undo_push(UNDO_RENAME, 1);
    if (!u) return;
    u->count = 1;
    u->now[0] = w_dup(now);
    u->back_name[0] = w_dup(old_name);
    u->ids[0] = id;
    leaf_u8(u->what, sizeof u->what, now);
}

void ui_undo_replace(const wchar_t *path, const wchar_t *recycled, const char *name) {
    OpsId id;
    if (!path || !recycled || !recycled[0] || !ops_identity(path, &id)) return;
    Undo *u = undo_push(UNDO_REPLACE, 1);
    if (!u) return;
    u->count = 1;
    u->now[0] = w_dup(path);
    u->ids[0] = id;
    u->recycled = w_dup(recycled);
    if (!u->now[0] || !u->recycled) { undo_free(u); undo_count--; return; }
    snprintf(u->what, sizeof u->what, "%s", name ? name : "");
}

/* The undo of a tool: Ctrl+Z calls run(ctx), and run owns ctx then. drop(ctx) frees ctx when the record goes
 * without an undo. */
void ui_undo_custom(const char *what, void (*run)(void *ctx), void (*drop)(void *ctx), void *ctx) {
    Undo *u = undo_push(UNDO_CUSTOM, 1);
    if (!u) { if (drop) drop(ctx); return; }
    u->run = run;
    u->drop = drop;
    u->ctx = ctx;
    snprintf(u->what, sizeof u->what, "%s", what ? what : "");
}

/* A delete to the Recycle Bin: each item is at recycled[i] now and came from from[i]. Undo puts back each item that
 * is still the same item in the Recycle Bin (plat_recycle_restore, with no replace). */
bool ui_undo_recycle(const wchar_t *const *from, const wchar_t *const *recycled, int n, const char *what) {
    if (n <= 0) return false;
    Undo *u = undo_push(UNDO_RECYCLE, n);
    if (!u) return false;
    for (int i = 0; i < n; i++) {
        if (!from[i] || !recycled[i] || !recycled[i][0] || !ops_identity(recycled[i], &u->ids[u->count])) continue;
        u->now[u->count] = w_dup(recycled[i]);
        u->back_dir[u->count] = w_dup(from[i]);
        if (!u->now[u->count] || !u->back_dir[u->count]) {
            free(u->now[u->count]);
            free(u->back_dir[u->count]);
            u->now[u->count] = u->back_dir[u->count] = NULL;
            continue;
        }
        u->count++;
    }
    if (!u->count) { undo_free(u); undo_count--; return false; }
    snprintf(u->what, sizeof u->what, "%s", what ? what : "");
    return true;
}

/* The same as ui_undo_recycle, and after the restore Undo calls after(ctx, paths, n) with the original paths of the
 * items that came back (n > 0 only; the paths are valid during the call). drop(ctx) frees ctx when the record goes.
 * Returns the number of items in the record: an item without a path in the Recycle Bin, or whose path fails the
 * identity check, is not in it. When no record is made (0), drop(ctx) runs at once. */
int ui_undo_recycle_then(const wchar_t *const *from, const wchar_t *const *recycled, int n, const char *what,
                          void (*after)(void *ctx, const wchar_t *const *restored, int n), void (*drop)(void *ctx),
                          void *ctx) {
    if (!ui_undo_recycle(from, recycled, n, what)) {
        if (drop && ctx) drop(ctx);
        return 0;
    }
    Undo *u = &undo[undo_count - 1];
    u->after = after;
    u->drop = drop;
    u->ctx = ctx;
    return u->count;
}

/* ---- the running job ----------------------------------------------------------------------------------------- */

typedef enum JobWhat { DO_COPY, DO_MOVE, DO_UNDO_MOVE, DO_UNDO_COPY } JobWhat;

static struct {
    OpsJob *job;
    JobWhat what;
    OpsConflict how;           /* copy, move: when the name is taken */
    uint32_t tab;              /* where it was started from (selects the result) */
    int count;
    wchar_t **from_dir;        /* copy, move: each item's folder before, for Undo */
    wchar_t **from_name;
    bool from_cut;
    uint32_t seq;              /* the clipboard when a cut was pasted */
    wchar_t dest[ADDR_MAX];
    char dest_u8[NAME_MAX_U8];
    char first[NAME_MAX_U8];
    char names[LISTED][NAME_MAX_U8];
    double started;
    bool cancelling;
    int left_alone;            /* undo: items that changed since and were left */
    wchar_t *group_path;       /* Add to New Folder: remove it only by identity and only when empty */
    OpsId group_id;
    bool *pre;                 /* the destination was there before the job, so Undo must not remove it or move it */
} X;

/* What failed, kept on screen until it's closed. */
static struct {
    bool open;
    char title[NAME_MAX_U8 + 96];
    char line[LISTED][NAME_MAX_U8 + 96];
    int lines, more;
} R;

static struct {
    ClipboardFiles *job;
    bool preparing, cancelled;
    uint32_t tab;
    wchar_t dest[ADDR_MAX];
    OpsId destination;
} V;

/* A copy that waits for the answer of ui_instant.c. */
static struct {
    wchar_t **paths, *dest;
    OpsId *ids, destination;
    int count;
    uint32_t tab;
} W;

bool ui_xfer_busy(void) { return X.job != NULL || V.preparing || W.paths; }

bool ui_xfer_fraction(float *done) {
    if (!X.job) return false;
    OpsProgress p = { 0 };
    ops_progress(X.job, &p);
    *done = (float)p.fraction;
    return true;
}

static void job_clear(void) {
    free_list(X.from_dir, X.count);
    free_list(X.from_name, X.count);
    free(X.group_path);
    free(X.pre);
    memset(&X, 0, sizeof X);
}

/* Moves or copies paths into one folder, or, for an undo, each back into its own (dirs and names per item). */
static bool job_start_checked(JobWhat what, wchar_t **paths, const wchar_t *const *dirs, const wchar_t *const *names,
                              int n, OpsConflict how, uint32_t tab, const OpsId *expected, OpsId destination) {
    if (X.job) { app_toast("Wait for the current transfer to finish."); return false; }   /* its result and its Undo must stay */
    bool move = what == DO_MOVE || what == DO_UNDO_MOVE;
    /* Replace merges into a folder that is there. Undo must not send the old contents to the Recycle Bin. Look before the job
     * starts, because it makes the first items at once. A move that replaces a file keeps its Undo: the record is the file that
     * moved. A move into a folder that is there merges, and Undo must not move the whole folder away. */
    bool *pre = calloc((size_t)n, sizeof *pre);
    for (int i = 0; pre && (what == DO_COPY || what == DO_MOVE) && how == OPS_REPLACE && i < n; i++) {
        wchar_t target[ADDR_MAX];
        if (!path_join(target, ADDR_MAX, dirs[i], path_leaf(paths[i]))) continue;
        uint32_t a = attrs_of(target);
        pre[i] = a != PLAT_ATTR_INVALID && (what == DO_COPY || (a & PLAT_ATTR_DIRECTORY));
    }
    if (move) ui_seeds_let_go((const wchar_t *const *)paths, n);
    OpsJob *j = ops_transfer_checked((const wchar_t *const *)paths, dirs, names, n, move, how, owner(), app_wake,
                                     expected, destination);
    if (!j) {
        free(pre);
        app_toast("Couldn't start. Nothing was changed.");
        ui_cmd_unattended_note(UI_NOTE_REFUSED, "Couldn't start. Nothing was changed.");
        return false;
    }
    job_clear();
    X.job = j;
    X.what = what;
    X.how = how;
    X.tab = tab;
    X.count = n;
    X.started = bare_time();
    ui_xfer_detail_begin(n);
    X.from_dir = calloc((size_t)n, sizeof *X.from_dir);
    X.from_name = calloc((size_t)n, sizeof *X.from_name);
    X.pre = pre;
    for (int i = 0; i < n; i++) {
        wchar_t parent[ADDR_MAX];
        if (X.from_dir && path_parent(paths[i], parent, ADDR_MAX)) X.from_dir[i] = w_dup(parent);
        if (X.from_name) X.from_name[i] = w_dup(path_leaf(paths[i]));
        if (i < LISTED) leaf_u8(X.names[i], NAME_MAX_U8, paths[i]);
    }
    snprintf(X.first, sizeof X.first, "%s", X.names[0]);
    wcsncpy(X.dest, dirs[0], ADDR_MAX - 1);
    if (path_is_root(X.dest)) u8_from_w(X.dest_u8, sizeof X.dest_u8, X.dest, -1);
    else leaf_u8(X.dest_u8, sizeof X.dest_u8, X.dest);
    bare_wake_in(0.35f);
    return true;
}

uint32_t ui_xfer_group(Tab *t, wchar_t **paths, const OpsId *ids, int n, const wchar_t *parent, const wchar_t *name) {
    if (ui_xfer_busy() || ui_ops_busy()) return PLAT_ERR_BUSY;
    wchar_t dest[ADDR_MAX];
    if (!path_join(dest, ADDR_MAX, parent, name)) return PLAT_ERR_FILENAME_EXCED_RANGE;
    for (int i = 0; i < n; i++)
        if (ops_inside(dest, paths[i])) return PLAT_ERR_CIRCULAR_DEPENDENCY;
    const wchar_t **dirs = malloc(sizeof *dirs * (size_t)n);
    wchar_t *record = w_dup(dest);
    if (!dirs || !record) { free(dirs); free(record); return PLAT_ERR_NOT_ENOUGH_MEMORY; }
    for (int i = 0; i < n; i++) dirs[i] = dest;
    uint32_t result = ops_new_folder(parent, name);
    if (!result) {
        OpsId group;
        if (!ops_identity(dest, &group)) result = PLAT_ERR_FILE_NOT_FOUND;
        else if (!job_start_checked(DO_MOVE, paths, dirs, NULL, n, OPS_KEEP_BOTH, t->uid, ids, group)) {
            ops_remove_new_folder(dest, group);
            result = PLAT_ERR_NOT_ENOUGH_MEMORY;
        } else {
            X.group_path = record;
            X.group_id = group;
            record = NULL;
        }
    }
    free(record);
    free(dirs);
    return result;
}

/* ---- Cut, Copy ------------------------------------------------------------------------------------------------ */

static struct {
    uint32_t seq;          /* the clipboard right after the cut: the marks last while it's unchanged */
    wchar_t **paths;
    int count;
} C;

static void cut_clear(void) {
    free_list(C.paths, C.count);
    memset(&C, 0, sizeof C);
}

bool ui_xfer_is_cut(const Tab *t, const FsEntry *e) {
    if (!C.count || clip_seq() != C.seq) return false;
    if (t->kind == LOC_DIR && !tab_searching(t)) {   /* the cheap way: same folder, same name */
        wchar_t name[NAME_MAX_U8];
        w_from_u8(name, NAME_MAX_U8, e->name, -1);
        for (int i = 0; i < C.count; i++)
            if (!plat_path_cmp(path_leaf(C.paths[i]), name) && parent_is(C.paths[i], t->path)) return true;
        return false;
    }
    wchar_t p[ADDR_MAX];
    tab_entry_path(t, e, p, ADDR_MAX);
    for (int i = 0; i < C.count; i++)
        if (!plat_path_cmp(C.paths[i], p)) return true;
    return false;
}

int ui_xfer_selection(Tab *t, wchar_t ***out) {
    *out = NULL;
    int cap = t->sel.count ? t->sel.count : 1, n = 0;
    wchar_t **list = calloc((size_t)cap, sizeof *list);
    if (!list) return 0;
    for (int i = 0; i < tab_count(t) && n < cap; i++) {
        const FsEntry *e = tab_at(t, i);
        bool take = t->sel.count ? tab_selected(t, e->id) : e->id == t->focus && ui_files_focus_shown();
        if (!take) continue;
        wchar_t p[ADDR_MAX];
        tab_entry_path(t, e, p, ADDR_MAX);
        if (p[0] && (list[n] = w_dup(p))) n++;
    }
    if (!n) { free(list); return 0; }
    *out = list;
    return n;
}

bool ui_xfer_can_copy(const Tab *t) {
    return t && tab_lists(t) && !t->arc && (t->sel.count > 0 || (t->focus && ui_files_focus_shown()));
}
bool ui_xfer_can_paste(const Tab *t) {
    if (t && t->arc) return ui_arc_can_change(t) && clip_has_files();   /* files are added to the archive */
    return t && t->kind == LOC_DIR && t->path && !ui_xfer_busy() && !ui_ops_busy() &&
           (clip_has_files() || clipboard_has_virtual_files() || clip_has_image() || clip_has_text());
}

static void copy_owned(wchar_t **list, int n, bool cut);

void ui_xfer_copy_path(const wchar_t *path, bool cut) {
    wchar_t **list = calloc(1, sizeof *list);
    if (!list || !(list[0] = w_dup(path))) { free(list); return; }
    copy_owned(list, 1, cut);
}

void ui_xfer_copy(Tab *t, bool cut) {
    if (!ui_xfer_can_copy(t)) return;
    wchar_t **list;
    int n = ui_xfer_selection(t, &list);
    if (!n) return;
    copy_owned(list, n, cut);
}

static void copy_owned(wchar_t **list, int n, bool cut) {
    if (!clip_put_files((const wchar_t *const *)list, n, cut, owner())) {
        app_toast("Another app is using the clipboard. Try again.");
        free_list(list, n);
        return;
    }
    char name[NAME_MAX_U8];
    leaf_u8(name, sizeof name, list[0]);
    cut_clear();   /* copying something new clears the old marks */
    if (cut) {
        C.seq = clip_seq();
        C.paths = list;
        C.count = n;
        if (n == 1) app_toast("Cut \"%s\"", name);
        else app_toast("Cut %d items", n);
    } else {
        if (n == 1) app_toast("Copied \"%s\"", name);
        else app_toast("Copied %d items", n);
        free_list(list, n);
    }
}

/* ---- Paste, and the question about taken names ------------------------------------------------------------- */

static struct {
    bool open, up;
    bool move, from_cut;
    uint32_t tab, seq;
    wchar_t **paths;
    OpsId *ids;
    OpsId destination;
    int count;
    wchar_t dest[ADDR_MAX];
    char dest_u8[NAME_MAX_U8];
    char taken[LISTED][NAME_MAX_U8];
    int taken_count;
} Q;

bool ui_xfer_sheet_open(void);

static void question_close(void) {
    free_list(Q.paths, Q.count);
    free(Q.ids);
    memset(&Q, 0, sizeof Q);
}

static void paste_start(wchar_t **paths, int n, bool move, bool from_cut, uint32_t seq, const wchar_t *dest,
                        uint32_t tab, OpsConflict how, const OpsId *ids, OpsId destination) {
    const wchar_t **dirs = malloc(sizeof *dirs * (size_t)n);
    if (!dirs) return;
    for (int i = 0; i < n; i++) dirs[i] = dest;
    if (job_start_checked(move ? DO_MOVE : DO_COPY, paths, dirs, NULL, n, how, tab, ids, destination)) {
        X.from_cut = from_cut;
        X.seq = seq;
    }
    free(dirs);
}

/* The items in dest that these items replace. free_list it */
static wchar_t **replaced_by(wchar_t *const *paths, int n, const wchar_t *dest) {
    wchar_t **over = calloc((size_t)(n ? n : 1), sizeof *over), p[ADDR_MAX];
    for (int i = 0; over && i < n; i++) if (path_join(p, ADDR_MAX, dest, path_leaf(paths[i]))) over[i] = w_dup(p);
    return over;
}
static bool rule_can_replace(wchar_t *const *paths, int n, const wchar_t *dest) {
    wchar_t **over = replaced_by(paths, n, dest);
    if (!over) return false;
    const bool can = !ui_seeds_needs((const wchar_t *const *)over, n);
    if (can) ui_seeds_let_go((const wchar_t *const *)over, n);
    free_list(over, n);
    return can;
}

/* A copy without a conflict: ui_instant.c can take it. True when it looks at the sources now; W has the copy then. */
static bool instant_try(wchar_t **list, int n, const wchar_t *dest, uint32_t tab, OpsId *ids, OpsId destination) {
    if (!ui_instant_offer((const wchar_t *const *)list, n, dest, tab)) return false;
    W.dest = w_dup(dest);
    W.paths = list;
    W.ids = ids;
    W.destination = destination;
    W.count = n;
    W.tab = tab;
    bare_wake_in(0.02f);
    return true;
}

static void instant_wait(void) {
    if (!W.paths) return;
    int a = ui_instant_answer();
    if (!a) { bare_wake_in(0.02f); return; }
    wchar_t **list = W.paths, *dest = W.dest;
    OpsId *ids = W.ids;
    int n = W.count;
    W.paths = NULL;                          /* not busy, so that the ordinary copy can start */
    if (a < 0 && dest) paste_start(list, n, false, false, 0, dest, W.tab, OPS_KEEP_BOTH, ids, W.destination);
    free_list(list, n);
    free(ids);
    free(dest);
    memset(&W, 0, sizeof W);
}

void ui_xfer_plain_copy(const wchar_t *const *paths, int n, const wchar_t *dest, uint32_t tab) {
    if (ui_xfer_busy() || ui_ops_busy() || n < 1) return;
    paste_start((wchar_t **)paths, n, false, false, 0, dest, tab, OPS_KEEP_BOTH, NULL, (OpsId){ 0 });
}

/* Copies or moves list into dest: refuses a folder into itself, asks when names are taken there, then starts.
 * Takes the list over. from_cut: it came off the clipboard as a cut (seq: the clipboard then). */
static void transfer_into(wchar_t **list, int n, bool move, bool from_cut, uint32_t seq, const wchar_t *dest,
                          uint32_t tab, OpsId *ids, OpsId destination) {
    int here = 0, taken = 0;
    for (int i = 0; i < n; i++) {
        uint32_t a = attrs_of(list[i]);
        if (a != PLAT_ATTR_INVALID && (a & PLAT_ATTR_DIRECTORY) && ops_inside(dest, list[i])) {
            char name[NAME_MAX_U8];
            leaf_u8(name, sizeof name, list[i]);
            app_toast("\"%s\" can't go inside itself. Choose another folder.", name);
            ui_cmd_unattended_note(UI_NOTE_REFUSED, "A folder can't go inside itself.");
            free_list(list, n);
            free(ids);
            return;
        }
        if (parent_is(list[i], dest)) here++;
        else if (ops_taken(dest, path_leaf(list[i]))) {
            if (taken < LISTED) leaf_u8(Q.taken[taken], NAME_MAX_U8, list[i]);
            taken++;
        }
    }
    if (move && ui_instant_needs((const wchar_t *const *)list, n)) {
        ui_cmd_unattended_note(UI_NOTE_REFUSED, "The item is still being copied.");
        free_list(list, n);
        free(ids);
        return;
    }
    if (move && here == n) {
        app_toast(n == 1 ? "It's already in this folder." : "They're already in this folder.");
        ui_cmd_unattended_note(UI_NOTE_NOTHING_TO_DO, "It's already in this folder.");
        free_list(list, n);
        free(ids);
        return;
    }
    OpsConflict rule_how;
    bool unattended = ui_cmd_unattended(&rule_how);
    if (!taken || unattended) {   /* a copy into its own folder gets "name - Copy", as in Explorer */
        /* Not for the staged files of another app (V): they go away when this function returns, before an instant copy has them. */
        bool staged = V.job && !V.preparing;
        if (!move && !taken && !here && !unattended && !staged && instant_try(list, n, dest, tab, ids, destination)) return;
        /* a rule gives its own answer (conflict:) and no sheet opens */
        if (taken && rule_how == OPS_REPLACE && !rule_can_replace(list, n, dest)) {
            ui_cmd_unattended_note(UI_NOTE_REFUSED, "A seed needs the item.");
            free_list(list, n);
            free(ids);
            memset(Q.taken, 0, sizeof Q.taken);
            return;
        }
        paste_start(list, n, move, from_cut, seq, dest, tab, taken ? rule_how : OPS_KEEP_BOTH, ids, destination);
        free_list(list, n);
        free(ids);
        memset(Q.taken, 0, sizeof Q.taken);
        return;
    }
    Q.open = true;
    Q.move = move;
    Q.from_cut = from_cut;
    Q.tab = tab;
    Q.seq = seq;
    Q.paths = list;
    Q.ids = ids;
    Q.destination = destination;
    Q.count = n;
    Q.taken_count = taken;
    wcsncpy(Q.dest, dest, ADDR_MAX - 1);
    if (path_is_root(Q.dest)) u8_from_w(Q.dest_u8, sizeof Q.dest_u8, Q.dest, -1);
    else leaf_u8(Q.dest_u8, sizeof Q.dest_u8, Q.dest);
}

static bool stage_destination(const wchar_t *dest, uint32_t tab) {
    if (ui_xfer_busy() || ui_ops_busy() || ui_xfer_sheet_open() || V.job || !dest || wcslen(dest) >= ADDR_MAX) return false;
    if (!ops_identity(dest, &V.destination)) return false;
    wcscpy(V.dest, dest);
    V.tab = tab;
    return true;
}

static void stage_started(ClipboardFiles *job) {
    V.job = job;
    V.preparing = job != NULL;
    if (job) bare_wake_in(0.1f);
    else app_toast("Couldn't read the files from the other app.");
}

void ui_xfer_drop_virtual(PlatClipData *data, const wchar_t *dest) {
    if (ui_arc_in_archive(dest)) { app_toast("Save the files to a folder first, then add them to the archive."); return; }
    Tab *t = active_tab();
    if (stage_destination(dest, t ? t->uid : 0)) stage_started(clipboard_stage_files(data, app_wake));
    else app_toast("Choose an available folder and wait for other transfers to finish.");
}

void ui_xfer_paste(Tab *t) { ui_xfer_paste_into(t, NULL); }

void ui_xfer_paste_into(Tab *t, const wchar_t *dir) {
    /* With a destination (a drive or a folder of a menu) the tab can show Home, This PC or an archive. */
    if (!t || (!dir && (t->kind != LOC_DIR || !t->path))) return;
    if (dir ? ui_arc_in_archive(dir) : t->arc) {   /* the files are added to the archive; a cut leaves them where they are */
        wchar_t **files;
        bool was_cut = false;
        int k = clip_get_files(&files, &was_cut, owner());
        if (!k) { app_toast("The clipboard has no files to add to the archive."); return; }
        ui_arc_add(dir ? dir : t->path, (const wchar_t *const *)files, k);
        for (int i = 0; i < k; i++) free(files[i]);
        free(files);
        return;
    }
    if (ui_xfer_busy() || ui_ops_busy()) { app_toast("Wait for the current transfer to finish, then paste."); return; }
    if (Q.open) return;
    wchar_t **list;
    bool cut = false;
    uint32_t seq = clip_seq();
    int n = clip_get_files(&list, &cut, owner());
    if (!n) {
        if (clipboard_has_virtual_files()) {
            if (stage_destination(dir ? dir : t->path, t->uid)) stage_started(clipboard_stage_paste(app_wake));
            else app_toast("The destination folder is unavailable.");
            return;
        }
        if (dir) { app_toast("Copy files before pasting here."); return; }
        uint32_t count;
        void *png = clip_png_copy(owner(), &count);
        if (png) { ui_ops_paste_png(t, png, count); return; }
        wchar_t *text = clip_text_copy(owner());
        if (text) ui_ops_paste_text(t, text);
        else app_toast("The clipboard has no readable files, screenshot or text.");
        return;
    }
    /* clip_get_files' list is freed the same way (malloc'd names in a calloc'd array) */
    transfer_into(list, n, cut, cut, seq, dir ? dir : t->path, t->uid, NULL, (OpsId){ 0 });
}

void ui_xfer_drop(const wchar_t *const *paths, int n, bool move, const wchar_t *dest) {
    if (n <= 0 || !dest || !dest[0]) return;
    if (ui_arc_in_archive(dest)) {   /* a copy into the archive */
        if (ui_cmd_unattended(NULL)) {
            ui_cmd_unattended_note(UI_NOTE_REFUSED, "A rule can't put items into an archive.");
            return;
        }
        ui_arc_add(dest, paths, n);
        return;
    }
    if (ui_xfer_busy() || ui_ops_busy()) {
        app_toast("Wait for the current transfer to finish, then drop.");
        ui_cmd_unattended_note(UI_NOTE_REFUSED, "Another transfer is running.");
        return;
    }
    if (Q.open || (ui_xfer_sheet_open() && !ui_cmd_unattended(NULL))) {
        ui_cmd_unattended_note(UI_NOTE_REFUSED, "Another transfer is running.");
        return;
    }
    wchar_t **list = calloc((size_t)n, sizeof *list);
    if (!list) return;
    int k = 0;
    for (int i = 0; i < n; i++)
        if (paths[i] && (list[k] = w_dup(paths[i]))) k++;
    if (!k) { free(list); return; }
    Tab *t = active_tab();
    transfer_into(list, k, move, false, 0, dest, t ? t->uid : 0, NULL, (OpsId){ 0 });
}

/* ---- to the other pane: says where first ------------------------------------------------------------------ */

static struct {
    bool open, up, move, choose, focus;
    uint32_t tab;
    wchar_t **paths;
    OpsId *ids;
    int count;
    char dest_u8[ADDR_MAX * 3];
    char first[NAME_MAX_U8];
    char error[160];
} T;

static void pane_close(void) {
    free_list(T.paths, T.count);
    free(T.ids);
    memset(&T, 0, sizeof T);
}

bool ui_xfer_sheet_open(void) { return Q.open || T.open || V.preparing; }

static void title_row(uint32_t glyph, const char *text, BareColor c);
static void body(const char *text, BareColor c);

static void select_destination(const wchar_t *path) {
    u8_from_w(T.dest_u8, sizeof T.dest_u8, path, -1);
    T.error[0] = 0;
}

static void destination_sheet(Tab *t, const wchar_t *const *paths, int n, bool move, Tab *o) {
    if (!t) return;
    if (ui_xfer_busy() || ui_ops_busy()) { app_toast("Wait for the current transfer to finish."); return; }
    pane_close();
    if (paths && n > 0) {
        T.paths = calloc((size_t)n, sizeof *T.paths);
        for (int i = 0; T.paths && i < n; i++) {
            if (!(T.paths[i] = w_dup(paths[i]))) break;
            T.count++;
        }
        if (T.count != n) { pane_close(); app_toast("Couldn't read the selection. Try again."); return; }
    } else T.count = ui_xfer_selection(t, &T.paths);
    if (!T.count) { pane_close(); app_toast("Select something to %s first.", move ? "move" : "copy"); return; }
    T.ids = calloc((size_t)T.count, sizeof *T.ids);
    if (!T.ids) { pane_close(); return; }
    for (int i = 0; i < T.count; i++) {
        if (!ops_identity(T.paths[i], &T.ids[i])) {
            pane_close();
            app_toast("Couldn't read a selected item. Refresh, then try again.");
            return;
        }
    }
    T.open = true;
    T.move = move;
    T.choose = o == NULL;
    T.focus = T.choose;
    T.tab = o ? o->uid : t->uid;
    if (o) select_destination(o->path);
    leaf_u8(T.first, sizeof T.first, T.paths[0]);
    app.menu = MENU_NONE;
}

void ui_xfer_to_folder(Tab *t, const wchar_t *const *paths, int n, bool move) {
    destination_sheet(t, paths, n, move, NULL);
}

void ui_xfer_to_pane(bool move) {
    Tab *o = app_other_pane();
    if (!o || o->kind != LOC_DIR || !o->path || tab_searching(o)) {
        app_toast("Open a folder in the other pane first.");
        return;
    }
    destination_sheet(active_tab(), NULL, 0, move, o);
}

static void destination_confirm(void) {
    wchar_t input[ADDR_MAX], dest[ADDR_MAX], api[ADDR_MAX + 16];
    w_from_u8(input, ADDR_MAX, T.dest_u8, -1);
    bool absolute = plat_is_abs(input);
    if (!absolute || !path_normalize(dest, ADDR_MAX, input)) {
        snprintf(T.error, sizeof T.error, "Enter a full folder path or choose Browse.");
        return;
    }
    path_for_api(api, countof(api), dest);
    uint32_t attrs = plat_attrs(api);
    OpsId destination;
    if (attrs == PLAT_ATTR_INVALID || !(attrs & PLAT_ATTR_DIRECTORY) || !ops_identity(dest, &destination)) {
        snprintf(T.error, sizeof T.error, "Choose an available destination folder.");
        return;
    }
    if (ui_xfer_busy() || ui_ops_busy() || Q.open) {   /* one that started while this sheet was open */
        snprintf(T.error, sizeof T.error, "Wait for the current transfer to finish.");
        return;
    }
    wchar_t **list = T.paths;
    OpsId *ids = T.ids;
    int count = T.count;
    bool move = T.move;
    uint32_t tab = T.tab;
    T.paths = NULL;
    T.ids = NULL;
    T.count = 0;
    pane_close();
    transfer_into(list, count, move, false, 0, dest, tab, ids, destination);
}

static void destination_presets(void) {
    Tab *other = app_other_pane();
    if (other && other->kind == LOC_DIR && other->path && !tab_searching(other) &&
        ui_button(BARE_ID("dest_other"), IC_SIDEBAR, "Other pane", true, false).clicked) select_destination(other->path);
    if (app.pin_count) body("Pinned folders", L.muted);
    for (int i = 0; i < app.pin_count; i++) {
        if (ui_button(BARE_IDI("dest_pin", i), IC_PIN, app.pins[i].name, true, false).clicked) select_destination(app.pins[i].path);
    }
    int recent = history_count(HIST_LOCATION);
    if (recent) body("Recent folders", L.muted);
    for (int i = 0; i < recent && i < 8; i++) {
        const char *path = history_at(HIST_LOCATION, i);
        if (!path) continue;
        wchar_t folder[ADDR_MAX];
        w_from_u8(folder, ADDR_MAX, path, -1);
        char name[NAME_MAX_U8];
        leaf_u8(name, sizeof name, folder);
        if (ui_button(BARE_IDI("dest_recent", i), IC_HISTORY, name, true, false).clicked) select_destination(folder);
    }
}

static void pane_sheet(void) {
    if (bare_key_down(BARE_KEY_ESCAPE)) { pane_close(); return; }
    char title[NAME_MAX_U8 + 64], line[ADDR_MAX * 3 + 64];
    const char *verb = T.move ? "Move" : "Copy";
    const char *target = T.choose ? "to folder" : "to the other pane";
    if (T.count == 1) snprintf(title, sizeof title, "%s \"%s\" %s", verb, T.first, target);
    else snprintf(title, sizeof title, "%s %d items %s", verb, T.count, target);
    snprintf(line, sizeof line, "%s into %s", T.count == 1 ? "It goes" : "They go", T.dest_u8);
    bare_stack(.id = BARE_ID("pane_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
               .a11y = { .role = BARE_ROLE_DIALOG, .label = title },
               .align = BARE_CENTER, .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110)) {
        bare_column(.id = BARE_ID("pane_sheet"), .width = 520, .padding = 22, .gap = 12, .radius = L.liquid ? 26.0f : 8.0f,
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar,
                    .border = 1, .border_color = L.edge, .shadow = L.float_shadow, .animate = L.ui) {
            title_row(T.move ? IC_CUT : IC_COPY, title, L.accent);
            bool submitted = false;
            if (T.choose) {
                BareBox field = { .padding = 8, .color = L.field, .border = 1, .border_color = L.field_border };
                bare_row(.width = BARE_GROW, .gap = 8) {
                    if (T.focus) { T.focus = false; bare_focus(BARE_ID("dest_path")); }
                    BareState s = bare_input(T.dest_u8, sizeof T.dest_u8, .id = BARE_ID("dest_path"), .style = &field,
                                             .placeholder = "Destination folder", .width = BARE_GROW);
                    if (s.changed) T.error[0] = 0;
                    submitted = s.submitted;
                    if (ui_button(BARE_ID("dest_browse"), IC_FOLDER, "Browse…", true, false).clicked) {
                        wchar_t path[ADDR_MAX], initial[ADDR_MAX];
                        w_from_u8(initial, ADDR_MAX, T.dest_u8, -1);
                        if (shell_pick_folder(initial, path, ADDR_MAX)) select_destination(path);
                    }
                }
                bare_column(.width = BARE_GROW, .height = 184, .scroll = BARE_SCROLL_Y, .gap = 4) { destination_presets(); }
            } else body(line, L.muted);
            if (T.error[0]) body(T.error, L.danger);
            bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
                bool cancel = ui_button(BARE_ID("pane_cancel"), 0, "Cancel", true, false).clicked;
                bool go = ui_button(BARE_ID("pane_go"), 0, verb, true, true).clicked || submitted;
                if (!T.choose && enter_answers(&T.up)) go = true;
                if (cancel) pane_close();
                else if (go) destination_confirm();
            }
        }
    }
}

/* The files that Replace overwrites can be sources of seeds: the question of ui_seeds.c comes first, and the paste after its answer. */
typedef struct Held {
    wchar_t **paths, dest[ADDR_MAX];
    OpsId *ids, destination;
    int n;
    bool move, from_cut;
    uint32_t seq, tab;
} Held;
static int held;   /* pastes that wait for that answer: the staged files of another app (V) must stay for them */
static void held_free(void *ctx) {
    Held *h = ctx;
    held--;
    free_list(h->paths, h->n);
    free(h->ids);
    free(h);
}
static void held_go(void *ctx) {
    Held *h = ctx;
    const uint32_t a = attrs_of(h->dest);
    if (ui_xfer_busy() || ui_ops_busy()) app_toast("Another operation is running, so nothing was replaced.");
    else if (a == PLAT_ATTR_INVALID || !(a & PLAT_ATTR_DIRECTORY)) app_toast("That folder is gone. Nothing was changed.");
    else paste_start(h->paths, h->n, h->move, h->from_cut, h->seq, h->dest, h->tab, OPS_REPLACE, h->ids, h->destination);
    held_free(h);
}
static bool replace_asks(void) {
    wchar_t **over = replaced_by(Q.paths, Q.count, Q.dest);
    Held *h = calloc(1, sizeof *h);
    bool asks = false;
    if (over && h) {
        *h = (Held){ .paths = Q.paths, .ids = Q.ids, .destination = Q.destination, .n = Q.count, .move = Q.move, .from_cut = Q.from_cut, .seq = Q.seq, .tab = Q.tab };
        wcscpy(h->dest, Q.dest);
        held++;
        asks = ui_seeds_asks((const wchar_t *const *)over, Q.count, UI_SEEDS_REPLACE, held_go, held_free, h);
        if (!asks) { held--; ui_seeds_let_go((const wchar_t *const *)over, Q.count); }
    }
    if (over) free_list(over, Q.count);
    if (asks) { Q.paths = NULL; Q.ids = NULL; Q.count = 0; }
    else free(h);
    return asks;
}

static void question_answer(OpsConflict how) {
    if (ui_xfer_busy() || ui_ops_busy()) { app_toast("Wait for the current transfer to finish."); return; }   /* the sheet stays */
    if (how == OPS_REPLACE && replace_asks()) { question_close(); return; }
    uint32_t a = attrs_of(Q.dest);
    if (a != PLAT_ATTR_INVALID && (a & PLAT_ATTR_DIRECTORY))
        paste_start(Q.paths, Q.count, Q.move, Q.from_cut, Q.seq, Q.dest, Q.tab, how, Q.ids, Q.destination);
    else app_toast("That folder is gone. Nothing was changed.");
    question_close();
}

/* The app closes. A copy that runs stops, and no partial file stays behind: the fast engine stops inside a file and removes it.
 * The shell engine completes its file first, so there is a limit for a very large one. */
void ui_xfer_quit(void) {
    if (!X.job) return;
    OpsResult r;
    ops_cancel(X.job);
    for (int i = 0; i < 1500 && !ops_finished(X.job, &r); i++) plat_sleep(10);
    if (!ops_finished(X.job, &r)) return;
    ops_free(X.job);
    job_clear();
}

/* The command and the click on the panel. false: nothing runs. */
bool ui_xfer_details(void) {
    if (X.job) ui_xfer_detail_toggle(0);
    else if (ui_xfer_detail_result()) ui_xfer_detail_close();
    else return ui_instant_details();
    return true;
}

/* ---- finishing -------------------------------------------------------------------------------------------- */

static const char *why(uint32_t e) {
    switch (e) {
    case PLAT_ERR_SHARING_VIOLATION:
    case PLAT_ERR_LOCK_VIOLATION: return "it's open in another app";
    case PLAT_ERR_ACCESS_DENIED: return "you don't have permission";
    case PLAT_ERR_DISK_FULL:
    case PLAT_ERR_HANDLE_DISK_FULL: return "there isn't enough space";
    case PLAT_ERR_FILE_NOT_FOUND:
    case PLAT_ERR_PATH_NOT_FOUND: return "it was moved or removed";
    case PLAT_ERR_FILENAME_EXCED_RANGE: return "the path would be too long";
    case PLAT_ERR_WRITE_PROTECT: return "the drive is read-only";
    case PLAT_ERR_DIR_NOT_EMPTY: return "some of what's inside couldn't be moved";
    case PLAT_ERR_NOT_READY:
    case PLAT_ERR_BAD_NETPATH:
    case PLAT_ERR_NETNAME_DELETED: return "the drive or share isn't available";
    default: return NULL;
    }
}

static void report_line(const char *name, const char *w, uint32_t e) {
    if (R.lines == LISTED) { R.more++; return; }
    if (w) snprintf(R.line[R.lines++], sizeof R.line[0], "%s: %s", name, w);
#ifdef _WIN32
    else snprintf(R.line[R.lines++], sizeof R.line[0], "%s: Windows refused (error 0x%08X)", name, e);
#else
    else snprintf(R.line[R.lines++], sizeof R.line[0], "%s: " W_OS " refused (" W_ERR_TEXT ")", name, W_ERR_ARG(plat_fileop_err_of((PlatResult)e)));
#endif
}

/* failed: also the items that failed as a whole. The items inside copied folders that stayed behind are always in it. */
static void report(const char *title, bool failed) {
    memset(&R, 0, sizeof R);
    R.open = true;
    snprintf(R.title, sizeof R.title, "%s", title);
    for (int i = 0; i < X.count; i++) {
        uint32_t e = 0;
        char name[NAME_MAX_U8];
        OpsItemState s = ops_item(X.job, i, NULL, &e, NULL);
        if (failed && (s == OPS_ITEM_FAILED || s == OPS_ITEM_INTO_ITSELF)) {
            snprintf(name, sizeof name, "%s", i < LISTED ? X.names[i] : "");
            if (!name[0] && X.from_name && X.from_name[i]) u8_from_w(name, sizeof name, X.from_name[i], -1);
            report_line(name, s == OPS_ITEM_INTO_ITSELF ? "a folder can't go inside itself" : why(e), e);
        }
        const wchar_t *path = NULL;
        int n = s == OPS_ITEM_DONE ? ops_missing(X.job, i, &path, &e) : 0;
        if (!n) continue;
        size_t skip = X.from_dir && X.from_dir[i] ? wcslen(X.from_dir[i]) : 0;       /* "Trip\\day 2\\a.jpg" */
        if (path && skip < wcslen(path)) path += skip;
        while (path && plat_is_sep(*path)) path++;
        u8_from_w(name, sizeof name, path ? path : L"", -1);
        report_line(name, why(e), e);
        R.more += n - 1;                                                              /* a job keeps the first one of each folder */
    }
}

static void report_failures(const char *title) { report(title, true); }

/* Folders that are there without some of their items. */
static void report_missing(const OpsResult *r, bool copy) {
    char title[NAME_MAX_U8 + 96];
    const char *verb = copy ? "Copied" : "Moved";
    if (r->done == 1 && r->count == 1)
        snprintf(title, sizeof title, r->missing == 1 ? "%s \"%s\", but %d item inside it wasn't:" : "%s \"%s\", but %d items inside it weren't:",
                 verb, X.first, r->missing);
    else snprintf(title, sizeof title, r->missing == 1 ? "%s %d items, but %d item inside them wasn't:" : "%s %d items, but %d items inside them weren't:",
                  verb, r->done, r->missing);
    report(title, false);
}

/* The user stopped the job, and before that some items could not be copied. A stop must not hide them. */
static void stopped_report(const OpsResult *r) {
    char title[96];
    int n = r->failed + r->missing;
    snprintf(title, sizeof title, n == 1 ? "%d item couldn't be %s before you stopped:" : "%d items couldn't be %s before you stopped:",
             n, X.what == DO_MOVE ? "moved" : "copied");
    report(title, true);
}

/* Items that a program uses or that need an administrator: the sheet of ui_safety.c (Retry, Skip, the programs,
 * "Try as administrator") in place of the report. */
static bool safety_sheet(void) {
    if ((X.what != DO_COPY && X.what != DO_MOVE) || !X.from_dir || !X.from_name || X.group_path) return false;
    wchar_t **paths = calloc((size_t)X.count, sizeof *paths);
    uint32_t *errors = calloc((size_t)X.count, sizeof *errors);
    for (int i = 0; paths && errors && i < X.count; i++) {
        uint32_t e = 0;
        wchar_t from[ADDR_MAX];
        if (ops_item(X.job, i, NULL, &e, NULL) != OPS_ITEM_FAILED || !X.from_dir[i] || !X.from_name[i] ||
            !path_join(from, ADDR_MAX, X.from_dir[i], X.from_name[i]) || !(paths[i] = w_dup(from)))
            continue;
        errors[i] = plat_fileop_err_of((PlatResult)e);
    }
    bool shown = paths && errors &&
                 ui_safety_failed(X.what == DO_MOVE ? UI_SAFE_MOVE : UI_SAFE_COPY, (const wchar_t *const *)paths, errors,
                                  X.count, X.dest);
    if (shown) ui_safety_conflict(X.how);
    free_list(paths, paths ? X.count : 0);
    free(errors);
    return shown;
}

static void record_undo(void) {
    int done = 0;
    for (int i = 0; i < X.count; i++)
        if (ops_item(X.job, i, NULL, NULL, NULL) == OPS_ITEM_DONE && !(X.pre && X.pre[i])) done++;
    if (!done) return;
    Undo *u = undo_push(X.what == DO_MOVE ? UNDO_MOVE : UNDO_COPY, done);
    if (!u) return;
    if (X.group_path) {
        u->group_path = w_dup(X.group_path);
        u->group_id = X.group_id;
    }
    for (int i = 0; i < X.count; i++) {
        const wchar_t *now = NULL;
        OpsId id;
        if (ops_item(X.job, i, &now, NULL, &id) != OPS_ITEM_DONE || !now) continue;
        if (X.pre && X.pre[i]) continue;
        int k = u->count++;
        u->now[k] = w_dup(now);
        u->ids[k] = id;
        if (X.from_dir && X.from_dir[i]) u->back_dir[k] = w_dup(X.from_dir[i]);
        if (X.from_name && X.from_name[i]) u->back_name[k] = w_dup(X.from_name[i]);
    }
    if (u->count == 1) leaf_u8(u->what, sizeof u->what, u->now[0]);   /* not X.first: that one can be an item that failed */
    else snprintf(u->what, sizeof u->what, "%d items", u->count);
}

static void select_result(void) {
    Tab *t = tab_by_uid(X.tab);
    if (!t) return;
    if (X.group_path) {
        if (t->kind == LOC_DIR && t->path && parent_is(X.group_path, t->path) && !tab_searching(t)) {
            tab_select_soon(t, X.dest_u8);
            tab_reload(t, true);
        } else if (tab_searching(t)) {
            wchar_t parent[ADDR_MAX];
            if (path_parent(X.group_path, parent, ADDR_MAX)) tab_go(t, LOC_DIR, parent, X.dest_u8);
        }
        return;
    }
    if (tab_searching(t)) { tab_reload(t, true); return; }
    for (int i = 0; i < X.count; i++) {
        const wchar_t *now = NULL;
        if (ops_item(X.job, i, &now, NULL, NULL) != OPS_ITEM_DONE || !now) continue;
        if (t->kind == LOC_DIR && t->path && parent_is(now, t->path)) {
            char name[NAME_MAX_U8];
            leaf_u8(name, sizeof name, now);
            tab_select_soon(t, name);
        }
        break;
    }
}

static void toast_undo(void) {
    app.toast_undo = undo_count > 0;
    if (app.toast_undo) bare_wake_in(6.2f);
}

static void stage_release(void) {
    clipboard_stage_free(V.job);
    memset(&V, 0, sizeof V);
}

static void stage_update(void) {
    if (!V.job) return;
    if (!V.preparing) {
        if (!X.job && !Q.open && !held) stage_release();
        return;
    }
    uint32_t error;
    if (!clipboard_stage_done(V.job, &error)) { bare_wake_in(0.1f); return; }
    V.preparing = false;
    if (V.cancelled || error || !tab_by_uid(V.tab)) {
        if (V.cancelled || error == PLAT_ERR_CANCELLED) app_toast("Paste canceled.");
        else if (error) app_toast("Couldn't read the files from the other app (" W_ERROR " 0x%08X).", error);
        stage_release();
        return;
    }
    int n;
    const wchar_t *const *items = clipboard_stage_paths(V.job, &n);
    wchar_t **list = n > 0 ? calloc((size_t)n, sizeof *list) : NULL;
    OpsId current;
    if (!ops_identity(V.dest, &current) || !ops_same(current, V.destination)) {
        free(list);
        app_toast("The destination folder changed. Paste again to choose it.");
        stage_release();
        return;
    }
    int copied = 0;
    for (int i = 0; list && i < n; i++) {
        if (!(list[i] = w_dup(items[i]))) break;
        copied++;
    }
    if (copied == n && n > 0) transfer_into(list, n, false, false, 0, V.dest, V.tab, NULL, V.destination);
    else {
        free_list(list, n);
        app_toast("Couldn't prepare the files to paste.");
    }
    if (!X.job && !Q.open) stage_release();
}

/* The outcome of the last job that ended (ui_xfer_last). */
static struct {
    uint64_t seq;
    UiJobKind kind;
    OpsResult result;
    int pairs;
    UiJobPair pair[UI_JOB_PAIRS];
} Last;

static void keep_outcome(const OpsResult *r) {
    for (int i = 0; i < Last.pairs; i++) {
        free((void *)Last.pair[i].from);
        free((void *)Last.pair[i].to);
    }
    memset(Last.pair, 0, sizeof Last.pair);
    Last.seq++;
    Last.kind = X.what == DO_COPY ? UI_JOB_COPY : X.what == DO_MOVE ? UI_JOB_MOVE : UI_JOB_UNDO;
    Last.result = *r;
    Last.pairs = 0;
    for (int i = 0; i < X.count && Last.pairs < UI_JOB_PAIRS; i++) {
        UiJobPair *p = &Last.pair[Last.pairs++];
        const wchar_t *now = NULL;
        p->state = ops_item(X.job, i, &now, &p->error, NULL);
        wchar_t from[ADDR_MAX];
        if (X.from_dir && X.from_dir[i] && X.from_name && X.from_name[i] &&
            path_join(from, ADDR_MAX, X.from_dir[i], X.from_name[i]))
            p->from = w_dup(from);
        if (X.what == DO_UNDO_COPY) now = NULL;   /* a delete: app.h tells that "to" is NULL (not the Recycle Bin path) */
        p->to = now ? w_dup(now) : NULL;
    }
}

bool ui_xfer_last(UiJobOutcome *out) {
    if (!Last.seq) return false;
    out->seq = Last.seq;
    out->kind = Last.kind;
    out->result = Last.result;
    out->pairs = Last.pairs;
    out->pair = Last.pair;
    return true;
}

void ui_xfer_update(void) {
    retag_update();
    if (C.count && clip_seq() != C.seq) cut_clear();   /* something else went on the clipboard */
    stage_update();
    instant_wait();
    ui_instant_update();
    if (!X.job) return;
    OpsResult r;
    ui_xfer_detail_feed(X.job);
    if (!ops_finished(X.job, &r)) { bare_wake_in(0.1f); return; }
    ui_xfer_detail_feed(X.job);                                               /* the last figures */
    ui_sizes_after_ops();
    bool copy = X.what == DO_COPY, move = X.what == DO_MOVE;
    wchar_t **olds = calloc((size_t)(X.count ? X.count : 1), sizeof *olds);
    const wchar_t **news = calloc((size_t)(X.count ? X.count : 1), sizeof *news);
    for (int i = 0; (move || X.what == DO_UNDO_MOVE) && i < X.count; i++) {   /* seeds and their sources have new places */
        const wchar_t *now = NULL;
        wchar_t was[ADDR_MAX];
        if (ops_item(X.job, i, &now, NULL, NULL) == OPS_ITEM_DONE && now && X.from_dir && X.from_dir[i] && X.from_name && X.from_name[i] &&
            path_join(was, ADDR_MAX, X.from_dir[i], X.from_name[i])) {
            ui_seeds_moved(was, now);
            icons_moved(was, now);   /* a folder keeps the icon it was given */
            if (olds && news) { olds[i] = w_dup(was); news[i] = now; }
            if (!move) undo_guard(now);   /* again: the job can be longer than the guard of its start */
        }
    }
    if (olds && news) ui_xfer_tags_moved((const wchar_t *const *)olds, news, X.count);
    free_list(olds, X.count);
    free(news);
    const wchar_t **places = calloc((size_t)(X.count ? X.count : 1), sizeof *places);
    for (int i = 0; places && i < X.count; i++) if (ops_item(X.job, i, &places[i], NULL, NULL) != OPS_ITEM_DONE) places[i] = NULL;
    if (places) ui_seeds_changed(places, X.count, false);                     /* a replaced item can be a source */
    free(places);
    const char *verb = copy ? "copied" : X.what == DO_UNDO_COPY ? "removed" : "moved";
    char title[200];
    if (move && X.from_cut && r.done == r.count) clip_moved(X.seq, owner());   /* can't be pasted a second time */
    if (move && X.from_cut) cut_clear();
    /* the second item with one name got a free name: what was there before is not its place, so Undo can take it back */
    for (int i = 0; X.pre && i < X.count; i++) if (ops_free_named(X.job, i)) X.pre[i] = false;
    uint32_t mark = undo_mark;
    int merged = 0;                  /* a move into a folder that was there: no Undo for it */
    for (int i = 0; move && X.pre && i < X.count; i++) merged += X.pre[i] && ops_item(X.job, i, NULL, NULL, NULL) == OPS_ITEM_DONE;
    if (copy || move) record_undo();
    const bool recorded = undo_mark != mark;   /* else the Undo button would undo an older action */

    if (X.what == DO_UNDO_COPY || X.what == DO_UNDO_MOVE) {
        const char *done = X.what == DO_UNDO_COPY ? "Undid the copy. Moved %d to the " W_BIN : "Moved %d back";
        if (r.done) snprintf(title, sizeof title, done, r.done);
        else snprintf(title, sizeof title, "Nothing could be undone");
        if (r.failed + r.skipped + X.left_alone) {
            size_t n = strlen(title);
            snprintf(title + n, sizeof title - n, ". Skipped %d that changed since or couldn't be moved.",
                     r.failed + r.skipped + X.left_alone);
        }
        if (X.group_path && !r.aborted && !r.failed && !r.skipped && !X.left_alone) {
            uint32_t error = ops_remove_new_folder(X.group_path, X.group_id);
            if (error == PLAT_ERR_DIR_NOT_EMPTY)
                snprintf(title + strlen(title), sizeof title - strlen(title), ". The folder still contains other items.");
        }
        app_toast("%s", title);
    } else if (r.aborted && r.done == 0) {
        app_toast("Stopped. Nothing was %s.", verb);
        if (r.failed) stopped_report(&r);
    } else if (r.aborted) {
        const char *was = r.done == 1 || r.count == 1 ? "was" : "were";
        if (r.partial && r.count == 1) app_toast("Stopped. Only a part of \"%s\" was %s.", X.first, verb);
        else if (r.partial) app_toast("Stopped. %d of %d items %s %s, %d of them only in part.", r.done, r.count, was, verb, r.partial);
        else app_toast("Stopped. %d of %d %s %s %s.", r.done, r.count, r.count == 1 ? "item" : "items", was, verb);
        if (recorded) toast_undo();
        if (r.failed + r.missing) stopped_report(&r);
    } else if (r.failed) {
        if (r.done) snprintf(title, sizeof title, "%d of %d items %s %s. These weren't:", r.done, r.count,
                             r.done == 1 ? "was" : "were", verb);
        else snprintf(title, sizeof title, r.count == 1 ? "It couldn't be %s:" : "None of the items could be %s:", verb);
        if (!safety_sheet()) report_failures(title);
        else if (r.missing) report_missing(&r, copy);
        if (r.done) { app_toast("%d of %d items %s %s", r.done, r.count, r.done == 1 ? "was" : "were", verb); if (recorded) toast_undo(); }
    } else if (r.missing) {
        report_missing(&r, copy);
        if (r.count == 1) app_toast(copy ? "Copied \"%s\", but not all of it" : "Moved \"%s\", but not all of it", X.first);
        else app_toast(copy ? "Copied %d items, but not all of them completely" : "Moved %d items, but not all of them completely", r.done);
        if (recorded) toast_undo();
    } else if (r.done == 0) {
        if (r.skipped == 1) app_toast("Skipped. Nothing was %s.", verb);
        else app_toast("All %d were skipped. Nothing was %s.", r.skipped, verb);
    } else {
        if (r.count == 1) app_toast(copy ? "Copied \"%s\" to %s" : "Moved \"%s\" to %s", X.first, X.dest_u8);
        else if (r.skipped) {
            char what[24];
            snprintf(what, sizeof what, r.done == 1 ? "%d item" : "%d items", r.done);
            app_toast(copy ? "Copied %s to %s. %d %s skipped." : "Moved %s to %s. %d %s skipped.", what, X.dest_u8, r.skipped,
                      r.skipped == 1 ? "was" : "were");
        }
        else app_toast(copy ? "Copied %d items to %s" : "Moved %d items to %s", r.done, X.dest_u8);
        if (recorded) toast_undo();
    }
    if (merged) {   /* added to the message of the end, and its Undo button stays */
        char said[sizeof app.toast];
        snprintf(said, sizeof said, "%s", app.toast);
        size_t len = strlen(said);
        if (len && said[len - 1] == '.') said[len - 1] = 0;
        const bool can = app.toast_undo;
        app_toast("%s. Merged folders can't be undone.", said);
        app.toast_undo = can;
        if (can) bare_wake_in(6.2f);
    }
    if (move && X.group_path && !r.done) ops_remove_new_folder(X.group_path, X.group_id);
    else if (copy || move) select_result();
    else {
        Tab *t = tab_by_uid(X.tab);
        if (t && tab_searching(t)) tab_reload(t, true);
    }
    keep_outcome(&r);
    ui_xfer_detail_end(app.toast);
    ops_free(X.job);
    job_clear();
    if (V.job && !V.preparing && !Q.open && !held) stage_release();
}

/* ---- Undo ------------------------------------------------------------------------------------------------- */

void ui_undo_toast(void) { toast_undo(); }

void ui_undo(void) {
    if (!X.job && ui_instant_undo()) return;
    if (ui_xfer_busy() || ui_ops_busy()) { app_toast("Wait for the current transfer to finish, then undo."); return; }
    if (!undo_count) { app_toast("There's nothing to undo."); return; }
    Undo *u = &undo[undo_count - 1];
    Tab *t = active_tab();
    uint32_t tab = t ? t->uid : 0;
    /* only what's still the same item where it was left */
    int same = 0;
    bool *ok = calloc((size_t)(u->count ? u->count : 1), sizeof *ok);
    for (int i = 0; ok && i < u->count; i++) {
        OpsId id;
        ok[i] = u->now[i] && ops_identity(u->now[i], &id) && ops_same(id, u->ids[i]);
        if (ok[i]) same++;
    }
    char name[NAME_MAX_U8];
    switch (u->kind) {
    case UNDO_NEW: {
        uint32_t e = ok && ok[0] ? ops_remove_new_folder(u->now[0], u->ids[0]) : PLAT_ERR_FILE_NOT_FOUND;
        if (!e) app_toast("Removed the new folder \"%s\"", u->what);
        else if (e == PLAT_ERR_DIR_NOT_EMPTY) app_toast("\"%s\" isn't empty, so it was kept.", u->what);
        else app_toast("\"%s\" has been moved, renamed or removed since, so the change wasn't undone.", u->what);
        break;
    }
    case UNDO_RENAME: {
        u8_from_w(name, sizeof name, u->back_name[0], -1);
        ui_seeds_let_go((const wchar_t *const *)u->now, 1);
        wchar_t up[ADDR_MAX], back[ADDR_MAX];
        bool placed = u->now[0] && path_parent(u->now[0], up, ADDR_MAX) && path_join(back, ADDR_MAX, up, u->back_name[0]);
        if (ok && ok[0] && placed) undo_guard(back);
        uint32_t e = ok && ok[0] ? ops_rename(u->now[0], u->back_name[0]) : PLAT_ERR_FILE_NOT_FOUND;
        if (!e) {
            if (placed) {
                ui_seeds_moved(u->now[0], back);
                icons_moved(u->now[0], back);
                const wchar_t *place = back;
                ui_xfer_tags_moved((const wchar_t *const *)u->now, &place, 1);
            }
            app_toast("Renamed back to \"%s\"", name);
            if (t && !tab_searching(t)) tab_select_soon(t, name);
            else if (t) tab_reload(t, true);
        } else if (e == PLAT_ERR_ALREADY_EXISTS || e == PLAT_ERR_FILE_EXISTS) {
            app_toast("Couldn't rename it back. The name \"%s\" is already taken.", name);
        } else if (e == PLAT_ERR_SHARING_VIOLATION || e == PLAT_ERR_LOCK_VIOLATION) {
            app_toast("\"%s\" is open in another app. Close it there, then undo again.", u->what);
            free(ok);
            return;   /* the record stays for a second try */
        } else if (e == PLAT_ERR_ACCESS_DENIED) {   /* it can stay so, and then the records before it would wait for ever */
            app_toast("\"%s\" couldn't be renamed back. You may not have permission, or an app is using something in it.", u->what);
        } else {
            app_toast("\"%s\" has been moved or changed since, so the change wasn't undone.", u->what);
        }
        break;
    }
    case UNDO_RENAMES: {
        /* the ones still where the rename left them, back to their old names, in an order that frees names first */
        const wchar_t **names = calloc((size_t)u->count, sizeof *names);
        uint32_t *errs = calloc((size_t)u->count, sizeof *errs);
        wchar_t **places = calloc((size_t)u->count, sizeof *places);
        int back = 0;
        if (names && errs) {
            for (int i = 0; i < u->count; i++) {
                wchar_t up[ADDR_MAX], was[ADDR_MAX];
                names[i] = ok && ok[i] ? u->back_name[i] : NULL;
                if (names[i] && path_parent(u->now[i], up, ADDR_MAX) && path_join(was, ADDR_MAX, up, names[i])) undo_guard(was);
            }
            ui_seeds_let_go((const wchar_t *const *)u->now, u->count);
            back = rename_apply((const wchar_t *const *)u->now, names, u->count, errs, places);
            if (places) {
                icons_moved_many((const wchar_t *const *)u->now, (const wchar_t *const *)places, u->count);
                ui_xfer_tags_moved((const wchar_t *const *)u->now, (const wchar_t *const *)places, u->count);
            }
            for (int i = 0; i < u->count; i++) {
                wchar_t up[ADDR_MAX], was[ADDR_MAX];
                if (names[i] && !errs[i] && path_parent(u->now[i], up, ADDR_MAX) && path_join(was, ADDR_MAX, up, names[i])) ui_seeds_moved(u->now[i], was);
            }
        }
        int left = u->count - back;
        if (back && !left) app_toast(back == 1 ? "Restored 1 item." : "Restored %d items.", back);
        else if (back) app_toast("Restored %d of %d items. Skipped %d that changed since or couldn't be renamed.",
                                 back, back + left, left);
        else app_toast("Nothing was renamed back. The items have changed since.");
        free_list(places, u->count);
        free(names);
        free(errs);
        if (t) tab_reload(t, true);
        break;
    }
    case UNDO_COPY:
    case UNDO_MOVE: {
        if (!same) { app_toast("Those items have been moved, renamed or removed since, so nothing was undone."); break; }
        wchar_t **paths = calloc((size_t)same, sizeof *paths);
        const wchar_t **dirs = calloc((size_t)same, sizeof *dirs), **names = calloc((size_t)same, sizeof *names);
        OpsId *expected = calloc((size_t)same, sizeof *expected);
        int k = 0;
        for (int i = 0; paths && dirs && names && expected && i < u->count; i++) {
            if (!ok[i] || (u->kind == UNDO_MOVE && !u->back_dir[i])) continue;
            paths[k] = u->now[i];
            dirs[k] = u->back_dir[i];
            names[k] = u->back_name[i];
            expected[k] = u->ids[i];
            k++;
        }
        bool started = false;
        if (k && u->kind == UNDO_MOVE) {
            for (int i = 0; i < k; i++) {
                wchar_t was[ADDR_MAX];
                if (path_join(was, ADDR_MAX, dirs[i], names[i])) undo_guard(was);
            }
            started = job_start_checked(DO_UNDO_MOVE, paths, dirs, names, k, OPS_SKIP, tab, expected, (OpsId){ 0 });
            if (started && u->group_path) {
                X.group_path = u->group_path;
                u->group_path = NULL;
                X.group_id = u->group_id;
            }
        } else if (k) {
            /* a copy's undo removes the copies, to the Recycle Bin as Explorer's does */
            if (!ui_seeds_free_or_say((const wchar_t *const *)paths, k)) {
                free(paths);
                free(dirs);
                free(names);
                free(expected);
                free(ok);
                return;                                      /* the record stays for a second try */
            }
            OpsJob *j = ops_delete((const wchar_t *const *)paths, k, true, owner(), app_wake);
            if (j) {
                job_clear();
                X.job = j;
                X.what = DO_UNDO_COPY;
                X.tab = tab;
                X.count = k;
                X.started = bare_time();
                ui_xfer_detail_begin(k);
                leaf_u8(X.first, sizeof X.first, paths[0]);
                started = true;
            }
        }
        if (started) X.left_alone = u->count - k;
        free(paths);
        free(dirs);
        free(names);
        free(expected);
        if (!started) { free(ok); return; }   /* keep the record: it may work on a second try */
        break;
    }
    case UNDO_RECYCLE: {
        /* Each item that is still in the Recycle Bin goes back to its path. A path that is taken now keeps its item,
         * and the deleted item stays in the Recycle Bin. */
        int back = 0, taken = 0, denied = 0;
        const wchar_t **dbin = calloc((size_t)(u->count ? u->count : 1), sizeof *dbin);
        const wchar_t **dto = calloc((size_t)(u->count ? u->count : 1), sizeof *dto);
        char first[NAME_MAX_U8] = "";
        const wchar_t **restored = u->after ? calloc((size_t)u->count, sizeof *restored) : NULL;
        /* the long form (path_for_api): an item path can have 260 characters or more */
        wchar_t *api = malloc(sizeof *api * PLAT_LONG_PATH_MAX);
        for (int i = 0; i < u->count; i++) {
            if (!(ok && ok[i])) continue;
            if (api) path_for_api(api, PLAT_LONG_PATH_MAX, u->back_dir[i]);
            undo_guard(u->back_dir[i]);
            uint32_t e = api ? plat_recycle_restore(u->now[i], api) : PLAT_ERR_NOT_ENOUGH_MEMORY;
            if (!e) {
                if (!back) leaf_u8(first, sizeof first, u->back_dir[i]);
                if (restored) restored[back] = u->back_dir[i];
                back++;
            } else if (e == PLAT_ERR_ALREADY_EXISTS || e == PLAT_ERR_FILE_EXISTS) taken++;
            else if (e == PLAT_ERR_ACCESS_DENIED && dbin && dto) {   /* its folder belongs to an administrator */
                dbin[denied] = u->now[i];
                dto[denied++] = u->back_dir[i];
            }
        }
        int left = u->count - back;
        if (back == 1 && !left) app_toast("Restored \"%s\" from the " W_BIN ".", first);
        else if (back && !left) app_toast("Restored %d items from the " W_BIN ".", back);
        else if (back) app_toast("Restored %d of %d items. Left in the " W_BIN ": %d that changed since or "
                                 "whose names are taken.",
                                 back, u->count, left);
        else if (taken) app_toast("Nothing was restored because the original names are taken.");
        else app_toast("Nothing was restored. The items are no longer in the " W_BIN ".");
        if (back && t && tab_searching(t)) tab_reload(t, true);
        else if (back == 1 && !left && t && t->kind == LOC_DIR && t->path && parent_is(u->back_dir[0], t->path)) tab_select_soon(t, first);
        /* the hook of ui_undo_recycle_then (for example the unpack of the Clean screen); undo_free then drops ctx */
        if (u->after && restored && back) u->after(u->ctx, restored, back);
        if (denied && ui_safety_restore_admin(dbin, dto, denied, u->after, u->drop, u->ctx)) {
            app_toast(denied == 1 ? "1 item needs administrator rights to come back." : "%d items need administrator rights to come back.", denied);
            u->ctx = NULL;   /* the administrator step has it now */
        }
        free(dbin);
        free(dto);
        free(restored);
        free(api);
        break;
    }
    case UNDO_REPLACE: {
        /* The new video gets a free "(edited)" name (it is never deleted), then the original comes back from the
         * Recycle Bin to its path. When the original can not come back, the new video gets its name back. */
        leaf_u8(name, sizeof name, u->now[0]);
        if (!(ok && ok[0]) || !u->recycled) {
            app_toast("\"%s\" has been moved or changed since, so the change wasn't undone.", name);
            break;
        }
        wchar_t dir[ADDR_MAX], stem[ADDR_MAX], fresh[ADDR_MAX];
        const wchar_t *leaf = path_leaf(u->now[0]), *dot = wcsrchr(leaf, L'.');
        size_t n = dot && dot != leaf ? (size_t)(dot - leaf) : wcslen(leaf);
        if (n >= ADDR_MAX) n = ADDR_MAX - 1;
        wmemcpy(stem, leaf, n);
        stem[n] = 0;
        uint32_t e = PLAT_ERR_INVALID_PARAMETER;
        if (path_parent(u->now[0], dir, ADDR_MAX) && vedit_free_name(dir, stem, dot && dot != leaf ? dot : L"", fresh, ADDR_MAX))
            e = ops_rename(u->now[0], path_leaf(fresh));
        if (e) {
            app_toast("Couldn't restore the original (" W_ERR_TEXT ").", W_ERR_ARG(e));
            break;
        }
        char fresh_u8[NAME_MAX_U8];
        leaf_u8(fresh_u8, sizeof fresh_u8, fresh);
        wchar_t api[ADDR_MAX + 16];
        path_for_api(api, countof(api), u->now[0]);
        e = plat_recycle_restore(u->recycled, api);
        if (e) {
            char why[NAME_MAX_U8 + 160];
            if (e == PLAT_ERR_ALREADY_EXISTS || e == PLAT_ERR_FILE_EXISTS)
                snprintf(why, sizeof why, "Couldn't restore the original because the name \"%s\" is taken.", name);
            else if (e == PLAT_ERR_FILE_NOT_FOUND || e == PLAT_ERR_PATH_NOT_FOUND)
                snprintf(why, sizeof why, "Couldn't restore the original because it's no longer in the " W_BIN ".");
            else
                snprintf(why, sizeof why, "Couldn't restore the original (" W_ERR_TEXT ").", W_ERR_ARG(e));
            if (ops_rename(fresh, leaf))   /* the new video stays at the free name */
                app_toast("%s The new video is now \"%s\".", why, fresh_u8);
            else
                app_toast("%s", why);
            break;
        }
        app_toast("The original \"%s\" is back. The new video is now \"%s\".", name, fresh_u8);
        if (t && t->kind == LOC_DIR && t->path && parent_is(u->now[0], t->path) && !tab_searching(t)) tab_select_soon(t, name);
        else if (t && tab_searching(t)) tab_reload(t, true);
        break;
    }
    case UNDO_CUSTOM: {
        /* the record goes first: run can put a new one on the list (:fm on and :fm off undo each other) */
        void (*run)(void *) = u->run, (*drop)(void *) = u->drop, *ctx = u->ctx;
        free(ok);
        u->ctx = NULL;
        undo_free(u);
        undo_count--;
        if (run) run(ctx);
        else if (drop) drop(ctx);
        return;
    }
    }
    free(ok);
    undo_free(u);
    undo_count--;
}

/* ---- the conflict sheet, the transfer panel, the report ------------------------------------------------------- */

static void title_row(uint32_t glyph, const char *text, BareColor c) {
    bare_row(.gap = 10, .align = BARE_CENTER) {
        ui_icon(glyph, 18, c);
        bare_text(text, .font = app.font, .size = 17, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
    }
}

static void body(const char *text, BareColor c) {
    bare_text(text, .font = app.font, .size = L.font, .color = c, .shadow = L.text_shadow);
}

static void names_box(char (*names)[NAME_MAX_U8], int shown, int total) {
    char more[64];
    bare_column(.width = BARE_GROW, .padding = 10, .gap = 3, .radius = L.liquid ? 12.0f : 4.0f, .color = L.field,
                .border = 1, .border_color = L.hairline) {
        for (int i = 0; i < shown; i++)
            bare_text(names[i], .font = app.font, .size = 12.5f, .color = L.text, .nowrap = true, .ellipsis = true);
        if (total > shown) {
            snprintf(more, sizeof more, "and %d more", total - shown);
            bare_text(more, .font = app.font, .size = 12.5f, .color = L.muted, .nowrap = true);
        }
    }
}

static void question_sheet(void) {
    if (!tab_by_uid(Q.tab)) { question_close(); return; }
    if (bare_key_pressed(BARE_KEY_ESCAPE)) { question_close(); return; }
    char title[NAME_MAX_U8 + 64], line[NAME_MAX_U8 + 200];
    if (Q.taken_count == 1) snprintf(title, sizeof title, "\"%s\" is already in %s", Q.taken[0], Q.dest_u8);
    else snprintf(title, sizeof title, "%d names are already in %s", Q.taken_count, Q.dest_u8);
    bare_stack(.id = BARE_ID("xfer_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
               .a11y = { .role = BARE_ROLE_DIALOG, .label = title },
               .align = BARE_CENTER, .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110)) {
        bare_column(.id = BARE_ID("xfer_sheet"), .width = 520, .padding = 22, .gap = 12, .radius = L.liquid ? 26.0f : 8.0f,
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar,
                    .border = 1, .border_color = L.edge, .shadow = L.float_shadow, .animate = L.ui) {
            title_row(IC_WARN, title, L.accent);
            if (Q.taken_count > 1) names_box(Q.taken, Q.taken_count < LISTED ? Q.taken_count : LISTED, Q.taken_count);
            if (Q.taken_count == 1)
                snprintf(line, sizeof line, "Keep both gives the new one a free name. Replace overwrites the existing "
                         "one, which is lost.");
            else
                snprintf(line, sizeof line, "%s %d items. Replace overwrites the existing ones, which are lost. Keep "
                         "both gives the new ones free names, and Skip leaves those %d out.",
                         Q.move ? "Moving" : "Copying", Q.count, Q.taken_count);
            body(line, L.muted);
            bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
                bool cancel = ui_button(BARE_ID("xfer_cancel"), 0, "Cancel", true, false).clicked;
                bool replace = ui_button(BARE_ID("xfer_replace"), 0, "Replace", true, false).clicked;
                bool skip = ui_button(BARE_ID("xfer_skip"), 0, "Skip", true, false).clicked;
                /* Enter keeps both: the answer that loses nothing */
                bool both = ui_button(BARE_ID("xfer_both"), 0, "Keep both", true, true).clicked;
                if (enter_answers(&Q.up)) both = true;
                if (cancel) question_close();
                else if (replace) question_answer(OPS_REPLACE);
                else if (skip) question_answer(OPS_SKIP);
                else if (both) question_answer(OPS_KEEP_BOTH);
            }
        }
    }
}

static void transfer_panel(void) {
    bool running = X.job && (bare_time() - X.started > 0.4 || X.cancelling);
    bool archives = ui_arc_panel_wanted();
    bool videos = ui_vedit_panel_wanted();   /* the exports of the video editor */
    bool instant = ui_instant_panel_wanted(), seeds = ui_seeds_panel_wanted(), copies = ui_copies_panel_wanted();
    const char *result = X.job || R.open ? NULL : ui_xfer_detail_result();   /* the detailed view stays open after the end */
    if (!running && !R.open && !result && !archives && !videos && !instant && !seeds && !copies) {
        ui_arc_panel();   /* draws nothing yet; keeps the wake for a job that shows soon */
        return;
    }
    OpsProgress p = { 0 };
    char title[NAME_MAX_U8 + 64], sub[NAME_MAX_U8 + 64];
    if (running) {
        ops_progress(X.job, &p);
        const char *verb = X.what == DO_COPY ? "Copying" : X.what == DO_UNDO_COPY ? "Undoing a copy of" : "Moving";
        if (X.count == 1) snprintf(title, sizeof title, "%s \"%s\"", verb, X.first);
        else snprintf(title, sizeof title, "%s %d items", verb, X.count);
        if (X.cancelling) snprintf(sub, sizeof sub, "Stopping after the current file");
        else if (X.what == DO_UNDO_COPY || X.what == DO_UNDO_MOVE) snprintf(sub, sizeof sub, "Undoing");
        else if (p.current >= 0 && p.current < LISTED && X.count > 1)
            snprintf(sub, sizeof sub, "To %s: %s, %d of %d", X.dest_u8, X.names[p.current], p.items_done + 1, X.count);
        else snprintf(sub, sizeof sub, "To %s", X.dest_u8);
    }
    bare_column(.position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW, .justify = BARE_END,
                .align = BARE_END, .pad = { 18, 18, L.glassy && L.part[TP_DOCK] != 2 ? 74.0f : 18.0f, 18 },   /* above the dock */
                .gap = 10, .passthrough = true) {
        ui_arc_panel();   /* archive jobs share the panel, above a file transfer */
        ui_vedit_panel();   /* the video exports too (ui_vedit_export.c) */
        ui_seeds_panel();     /* the work for the seeds (ui_seeds.c) */
        ui_copies_panel();    /* the copies with a check (ui_copies.c) */
        /* and the copies whose files are ready before their bytes (ui_instant.c). A card without details has about this height */
        const float small_card = 118;
        float room = bare_window_size().y - small_card * (float)ui_copies_panel_cards();
        ui_instant_panel(running || R.open || result ? room - small_card : room, small_card);
        room -= small_card * (float)ui_instant_panel_cards();
        bool open = ui_xfer_detail_open(0) && !R.open;
        float width = open ? ui_xfer_detail_width(true) : 380, inner = width - 32;
        if (running || R.open || result)
        bare_column(.id = BARE_ID("xfer_panel"), .width = width, .padding = 16, .gap = open ? 13.0f : 9.0f, .radius = L.liquid ? 20.0f : 8.0f,
                    .a11y = { .role = BARE_ROLE_GROUP, .label = running ? title : result ? result : R.title },
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar,
                    .border = 1, .border_color = L.edge, .shadow = L.float_shadow, .animate = L.ui) {
            if (running) {
                ui_xfer_detail_head(0, title, sub, false, p.fraction, inner);
                if (open) ui_xfer_detail_body(ui_xfer_detail_view(), inner, room, X.cancelling);
                bare_row(.width = BARE_GROW, .align = BARE_CENTER, .justify = open ? BARE_END : BARE_SPACE_BETWEEN) {
                    if (!open) ui_xfer_detail_line(ui_xfer_detail_view(), p.fraction);
                    if (ui_button(BARE_ID("xfer_stop"), 0, X.cancelling ? "Stopping" : "Stop", !X.cancelling, false).clicked) {
                        X.cancelling = true;
                        ops_cancel(X.job);
                    }
                }
            } else if (result) {
                bare_text(result, .font = app.font, .size = L.font, .weight = BARE_SEMIBOLD, .color = L.text, .nowrap = true, .ellipsis = true,
                          .shadow = L.text_shadow);
                ui_xfer_detail_body(ui_xfer_detail_view(), inner, room, false);
                bare_row(.width = BARE_GROW, .justify = BARE_END) {
                    if (ui_button(BARE_ID("xfer_done"), 0, "Close", true, true).clicked) ui_xfer_detail_close();
                }
            } else {
                bare_row(.gap = 8, .align = BARE_CENTER) {
                    ui_icon(IC_WARN, 16, L.danger);
                    bare_text(R.title, .font = app.font, .size = L.font, .weight = BARE_SEMIBOLD, .color = L.text,
                              .shadow = L.text_shadow);
                }
                for (int i = 0; i < R.lines; i++)
                    bare_text(R.line[i], .font = app.font, .size = 12.5f, .color = L.text, .shadow = L.text_shadow);
                if (R.more) {
                    char more[64];
                    snprintf(more, sizeof more, "and %d more", R.more);
                    bare_text(more, .font = app.font, .size = 12.5f, .color = L.muted);
                }
                bare_text("Close the other app, check the permissions or free some space, then try again.",
                          .font = app.font, .size = 12.5f, .color = L.muted, .shadow = L.text_shadow);
                bare_row(.width = BARE_GROW, .justify = BARE_END) {
                    if (ui_button(BARE_ID("xfer_close"), 0, "Close", true, true).clicked) R.open = false;
                }
            }
        }
    }
}

void ui_xfer_overlay(void) {
    transfer_panel();
    if (Q.open) question_sheet();
    if (T.open) pane_sheet();
    if (V.preparing) {
        bare_stack(.id = BARE_ID("attachment_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
                   .a11y = { .role = BARE_ROLE_DIALOG, .label = "Attachments" },
                   .align = BARE_CENTER, .color = BARE_RGBA(0, 0, 0, 94)) {
            bare_column(.width = 440, .padding = 22, .gap = 10, .radius = 10, .color = L.bar, .shadow = L.float_shadow) {
                title_row(IC_PASTE, "Preparing files from the other app", L.accent);
                if (ui_button(BARE_ID("attachment_cancel"), 0, V.cancelled ? "Stopping" : "Cancel", !V.cancelled, false).clicked ||
                    bare_key_down(BARE_KEY_ESCAPE)) {
                    V.cancelled = true;
                    clipboard_stage_cancel(V.job);
                }
            }
        }
    }
}
