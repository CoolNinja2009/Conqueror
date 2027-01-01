/* session.c: the open tabs and the closed ones, kept so a restart picks up where the last run left off.
 *
 * The whole session is written as one snapshot (session_tabs and session_visits, migration 3) when the tabs
 * change, at most every 2 seconds, and once more on a clean exit with the latest scroll and focus. A crash
 * loses at most those 2 seconds. Restoring reads only the database: each tab opens its folder as any
 * navigation does, on a worker, so a folder that has gone shows "not found" and the others open normally.
 *
 * The closed-tab list (Ctrl+Shift+T) is kept whether or not "Restore previous session" is on. */
#include "app.h"
#include "db.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_KEPT (MAX_TABS + MAX_CLOSED)

typedef struct Snapshot {
    int n;
    TabState st[MAX_KEPT];
    bool closed[MAX_KEPT];
    int active[MAX_KEPT];           /* 1: the tab on the screen of its pane, 2: that of the pane with the focus */
    int pane[MAX_KEPT];
    char panes[PANES_TEXT];
} Snapshot;

static bool loaded;                 /* nothing is written before the last session has been read */
static uint64_t last_sig;
static double last_at = -10;

static const char *kind_name(LocKind k) { return k == LOC_DIR ? "dir" : k == LOC_THISPC ? "thispc" : "home"; }
static LocKind kind_of(const char *s) {
    return s && !strcmp(s, "dir") ? LOC_DIR : s && !strcmp(s, "thispc") ? LOC_THISPC : LOC_HOME;
}

/* ---- writing ---- */

static bool insert_tab(sqlite3 *db, const TabState *s, const char *list, int position, int active, int pane) {
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "INSERT INTO session_tabs (list, position, active, hist_pos, sort, sort_desc, view_mode, view_widths, pane) "
                               "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)", -1, &st, NULL) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, list, -1, SQLITE_STATIC);
    sqlite3_bind_int(st, 2, position);
    sqlite3_bind_int(st, 3, active);
    sqlite3_bind_int(st, 4, s->pos);
    sqlite3_bind_int(st, 5, (int)s->sort);
    sqlite3_bind_int(st, 6, s->desc);
    sqlite3_bind_int(st, 7, (int)s->mode);
    char widths[96];
    cols_widths_write(widths, sizeof widths, s->col_w, COL_COUNT);
    sqlite3_bind_text(st, 8, widths, -1, SQLITE_STATIC);
    sqlite3_bind_int(st, 9, pane);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    if (!ok) return false;
    sqlite3_int64 id = sqlite3_last_insert_rowid(db);

    if (sqlite3_prepare_v2(db, "INSERT INTO session_visits (tab_id, seq, kind, path, focus, scroll, search, content, "
                               "search_sort, search_desc, continue_watching, last_watched) "
                               "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)", -1, &st, NULL)
        != SQLITE_OK)
        return false;
    for (int i = 0; i < s->count && ok; i++) {
        const Visit *v = &s->hist[i];
        char *path = v->path ? u8_dup_w(v->path) : NULL;
        sqlite3_reset(st);
        sqlite3_bind_int64(st, 1, id);
        sqlite3_bind_int(st, 2, i);
        sqlite3_bind_text(st, 3, kind_name(v->kind), -1, SQLITE_STATIC);
        if (path) sqlite3_bind_text(st, 4, path, -1, SQLITE_TRANSIENT);
        else sqlite3_bind_null(st, 4);
        sqlite3_bind_text(st, 5, v->focus, -1, SQLITE_TRANSIENT);
        sqlite3_bind_double(st, 6, v->scroll);
        sqlite3_bind_text(st, 7, v->search, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(st, 8, v->content);
        sqlite3_bind_int(st, 9, (int)v->search_sort);
        sqlite3_bind_int(st, 10, v->search_desc);
        sqlite3_bind_int(st, 11, v->continue_watching);
        sqlite3_bind_int(st, 12, v->last_watched);
        ok = sqlite3_step(st) == SQLITE_DONE;
        free(path);
    }
    sqlite3_finalize(st);
    return ok;
}

static bool save_job(sqlite3 *db, void *ctx) {
    Snapshot *s = ctx;
    if (sqlite3_exec(db, "DELETE FROM session_tabs WHERE move_token IS NULL OR move_started < "
                         "(unixepoch() - 86400) * 1000", NULL, NULL, NULL) != SQLITE_OK)
        return false;
    int open_pos = 0, closed_pos = 0;
    for (int i = 0; i < s->n; i++) {
        if (!s->st[i].count) continue;
        bool c = s->closed[i];
        if (!insert_tab(db, &s->st[i], c ? "closed" : "open", c ? closed_pos++ : open_pos++, s->active[i], s->pane[i])) return false;
    }
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "INSERT OR REPLACE INTO session_layout (id, panes) VALUES (1, ?)", -1, &st, NULL) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, s->panes, -1, SQLITE_STATIC);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

typedef struct MoveTab { const char *token; TabState state; } MoveTab;

static bool stage_job(sqlite3 *db, void *ctx) {
    MoveTab *move = ctx;
    if (!insert_tab(db, &move->state, "closed", -1, 0, 0)) return false;
    sqlite3_int64 id = sqlite3_last_insert_rowid(db);
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "UPDATE session_tabs SET move_token = ?, move_started = ? WHERE id = ?",
                           -1, &st, NULL) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, move->token, -1, SQLITE_STATIC);
    sqlite3_bind_int64(st, 2, db_now());
    sqlite3_bind_int64(st, 3, id);
    bool ok = sqlite3_step(st) == SQLITE_DONE && sqlite3_changes(db) == 1;
    sqlite3_finalize(st);
    return ok;
}

bool session_stage_tab(Tab *t, const char *token) {
    MoveTab move = { .token = token };
    tab_capture(t, &move.state);
    bool ok = move.state.count > 0 && db_call(stage_job, &move);
    tabstate_free(&move.state);
    return ok;
}

static bool delete_move(sqlite3 *db, void *ctx) {
    const char *token = ctx;
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "DELETE FROM session_tabs WHERE move_token = ?", -1, &st, NULL) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, token, -1, SQLITE_STATIC);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

void session_drop_staged_tab(const char *token) {
    char *copy = _strdup(token);
    if (copy) db_post(delete_move, copy, free);
}

static void snapshot_free(void *ctx) {
    Snapshot *s = ctx;
    for (int i = 0; i < s->n; i++) tabstate_free(&s->st[i]);
    free(s);
}

static void copy_state(TabState *to, const TabState *from) {
    *to = *from;
    to->hist = NULL;
    to->count = 0;
    if (!from->count) return;
    to->hist = calloc((size_t)from->count, sizeof *to->hist);
    if (!to->hist) return;
    for (int i = 0; i < from->count; i++) {
        to->hist[i] = from->hist[i];
        to->hist[i].path = from->hist[i].path ? w_dup(from->hist[i].path) : NULL;
    }
    to->count = from->count;
}

/* ---- the closed list in a window that did not load the session (a folder window) ---- */

static bool clear_closed_job(sqlite3 *db, void *ctx) {
    (void)ctx;
    /* session_visits goes with it (ON DELETE CASCADE). A tab on its way to another window stays. */
    return sqlite3_exec(db, "DELETE FROM session_tabs WHERE list = 'closed' AND move_token IS NULL", NULL, NULL, NULL) == SQLITE_OK;
}

void session_clear_closed(void) { db_post(clear_closed_job, NULL, NULL); }

static bool count_closed_job(sqlite3 *db, void *ctx) {
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM session_tabs WHERE list = 'closed' AND move_token IS NULL", -1, &st, NULL)
        != SQLITE_OK) return false;
    if (sqlite3_step(st) == SQLITE_ROW) *(int *)ctx = sqlite3_column_int(st, 0);
    sqlite3_finalize(st);
    return true;
}

int session_saved_closed(void) {
    int n = 0;
    if (!loaded) db_call(count_closed_job, &n);
    return n;
}

/* What would be written: changes with navigation, sorting, views, tabs opened, closed or reordered. Scroll and
 * focus alone don't count; they are written with the next change, and on exit. */
static uint64_t signature(void) {
    uint64_t h = 1469598103934665603ull;
#define MIX(x) (h = (h ^ (uint64_t)(x)) * 1099511628211ull)
    char panes[PANES_TEXT];
    panes_write(&app.panes, panes, sizeof panes);
    for (const char *p = panes; *p; p++) MIX(*p);
    for (int p = 0; p < PANES_MAX; p++) MIX(app.pane_open[p]);
    MIX(app.tab_count); MIX(app.active); MIX(app.closed_count); MIX(app.restore_session);
    for (int i = 0; i < app.tab_count; i++) {
        const Tab *t = app.tabs[i];
        MIX(t->uid); MIX(t->nav); MIX(t->pos); MIX(t->hist_count); MIX(t->sort); MIX(t->desc); MIX(t->mode);
        MIX(t->pane); MIX(t->continue_watching); MIX(t->last_watched);
        for (int c = 0; c < COL_COUNT; c++) MIX(t->col_w[c]);
    }
    for (int i = 0; i < app.closed_count; i++) { MIX(app.closed[i].count); MIX(app.closed[i].pos); }
#undef MIX
    return h;
}

void session_save(bool now) {
    if (!loaded) return;
    uint64_t sig = signature();
    if (!now) {
        if (sig == last_sig) return;
        double wait = 2.0 - (bare_time() - last_at);
        if (wait > 0) { bare_wake_in((float)wait); return; }   /* a frame then, even if nothing else moves */
    }
    Snapshot *s = calloc(1, sizeof *s);
    if (!s) return;
    for (int i = 0; i < app.tab_count && s->n < MAX_KEPT; i++) {
        tab_capture(app.tabs[i], &s->st[s->n]);
        s->active[s->n] = i == app.active ? 2 : app_tab_shown(app.tabs[i]);
        s->pane[s->n] = app.tabs[i]->pane;
        s->n++;
    }
    for (int i = 0; i < app.closed_count && s->n < MAX_KEPT; i++) {
        copy_state(&s->st[s->n], &app.closed[i]);
        s->closed[s->n] = true;
        s->n++;
    }
    panes_write(&app.panes, s->panes, sizeof s->panes);
    last_sig = sig;
    last_at = bare_time();
    db_post(save_job, s, snapshot_free);
}

/* ---- reading ---- */

typedef struct Loaded {
    TabState open[MAX_TABS];
    int open_n, active;
    int pane[MAX_TABS];
    bool shown[MAX_TABS];
    PaneLayout panes;
    TabState closed[MAX_CLOSED];
    int closed_n;
} Loaded;

static bool read_visits(sqlite3 *db, sqlite3_int64 id, TabState *out) {
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "SELECT kind, path, focus, scroll, search, content, search_sort, search_desc, continue_watching, last_watched "
                               "FROM session_visits WHERE tab_id = ? ORDER BY seq", -1, &st, NULL) != SQLITE_OK)
        return false;
    sqlite3_bind_int64(st, 1, id);
    int cap = 0;
    while (sqlite3_step(st) == SQLITE_ROW) {
        if (out->count == cap) {
            int nc = cap ? cap * 2 : 8;
            Visit *h = realloc(out->hist, sizeof *h * (size_t)nc);
            if (!h) break;
            out->hist = h;
            cap = nc;
        }
        Visit *v = &out->hist[out->count];
        memset(v, 0, sizeof *v);
        v->kind = kind_of((const char *)sqlite3_column_text(st, 0));
        const char *path = (const char *)sqlite3_column_text(st, 1);
        v->path = v->kind == LOC_DIR && path && path[0] ? w_dup_u8(path) : NULL;
        if (v->kind == LOC_DIR && !v->path) continue;          /* a folder visit without its folder: dropped */
        const char *focus = (const char *)sqlite3_column_text(st, 2), *search = (const char *)sqlite3_column_text(st, 4);
        snprintf(v->focus, sizeof v->focus, "%s", focus ? focus : "");
        v->scroll = (float)sqlite3_column_double(st, 3);
        snprintf(v->search, sizeof v->search, "%s", search ? search : "");
        v->content = sqlite3_column_int(st, 5) != 0;
        v->search_sort = (FsSort)sqlite3_column_int(st, 6);
        v->search_desc = sqlite3_column_int(st, 7) != 0;
        v->continue_watching = sqlite3_column_int(st, 8) != 0;
        v->last_watched = sqlite3_column_int(st, 9) != 0;
        out->count++;
    }
    sqlite3_finalize(st);
    return true;
}

static void read_state(sqlite3 *db, sqlite3_stmt *st, TabState *s) {
    memset(s, 0, sizeof *s);
    s->pos = sqlite3_column_int(st, 3);
    s->sort = (FsSort)sqlite3_column_int(st, 4);
    s->desc = sqlite3_column_int(st, 5) != 0;
    int mode = sqlite3_column_int(st, 6);
    s->mode = mode >= VIEW_DETAILS && mode <= VIEW_TREE ? (ViewMode)mode : VIEW_DETAILS;
    const char *widths = (const char *)sqlite3_column_text(st, 7);
    cols_widths_read(widths, s->col_w, COL_COUNT);   /* an older session has fewer: the others get the width of new tabs */
    read_visits(db, sqlite3_column_int64(st, 0), s);
    if (!s->count) tabstate_free(s);
    else if (s->pos < 0 || s->pos >= s->count) s->pos = s->count - 1;
}

static bool take_job(sqlite3 *db, void *ctx) {
    MoveTab *move = ctx;
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "SELECT id, list, active, hist_pos, sort, sort_desc, view_mode, view_widths FROM session_tabs "
                               "WHERE move_token = ?", -1, &st, NULL) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, move->token, -1, SQLITE_STATIC);
    if (sqlite3_step(st) == SQLITE_ROW) read_state(db, st, &move->state);
    sqlite3_finalize(st);
    return move->state.count && delete_move(db, (void *)move->token);
}

Tab *session_take_tab(const char *token) {
    MoveTab move = { .token = token };
    Tab *t = db_call(take_job, &move) ? tab_restore(&move.state) : NULL;
    tabstate_free(&move.state);
    return t;
}

static bool load_job(sqlite3 *db, void *ctx) {
    Loaded *L_ = ctx;
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "SELECT id, list, active, hist_pos, sort, sort_desc, view_mode, view_widths, pane FROM session_tabs "
                               "WHERE move_token IS NULL ORDER BY list, position", -1, &st, NULL) != SQLITE_OK)
        return false;
    bool focus = false;
    while (sqlite3_step(st) == SQLITE_ROW) {
        bool closed = !strcmp((const char *)sqlite3_column_text(st, 1), "closed");
        TabState *s = closed ? (L_->closed_n < MAX_CLOSED ? &L_->closed[L_->closed_n] : NULL)
                             : (L_->open_n < MAX_TABS ? &L_->open[L_->open_n] : NULL);
        if (!s) continue;
        read_state(db, st, s);
        if (!s->count) continue;
        if (closed) L_->closed_n++;
        else {
            int active = sqlite3_column_int(st, 2);
            if (active == 2 || (active && !focus)) L_->active = L_->open_n;   /* an older session has one tab with 1 */
            focus |= active == 2;
            L_->shown[L_->open_n] = active != 0;
            L_->pane[L_->open_n] = sqlite3_column_int(st, 8);
            L_->open_n++;
        }
    }
    sqlite3_finalize(st);
    if (sqlite3_prepare_v2(db, "SELECT panes FROM session_layout", -1, &st, NULL) != SQLITE_OK) return true;
    if (sqlite3_step(st) == SQLITE_ROW) panes_read(&L_->panes, (const char *)sqlite3_column_text(st, 0));
    sqlite3_finalize(st);
    return true;
}

int session_load(void) {
    Loaded *l = calloc(1, sizeof *l);
    int opened = 0, front = 0;
    if (l && db_call(load_job, l)) {
        for (int i = 0; i < l->closed_n; i++) {          /* oldest first, so Ctrl+Shift+T takes the newest */
            if (app.closed_count == MAX_CLOSED) break;
            app.closed[app.closed_count++] = l->closed[i];
            memset(&l->closed[i], 0, sizeof l->closed[i]);
        }
        for (int i = 0; app.restore_session && i < l->open_n && app.tab_count < MAX_TABS; i++) {
            Tab *t = tab_restore_asleep(&l->open[i]);    /* the tab on the screen wakes in active_tab */
            if (!t) continue;
            t->pane = panes_has(&l->panes, l->pane[i]) ? l->pane[i] : -1;
            if (i == l->active) front = app.tab_count;
            if (l->shown[i] && t->pane >= 0) app.pane_open[t->pane] = t->uid;
            app.tabs[app.tab_count++] = t;
            opened++;
        }
        if (opened) {
            app.panes = l->panes;
            app_panes_settle();         /* a pane without tabs closes, and a tab without a pane goes to the first one */
            app_activate(front);
        }
    }
    if (l) {
        for (int i = 0; i < l->open_n; i++) tabstate_free(&l->open[i]);
        for (int i = 0; i < l->closed_n; i++) tabstate_free(&l->closed[i]);
        free(l);
    }
    loaded = true;
    last_sig = signature();
    return opened;
}
