#include "app.h"
#include "catalog.h"
#include "db.h"
#include "nameindex.h"

#include <stdlib.h>
#include <string.h>

/* Selected folders are per user. Query workers receive their own copy of the current scope. */
static wchar_t *roots[CATALOG_ROOT_MAX];
static int root_count;

bool search_index_paused(void) { return db_get_bool("search.pause_local_index", false); }

void search_index_pause(bool paused) {
    db_set_bool("search.pause_local_index", paused);
    catalog_roots((const wchar_t *const *)roots, root_count, paused);
    tabs_refresh_global_search();
}

void search_index_reset(bool remove) {
    search_index_pause(remove);
    catalog_reset(remove);
    if (remove) search_drives_set(false);
    else nameindex_rebuild();
}

/* The names of all drives (nameindex.h). Off until the user turns it on. */
bool search_drives_on(void) { return nameindex_available() && db_get_bool("search.name_index", false); }

void search_drives_set(bool on) {
    db_set_bool("search.name_index", on);
    nameindex_enable(on && nameindex_available());
}

int search_root_count(void) { return root_count; }
const wchar_t *search_root_at(int i) { return i >= 0 && i < root_count ? roots[i] : NULL; }

/* A search in This PC covers each drive that is ready. Network drives stay out: a slow server holds up the walk of
 * all the others. A network drive has its own search when it is open. */
int search_pc_drives(Drive *out, int max) {
    static Drive all[DRIVES_MAX];   /* the UI thread only */
    int n = shell_drives(all, DRIVES_MAX), k = 0;
    for (int i = 0; i < n && k < max; i++)
        if (all[i].ready && all[i].type != PLAT_DRIVE_REMOTE) out[k++] = all[i];
    return k;
}

static int root_find(const wchar_t *path) {
    for (int i = 0; i < root_count; i++)
        if (plat_path_equal(roots[i], -1, path, -1)) return i;
    return -1;
}

bool search_root_contains(const wchar_t *path) { return path && root_find(path) >= 0; }

static bool load_roots(sqlite3 *db, void *ctx) {
    (void)ctx;
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "SELECT display_path FROM search_roots ORDER BY norm_path", -1, &st, NULL) != SQLITE_OK)
        return false;
    while (root_count < countof(roots) && sqlite3_step(st) == SQLITE_ROW) {
        const char *path = (const char *)sqlite3_column_text(st, 0);
        wchar_t *wide = path && path[0] ? w_dup_u8(path) : NULL;
        if (wide) roots[root_count++] = wide;
    }
    sqlite3_finalize(st);
    return true;
}

void search_roots_free(void) {
    for (int i = 0; i < root_count; i++) free(roots[i]);
    root_count = 0;
}

void search_roots_load(void) {
    search_roots_free();
    db_call(load_roots, NULL);
    if (db_status() != DB_NOT_SAVED) {
        catalog_start(db_file(), bare_wake);
        wchar_t cache[ADDR_MAX], folder[ADDR_MAX];
        db_cache_dir(cache, countof(cache));
        if (path_join(folder, countof(folder), cache, L"names")) nameindex_start(folder, NULL, 0, bare_wake);
        if (search_drives_on()) nameindex_enable(true);
    }
    catalog_roots((const wchar_t *const *)roots, root_count, search_index_paused());
}

typedef struct RootChange { char *key, *path; } RootChange;

static void change_free(void *data) {
    RootChange *change = data;
    free(change->key);
    free(change->path);
    free(change);
}

static bool save_change(sqlite3 *db, void *data) {
    RootChange *change = data;
    const char *sql = change->path ? "INSERT OR REPLACE INTO search_roots VALUES (?, ?)"
                                   : "DELETE FROM search_roots WHERE norm_path = ?";
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, change->key, -1, SQLITE_STATIC);
    if (change->path) sqlite3_bind_text(st, 2, change->path, -1, SQLITE_STATIC);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

void search_root_toggle(const wchar_t *path) {
    wchar_t normal[ADDR_MAX];
    if (!path || !path_normalize(normal, ADDR_MAX, path)) return;
    int existing = root_find(normal);
    if (existing < 0 && root_count == countof(roots)) { app_toast("Choose up to %d search folders.", countof(roots)); return; }
    if (existing < 0) {
        wchar_t api[ADDR_MAX + 16];
        path_for_api(api, countof(api), normal);
        PlatFile *dir = plat_file_open(api, PLAT_OPEN_LIST | PLAT_SHARE_ALL | PLAT_OPEN_DIR);
        if (!dir) { app_toast("Choose a folder you can read."); return; }
        plat_file_close(dir);
    }
    wchar_t *added = existing < 0 ? w_dup(normal) : NULL;
    if (existing < 0 && !added) return;
    RootChange *change = calloc(1, sizeof *change);
    if (!change) { free(added); return; }
    if (added) change->path = u8_dup_w(normal);
    plat_path_fold(normal, (int)wcslen(normal));
    change->key = u8_dup_w(normal);
    if (!change->key || (added && !change->path)) { change_free(change); free(added); return; }
    db_post(save_change, change, change_free);
    if (added) roots[root_count++] = added;
    else {
        free(roots[existing]);
        memmove(roots + existing, roots + existing + 1, sizeof roots[0] * (size_t)(root_count - existing - 1));
        root_count--;
    }
    catalog_roots((const wchar_t *const *)roots, root_count, search_index_paused());
    if (!added) catalog_reset(true);
    tabs_refresh_global_search();
    app_toast(added ? "Folder added to global search." : "Folder removed from global search.");
}
