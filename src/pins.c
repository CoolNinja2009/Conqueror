/* pins.c: the folders pinned to the sidebar, kept in the favorites table.
 *
 * Until the user pins, unpins or reorders anything, the list is the known folders (Desktop, Downloads, ...),
 * and nothing is stored: a new known folder, or one moved by Windows, shows up as it is. The first change
 * stores the whole list ("pins.custom"), and from then on the stored list is the list. Loading reads only
 * the database, never the folders themselves, so a pinned share that's offline can't hold up the start. */
#include "app.h"
#include "plat/plat_ui.h"
#include "db.h"
#include "rpath.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The known folder a path is: where Windows has it now, or its default place (a pin made before the folder was
   moved, as Explorer's own pins follow it). -1 for any other folder. */
static int place_of(const wchar_t *path) {
    for (int i = 0; i < app.place_count; i++)
        if (!plat_path_cmp(app.places[i].path, path)) return i;
    for (int i = 0; i < app.place_count; i++)
        if (app.places[i].def[0] && !plat_path_cmp(app.places[i].def, path)) return i;
    return -1;
}

static int place_by_key(const char *key) {
    for (int i = 0; i < app.place_count; i++)
        if (app.places[i].key && !strcmp(app.places[i].key, key)) return i;
    return -1;
}

static int place_now(const wchar_t *path) {
    for (int i = 0; i < app.place_count; i++)
        if (!plat_path_cmp(app.places[i].path, path)) return i;
    return -1;
}

/* The known folder that a folder is named like (F:\Music is like Music), or NULL. A drive root is like none. */
static int like_place(const wchar_t *path) {
    if (path_is_root(path)) return -1;
    const wchar_t *leaf = path_leaf(path);
    if (!leaf || !leaf[0]) return -1;
    for (int i = 0; i < app.place_count; i++) {
        const Place *pl = &app.places[i];
        wchar_t key[32] = L"";
        for (int k = 0; pl->key && pl->key[k] && k < 31; k++) key[k] = (wchar_t)(unsigned char)pl->key[k];
        if ((key[0] && !_wcsicmp(leaf, key)) || !_wcsicmp(leaf, path_leaf(pl->path)) ||
            (pl->def[0] && !_wcsicmp(leaf, path_leaf(pl->def))))
            return i;
    }
    return -1;
}

static const char *like_of(const wchar_t *path) {
    int i = like_place(path);
    return i >= 0 ? app.places[i].key : NULL;
}

/* The glyph of a pin: its known folder's, else the one of the known folder it is like, else drive or folder. */
static uint32_t glyph_of(const wchar_t *path, int place) {
    if (place >= 0) return app.places[place].glyph;
    int like = like_place(path);
    if (like >= 0) return app.places[like].glyph;
    return path_is_root(path) ? IC_DRIVE : IC_FOLDER;
}

/* `place`: the known folder it is, or -1. A known folder takes the path Windows has for it now. */
static bool set_pin(Pin *p, const wchar_t *path, const char *name, int place) {
    p->place = place;
    p->path = w_dup(place >= 0 ? app.places[place].path : path);
    if (!p->path) return false;
    snprintf(p->name, sizeof p->name, "%s", name);
    p->like = place >= 0 ? app.places[place].key : like_of(path);
    p->glyph = glyph_of(path, place);
    return true;
}

/* The name of a folder in the sidebar: the name of the known folder, else the display name, else the leaf. */
static void name_of(const wchar_t *norm, char *name, size_t cap) {
    name[0] = 0;
    for (int i = 0; i < app.place_count && !name[0]; i++)
        if (!plat_path_cmp(app.places[i].path, norm)) snprintf(name, cap, "%s", app.places[i].name);
    if (name[0]) return;
    wchar_t shown[PLAT_PATH_MAX];
    if (!rpath_is_remote(norm) && plat_ui_display_name(norm, shown, countof(shown)))
        u8_from_w(name, (int)cap, shown, -1);
    else
        u8_from_w(name, (int)cap, path_leaf(norm), -1);
}

void pins_free(void) {
    for (int i = 0; i < app.pin_count; i++) free(app.pins[i].path);
    app.pin_count = 0;
}

static void use_known_folders(void) {
    pins_free();
    for (int i = 0; i < app.place_count && app.pin_count < MAX_PINS; i++)
        if (set_pin(&app.pins[app.pin_count], app.places[i].path, app.places[i].name, i)) app.pin_count++;
}

/* ---- reading and writing ---- */

static bool load_job(sqlite3 *db, void *ctx) {
    (void)ctx;
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "SELECT display_path, label, norm_path FROM favorites WHERE kind = 'folder' ORDER BY position",
                           -1, &st, NULL) != SQLITE_OK)
        return false;
    while (sqlite3_step(st) == SQLITE_ROW && app.pin_count < MAX_PINS) {
        const char *path = (const char *)sqlite3_column_text(st, 0), *label = (const char *)sqlite3_column_text(st, 1);
        const char *norm = (const char *)sqlite3_column_text(st, 2);
        if (!path || !path[0]) continue;
        /* a known folder is stored as "known:music": it's wherever Windows has Music now */
        int place = norm && !strncmp(norm, "known:", 6) ? place_by_key(norm + 6) : -1;
        wchar_t *w = w_dup_u8(path);
        if (!w) continue;
        if (place < 0) place = place_of(w);   /* stored before "known:": its path, or the folder's default place */
        if (set_pin(&app.pins[app.pin_count], w, label ? label : "", place)) app.pin_count++;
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
        plat_path_fold(low, (int)wcslen(low));     /* norm_path: one row whatever the casing it was pinned in */
        int place = app.pins[i].place;
        char known[64];
        snprintf(known, sizeof known, "known:%s", place >= 0 && app.places[place].key ? app.places[place].key : "");
        s->path[s->n] = u8_dup_w(app.pins[i].path);
        s->norm[s->n] = place >= 0 && app.places[place].key ? _strdup(known) : u8_dup_w(low);
        s->label[s->n] = _strdup(app.pins[i].name);
        s->n++;
        if (!s->path[s->n - 1] || !s->norm[s->n - 1] || !s->label[s->n - 1]) { saved_free(s); return; }
    }
    db_post(save_job, s, saved_free);
}

/* ---- changing the list ---- */

/* The form of a path in the list. A remote location keeps its "/" and gets no current folder. */
static bool pin_path(wchar_t *out, const wchar_t *path) {
    return rpath_is_remote(path) ? rpath_normalize(path, out, ADDR_MAX) : path_normalize(out, ADDR_MAX, path);
}

int pins_find(const wchar_t *path) {
    if (!path) return -1;
    wchar_t norm[ADDR_MAX];
    if (!pin_path(norm, path)) return -1;
    for (int i = 0; i < app.pin_count; i++)
        if (!plat_path_cmp(app.pins[i].path, norm)) return i;
    return -1;
}

bool pins_add(const wchar_t *path) {
    wchar_t norm[ADDR_MAX];
    if (!path || !pin_path(norm, path) || pins_find(norm) >= 0) return false;
    if (app.pin_count >= MAX_PINS) {
        app_toast("You can pin up to %d folders. Unpin one first.", MAX_PINS);
        return false;
    }
    char name[128];
    name_of(norm, name, sizeof name);
    if (!set_pin(&app.pins[app.pin_count], norm, name, place_now(norm))) return false;
    app.pin_count++;
    save();
    app_toast("Added %s to the sidebar.", name);
    return true;
}

/* A different folder in the place of pin i. The position stays. */
bool pins_replace(int i, const wchar_t *path) {
    wchar_t norm[ADDR_MAX];
    if (i < 0 || i >= app.pin_count) return false;
    if (!path || !pin_path(norm, path)) return false;
    int other = pins_find(norm);
    if (other == i) return false;
    if (other >= 0) {
        app_toast("This folder is already pinned");
        return false;
    }
    char name[128];
    name_of(norm, name, sizeof name);
    Pin fresh;
    if (!set_pin(&fresh, norm, name, place_now(norm))) return false;
    char old[128];
    snprintf(old, sizeof old, "%s", app.pins[i].name);
    free(app.pins[i].path);
    app.pins[i] = fresh;
    save();
    app_toast("Replaced %s with %s in the sidebar.", old, name);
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
    app_toast("Removed %s from the sidebar. The folder wasn't changed.", name);
}

/* Windows' known folders can be moved while Conqueror runs (Properties > Location): read them again now and
   then, and move their pins along. A few registry reads, so every 3 s is nothing. */
void pins_follow_places(void) {
    static uint64_t last;
    uint64_t now = plat_ticks_ms();
    if (now - last < 3000) return;
    last = now;
    Place fresh[countof(app.places)];
    int n = shell_places(fresh, countof(fresh));
    if (n < app.place_count) return;   /* one couldn't be read just now: try again later */
    bool changed = n != app.place_count;
    for (int i = 0; i < n && !changed; i++)
        if (plat_path_cmp(fresh[i].path, app.places[i].path)) changed = true;
    if (!changed) return;
    /* A place can also come back: Windows gave no path for it at the start. Then the indexes move, so find the
       place of each pin again by its key. The keys are fixed strings in shell.c, so they stay valid. */
    const char *key[MAX_PINS];
    for (int k = 0; k < app.pin_count; k++) key[k] = app.pins[k].place >= 0 ? app.places[app.pins[k].place].key : NULL;
    memcpy(app.places, fresh, sizeof fresh[0] * (size_t)n);
    app.place_count = n;
    for (int k = 0; k < app.pin_count; k++) {
        Pin *p = &app.pins[k];
        /* A pin without a place can be the folder that came back: its path, or the folder's default place. */
        int place = key[k] ? place_by_key(key[k]) : place_of(p->path);
        p->place = place;
        p->like = place >= 0 ? app.places[place].key : like_of(p->path);
        p->glyph = glyph_of(p->path, place);
        if (place < 0) continue;
        p->glyph = app.places[place].glyph;
        if (!plat_path_cmp(p->path, app.places[place].path)) continue;
        wchar_t *w = w_dup(app.places[place].path);
        if (!w) continue;
        free(p->path);
        p->path = w;
    }
    bare_wake();
}

void pins_move(int i, int delta) {
    int j = i + delta;
    if (i < 0 || i >= app.pin_count || j < 0 || j >= app.pin_count) return;
    Pin p = app.pins[i];
    app.pins[i] = app.pins[j];
    app.pins[j] = p;
    save();
}

/* Pin i goes to place to (0..pin_count-1). The others keep their order. */
static void pin_to(int i, int to) {
    if (i < 0 || i >= app.pin_count) return;
    if (to < 0) to = 0;
    if (to > app.pin_count - 1) to = app.pin_count - 1;
    if (to == i) return;
    Pin p = app.pins[i];
    if (to < i) memmove(&app.pins[to + 1], &app.pins[to], sizeof p * (size_t)(i - to));
    else memmove(&app.pins[i], &app.pins[i + 1], sizeof p * (size_t)(to - i));
    app.pins[to] = p;
}

/* A drop on the Pinned section: the folder goes in before pin at (at == pin_count: at the end). A folder that is
   pinned already moves to that place. Returns the place after it, for the next folder of the same drop. */
int pins_insert(const wchar_t *path, int at) {
    if (at < 0) at = 0;
    if (at > app.pin_count) at = app.pin_count;
    int i = pins_find(path);
    if (i < 0) {
        if (!pins_add(path)) return at;
        i = app.pin_count - 1;
    }
    int to = i < at ? at - 1 : at;   /* the pin itself leaves its old place first */
    pin_to(i, to);
    save();
    bare_wake();
    return to + 1;
}
