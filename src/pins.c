/* pins.c: the folders pinned to the sidebar, kept in the favorites table.
 *
 * Until the user pins, unpins or reorders anything, the list is the known folders (Desktop, Downloads, ...),
 * and nothing is stored: a new known folder, or one moved by Windows, shows up as it is. The first change
 * stores the whole list ("pins.custom"), and from then on the stored list is the list. Loading reads only
 * the database, never the folders themselves, so a pinned share that's offline can't hold up the start. */
#include "app.h"
#include "db.h"

#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t glyph_for(const wchar_t *path) {
    for (int i = 0; i < app.place_count; i++)
        if (!_wcsicmp(app.places[i].path, path)) return app.places[i].glyph;
    return path_is_root(path) ? IC_DRIVE : IC_FOLDER;
}

static bool set_pin(Pin *p, const wchar_t *path, const char *name) {
    p->path = w_dup(path);
    if (!p->path) return false;
    snprintf(p->name, sizeof p->name, "%s", name);
    p->glyph = glyph_for(path);
    return true;
}

void pins_free(void) {
    for (int i = 0; i < app.pin_count; i++) free(app.pins[i].path);
    app.pin_count = 0;
}

static void use_known_folders(void) {
    pins_free();
    for (int i = 0; i < app.place_count && app.pin_count < MAX_PINS; i++)
        if (set_pin(&app.pins[app.pin_count], app.places[i].path, app.places[i].name)) app.pin_count++;
}

/* ---- reading and writing ---- */

static bool load_job(sqlite3 *db, void *ctx) {
    (void)ctx;
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "SELECT display_path, label FROM favorites WHERE kind = 'folder' ORDER BY position",
                           -1, &st, NULL) != SQLITE_OK)
        return false;
    while (sqlite3_step(st) == SQLITE_ROW && app.pin_count < MAX_PINS) {
        const char *path = (const char *)sqlite3_column_text(st, 0), *label = (const char *)sqlite3_column_text(st, 1);
        if (!path || !path[0]) continue;
        wchar_t *w = w_dup_u8(path);
        if (!w) continue;
        if (set_pin(&app.pins[app.pin_count], w, label ? label : "")) app.pin_count++;
        free(w);
    }
    sqlite3_finalize(st);
    return true;
}

void pins_load(void) {
    pins_free();
    if (db_get_bool("pins.custom", false)) {
        db_call(load_job, NULL);
        return;                     /* an empty stored list is a choice too: everything was unpinned */
    }
    use_known_folders();
}

typedef struct Saved { int n; char *path[MAX_PINS], *norm[MAX_PINS], *label[MAX_PINS]; } Saved;

static bool save_job(sqlite3 *db, void *ctx) {
    Saved *s = ctx;
    if (sqlite3_exec(db, "DELETE FROM favorites WHERE kind = 'folder'", NULL, NULL, NULL) != SQLITE_OK) return false;
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "INSERT INTO favorites (kind, label, norm_path, display_path, position, created_at) "
                               "VALUES ('folder', ?, ?, ?, ?, ?)", -1, &st, NULL) != SQLITE_OK)
        return false;
    bool ok = true;
    for (int i = 0; i < s->n; i++) {
        sqlite3_reset(st);
        sqlite3_bind_text(st, 1, s->label[i], -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 2, s->norm[i], -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 3, s->path[i], -1, SQLITE_STATIC);
        sqlite3_bind_int(st, 4, i);
        sqlite3_bind_int64(st, 5, db_now());
        if (sqlite3_step(st) != SQLITE_DONE) ok = false;
    }
    sqlite3_finalize(st);
    return ok;
}

static void saved_free(void *ctx) {
    Saved *s = ctx;
    for (int i = 0; i < s->n; i++) { free(s->path[i]); free(s->norm[i]); free(s->label[i]); }
    free(s);
}

/* The whole list, in its order, replaces what's stored. */
static void save(void) {
    db_set_bool("pins.custom", true);
    Saved *s = calloc(1, sizeof *s);
    if (!s) return;
    for (int i = 0; i < app.pin_count; i++) {
        wchar_t low[ADDR_MAX];
        wcsncpy(low, app.pins[i].path, ADDR_MAX - 1);
        low[ADDR_MAX - 1] = 0;
        CharLowerBuffW(low, (DWORD)wcslen(low));     /* norm_path: one row whatever the casing it was pinned in */
        s->path[s->n] = u8_dup_w(app.pins[i].path);
        s->norm[s->n] = u8_dup_w(low);
        s->label[s->n] = _strdup(app.pins[i].name);
        s->n++;
        if (!s->path[s->n - 1] || !s->norm[s->n - 1] || !s->label[s->n - 1]) { saved_free(s); return; }
    }
    db_post(save_job, s, saved_free);
}

/* ---- changing the list ---- */

int pins_find(const wchar_t *path) {
    if (!path) return -1;
    wchar_t norm[ADDR_MAX];
    if (!path_normalize(norm, ADDR_MAX, path)) return -1;
    for (int i = 0; i < app.pin_count; i++)
        if (!_wcsicmp(app.pins[i].path, norm)) return i;
    return -1;
}

bool pins_add(const wchar_t *path) {
    wchar_t norm[ADDR_MAX];
    if (!path || !path_normalize(norm, ADDR_MAX, path) || pins_find(norm) >= 0) return false;
    if (app.pin_count >= MAX_PINS) {
        app_toast("You can pin up to %d folders. Unpin one first.", MAX_PINS);
        return false;
    }
    char name[128] = "";
    for (int i = 0; i < app.place_count && !name[0]; i++)
        if (!_wcsicmp(app.places[i].path, norm)) snprintf(name, sizeof name, "%s", app.places[i].name);
    if (!name[0]) {
        SHFILEINFOW fi;
        memset(&fi, 0, sizeof fi);
        if (SHGetFileInfoW(norm, 0, &fi, sizeof fi, SHGFI_DISPLAYNAME) && fi.szDisplayName[0])
            u8_from_w(name, sizeof name, fi.szDisplayName, -1);
        else
            u8_from_w(name, sizeof name, path_leaf(norm), -1);
    }
    if (!set_pin(&app.pins[app.pin_count], norm, name)) return false;
    app.pin_count++;
    save();
    app_toast("Added %s to the sidebar.", name);
    return true;
}

void pins_remove(int i) {
    if (i < 0 || i >= app.pin_count) return;
    char name[128];
    snprintf(name, sizeof name, "%s", app.pins[i].name);
    free(app.pins[i].path);
    memmove(&app.pins[i], &app.pins[i + 1], sizeof app.pins[0] * (size_t)(app.pin_count - i - 1));
    app.pin_count--;
    save();
    app_toast("Removed %s from the sidebar. The folder was not changed.", name);
}

void pins_move(int i, int delta) {
    int j = i + delta;
    if (i < 0 || i >= app.pin_count || j < 0 || j >= app.pin_count) return;
    Pin p = app.pins[i];
    app.pins[i] = app.pins[j];
    app.pins[j] = p;
    save();
}
