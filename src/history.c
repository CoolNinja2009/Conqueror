/* history.c: what Conqueror remembers having been used: recent locations (folders opened), searches (queries
 * that were run) and commands (run from the address bar), plus clearing them and the closed-tab list.
 *
 * Each list is kept newest first, at most HIST_KEEP entries, read into memory at start and written in the
 * background (migration 5). Locations and searches are the same entry whatever their capitals; commands are
 * kept as typed. Recent locations come back as address-bar suggestions, searches under the empty search box,
 * commands as suggestions while typing a command. Restoring an entry only fills a field: nothing runs.
 *
 * Remembering commands can be turned off ("history.commands"); turning it off doesn't clear what's kept.
 *
 * The recent locations also make the Recent view of the sidebar (history_recent_listing): the folders that still
 * exist, with the time of the last visit as their date. */
#include "app.h"
#include "db.h"
#include "query.h"
#include "rpath.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HIST_KEEP 100
#define HIST_TEXT 1024              /* longer entries aren't remembered */

typedef struct Entry { char *value, *norm; int64_t at; } Entry;   /* at: db_now() of the last use */

static Entry list[HIST_KINDS][HIST_KEEP];
static int count[HIST_KINDS];
static bool keep_commands = true;

static const char *kind_name(HistKind k) {
    return k == HIST_LOCATION ? "location" : k == HIST_SEARCH ? "search" : "command";
}

static HistKind kind_of(const char *s) {
    return s && !strcmp(s, "location") ? HIST_LOCATION : s && !strcmp(s, "search") ? HIST_SEARCH : HIST_COMMAND;
}

/* What makes two entries the same: a location's normalised path, a search, lower-cased; a command as typed. */
static char *make_norm(HistKind k, const char *value) {
    if (k == HIST_COMMAND) return _strdup(value);
    wchar_t *w = w_dup_u8(value);
    if (!w) return NULL;
    if (k == HIST_LOCATION) {
        static wchar_t n[ADDR_MAX];
        if (path_normalize(n, ADDR_MAX, w)) { free(w); w = _wcsdup(n); if (!w) return NULL; }
    }
    plat_lower(w, (int)wcslen(w));
    char *u = u8_dup_w(w);
    free(w);
    return u;
}

static void entry_free(Entry *e) {
    free(e->value);
    free(e->norm);
    e->value = e->norm = NULL;
}

/* Puts value at the front of the list in memory, dropping an older copy and the oldest beyond HIST_KEEP. */
static void remember(HistKind k, char *value, char *norm, int64_t at) {
    Entry *L_ = list[k];
    int n = count[k];
    for (int i = 0; i < n; i++)
        if (!strcmp(L_[i].norm, norm)) {
            entry_free(&L_[i]);
            memmove(&L_[i], &L_[i + 1], sizeof *L_ * (size_t)(n - i - 1));
            n--;
            break;
        }
    if (n == HIST_KEEP) entry_free(&L_[--n]);
    memmove(&L_[1], &L_[0], sizeof *L_ * (size_t)n);
    L_[0].value = value;
    L_[0].norm = norm;
    L_[0].at = at;
    count[k] = n + 1;
}

/* ---- the database ---- */

typedef struct AddJob {
    HistKind kind;
    int64_t at;
    char *value, *norm;
} AddJob;

static bool add_job(sqlite3 *db, void *ctx) {
    AddJob *a = ctx;
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "INSERT INTO history (kind, norm, value, used_at) VALUES (?, ?, ?, ?) "
                               "ON CONFLICT (kind, norm) DO UPDATE SET value = excluded.value, "
                               "used_at = excluded.used_at, uses = uses + 1", -1, &st, NULL) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, kind_name(a->kind), -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 2, a->norm, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 3, a->value, -1, SQLITE_STATIC);
    sqlite3_bind_int64(st, 4, a->at);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    if (!ok) return false;
    if (sqlite3_prepare_v2(db, "DELETE FROM history WHERE kind = ?1 AND norm NOT IN "
                               "(SELECT norm FROM history WHERE kind = ?1 ORDER BY used_at DESC LIMIT ?2)",
                           -1, &st, NULL) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, kind_name(a->kind), -1, SQLITE_STATIC);
    sqlite3_bind_int(st, 2, HIST_KEEP);
    ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

static void add_done(void *ctx) {
    AddJob *a = ctx;
    free(a->value);
    free(a->norm);
    free(a);
}

static bool clear_job(sqlite3 *db, void *ctx) {
    HistKind k = (HistKind)(intptr_t)ctx;
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "DELETE FROM history WHERE kind = ?", -1, &st, NULL) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, kind_name(k), -1, SQLITE_STATIC);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

static bool load_job(sqlite3 *db, void *ctx) {
    (void)ctx;
    sqlite3_stmt *st;
    /* oldest first, each put in front of the last, so the newest ends up first */
    if (sqlite3_prepare_v2(db, "SELECT kind, value, norm, used_at FROM history ORDER BY used_at", -1, &st, NULL) != SQLITE_OK)
        return false;
    while (sqlite3_step(st) == SQLITE_ROW) {
        const char *v = (const char *)sqlite3_column_text(st, 1), *n = (const char *)sqlite3_column_text(st, 2);
        if (!v || !n || !v[0]) continue;
        char *value = _strdup(v), *norm = _strdup(n);
        if (value && norm) remember(kind_of((const char *)sqlite3_column_text(st, 0)), value, norm, sqlite3_column_int64(st, 3));
        else { free(value); free(norm); }
    }
    sqlite3_finalize(st);
    return true;
}

/* ---- the lists ---- */

void history_load(void) {
    keep_commands = db_get_bool("history.commands", true);
    db_call(load_job, NULL);
}

void history_free(void) {
    for (int k = 0; k < HIST_KINDS; k++) {
        for (int i = 0; i < count[k]; i++) entry_free(&list[k][i]);
        count[k] = 0;
    }
}

void history_add(HistKind k, const char *value) {
    if (!value) return;
    while (*value == ' ') value++;
    size_t len = strlen(value);
    while (len && value[len - 1] == ' ') len--;
    if (!len || len >= HIST_TEXT || strchr(value, '\n') || strchr(value, '\r')) return;
    if (k == HIST_COMMAND && !keep_commands) return;
    char *v = malloc(len + 1);
    if (!v) return;
    memcpy(v, value, len);
    v[len] = 0;
    char *norm = make_norm(k, v);
    if (!norm) { free(v); return; }
    int64_t now = db_now();
    if (count[k] && !strcmp(list[k][0].norm, norm) && !strcmp(list[k][0].value, v)) {   /* already the newest */
        list[k][0].at = now;   /* the database keeps the older time: Recent only shows it until the next start */
        free(v);
        free(norm);
        return;
    }
    AddJob *a = calloc(1, sizeof *a);
    if (a) {
        a->kind = k;
        a->at = now;
        a->value = _strdup(v);
        a->norm = _strdup(norm);
        if (!a->value || !a->norm) add_done(a);
        else db_post(add_job, a, add_done);   /* refused (closed), it still frees a */
    }
    remember(k, v, norm, now);
}

void history_add_w(HistKind k, const wchar_t *value) {
    char *u = value ? u8_dup_w(value) : NULL;
    if (u) history_add(k, u);
    free(u);
}

int history_count(HistKind k) { return k >= 0 && k < HIST_KINDS ? count[k] : 0; }

const char *history_at(HistKind k, int i) {
    return k >= 0 && k < HIST_KINDS && i >= 0 && i < count[k] ? list[k][i].value : NULL;
}

uint64_t history_used(HistKind k, int i) {
    if (k < 0 || k >= HIST_KINDS || i < 0 || i >= count[k] || list[k][i].at <= 0) return 0;
    return (uint64_t)list[k][i].at * PLAT_FILETIME_PER_MS + PLAT_FILETIME_UNIX_EPOCH;
}

/* ---- the Recent view ---- */

typedef struct RecentWalk {
    int n;
    wchar_t **path;
    uint64_t *used;
} RecentWalk;

static void recent_free(void *ctx) {
    RecentWalk *w = ctx;
    for (int i = 0; i < w->n; i++) free(w->path[i]);
    free(w->path);
    free(w->used);
    free(w);
}

/* On the listing's worker: each folder as an item of its parent folder (given in full, so a row opens without a
 * folder of the tab). A folder that is gone, or that is not a folder now, is left out. */
static uint32_t recent_walk(FsListing *l, void *ctx) {
    RecentWalk *w = ctx;
    for (int i = 0; i < w->n; i++) {
        wchar_t parent[ADDR_MAX];
        PlatStat st;
        if (!path_parent(w->path[i], parent, countof(parent))) continue;
        if (!plat_stat(w->path[i], &st) || !(st.attrs & PLAT_ATTR_DIRECTORY)) continue;
        if (!fs_walk_folder(l, parent)) break;
        if (!fs_walk_item(l, path_leaf(w->path[i]), st.attrs, 0, w->used[i] ? w->used[i] : st.written)) break;
    }
    return 0;
}

/* Drive roots are left out (the sidebar lists the drives), and so are remote locations (they cannot be checked
 * without the network). A folder in an archive is not on the disk, so the walk leaves it out. */
FsListing *history_recent_listing(const FsOptions *o) {
    RecentWalk *w = calloc(1, sizeof *w);
    int n = count[HIST_LOCATION];
    if (!w) return NULL;
    w->path = calloc((size_t)(n ? n : 1), sizeof *w->path);
    w->used = calloc((size_t)(n ? n : 1), sizeof *w->used);
    if (!w->path || !w->used) { recent_free(w); return NULL; }
    for (int i = 0; i < n; i++) {
        wchar_t *p = w_dup_u8(list[HIST_LOCATION][i].value);
        if (!p) continue;
        if (path_is_root(p) || rpath_is_remote(p)) {
            free(p);
            continue;
        }
        w->path[w->n] = p;
        w->used[w->n++] = history_used(HIST_LOCATION, i);
    }
    char err[8];
    Query *q = query_parse("", 0, err, sizeof err);   /* no terms: every item matches */
    if (!q) { recent_free(w); return NULL; }
    return fs_search_walk(L"", q, o, recent_walk, w, recent_free);
}

/* Entries containing text (or starting with it), any capitals, newest first. */
int history_match(HistKind k, const char *text, bool prefix, const char **out, int max) {
    int n = 0, tl = text ? (int)strlen(text) : 0;
    for (int i = 0; i < count[k] && n < max; i++) {
        const char *v = list[k][i].value;
        int vl = (int)strlen(v);
        bool hit = !tl || (prefix ? vl >= tl && u8_contains_ci(v, tl, text, tl) : u8_contains_ci(v, vl, text, tl));
        if (hit) out[n++] = v;
    }
    return n;
}

void history_clear(HistKind k) {
    if (k < 0 || k >= HIST_KINDS) return;
    for (int i = 0; i < count[k]; i++) entry_free(&list[k][i]);
    count[k] = 0;
    db_post(clear_job, (void *)(intptr_t)k, NULL);
}

void history_clear_closed(void) {
    for (int i = 0; i < app.closed_count; i++) tabstate_free(&app.closed[i]);
    app.closed_count = 0;
    session_save(true);   /* now, rather than up to 2 s later: a crash mustn't bring them back */
}

bool history_keeps_commands(void) { return keep_commands; }

void history_keep_commands(bool on) {
    keep_commands = on;
    db_set_bool("history.commands", on);
}
