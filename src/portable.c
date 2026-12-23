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

/* Copies the files (not the subfolders) of one folder into another, and does not replace a file. */
static void copy_flat(const wchar_t *from, const wchar_t *to) {
    PlatDir *d = plat_dir_open(from, 0);
    if (!d) return;
    plat_make_dirs(to);
    PlatDirEntry e;
    while (plat_dir_next(d, &e)) {
        if (e.attrs & PLAT_ATTR_DIRECTORY) continue;
        wchar_t a[PLAT_PATH_MAX], b[PLAT_PATH_MAX];
        if (!path_join(a, PLAT_PATH_MAX, from, e.name) || !path_join(b, PLAT_PATH_MAX, to, e.name)) continue;
        PlatFile *in = plat_file_open(a, PLAT_OPEN_READ | PLAT_SHARE_ALL);
        if (!in) continue;
        PlatFile *out = plat_file_open(b, PLAT_OPEN_WRITE | PLAT_CREATE_NEW);
        if (out) {
            char buf[65536];
            uint32_t got = 0, put = 0;
            bool ok = true;
            while (ok && plat_file_read(in, buf, sizeof buf, &got) && got) ok = plat_file_write(out, buf, got, &put) && put == got;
            plat_file_close(out);
            if (!ok) plat_delete_file(b);
        }
        plat_file_close(in);
    }
    plat_dir_close(d);
}

/* Copies the state now into the data folder: state.db through VACUUM INTO on a second connection that only reads
 * (the writer thread keeps its own), then the files of the rules and plugins folders. */
static void copy_state(const wchar_t *data) {
    wchar_t dst[PLAT_PATH_MAX], state[PLAT_PATH_MAX];
    const wchar_t *db = db_file();
    if (!db || !db[0] || !path_join(dst, PLAT_PATH_MAX, data, L"state.db")) return;
    if (plat_attrs(dst) == PLAT_ATTR_INVALID && db_status() == DB_OK) {
        db_flush();
        char *src8 = u8_dup_w(db), *dst8 = u8_dup_w(dst);
        sqlite3 *ro = NULL;
        if (src8 && dst8 && sqlite3_open_v2(src8, &ro, SQLITE_OPEN_READONLY, NULL) == SQLITE_OK) {
            sqlite3_stmt *st;
            if (sqlite3_prepare_v2(ro, "VACUUM INTO ?", -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_text(st, 1, dst8, -1, SQLITE_STATIC);
                sqlite3_step(st);
                sqlite3_finalize(st);
            }
        }
        if (ro) sqlite3_close(ro);
        free(src8);
        free(dst8);
    }
    if (!path_parent(db, state, PLAT_PATH_MAX)) return;
    static const wchar_t *const subs[] = { L"rules", L"plugins" };
    for (int i = 0; i < 2; i++) {
        wchar_t a[PLAT_PATH_MAX], b[PLAT_PATH_MAX];
        if (path_join(a, PLAT_PATH_MAX, state, subs[i]) && path_join(b, PLAT_PATH_MAX, data, subs[i]) && plat_path_cmp(a, b))
            copy_flat(a, b);
    }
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
    if (plat_attrs(marker) == PLAT_ATTR_INVALID) {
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
    if (!on) copy_state(data);
    return true;
}
