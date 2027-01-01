/* workspace.c: named workspaces (workspace.h; docs/plans/m14-workspaces.md, section 2). No Bare, no Win32.
 *
 * A save is one database job: it deletes the rows of the name and writes the new ones, so a failure leaves the old
 * workspace as it was (the job has its own savepoint, db.h). */
#include "workspace.h"

#include "db.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool ws_name_ok(const char *name) {
    if (!name) return false;
    size_t n = strlen(name);
    if (!n || n >= WS_NAME_MAX) return false;
    bool text = false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c < 0x20 || c == 0x7F) return false;
        if (c != ' ') text = true;
    }
    return text;
}

static const char *kind_word(WsKind k) { return k == WS_DIR ? "dir" : k == WS_THISPC ? "thispc" : "home"; }
static WsKind kind_of(const char *s) {
    return s && !strcmp(s, "dir") ? WS_DIR : s && !strcmp(s, "thispc") ? WS_THISPC : WS_HOME;
}

static void widths_text(const WsTab *t, char *out, size_t cap) {
    size_t n = 0;
    out[0] = 0;
    for (int i = 0; i < WS_COLS && n < cap; i++)
        n += (size_t)snprintf(out + n, cap - n, "%s%.0f", i ? "," : "", (double)t->col_w[i]);
}

static void widths_read(WsTab *t, const char *s) {
    for (int i = 0; i < WS_COLS && s && *s; i++) {
        t->col_w[i] = (float)atof(s);
        s = strchr(s, ',');
        if (s) s++;
    }
}

/* ---- save ---- */

typedef struct SaveCtx { const char *name; const WsLayout *l; } SaveCtx;

static bool insert_tab(sqlite3 *db, const char *name, int position, const WsTab *t) {
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "INSERT INTO workspace_tabs (workspace, position, kind, path, sort, sort_desc, view_mode, "
                               "view_widths, pane, is_open) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)", -1, &st, NULL) != SQLITE_OK)
        return false;
    char *path = t->kind == WS_DIR && t->path ? u8_dup_w(t->path) : NULL;
    char widths[160];
    widths_text(t, widths, sizeof widths);
    sqlite3_bind_text(st, 1, name, -1, SQLITE_STATIC);
    sqlite3_bind_int(st, 2, position);
    sqlite3_bind_text(st, 3, kind_word(t->kind), -1, SQLITE_STATIC);
    if (path) sqlite3_bind_text(st, 4, path, -1, SQLITE_TRANSIENT);
    else sqlite3_bind_null(st, 4);
    sqlite3_bind_int(st, 5, t->sort);
    sqlite3_bind_int(st, 6, t->desc);
    sqlite3_bind_int(st, 7, t->mode);
    sqlite3_bind_text(st, 8, widths, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(st, 9, t->pane);
    sqlite3_bind_int(st, 10, t->open);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    free(path);
    return ok;
}

static bool exec_name(sqlite3 *db, const char *sql, const char *name) {
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, name, -1, SQLITE_STATIC);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

static bool save_job(sqlite3 *db, void *ctx) {
    SaveCtx *c = ctx;
    const WsLayout *l = c->l;
    long long created = db_now();
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "SELECT created_at FROM workspaces WHERE name = ?", -1, &st, NULL) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, c->name, -1, SQLITE_STATIC);
    if (sqlite3_step(st) == SQLITE_ROW) created = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    if (!exec_name(db, "DELETE FROM workspace_tabs WHERE workspace = ?", c->name)) return false;
    if (!exec_name(db, "DELETE FROM workspaces WHERE name = ?", c->name)) return false;
    if (sqlite3_prepare_v2(db, "INSERT INTO workspaces (name, active, panes, sidebar, preview, sidebar_w, preview_w, "
                               "created_at, updated_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)", -1, &st, NULL) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, c->name, -1, SQLITE_STATIC);
    sqlite3_bind_int(st, 2, l->active);
    sqlite3_bind_text(st, 3, l->panes, -1, SQLITE_STATIC);
    sqlite3_bind_int(st, 4, l->sidebar);
    sqlite3_bind_int(st, 5, l->preview);
    sqlite3_bind_double(st, 6, l->sidebar_w);
    sqlite3_bind_double(st, 7, l->preview_w);
    sqlite3_bind_int64(st, 8, created);
    sqlite3_bind_int64(st, 9, db_now());
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    for (int i = 0; ok && i < l->ntabs && i < WS_MAX_TABS; i++) ok = insert_tab(db, c->name, i, &l->tabs[i]);
    return ok;
}

bool ws_save(const char *name, const WsLayout *l) {
    if (!ws_name_ok(name) || !l) return false;
    SaveCtx c = { name, l };
    return db_call(save_job, &c);
}

/* ---- load ---- */

typedef struct LoadCtx { const char *name; WsLayout *l; char *name_out; bool found; } LoadCtx;

static bool load_job(sqlite3 *db, void *ctx) {
    LoadCtx *c = ctx;
    WsLayout *l = c->l;
    sqlite3_stmt *st;
    bool split = false;             /* a workspace of an older version: two panes, and the second one is the tab at position -1 */
    int old_pane = 0;
    if (sqlite3_prepare_v2(db, "SELECT name, active, split, pane, sidebar, preview, sidebar_w, preview_w, panes FROM workspaces "
                               "WHERE name = ?", -1, &st, NULL) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, c->name, -1, SQLITE_STATIC);
    if (sqlite3_step(st) == SQLITE_ROW) {
        c->found = true;
        if (c->name_out) snprintf(c->name_out, WS_NAME_MAX, "%s", (const char *)sqlite3_column_text(st, 0));
        l->active = sqlite3_column_int(st, 1);
        split = sqlite3_column_int(st, 2) != 0;
        old_pane = sqlite3_column_int(st, 3);
        const char *panes = (const char *)sqlite3_column_text(st, 8);
        snprintf(l->panes, sizeof l->panes, "%s", panes ? panes : "");
        l->sidebar = sqlite3_column_int(st, 4) != 0;
        l->preview = sqlite3_column_int(st, 5) != 0;
        l->sidebar_w = (float)sqlite3_column_double(st, 6);
        l->preview_w = (float)sqlite3_column_double(st, 7);
    }
    sqlite3_finalize(st);
    if (!c->found) return true;
    if (sqlite3_prepare_v2(db, "SELECT position, kind, path, sort, sort_desc, view_mode, view_widths, pane, is_open FROM workspace_tabs "
                               "WHERE workspace = ? ORDER BY position", -1, &st, NULL) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, c->name, -1, SQLITE_STATIC);
    WsTab second = { 0 };
    bool has_second = false;
    while (sqlite3_step(st) == SQLITE_ROW) {
        int pos = sqlite3_column_int(st, 0);
        WsTab *t = pos < 0 ? &second : l->ntabs < WS_MAX_TABS ? &l->tabs[l->ntabs] : NULL;
        if (!t) continue;
        memset(t, 0, sizeof *t);
        t->kind = kind_of((const char *)sqlite3_column_text(st, 1));
        const char *path = (const char *)sqlite3_column_text(st, 2);
        if (t->kind == WS_DIR) {
            t->path = path && path[0] ? w_dup_u8(path) : NULL;
            if (!t->path) t->kind = WS_HOME;   /* a folder tab without its folder opens Home */
        }
        t->sort = sqlite3_column_int(st, 3);
        t->desc = sqlite3_column_int(st, 4) != 0;
        t->mode = sqlite3_column_int(st, 5);
        widths_read(t, (const char *)sqlite3_column_text(st, 6));
        t->pane = sqlite3_column_int(st, 7);
        t->open = sqlite3_column_int(st, 8) != 0;
        if (pos < 0) has_second = true;
        else l->ntabs++;
    }
    sqlite3_finalize(st);
    if (l->active < 0 || l->active >= l->ntabs) l->active = 0;
    if (has_second && split && l->ntabs > 0 && l->ntabs < WS_MAX_TABS) {
        l->tabs[l->active].open = true;
        second.pane = 1;
        second.open = true;
        if (old_pane == 1) l->active = l->ntabs;
        l->tabs[l->ntabs++] = second;
        snprintf(l->panes, sizeof l->panes, "r500(0,1)");
    } else free(second.path);
    return true;
}

bool ws_load(const char *name, WsLayout *out, char *name_out) {
    if (!out) return false;
    memset(out, 0, sizeof *out);
    if (!ws_name_ok(name)) return false;
    LoadCtx c = { name, out, name_out, false };
    if (!db_call(load_job, &c) || !c.found) { ws_layout_free(out); return false; }
    return true;
}

static bool delete_job(sqlite3 *db, void *ctx) {
    const char *name = ctx;
    if (!exec_name(db, "DELETE FROM workspace_tabs WHERE workspace = ?", name)) return false;
    if (!exec_name(db, "DELETE FROM workspaces WHERE name = ?", name)) return false;
    return sqlite3_changes(db) > 0;
}

bool ws_delete(const char *name) { return ws_name_ok(name) && db_call(delete_job, (void *)name); }

typedef struct ListCtx { WsInfo *out; int cap, n; const char *only; } ListCtx;

static bool list_job(sqlite3 *db, void *ctx) {
    ListCtx *c = ctx;
    sqlite3_stmt *st;
    const char *sql = c->only ? "SELECT w.name, (SELECT count(*) FROM workspace_tabs t WHERE t.workspace = w.name AND "
                                "t.position >= 0), w.updated_at FROM workspaces w WHERE w.name = ?"
                              : "SELECT w.name, (SELECT count(*) FROM workspace_tabs t WHERE t.workspace = w.name AND "
                                "t.position >= 0), w.updated_at FROM workspaces w ORDER BY w.name COLLATE NOCASE";
    if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK) return false;
    if (c->only) sqlite3_bind_text(st, 1, c->only, -1, SQLITE_STATIC);
    while (sqlite3_step(st) == SQLITE_ROW && c->n < c->cap) {
        WsInfo *w = &c->out[c->n++];
        snprintf(w->name, sizeof w->name, "%s", (const char *)sqlite3_column_text(st, 0));
        w->ntabs = sqlite3_column_int(st, 1);
        w->updated_at = sqlite3_column_int64(st, 2);
    }
    sqlite3_finalize(st);
    return true;
}

int ws_list(WsInfo *out, int cap) {
    ListCtx c = { out, cap, 0, NULL };
    return out && cap > 0 && db_call(list_job, &c) ? c.n : 0;
}

bool ws_exists(const char *name) {
    WsInfo one;
    ListCtx c = { &one, 1, 0, name };
    return ws_name_ok(name) && db_call(list_job, &c) && c.n == 1;
}

void ws_layout_free(WsLayout *l) {
    if (!l) return;
    for (int i = 0; i < WS_MAX_TABS; i++) {
        free(l->tabs[i].path);
        l->tabs[i].path = NULL;
    }
}
