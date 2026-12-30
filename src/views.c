/* views.c: saved folder views.
 *
 * A view is a sort order, a layout (details or thumbnails) and the details columns' widths, saved for one
 * folder, for a folder and everything below it, or for all folders. Entering a folder applies the nearest:
 * the folder's own view wins, then the subtree view saved closest above it, then the all-folders view. With
 * nothing saved, the folder shows Details, and the tab keeps its sort order and column widths. With "Views that match the
 * content" on (viewrule.h), a folder of pictures or songs with nothing saved gets the view that fits.
 *
 * As in Explorer, a layout change is kept for its folder at once: it saves the folder's own view, with no
 * Save click. After that, a sort change or a column resize in that folder also updates its view. A folder
 * that the user did not change keeps the all-folders view (or Details).
 *
 * Folders are matched by their normalised, lower-cased path, so Downloads opened from Home, typed as a path
 * or restored from the last session finds the same view. All views are read into memory at start, so
 * entering a folder never waits on the disk; changes are written in the background. */
#include "app.h"
#include "db.h"
#include "rpath.h"
#include "viewrule.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct SavedView {
    int scope;                      /* VIEW_FROM_FOLDER, _SUBTREE or _ALL */
    wchar_t *key;                   /* lower-cased normalised path; L"" for all folders */
    wchar_t *disp;                  /* the path as it was shown */
    FsSort sort;
    bool desc;
    ViewMode mode;
    GroupBy group;
    float col_w[COL_COUNT];
} SavedView;

/* Group by in the saved_views table (its group_by column). */
static const char *const group_names[] = { "none", "name", "type", "date", "size", "rating", "taken" };
static GroupBy group_of(const char *s) {
    for (int i = 0; s && i < (int)countof(group_names); i++)
        if (!strcmp(s, group_names[i])) return (GroupBy)i;
    return GROUP_NONE;
}

static SavedView *V;
static int vn, vcap;

static const char *scope_name(int s) { return s == VIEW_FROM_FOLDER ? "folder" : s == VIEW_FROM_SUBTREE ? "subtree" : "global"; }
static int scope_of(const char *s) {
    return !s ? 0 : !strcmp(s, "folder") ? VIEW_FROM_FOLDER : !strcmp(s, "subtree") ? VIEW_FROM_SUBTREE
                  : !strcmp(s, "global") ? VIEW_FROM_ALL : 0;
}

static bool make_key(const wchar_t *path, wchar_t *out, int cap) {
    if (path && rpath_is_remote(path)) return rpath_normalize(path, out, cap);   /* path_normalize would put the current folder before it */
    if (!path || !path_normalize(out, cap, path)) return false;
    plat_path_fold(out, (int)wcslen(out));
    return true;
}

/* key is sub itself or one of its ancestors. */
static bool covers(const wchar_t *key, const wchar_t *sub) {
    size_t n = wcslen(key);
    if (wcsncmp(key, sub, n) != 0) return false;
    wchar_t sep = rpath_is_remote(sub) ? L'/' : PLAT_SEP;
    return sub[n] == 0 || sub[n] == sep || (n && key[n - 1] == sep);   /* "c:\" covers "c:\x" */
}

static SavedView *find(int scope, const wchar_t *key) {
    for (int i = 0; i < vn; i++)
        if (V[i].scope == scope && !wcscmp(V[i].key, key)) return &V[i];
    return NULL;
}

/* The view that applies to the folder key, and where it comes from. */
static const SavedView *resolve(const wchar_t *key, int *from) {
    const SavedView *v = find(VIEW_FROM_FOLDER, key);
    if (v) { *from = VIEW_FROM_FOLDER; return v; }
    const SavedView *best = NULL;
    for (int i = 0; i < vn; i++)
        if (V[i].scope == VIEW_FROM_SUBTREE && covers(V[i].key, key) &&
            (!best || wcslen(V[i].key) > wcslen(best->key)))
            best = &V[i];
    if (best) { *from = VIEW_FROM_SUBTREE; return best; }
    v = find(VIEW_FROM_ALL, L"");
    *from = v ? VIEW_FROM_ALL : VIEW_FROM_NONE;
    return v;
}

static void free_view(SavedView *v) { free(v->key); free(v->disp); }

void views_free(void) {
    for (int i = 0; i < vn; i++) free_view(&V[i]);
    free(V);
    V = NULL;
    vn = vcap = 0;
}

static SavedView *add(int scope, const wchar_t *key, const wchar_t *disp) {
    if (vn == vcap) {
        int cap = vcap ? vcap * 2 : 16;
        SavedView *nv = realloc(V, sizeof *nv * (size_t)cap);
        if (!nv) return NULL;
        V = nv;
        vcap = cap;
    }
    SavedView *v = &V[vn];
    memset(v, 0, sizeof *v);
    v->scope = scope;
    v->key = w_dup(key);
    v->disp = w_dup(disp ? disp : L"");
    if (!v->key || !v->disp) { free_view(v); return NULL; }
    vn++;
    return v;
}

/* ---- the database ---- */

static bool load_job(sqlite3 *db, void *ctx) {
    (void)ctx;
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "SELECT scope, norm_path, display_path, view_mode, sort, sort_desc, columns_json, "
                               "group_by FROM saved_views", -1, &st, NULL) != SQLITE_OK)
        return false;
    while (sqlite3_step(st) == SQLITE_ROW) {
        int scope = scope_of((const char *)sqlite3_column_text(st, 0));
        const char *k = (const char *)sqlite3_column_text(st, 1), *d = (const char *)sqlite3_column_text(st, 2);
        if (!scope || !k || (scope != VIEW_FROM_ALL && !k[0])) continue;
        wchar_t *wk = w_dup_u8(k), *wd = w_dup_u8(d ? d : "");
        SavedView *v = wk && wd ? add(scope, wk, wd) : NULL;
        free(wk);
        free(wd);
        if (!v) continue;
        int mode = sqlite3_column_int(st, 3);
        v->mode = mode >= VIEW_DETAILS && mode <= VIEW_TREE ? (ViewMode)mode : VIEW_DETAILS;
        v->sort = (FsSort)sqlite3_column_int(st, 4);
        v->desc = sqlite3_column_int(st, 5) != 0;
        float w[COL_COUNT];
        memcpy(w, app.col_w, sizeof w);   /* an older view has fewer widths: the rest are those of a new tab */
        const char *cols = (const char *)sqlite3_column_text(st, 6);
        cols_widths_read(cols, w, COL_COUNT);
        for (int i = 0; i < COL_COUNT; i++) v->col_w[i] = w[i] < 60 ? 60 : w[i] > 1200 ? 1200 : w[i];
        v->group = group_of((const char *)sqlite3_column_text(st, 7));
    }
    sqlite3_finalize(st);
    return true;
}

void views_load(void) {
    views_free();
    db_call(load_job, NULL);
}

typedef struct Row {
    char scope[8], *key, *disp, cols[96], group[8];
    int mode, sort, desc;
    bool remove;
} Row;

static bool row_job(sqlite3 *db, void *ctx) {
    Row *r = ctx;
    sqlite3_stmt *st;
    const char *sql = r->remove
        ? "DELETE FROM saved_views WHERE scope = ? AND norm_path = ?"
        : "INSERT INTO saved_views (scope, norm_path, display_path, view_mode, sort, sort_desc, columns_json, updated_at, "
          "group_by) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?) ON CONFLICT (scope, norm_path) DO UPDATE SET "
          "display_path = excluded.display_path, view_mode = excluded.view_mode, sort = excluded.sort, "
          "sort_desc = excluded.sort_desc, columns_json = excluded.columns_json, updated_at = excluded.updated_at, "
          "group_by = excluded.group_by";
    if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, r->scope, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 2, r->key, -1, SQLITE_STATIC);
    if (!r->remove) {
        sqlite3_bind_text(st, 3, r->disp, -1, SQLITE_STATIC);
        sqlite3_bind_int(st, 4, r->mode);
        sqlite3_bind_int(st, 5, r->sort);
        sqlite3_bind_int(st, 6, r->desc);
        sqlite3_bind_text(st, 7, r->cols, -1, SQLITE_STATIC);
        sqlite3_bind_int64(st, 8, db_now());
        sqlite3_bind_text(st, 9, r->group, -1, SQLITE_STATIC);
    }
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

static void row_free(void *ctx) {
    Row *r = ctx;
    free(r->key);
    free(r->disp);
    free(r);
}

static void write_row(const SavedView *v, bool remove) {
    Row *r = calloc(1, sizeof *r);
    if (!r) return;
    snprintf(r->scope, sizeof r->scope, "%s", scope_name(v->scope));
    r->key = u8_dup_w(v->key);
    r->disp = u8_dup_w(v->disp);
    if (!r->key || !r->disp) { row_free(r); return; }
    r->remove = remove;
    r->mode = (int)v->mode;
    r->sort = (int)v->sort;
    r->desc = v->desc;
    snprintf(r->group, sizeof r->group, "%s", group_names[v->group >= 0 && v->group < (int)countof(group_names) ? v->group : 0]);
    char w[88];
    cols_widths_write(w, sizeof w, v->col_w, COL_COUNT);
    snprintf(r->cols, sizeof r->cols, "[%s]", w);
    db_post(row_job, r, row_free);
}

/* ---- tabs ---- */

static void show_view(Tab *t, const SavedView *v, bool live) {
    t->mode = v->mode;
    t->group = v->group;
    memcpy(t->col_w, v->col_w, sizeof t->col_w);
    if (live) {
        if (!tab_searching(t) && (t->sort != v->sort || t->desc != v->desc)) tab_set_sort(t, v->sort, v->desc);
        t->reveal = true;
    } else {
        t->sort = v->sort;
        t->desc = v->desc;
    }
}

static bool applying;   /* show_view sorts the tab: that is not a change of the user */

static ViewMode look_mode(void) { return look_part(TP_TILES) == 1 ? VIEW_TILES : VIEW_DETAILS; }

void views_apply(Tab *t) {
    t->view_from = VIEW_FROM_NONE;
    t->view_fit = FIT_NONE;
    wchar_t key[ADDR_MAX];
    if (t->kind != LOC_DIR || !make_key(t->path, key, ADDR_MAX)) return;
    int from;
    const SavedView *v = resolve(key, &from);
    t->view_from = from;
    if (v) show_view(t, v, false);
    else {
        t->mode = look_mode();
        t->group = GROUP_NONE;
    }
}

/* ---- views that match the content (viewrule.h) ---- */

bool views_content_on(void) { return db_get_bool("views.content", false); }

/* Local folders only: an archive and a remote folder open in the start view of the look. */
void views_content_start(Tab *t) {
    if (t->kind != LOC_DIR || t->arc || t->remote || t->view_from != VIEW_FROM_NONE || !views_content_on()) return;
    t->view_fit = VIEW_FIT_WAIT;
}

void views_content_look(Tab *t) {
    t->mode = t->view_fit == FIT_PICTURES ? VIEW_TILES : t->view_fit == FIT_SONGS ? VIEW_CONTENT : look_mode();
}

void views_content_update(Tab *t) {
    if (t->view_fit != VIEW_FIT_WAIT) return;
    if (t->shown != t->list) return;                    /* results of a search: the folder decides later */
    uint32_t ms = (uint32_t)(now_ms() - t->opened_at);
    bool complete = t->snap.status != FS_LOADING;
    if (!viewrule_ready(complete, t->snap.count, ms)) {
        bare_wake_in((float)viewrule_wait(t->snap.count, ms) / 1000.0f);
        return;
    }
    ViewCount c = { 0 };
    int step = 1 + (t->snap.count - 1) / FIT_SAMPLE;
    for (int i = 0; i < t->snap.count; i += step < 1 ? 1 : step) {
        const FsEntry *e = fs_at(t->list, &t->snap, i);
        if (e) viewrule_add(&c, e->name, e->name + e->ext, e->size, fs_is_dir(e), (e->attrs & (FS_ATTR_HIDDEN | FS_ATTR_SYSTEM)) != 0);
    }
    t->view_fit = (int)viewrule_fit(&c);
    views_content_look(t);
    t->reveal = t->focus != 0;
}

/* The switch works at once: the open folders without a saved view decide again. */
void views_content_set(bool on) {
    if (on == views_content_on()) return;
    db_set_bool("views.content", on);
    for (int i = 0; i <= app.tab_count; i++) {
        Tab *t = i == app.tab_count ? app.pane2 : app.tabs[i];
        if (!t || t->kind != LOC_DIR || t->view_from != VIEW_FROM_NONE) continue;
        t->view_fit = FIT_NONE;
        views_content_start(t);
        if (t->view_fit == FIT_NONE) views_content_look(t);
    }
    app_wake();
}

/* Writes what t shows now into the folder's own view. With create false, only a view that is there already. */
static void keep_own(Tab *t, bool create) {
    wchar_t key[ADDR_MAX];
    if (applying || t->kind != LOC_DIR || tab_searching(t) || !make_key(t->path, key, ADDR_MAX)) return;
    SavedView *v = find(VIEW_FROM_FOLDER, key);
    if (!v && !create) return;
    if (!v && !(v = add(VIEW_FROM_FOLDER, key, t->path))) return;
    v->sort = t->sort;
    v->desc = t->desc;
    v->mode = t->mode;
    v->group = t->group;
    memcpy(v->col_w, t->col_w, sizeof v->col_w);
    write_row(v, false);
    t->view_from = VIEW_FROM_FOLDER;
    t->view_fit = FIT_NONE;
}

void views_set_mode(Tab *t, ViewMode mode) {
    t->mode = mode;
    t->reveal = true;
    keep_own(t, true);
}

void views_changed(Tab *t) { keep_own(t, false); }

void views_set_group(Tab *t, GroupBy g) {
    t->group = g;
    t->reveal = true;
    keep_own(t, true);
}

/* After a save or a removal: every open folder shows what now applies to it. One that inherits nothing keeps
 * what it shows. */
static void refresh_tabs(void) {
    applying = true;
    for (int i = 0; i <= app.tab_count; i++) {
        Tab *t = i == app.tab_count ? app.pane2 : app.tabs[i];
        wchar_t key[ADDR_MAX];
        if (!t || t->kind != LOC_DIR || !make_key(t->path, key, ADDR_MAX)) continue;
        int from;
        const SavedView *v = resolve(key, &from);
        t->view_from = from;
        if (v) { t->view_fit = FIT_NONE; show_view(t, v, true); }
    }
    applying = false;
}

void views_save(Tab *t, int scope) {
    wchar_t key[ADDR_MAX];
    if (scope != VIEW_FROM_ALL && (t->kind != LOC_DIR || !make_key(t->path, key, ADDR_MAX))) return;
    if (scope == VIEW_FROM_ALL) key[0] = 0;
    SavedView *v = find(scope, key);
    if (!v) v = add(scope, key, scope == VIEW_FROM_ALL ? L"" : t->path);
    if (!v) return;
    v->sort = t->sort;
    v->desc = t->desc;
    v->mode = t->mode;
    v->group = t->group;
    memcpy(v->col_w, t->col_w, sizeof v->col_w);
    write_row(v, false);
    refresh_tabs();
    char name[NAME_MAX_U8];
    snprintf(name, sizeof name, "%s", t->title);
    if (scope == VIEW_FROM_FOLDER) app_toast("Saved this view for %s.", name);
    else if (scope == VIEW_FROM_SUBTREE) app_toast("Saved this view for %s and its subfolders.", name);
    else app_toast("Saved this view for all folders.");
}

bool views_has_own(const Tab *t) {
    wchar_t key[ADDR_MAX];
    if (t->kind != LOC_DIR || !make_key(t->path, key, ADDR_MAX)) return false;
    return find(VIEW_FROM_FOLDER, key) || find(VIEW_FROM_SUBTREE, key);
}

void views_forget(Tab *t) {
    wchar_t key[ADDR_MAX];
    if (t->kind != LOC_DIR || !make_key(t->path, key, ADDR_MAX)) return;
    for (int s = VIEW_FROM_FOLDER; s <= VIEW_FROM_SUBTREE; s++) {
        SavedView *v = find(s, key);
        if (!v) continue;
        write_row(v, true);
        free_view(v);
        *v = V[--vn];
    }
    refresh_tabs();
    app_toast("%s now uses the view it inherits.", t->title);
}

const char *views_source(const Tab *t, char *buf, int cap) {
    buf[0] = 0;
    wchar_t key[ADDR_MAX];
    if (t->kind != LOC_DIR || !make_key(t->path, key, ADDR_MAX)) return buf;
    int from;
    const SavedView *v = resolve(key, &from);
    if (!v) {
        if (t->view_fit == FIT_PICTURES) snprintf(buf, cap, "Fits the pictures and videos here");
        else if (t->view_fit == FIT_SONGS) snprintf(buf, cap, "Fits the songs here");
        return buf;
    }
    if (from == VIEW_FROM_FOLDER) snprintf(buf, cap, "Saved for this folder");
    else if (from == VIEW_FROM_ALL) snprintf(buf, cap, "Saved for all folders");
    else {
        char leaf[NAME_MAX_U8];
        u8_from_w(leaf, sizeof leaf, path_leaf(v->disp), -1);
        if (!wcscmp(v->key, key)) snprintf(buf, cap, "Saved for this folder and its subfolders");
        else snprintf(buf, cap, "Saved for %s and its subfolders", leaf);
    }
    return buf;
}
