/* portable.c: portable mode (portable.h; docs/plans/m14-workspaces.md, section 4). No Bare, no Win32.
 *
 * The environment is the one switch: db.c, rules_engine.c, covers.c, the player and the Rust helper all read
 * CONQUEROR_STATE_DIR, and the network files follow CONQUEROR_NET_DIR. A helper process gets the environment of
 * Conqueror, so it follows too. CONQUEROR_PORTABLE tells the code that writes the registry (the default file manager)
 * and the Credential Manager (remote/src/open.rs) to write nothing. */
#include "portable.h"

#include "db.h"
#include "util.h"
#include "plat/plat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static wchar_t exe_dir[PLAT_PATH_MAX];
static wchar_t data_dir[PLAT_PATH_MAX];
static bool on;

bool portable_detect(const wchar_t *dir, wchar_t *data_out, int cap) {
    wchar_t marker[PLAT_PATH_MAX];
    if (!dir || !dir[0] || !path_join(marker, PLAT_PATH_MAX, dir, PORTABLE_MARKER)) return false;
    uint32_t a = plat_attrs(marker);
    bool found = a != PLAT_ATTR_INVALID && !(a & PLAT_ATTR_DIRECTORY);
    if (data_out && cap > 0 && !path_join(data_out, cap, dir, PORTABLE_DATA)) data_out[0] = 0;
    return found;
}

static void set_env(const wchar_t *name, const wchar_t *value) {
    plat_env_set(name, value);
}

bool portable_apply_in(const wchar_t *dir) {
    on = false;
    data_dir[0] = 0;
    wcsncpy(exe_dir, dir ? dir : L"", PLAT_PATH_MAX - 1);
    exe_dir[PLAT_PATH_MAX - 1] = 0;
    wchar_t data[PLAT_PATH_MAX];
    if (!portable_detect(exe_dir, data, PLAT_PATH_MAX) || !data[0]) return false;
    plat_make_dirs(data);   /* PLAT_ERR_ALREADY_EXISTS when it is there */
    wcscpy(data_dir, data);
    on = true;
    wchar_t have[PLAT_PATH_MAX];   /* plat_env_get gives 0 for a value that does not fit */
    if (plat_env_get(L"CONQUEROR_STATE_DIR", have, PLAT_PATH_MAX) <= 0) set_env(L"CONQUEROR_STATE_DIR", data_dir);
    wchar_t net[PLAT_PATH_MAX];
    if (plat_env_get(L"CONQUEROR_NET_DIR", have, PLAT_PATH_MAX) <= 0 && path_join(net, PLAT_PATH_MAX, data_dir, L"net"))
        set_env(L"CONQUEROR_NET_DIR", net);
    set_env(L"CONQUEROR_PORTABLE", L"1");
    set_env(L"BARE_BEATER", L"0");   /* Bare keeps its start picture in %LOCALAPPDATA%\Bare */
    return true;
}

bool portable_apply(void) {
    wchar_t exe[PLAT_PATH_MAX], dir[PLAT_PATH_MAX];
    if (plat_exe_path(exe, PLAT_PATH_MAX) <= 0 || !path_parent(exe, dir, PLAT_PATH_MAX)) return false;
    return portable_apply_in(dir);
}

bool portable_on(void) { return on; }
const wchar_t *portable_data_dir(void) { return data_dir; }
const wchar_t *portable_exe_dir(void) { return exe_dir; }

bool portable_env(void) {
    wchar_t v[8];
    return plat_env_get(L"CONQUEROR_PORTABLE", v, 8) > 0 && v[0] == L'1';
}

bool portable_next_start(void) { return portable_detect(exe_dir, NULL, 0); }

/* Copies the files and subfolders of one folder into another, and does not replace a file. A link to a folder is not
 * followed. */
static void copy_tree(const wchar_t *from, const wchar_t *to, int depth) {
    PlatDir *d = depth < 16 ? plat_dir_open(from, 0) : NULL;
    if (!d) return;
    plat_make_dirs(to);
    PlatDirEntry e;
    while (plat_dir_next(d, &e)) {
        if (!wcscmp(e.name, L".") || !wcscmp(e.name, L"..")) continue;
        wchar_t a[PLAT_PATH_MAX], b[PLAT_PATH_MAX];
        if (!path_join(a, PLAT_PATH_MAX, from, e.name) || !path_join(b, PLAT_PATH_MAX, to, e.name)) continue;
        if (e.attrs & PLAT_ATTR_DIRECTORY) {
            if (!(e.attrs & PLAT_ATTR_REPARSE_POINT)) copy_tree(a, b, depth + 1);
            continue;
        }
        PlatFile *in = plat_file_open(a, PLAT_OPEN_READ | PLAT_SHARE_ALL);
        if (!in) continue;
        PlatFile *out = plat_file_open(b, PLAT_OPEN_WRITE | PLAT_CREATE_NEW);
        if (out) {
            char buf[16384];   /* one for each level on the stack */
            uint32_t got = 0, put = 0;
            bool ok = true, more = true;
            while (ok && more) {
                ok = plat_file_read(in, buf, sizeof buf, &got);   /* a read that fails is not the end of the file */
                more = ok && got;
                if (more) ok = plat_file_write(out, buf, got, &put) && put == got;
            }
            plat_file_close(out);
            if (!ok) plat_delete_file(b);
        }
        plat_file_close(in);
    }
    plat_dir_close(d);
}

/* The folder pictures that the user chose are stored as "file:<full path>": the copied database must name the copies. */
static void move_icon_specs(const char *db8, const wchar_t *state, const wchar_t *data) {
    wchar_t a[PLAT_PATH_MAX], b[PLAT_PATH_MAX];
    if (!path_join(a, PLAT_PATH_MAX, state, L"icons") || !path_join(b, PLAT_PATH_MAX, data, L"icons")) return;
    char *a8 = u8_dup_w(a), *b8 = u8_dup_w(b);
    char from[PLAT_PATH_MAX * 3 + 8], to[PLAT_PATH_MAX * 3 + 8];
    sqlite3 *db = NULL;
    if (a8 && b8 && sqlite3_open_v2(db8, &db, SQLITE_OPEN_READWRITE, NULL) == SQLITE_OK) {
        snprintf(from, sizeof from, "file:%s", a8);
        snprintf(to, sizeof to, "file:%s", b8);
        sqlite3_stmt *st;
        if (sqlite3_prepare_v2(db, "UPDATE folder_icons SET spec = ?2 || substr(spec, length(?1) + 1) "
                                   "WHERE substr(spec, 1, length(?1)) = ?1", -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, from, -1, SQLITE_STATIC);
            sqlite3_bind_text(st, 2, to, -1, SQLITE_STATIC);
            sqlite3_step(st);
            sqlite3_finalize(st);
        }
    }
    if (db) sqlite3_close(db);
    free(a8);
    free(b8);
}

static PortableCopy last_copy;

PortableCopy portable_copied(void) { return last_copy; }

/* Copies the state now into the data folder: state.db through VACUUM INTO on a second connection that only reads
 * (the writer thread keeps its own), then the folders of the rules, plugins, themes and folder pictures. A database
 * that is there already stays. Seeds are not copied: two copies must not manage the same seeds. False when the
 * database could not be copied. */
static bool copy_state(const wchar_t *data) {
    wchar_t dst[PLAT_PATH_MAX], state[PLAT_PATH_MAX];
    const wchar_t *db = db_file();
    if (!db || !db[0] || !path_join(dst, PLAT_PATH_MAX, data, L"state.db") || !path_parent(db, state, PLAT_PATH_MAX))
        return false;
    bool there = plat_attrs(dst) != PLAT_ATTR_INVALID, done = false;
    char *dst8 = u8_dup_w(dst);
    if (!there && (db_status() == DB_OK || db_status() == DB_FRESH)) {
        db_flush();
        char *src8 = u8_dup_w(db);
        sqlite3 *ro = NULL;
        if (src8 && dst8 && sqlite3_open_v2(src8, &ro, SQLITE_OPEN_READONLY, NULL) == SQLITE_OK) {
            sqlite3_stmt *st;
            if (sqlite3_prepare_v2(ro, "VACUUM INTO ?", -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_text(st, 1, dst8, -1, SQLITE_STATIC);
                done = sqlite3_step(st) == SQLITE_DONE;
                sqlite3_finalize(st);
            }
        }
        if (ro) sqlite3_close(ro);
        free(src8);
        if (!done) plat_delete_file(dst);   /* a partial file: there was none before */
    }
    if (!there && !done) { free(dst8); return false; }
    static const wchar_t *const subs[] = { L"rules", L"plugins", L"themes", L"icons" };
    for (int i = 0; i < 4; i++) {
        wchar_t a[PLAT_PATH_MAX], b[PLAT_PATH_MAX];
        if (path_join(a, PLAT_PATH_MAX, state, subs[i]) && path_join(b, PLAT_PATH_MAX, data, subs[i]) && plat_path_cmp(a, b))
            copy_tree(a, b, 0);
    }
    if (done) move_icon_specs(dst8, state, data);
    free(dst8);
    last_copy = done ? PORTABLE_COPIED : PORTABLE_KEPT;
    return true;
}

bool portable_set(bool want, char *why, int cap) {
    if (why && cap > 0) why[0] = 0;
    wchar_t marker[PLAT_PATH_MAX], data[PLAT_PATH_MAX];
    if (!exe_dir[0] || !path_join(marker, PLAT_PATH_MAX, exe_dir, PORTABLE_MARKER) ||
        !path_join(data, PLAT_PATH_MAX, exe_dir, PORTABLE_DATA)) {
        if (why) snprintf(why, (size_t)cap, "Couldn't find the Conqueror folder.");
        return false;
    }
    if (!want) {
        if (plat_attrs(marker) == PLAT_ATTR_INVALID || plat_delete_file(marker)) return true;
        if (why) snprintf(why, (size_t)cap, "Couldn't change the Conqueror folder. Remove the file Conqueror.portable.");
        return false;
    }
    last_copy = PORTABLE_ACTIVE;
    bool made = plat_attrs(marker) == PLAT_ATTR_INVALID;
    if (made) {
        PlatFile *f = plat_file_open(marker, PLAT_OPEN_WRITE | PLAT_CREATE_NEW);
        if (!f) {
            if (why) snprintf(why, (size_t)cap, "Couldn't write to the Conqueror folder. Move Conqueror to a folder that you can change.");
            return false;
        }
        static const char text[] = "Conqueror keeps its state in the folder ConquerorData next to this file.\r\n";
        uint32_t put = 0;
        plat_file_write(f, text, (uint32_t)(sizeof text - 1), &put);
        plat_file_close(f);
    }
    PlatErr e = plat_make_dirs(data);
    if (e && e != PLAT_ERR_ALREADY_EXISTS) {
        plat_delete_file(marker);
        if (why) snprintf(why, (size_t)cap, "Couldn't create the folder ConquerorData.");
        return false;
    }
    if (!on && !copy_state(data)) {
        if (made) plat_delete_file(marker);
        if (why) snprintf(why, (size_t)cap, "Couldn't copy your data to ConquerorData. Check the free space, then try again.");
        return false;
    }
    return true;
}
