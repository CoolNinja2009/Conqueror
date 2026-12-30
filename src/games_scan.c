/* games_scan.c: finds the installed games on a worker (see games_scan.h). Each part that is missing or damaged is skipped without a
 * message. It opens files to read only. */
#include "games_scan.h"
#include "util.h"
#include "plat/plat.h"
#include "plat/plat_paths.h"
#include "sqlite3.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define P_MAX 1024                       /* the longest path that this file makes */
#define FILE_MAX_BYTES (32u << 20)       /* a larger file is not a manifest */

/* ---- files ------------------------------------------------------------------------------------------------------ */

static uint32_t attrs_of(const wchar_t *p) {
    wchar_t api[P_MAX + 16];
    path_for_api(api, countof(api), p);
    return plat_attrs(api);
}
static bool is_dir(const wchar_t *p) { uint32_t a = attrs_of(p); return a != PLAT_ATTR_INVALID && (a & PLAT_ATTR_DIRECTORY); }
static bool is_file(const wchar_t *p) { uint32_t a = attrs_of(p); return a != PLAT_ATTR_INVALID && !(a & PLAT_ATTR_DIRECTORY); }

/* dir and up to three more parts. A part can have \ or / in it. False when the path is too long. */
static bool join(wchar_t *out, const wchar_t *dir, const wchar_t *a, const wchar_t *b, const wchar_t *c) {
    const wchar_t *part[3] = { a, b, c };
    int n = _snwprintf(out, P_MAX, L"%ls", dir);
    for (int i = 0; i < 3 && n >= 0 && n < P_MAX; i++) {
        if (!part[i]) continue;
        bool sep = n > 0 && out[n - 1] == PLAT_SEP;
        int k = _snwprintf(out + n, (size_t)(P_MAX - n), sep ? L"%ls" : PLAT_SEPS L"%ls", part[i]);
        if (k < 0) return false;
        for (int q = n; q < n + k && q < P_MAX; q++) if (out[q] == L'\\' || out[q] == L'/') out[q] = PLAT_SEP;
        n += k;
    }
    return n > 0 && n < P_MAX;
}

static char *read_file(const wchar_t *path, size_t *len) {
    wchar_t api[P_MAX + 16];
    path_for_api(api, countof(api), path);
    *len = 0;
    PlatFile *f = plat_file_open(api, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    if (!f) return NULL;
    uint64_t size = 0;
    char *b = NULL;
    if (plat_file_size(f, &size) && size && size <= FILE_MAX_BYTES && (b = malloc((size_t)size + 1)) != NULL) {
        if (plat_file_read_all(f, b, (size_t)size)) { b[size] = 0; *len = (size_t)size; }
        else { free(b); b = NULL; }
    }
    plat_file_close(f);
    return b;
}

static PlatDir *list_dir(const wchar_t *p) {
    wchar_t api[P_MAX + 16];
    path_for_api(api, countof(api), p);
    return plat_dir_open(api, 0);
}
static bool next_item(PlatDir *d, PlatDirEntry *e) {
    while (plat_dir_next(d, e))
        if (wcscmp(e->name, L".") && wcscmp(e->name, L"..")) return true;
    return false;
}

static bool starts(const wchar_t *s, const wchar_t *with) { return !_wcsnicmp(s, with, wcslen(with)); }
static bool ends(const wchar_t *s, const wchar_t *with) {
    size_t n = wcslen(s), k = wcslen(with);
    return n >= k && !_wcsicmp(s + n - k, with);
}

/* ---- the scan --------------------------------------------------------------------------------------------------- */

typedef struct Played { char id[32]; uint64_t when; uint32_t minutes; } Played;
typedef struct Scan {
    const GamesPlaces *p;
    volatile long *cancel;
    GameList *list;
    bool loose;               /* gog_game: the folder comes from the search for folders */
    Played *played;           /* the times of the launcher in work */
    int n_played, cap_played;
} Scan;

static bool stopped(Scan *s) { return s->cancel && plat_atomic_get(s->cancel); }

static void played_add(const char *id, uint64_t when, uint32_t minutes, void *user) {
    Scan *s = user;
    for (int i = 0; i < s->n_played; i++)
        if (!strcmp(s->played[i].id, id)) {   /* two accounts: the later time, and the sum of the play time */
            if (when > s->played[i].when) s->played[i].when = when;
            s->played[i].minutes += minutes;
            return;
        }
    if (s->n_played == s->cap_played) {
        int cap = s->cap_played ? s->cap_played * 2 : 128;
        Played *v = realloc(s->played, (size_t)cap * sizeof *v);
        if (!v) return;
        s->played = v;
        s->cap_played = cap;
    }
    Played *a = &s->played[s->n_played++];
    snprintf(a->id, sizeof a->id, "%s", id);
    a->when = when;
    a->minutes = minutes;
}
static void played_of(const Scan *s, Game *g) {
    for (int i = 0; g->id && i < s->n_played; i++)
        if (!strcmp(s->played[i].id, g->id)) { g->played = s->played[i].when; g->minutes = s->played[i].minutes; return; }
}

static char *dup8(const char *t) {
    size_t n = strlen(t) + 1;
    char *d = malloc(n);
    if (d) memcpy(d, t, n);
    return d;
}

/* The drive of g->dir, and whether the game is there. False: the drive is connected and the folder is gone. */
static bool place(Game *g) {
    if (!plat_drive_root(g->dir, g->drive, countof(g->drive)) && !plat_volume_root(g->dir, g->drive, countof(g->drive))) {
        wcsncpy(g->drive, g->dir, 3);   /* no volume: the text of the path is the only source */
        g->drive[3] = 0;
    }
#ifdef _WIN32
    PlatDriveType t = plat_drive_type(g->drive);
    if (t == PLAT_DRIVE_NONE || t == PLAT_DRIVE_UNKNOWN) { g->offline = true; return true; }
#endif
    return is_dir(g->dir);
}

/* The rest of the line of a choice (games_choice). False when there is none. */
static bool choice_text(const Scan *s, char kind, const char *key, char *out, int cap) {
    const char *t = games_choice(s->p->choices, kind, key);
    int n = t ? (int)strcspn(t, "\n") : 0;
    if (!n || n >= cap) return false;
    memcpy(out, t, (size_t)n);
    out[n] = 0;
    return true;
}

bool games_shared_folder(const wchar_t *dir) {
    static const PlatKnownFolder known[] = { PLAT_FOLDER_DOWNLOADS, PLAT_FOLDER_DESKTOP, PLAT_FOLDER_DOCUMENTS };
    wchar_t up[P_MAX];
    bool shared = !path_parent(dir, up, countof(up));
    for (int i = 0; i < countof(known) && !shared; i++) {
        wchar_t *k = plat_known_folder(known[i], PLAT_KNOWN_DONT_VERIFY);
        shared = k && !plat_path_cmp(k, dir);
        free(k);
    }
    return shared;
}
static bool shared(const Scan *s, const wchar_t *dir) {
    return games_shared_folder(dir) || (s->p->documents && !plat_path_cmp(s->p->documents, dir));
}

static void add(Scan *s, Game *g, const GameBases *user) {
    char *was = NULL;                         /* the name before the choice of the user */
    if (s->p->choices && g->id && g->dir) {   /* the name, the cover and the store item that the user chose */
        char key[P_MAX * 3], t[P_MAX * 3];
        wchar_t w[P_MAX];
        games_key(g, key, sizeof key);
        if (choice_text(s, '#', key, t, sizeof t)) { was = g->name; g->name = dup8(t); }
        if (choice_text(s, '$', key, t, sizeof t)) g->app = (uint32_t)strtoul(t, NULL, 10);
        if (choice_text(s, '@', key, t, sizeof t) && w_from_u8(w, countof(w), t, -1) > 0 && is_file(w)) {
            free(g->picture);
            g->picture = dup8(t);
            g->own_picture = true;
        }
    }
    if (!g->offline) {
        GameBases b = *user;
        wchar_t w[P_MAX];
        /* The folders have the real name of the game. A launcher knows it. For a folder, the user can know it better. */
        const char *name[2] = { g->loose || !was ? g->name : was, g->loose ? was : was ? g->name : NULL };
        b.game = g->manual && shared(s, g->dir) ? NULL : g->dir;
        bool mods = g->mods != NULL, saves = false;
        for (int i = 0; i < 2; i++) {
            if (!mods && name[i] && (mods = games_mods_dir(name[i], &b, is_dir, w, countof(w)))) g->mods = w_dup(w);
            if (!saves && name[i] && (saves = games_saves_dir(name[i], &b, is_dir, w, countof(w)))) { free(g->saves); g->saves = w_dup(w); }
        }
        if (!g->size_known) {
            PlatFileInfo info;
            wchar_t api[P_MAX + 16];
            path_for_api(api, countof(api), g->dir);
            if (plat_path_info(api, false, &info)) {
                g->volume = (uint32_t)info.volume;
                memcpy(&g->file_id, info.id, sizeof g->file_id);
            }
        }
    }
    free(was);
    games_add(s->list, g);
}

static GameBases user_bases(const GamesPlaces *p) {
    return (GameBases){ .documents = p->documents, .saved = p->saved, .roaming = p->roaming, .local = p->local, .locallow = p->locallow };
}

/* ---- Steam ------------------------------------------------------------------------------------------------------ */

#define LIBS_MAX 64
typedef struct Libs { wchar_t *v[LIBS_MAX]; int n; } Libs;

static void lib_add(const wchar_t *path, Libs *l) {
    wchar_t w[P_MAX];
    if (l->n == LIBS_MAX || !path_normalize(w, countof(w), path)) return;
    for (int i = 0; i < l->n; i++) if (!plat_path_cmp(l->v[i], w)) return;
    l->v[l->n] = w_dup(w);
    if (l->v[l->n]) l->n++;
}
static void lib_add_u8(const char *path, void *user) {
    wchar_t w[P_MAX];
    if (w_from_u8(w, countof(w), path, -1) > 0) lib_add(w, user);
}

static bool is_remote(const wchar_t *path) {
    wchar_t root[260];
    return path_is_unc(path) || (plat_drive_root(path, root, countof(root)) && plat_drive_type(root) == PLAT_DRIVE_REMOTE);
}

/* The accounts of this PC: the times of the last play, and in out the account folders (for the Steam Cloud). */
static void steam_accounts(Scan *s, const wchar_t *steam, Libs *out) {
    wchar_t dir[P_MAX], w[P_MAX];
    if (!join(dir, steam, L"userdata", NULL, NULL)) return;
    PlatDir *d = list_dir(dir);
    PlatDirEntry e;
    while (d && !stopped(s) && next_item(d, &e)) {
        if (!(e.attrs & PLAT_ATTR_DIRECTORY) || wcsspn(e.name, L"0123456789") != wcslen(e.name) || !join(w, dir, e.name, NULL, NULL)) continue;
        lib_add(w, out);
        size_t n = 0;
        char *t = join(w, dir, e.name, L"config\\localconfig.vdf", NULL) ? read_file(w, &n) : NULL;
        if (t) steam_played(t, n, played_add, s);
        free(t);
    }
    if (d) plat_dir_close(d);
}

/* The cover of an app: the tall picture, else the wide one. */
static char *steam_picture(const wchar_t *steam, const char *id) {
    static const wchar_t *const names[] = { L"library_600x900.jpg", L"library_capsule.jpg", L"header.jpg", L"library_header.jpg" };
    wchar_t cache[P_MAX], w[P_MAX], wid[32], one[64];
    w_from_u8(wid, countof(wid), id, -1);
    if (!join(cache, steam, L"appcache\\librarycache", NULL, NULL)) return NULL;
    for (int i = 0; i < countof(names); i++) {
        _snwprintf(one, countof(one), L"%ls_%ls", wid, names[i]);
        if (join(w, cache, one, NULL, NULL) && is_file(w)) return u8_dup_w(w);
        if (join(w, cache, wid, names[i], NULL) && is_file(w)) return u8_dup_w(w);
    }
    wchar_t dir[P_MAX];   /* a newer Steam has one more folder with a hash as its name */
    char *found = NULL;
    int best = countof(names);
    PlatDir *d = join(dir, cache, wid, NULL, NULL) ? list_dir(dir) : NULL;
    PlatDirEntry e;
    while (d && next_item(d, &e)) {
        if (!(e.attrs & PLAT_ATTR_DIRECTORY)) continue;
        for (int i = 0; i < best; i++)
            if (join(w, dir, e.name, names[i], NULL) && is_file(w)) { free(found); found = u8_dup_w(w); best = i; }
    }
    if (d) plat_dir_close(d);
    return found;
}

static void steam_app(Scan *s, const wchar_t *steam, const wchar_t *lib, const Libs *accounts, const SteamApp *a) {
    wchar_t w[P_MAX], wid[32], wdir[260];
    Game g = { .store = GAME_STEAM };
    w_from_u8(wid, countof(wid), a->id, -1);
    w_from_u8(wdir, countof(wdir), a->dir, -1);
    if (!join(w, lib, L"steamapps\\common", wdir, NULL)) return;
    g.dir = w_dup(w);
    if (!g.dir || !place(&g)) { games_free_one(&g); return; }
    g.id = dup8(a->id);
    g.name = dup8(a->name);
    g.size = a->size;
    g.size_known = a->size > 0;
    played_of(s, &g);
    g.app = (uint32_t)strtoul(a->id, NULL, 10);
    if (a->played > g.played) g.played = a->played;
    g.picture = steam_picture(steam, a->id);
    _snwprintf(w, countof(w), L"steam://rungameid/%ls", wid);
    g.play = w_dup(w);
    _snwprintf(w, countof(w), L"steam://uninstall/%ls", wid);
    g.remove = w_dup(w);
    int clouds = 0;
    for (int i = 0; i < accounts->n; i++)   /* the Steam Cloud folder: sure only with one account */
        if (join(w, accounts->v[i], wid, L"remote", NULL) && is_dir(w) && !clouds++) g.saves = w_dup(w);
    if (clouds > 1) { free(g.saves); g.saves = NULL; }

    GameBases b = user_bases(s->p);
#ifndef _WIN32
    /* A Windows game of Proton has its own user folders. A Linux game has no common place, so it gets no bases. */
    wchar_t pfx[P_MAX], docs[P_MAX], saved[P_MAX], roaming[P_MAX], local[P_MAX], low[P_MAX];
    b = (GameBases){ 0 };
    if (join(w, lib, L"steamapps/compatdata", wid, L"pfx/drive_c/users/steamuser") && is_dir(w)) {
        wcscpy(pfx, w);
        if (join(docs, pfx, L"Documents", NULL, NULL)) b.documents = docs;
        if (join(saved, pfx, L"Saved Games", NULL, NULL)) b.saved = saved;
        if (join(roaming, pfx, L"AppData/Roaming", NULL, NULL)) b.roaming = roaming;
        if (join(local, pfx, L"AppData/Local", NULL, NULL)) b.local = local;
        if (join(low, pfx, L"AppData/LocalLow", NULL, NULL)) b.locallow = low;
    }
#endif
    b.game = g.dir;
    if (!g.offline && !games_mods_dir(a->name, &b, is_dir, w, countof(w)) &&
        join(w, lib, L"steamapps\\workshop\\content", wid, NULL) && is_dir(w)) g.mods = w_dup(w);
    add(s, &g, &b);
}

static void steam_library(Scan *s, const wchar_t *steam, const wchar_t *lib, const Libs *accounts) {
    wchar_t dir[P_MAX], w[P_MAX];
    PlatDir *d = join(dir, lib, L"steamapps", NULL, NULL) ? list_dir(dir) : NULL;
    PlatDirEntry e;
    while (d && !stopped(s) && next_item(d, &e)) {
        if ((e.attrs & PLAT_ATTR_DIRECTORY) || !starts(e.name, L"appmanifest_") || !ends(e.name, L".acf") || !join(w, dir, e.name, NULL, NULL)) continue;
        size_t n = 0;
        SteamApp a;
        char *t = read_file(w, &n);
        if (t && steam_manifest(t, n, &a)) steam_app(s, steam, lib, accounts, &a);
        free(t);
    }
    if (d) plat_dir_close(d);
}

/* remote: the libraries on network drives, else the others. */
static void scan_steam(Scan *s, bool remote) {
    for (int i = 0; i < GAMES_PLACES && s->p->steam[i] && !stopped(s); i++) {
        const wchar_t *steam = s->p->steam[i];
        wchar_t w[P_MAX];
        Libs libs = { 0 }, accounts = { 0 };
        if (!is_dir(steam)) continue;
        lib_add(steam, &libs);
        size_t n = 0;
        char *t = join(w, steam, L"steamapps\\libraryfolders.vdf", NULL, NULL) ? read_file(w, &n) : NULL;
        if (!t || !steam_libraries(t, n, lib_add_u8, &libs)) {   /* a second copy of the same list */
            free(t);
            t = join(w, steam, L"config\\libraryfolders.vdf", NULL, NULL) ? read_file(w, &n) : NULL;
            if (t) steam_libraries(t, n, lib_add_u8, &libs);
        }
        free(t);
        bool any = false;
        for (int k = 0; k < libs.n; k++) any |= is_remote(libs.v[k]) == remote;
        if (any) {
            s->n_played = 0;
            steam_accounts(s, steam, &accounts);
            for (int k = 0; k < libs.n && !stopped(s); k++)
                if (is_remote(libs.v[k]) == remote) steam_library(s, steam, libs.v[k], &accounts);
        }
        for (int k = 0; k < libs.n; k++) free(libs.v[k]);
        for (int k = 0; k < accounts.n; k++) free(accounts.v[k]);
    }
}

/* ---- Epic Games ------------------------------------------------------------------------------------------------- */

static void scan_epic(Scan *s) {
    PlatDir *d = s->p->epic ? list_dir(s->p->epic) : NULL;
    PlatDirEntry e;
    GameBases b = user_bases(s->p);
    EpicApp *a = malloc(sizeof *a);
    while (d && a && !stopped(s) && next_item(d, &e)) {
        wchar_t w[P_MAX], raw[P_MAX];
        size_t n = 0;
        if ((e.attrs & PLAT_ATTR_DIRECTORY) || !ends(e.name, L".item") || !join(w, s->p->epic, e.name, NULL, NULL)) continue;
        char *t = read_file(w, &n);
        bool ok = t && epic_manifest(t, n, a);
        free(t);
        if (!ok || w_from_u8(raw, countof(raw), a->dir, -1) <= 0 || !path_normalize(w, countof(w), raw)) continue;
        Game g = { .store = GAME_EPIC, .dir = w_dup(w) };
        if (!g.dir || !place(&g)) { games_free_one(&g); continue; }
        g.id = dup8(a->id);
        g.name = dup8(a->name);
        g.size = a->size;
        g.size_known = a->size > 0;
        if (a->link[0]) g.play = w_dup_u8(a->link);
        g.remove = w_dup(L"com.epicgames.launcher://store/library");   /* the launcher has no address for one uninstall */
        if (a->exe[0] && !g.offline) {
            w_from_u8(raw, countof(raw), a->exe, -1);
            if (join(w, g.dir, raw, NULL, NULL) && is_file(w)) g.exe = w_dup(w);
        }
        add(s, &g, &b);
    }
    free(a);
    if (d) plat_dir_close(d);
}

/* ---- GOG -------------------------------------------------------------------------------------------------------- */

/* The times of the last play in the database of GOG Galaxy. immutable: SQLite takes no lock and writes no file next to it. */
static void galaxy_times(Scan *s) {
    wchar_t w[P_MAX];
    if (!s->p->gog_galaxy || !join(w, s->p->gog_galaxy, L"storage\\galaxy-2.0.db", NULL, NULL) || !is_file(w)) return;
    char path[P_MAX * 3], uri[P_MAX * 9 + 32];
    u8_from_w(path, sizeof path, w, -1);
    int n = snprintf(uri, sizeof uri, path[0] == '/' ? "file://" : "file:///");
    for (const char *c = path; *c && n + 4 < (int)sizeof uri; c++) {
        bool code = *c == '%' || *c == '?' || *c == '#';
        n += snprintf(uri + n, sizeof uri - (size_t)n, code ? "%%%02X" : "%c", *c == '\\' ? '/' : *c);
    }
    if (n + 16 > (int)sizeof uri) return;
    strcat(uri, "?immutable=1");
    sqlite3 *db = NULL;
    sqlite3_stmt *q = NULL;
    if (sqlite3_open_v2(uri, &db, SQLITE_OPEN_READONLY | SQLITE_OPEN_URI, NULL) == SQLITE_OK &&
        sqlite3_prepare_v2(db, "SELECT gameReleaseKey, lastPlayedDate FROM LastPlayedDates", -1, &q, NULL) == SQLITE_OK)
        while (!stopped(s) && sqlite3_step(q) == SQLITE_ROW) {
            const char *key = (const char *)sqlite3_column_text(q, 0), *date = (const char *)sqlite3_column_text(q, 1);
            PlatDate t = { 0 };
            uint64_t when;
            if (key && date && !strncmp(key, "gog_", 4) &&
                sscanf(date, "%d-%d-%d%*c%d:%d:%d", &t.year, &t.month, &t.day, &t.hour, &t.minute, &t.second) >= 3 &&
                t.year > 2000 && plat_time_from_utc(&t, &when)) played_add(key + 4, when, 0, s);
        }
    sqlite3_finalize(q);
    q = NULL;
    if (db && sqlite3_prepare_v2(db, "SELECT releaseKey, minutesInGame FROM GameTimes", -1, &q, NULL) == SQLITE_OK)
        while (!stopped(s) && sqlite3_step(q) == SQLITE_ROW) {
            const char *key = (const char *)sqlite3_column_text(q, 0);
            int minutes = sqlite3_column_int(q, 1);
            if (key && !strncmp(key, "gog_", 4) && minutes > 0) played_add(key + 4, 0, (uint32_t)minutes, s);
        }
    sqlite3_finalize(q);
    sqlite3_close(db);
}

/* webcache\<account>\gog\<id>\<hash>_glx_vertical_cover.webp */
static char *galaxy_picture(const Scan *s, const wchar_t *id) {
    wchar_t cache[P_MAX], dir[P_MAX], w[P_MAX];
    char *found = NULL;
    PlatDir *d = s->p->gog_galaxy && join(cache, s->p->gog_galaxy, L"webcache", NULL, NULL) ? list_dir(cache) : NULL;
    PlatDirEntry e, f;
    while (d && !found && next_item(d, &e)) {
        if (!(e.attrs & PLAT_ATTR_DIRECTORY) || !join(dir, cache, e.name, L"gog", id)) continue;
        PlatDir *k = list_dir(dir);
        while (k && !found && next_item(k, &f))
            if (wcsstr(f.name, L"_vertical_cover") && join(w, dir, f.name, NULL, NULL)) found = u8_dup_w(w);
        if (k) plat_dir_close(k);
    }
    if (d) plat_dir_close(d);
    return found;
}

/* The program of a command line, when it is a file. Its arguments do not go on: the uninstaller must ask the user. */
static wchar_t *program_of(const wchar_t *cmd) {
    wchar_t w[P_MAX];
    bool quoted = cmd[0] == L'"';
    wcsncpy(w, cmd + (quoted ? 1 : 0), countof(w) - 1);
    w[countof(w) - 1] = 0;
    if (quoted) { wchar_t *q = wcschr(w, L'"'); if (q) *q = 0; }
    else for (wchar_t *q = w; *q; q++) if (!_wcsnicmp(q, L".exe ", 5)) { q[4] = 0; break; }
    return ends(w, L".exe") && is_file(w) ? w_dup(w) : NULL;
}

/* One folder of a GOG game. id "": the .info file gives it. name, exe and uninstall come from the registry and can be "". */
static bool gog_game(Scan *s, const wchar_t *folder, const char *id, const wchar_t *name, const wchar_t *exe, const wchar_t *uninstall) {
    wchar_t w[P_MAX], wid[40];
    Game g = { .store = GAME_GOG };
    GogApp a = { 0 };
    if (!path_normalize(w, countof(w), folder)) return false;
    g.dir = w_dup(w);
    if (!g.dir || !place(&g)) { games_free_one(&g); return false; }
    bool have = false, addon = false;
    PlatDir *d = g.offline ? NULL : list_dir(g.dir);
    PlatDirEntry e;
    while (d && !have && next_item(d, &e)) {
        if (!starts(e.name, L"goggame-") || !ends(e.name, L".info") || !join(w, g.dir, e.name, NULL, NULL)) continue;
        size_t n = 0;
        GogApp one = { 0 };
        char *t = read_file(w, &n);
        char leaf[64], want[64];
        u8_from_w(leaf, sizeof leaf, e.name, -1);
        snprintf(want, sizeof want, "goggame-%s.info", id);
        bool ok = t && gog_info(t, n, &one);
        if (ok && (!id[0] || !strcmp(one.id, id))) { a = one; have = true; }
        else if (t && one.addon && !_stricmp(leaf, want)) addon = true;
        free(t);
    }
    if (d) plat_dir_close(d);
    if (addon || (!have && (!id[0] || !name[0]))) { games_free_one(&g); return false; }
    g.id = dup8(have ? a.id : id);
    g.name = have ? dup8(a.name) : u8_dup_w(name);
    played_of(s, &g);
    w_from_u8(wid, countof(wid), g.id ? g.id : "", -1);
    g.picture = galaxy_picture(s, wid);
    if (a.exe[0]) {
        wchar_t rel[512];
        w_from_u8(rel, countof(rel), a.exe, -1);
        if (join(w, g.dir, rel, NULL, NULL) && is_file(w)) g.exe = w_dup(w);
    }
    if (!g.exe && exe[0] && is_file(exe)) g.exe = w_dup(exe);
    if (s->loose) {   /* a copied folder: Galaxy does not know it, so its program starts */
        if (!g.exe || games_find(s->list, GAME_GOG, g.id) >= 0) { games_free_one(&g); return false; }
        g.loose = true;
        g.play = w_dup(g.exe);
        if (join(w, g.dir, L"unins000.exe", NULL, NULL) && is_file(w)) g.remove = w_dup(w);
    } else if (s->p->gog_client && is_file(s->p->gog_client)) {
        g.play = w_dup(s->p->gog_client);
        _snwprintf(w, countof(w), L"/command=runGame /gameId=%ls /path=\"%ls\"", wid, g.dir);
        w[countof(w) - 1] = 0;
        g.play_args = w_dup(w);
    } else if (g.exe) g.play = w_dup(g.exe);   /* no Galaxy: a GOG game starts without a launcher */
    if (uninstall[0]) g.remove = program_of(uninstall);
    if (!s->loose && !g.remove && !g.offline && join(w, g.dir, L"unins000.exe", NULL, NULL) && is_file(w)) g.remove = w_dup(w);
    if (!s->loose && !g.remove) g.remove = w_dup(L"ms-settings:appsfeatures");
    GameBases b = user_bases(s->p);
    add(s, &g, &b);
    return true;
}

#define GOG_KEY L"SOFTWARE\\WOW6432Node\\GOG.com\\Games"
static bool gog_key(const wchar_t *sub, void *user) {
    Scan *s = user;
    wchar_t key[400], dir[P_MAX], name[260], exe[P_MAX], un[P_MAX], dep[64];
    if (wcslen(sub) > 30 || wcsspn(sub, L"0123456789") != wcslen(sub)) return true;
    _snwprintf(key, countof(key), GOG_KEY L"\\%ls", sub);
    if (!plat_reg_string(PLAT_REG_MACHINE, key, L"path", false, dir, countof(dir)) || !dir[0]) return true;
    if (plat_reg_string(PLAT_REG_MACHINE, key, L"dependsOn", false, dep, countof(dep)) && dep[0]) return true;   /* an add-on */
    if (!plat_reg_string(PLAT_REG_MACHINE, key, L"gameName", false, name, countof(name))) name[0] = 0;
    if (!plat_reg_string(PLAT_REG_MACHINE, key, L"exe", false, exe, countof(exe))) exe[0] = 0;
    if (!plat_reg_string(PLAT_REG_MACHINE, key, L"uninstallCommand", false, un, countof(un))) un[0] = 0;
    char id[32];
    u8_from_w(id, sizeof id, sub, -1);
    gog_game(s, dir, id, name, exe, un);
    return !stopped(s);
}

static void scan_gog(Scan *s) {
    s->n_played = 0;
    galaxy_times(s);
    if (!s->p->gog_games) { plat_reg_subkeys(PLAT_REG_MACHINE, GOG_KEY, gog_key, s); return; }
    PlatDir *d = list_dir(s->p->gog_games);
    PlatDirEntry e;
    wchar_t w[P_MAX];
    while (d && !stopped(s) && next_item(d, &e))
        if ((e.attrs & PLAT_ATTR_DIRECTORY) && join(w, s->p->gog_games, e.name, NULL, NULL)) gog_game(s, w, "", L"", L"", L"");
    if (d) plat_dir_close(d);
}

/* ---- Xbox ------------------------------------------------------------------------------------------------------- */

static void scan_xbox(Scan *s) {
    GameBases b = user_bases(s->p);
    for (int i = 0; i < countof(s->p->xbox_drives) && s->p->xbox_drives[i] && !stopped(s); i++) {
        const wchar_t *root = s->p->xbox_drives[i];
        wchar_t w[P_MAX], games[P_MAX], wf[300];
        char folder[600];
        size_t n = 0;
        char *t = join(w, root, L".GamingRoot", NULL, NULL) ? read_file(w, &n) : NULL;
        bool ok = t && xbox_gaming_root(t, n, folder, sizeof folder);
        free(t);
        if (!ok) continue;
        w_from_u8(wf, countof(wf), folder, -1);
        PlatDir *d = join(games, root, wf, NULL, NULL) ? list_dir(games) : NULL;
        PlatDirEntry e;
        while (d && !stopped(s) && next_item(d, &e)) {
            XboxApp a;
            if (!(e.attrs & PLAT_ATTR_DIRECTORY) || !join(w, games, e.name, L"Content\\MicrosoftGame.config", NULL)) continue;
            t = read_file(w, &n);
            ok = t && xbox_config(t, n, &a);
            free(t);
            if (!ok || !join(w, games, e.name, NULL, NULL)) continue;
            Game g = { .store = GAME_XBOX, .dir = w_dup(w) };
            if (!g.dir || !place(&g)) { games_free_one(&g); continue; }
            g.id = dup8(a.package);
            g.name = a.name[0] ? dup8(a.name) : u8_dup_w(e.name);
            if (a.logo[0]) {
                w_from_u8(wf, countof(wf), a.logo, -1);
                if (join(w, g.dir, L"Content", wf, NULL) && is_file(w)) g.picture = u8_dup_w(w);
            }
            if (a.family[0] && a.app[0]) {
                char link[300];
                snprintf(link, sizeof link, "shell:AppsFolder\\%s!%s", a.family, a.app);
                g.play = w_dup_u8(link);
            }
            g.remove = w_dup(L"ms-settings:appsfeatures");
            add(s, &g, &b);
        }
        if (d) plat_dir_close(d);
    }
}

/* ---- a folder with a program --------------------------------------------------------------------------------------- */

#define SUBS_MAX 256
#define DEEP 4            /* how far below the folder of a game its program can be */

typedef struct Names { wchar_t *v[SUBS_MAX]; int n; } Names;
static void names_free(Names *l) { for (int i = 0; i < l->n; i++) free(l->v[i]); l->n = 0; }

typedef struct Look {     /* one folder, read once */
    Names subs;
    wchar_t *exe;         /* the best program here (a full path), or NULL */
    wchar_t *remove;      /* an uninstaller, or NULL */
    char    *picture;     /* a cover next to the program, or NULL */
    int      score;
    bool     gog, steam;  /* a goggame file; a Steam library */
} Look;
static void look_free(Look *l) { names_free(&l->subs); free(l->exe); free(l->remove); free(l->picture); }

/* title: the folder name of the game, for the score of a program. */
static void look_at(const wchar_t *dir, const char *title, Look *l) {
    static const wchar_t *const covers[] = { L"cover.jpg", L"cover.png", L"folder.jpg", L"poster.jpg", L"poster.png" };
    typedef struct Exe { wchar_t name[260]; uint64_t size; } Exe;
    memset(l, 0, sizeof *l);
    Exe *exes = NULL;
    int n = 0, cap = 0;
    wchar_t w[P_MAX];
    PlatDir *d = list_dir(dir);
    PlatDirEntry e;
    while (d && next_item(d, &e)) {
        if (wcslen(e.name) >= 256) continue;
        if (e.attrs & PLAT_ATTR_DIRECTORY) {
            if (!_wcsicmp(e.name, L"steamapps")) l->steam = true;
            if (l->subs.n < SUBS_MAX && (l->subs.v[l->subs.n] = w_dup(e.name)) != NULL) l->subs.n++;
            continue;
        }
        if (starts(e.name, L"goggame-") && ends(e.name, L".info")) l->gog = true;
        if (!l->remove && starts(e.name, L"unins") && ends(e.name, L".exe") && join(w, dir, e.name, NULL, NULL))
            l->remove = w_dup(w);
        for (int i = 0; i < countof(covers) && !l->picture; i++)
            if (!_wcsicmp(e.name, covers[i]) && join(w, dir, e.name, NULL, NULL)) l->picture = u8_dup_w(w);
        char u[800];
        u8_from_w(u, sizeof u, e.name, -1);
        if (games_program_score(u, e.size, title, false) < 0) continue;
        if (n == cap) {
            Exe *v = realloc(exes, (size_t)(cap = cap ? cap * 2 : 8) * sizeof *v);
            if (!v) break;
            exes = v;
        }
        wcscpy(exes[n].name, e.name);
        exes[n++].size = e.size;
    }
    if (d) plat_dir_close(d);
    int best = -1;
    for (int i = 0; i < n; i++) {
        wchar_t data[300];
        size_t stem = wcslen(exes[i].name);
        const wchar_t *dot = wcsrchr(exes[i].name, L'.');
        if (dot) stem = (size_t)(dot - exes[i].name);
        _snwprintf(data, countof(data), L"%.*ls_Data", (int)stem, exes[i].name);
        bool unity = false;
        for (int k = 0; k < l->subs.n; k++) if (!_wcsicmp(l->subs.v[k], data)) unity = true;
        char u[800];
        u8_from_w(u, sizeof u, exes[i].name, -1);
        int score = games_program_score(u, exes[i].size, title, unity);
        if (score > l->score || best < 0) { best = i; l->score = score; }
    }
    if (best >= 0 && join(w, dir, exes[best].name, NULL, NULL)) l->exe = w_dup(w);
    free(exes);
}

/* The best program below a folder whose root has none ("Binaries\\Win64\\Game.exe"). *left: the folders that it can still read. */
static void look_below(Scan *s, const wchar_t *dir, const char *title, const Names *subs, int depth, int *left, wchar_t **exe, int *score) {
    for (int i = 0; i < subs->n && *left > 0 && !stopped(s); i++) {
        char u[800];
        wchar_t w[P_MAX];
        u8_from_w(u, sizeof u, subs->v[i], -1);
        if (games_skip_folder(u) || !join(w, dir, subs->v[i], NULL, NULL)) continue;
        --*left;
        Look *l = malloc(sizeof *l);   /* large: not on the stack of a recursion */
        if (!l) return;
        look_at(w, title, l);
        int points = l->score - depth * 5;
        if (l->exe && (!*exe || points > *score)) { free(*exe); *exe = l->exe; l->exe = NULL; *score = points; }
        if (depth < DEEP) look_below(s, w, title, &l->subs, depth + 1, left, exe, score);
        look_free(l);
        free(l);
    }
}

static bool inside_dir(const wchar_t *in, const wchar_t *dir) {   /* also true for the same folder */
    size_t n = wcslen(dir);
    wchar_t w[P_MAX];
    if (n >= P_MAX || wcslen(in) < n) return false;
    wmemcpy(w, in, n);
    w[n] = 0;
    return !plat_path_cmp(w, dir) && (!in[n] || in[n] == PLAT_SEP || (n && dir[n - 1] == PLAT_SEP));
}

static void add_folder(Scan *s, const wchar_t *dir, const char *title, const char *u8, const wchar_t *exe, const Look *l) {
    Game g = { .store = GAME_FOLDER, .loose = true, .dir = w_dup(dir), .id = dup8(u8) };
    wchar_t w[P_MAX];
    char line[P_MAX * 3];
    if (choice_text(s, '=', u8, line, sizeof line) && w_from_u8(w, countof(w), line, -1) > 0 && is_file(w)) g.exe = w_dup(w);   /* the user chose it */
    if (!g.exe && exe[0]) g.exe = w_dup(exe);
    if (!g.dir || !g.exe || !place(&g)) { games_free_one(&g); return; }
    g.name = dup8(title);
    g.play = w_dup(g.exe);
    if (l->remove) g.remove = w_dup(l->remove);
    if (l->picture) g.picture = dup8(l->picture);
    GameBases b = user_bases(s->p);
    add(s, &g, &b);
}

/* A folder that can be one game, or a folder of games. self: the user chose it, so its own name does not matter. */
static void try_folder(Scan *s, const wchar_t *folder, int depth, bool self) {
    wchar_t dir[P_MAX], w[P_MAX];
    char u8[P_MAX * 3], leaf[800], title[800];
    if (stopped(s) || !path_normalize(dir, countof(dir), folder)) return;
    u8_from_w(u8, sizeof u8, dir, -1);
    u8_from_w(leaf, sizeof leaf, path_leaf(dir), -1);
    if (games_choice(s->p->choices, '-', u8) || (!self && games_skip_folder(leaf))) return;
    bool holds = false;   /* a game of a launcher is below it, so this is a folder of games */
    for (int i = 0; i < s->list->n; i++) {
        /* a game that the user added can be in a folder with others ("Downloads\\game.exe") */
        if (s->list->v[i].manual ? !plat_path_cmp(dir, s->list->v[i].dir) : inside_dir(dir, s->list->v[i].dir)) return;
        if (inside_dir(s->list->v[i].dir, dir)) holds = true;
    }
    games_title(leaf, title, sizeof title);
    Look *l = malloc(sizeof *l);
    if (!l) return;
    look_at(dir, leaf, l);
    if (l->steam) { look_free(l); free(l); return; }   /* a Steam library: its manifests tell what is installed */
    bool own = games_choice(s->p->choices, '=', u8) != NULL;
    if (!holds) {
        s->loose = true;
        bool gog = l->gog && !own && gog_game(s, dir, "", L"", L"", L"");
        s->loose = false;
        if (gog) { look_free(l); free(l); return; }
        if (l->exe || own) { add_folder(s, dir, title, u8, l->exe ? l->exe : L"", l); look_free(l); free(l); return; }
    }
    /* No program here. A subfolder with its own name and a program is a game ("RPG\\Stone Path", or a folder in a folder). */
    int games = 0;
    for (int i = 0; i < l->subs.n && depth < 2 && !stopped(s); i++) {
        u8_from_w(leaf, sizeof leaf, l->subs.v[i], -1);
        if (games_part_folder(leaf) || !join(w, dir, l->subs.v[i], NULL, NULL)) continue;
        bool try = holds || self;
        if (!try) {
            Look *k = malloc(sizeof *k);
            if (!k) break;
            look_at(w, leaf, k);
            try = k->exe || k->gog;
            look_free(k);
            free(k);
        }
        if (try) { int before = s->list->n; try_folder(s, w, depth + 1, false); games += s->list->n > before; }
    }
    if (!games && !holds) {
        wchar_t *exe = NULL;
        int score = 0, left = 200;
        u8_from_w(leaf, sizeof leaf, path_leaf(dir), -1);
        look_below(s, dir, leaf, &l->subs, 1, &left, &exe, &score);
        if (exe && !stopped(s)) add_folder(s, dir, title, u8, exe, l);
        free(exe);
    }
    look_free(l);
    free(l);
}

/* Each subfolder of parent is a game or a folder of games. */
static void scan_parent(Scan *s, const wchar_t *parent) {
    wchar_t w[P_MAX];
    PlatDir *d = parent && is_dir(parent) ? list_dir(parent) : NULL;
    PlatDirEntry e;
    while (d && !stopped(s) && next_item(d, &e)) {
        char u[800];
        u8_from_w(u, sizeof u, e.name, -1);
        if ((e.attrs & PLAT_ATTR_DIRECTORY) && !games_part_folder(u) && join(w, parent, e.name, NULL, NULL)) try_folder(s, w, 0, false);
    }
    if (d) plat_dir_close(d);
}

/* The programs that the user added as games. The folder of the game is above "bin", "x64" and so on. In a shared folder, only the
 * program is the game: the other files, and the uninstaller there, are of something else. */
static void scan_manual(Scan *s) {
    for (const char *c = s->p->choices; c && *c && !stopped(s); ) {
        size_t n = strcspn(c, "\n");
        if (*c == '!' && n < P_MAX * 3) {
            char line[P_MAX * 3], leaf[800];
            wchar_t exe[P_MAX], dir[P_MAX], up[P_MAX], w[P_MAX];
            snprintf(line, sizeof line, "%.*s", (int)n - 1, c + 1);
            char *name = strchr(line, '\t');
            if (name) *name++ = 0;
            if (w_from_u8(exe, countof(exe), line, -1) > 0 && path_parent(exe, dir, countof(dir))) {
                for (int i = 0; i < 4; i++) {
                    u8_from_w(leaf, sizeof leaf, path_leaf(dir), -1);
                    if (!games_part_folder(leaf) || shared(s, dir) || !path_parent(dir, up, countof(up)) || !path_leaf(up)[0] || shared(s, up)) break;
                    wcscpy(dir, up);
                }
                u8_from_w(leaf, sizeof leaf, path_leaf(dir), -1);
                Game g = { .store = GAME_FOLDER, .loose = true, .manual = true, .dir = w_dup(dir), .id = dup8(line), .exe = w_dup(exe), .play = w_dup(exe) };
                if (g.dir && g.exe && place(&g) && (g.offline || is_file(exe))) {
                    char title[800];
                    games_title(leaf, title, sizeof title);
                    g.name = dup8(name && name[0] ? name : title);
                    PlatStat st;
                    if (shared(s, dir)) {
                        path_for_api(w, countof(w), exe);
                        if (plat_stat(w, &st)) g.size = st.size, g.size_known = true;
                    } else if (join(w, dir, L"unins000.exe", NULL, NULL) && is_file(w)) g.remove = w_dup(w);
                    GameBases b = user_bases(s->p);
                    add(s, &g, &b);
                } else games_free_one(&g);
            }
        }
        c += n + (c[n] == '\n');
    }
}

/* The folders that the user added. remote: the ones on network drives, else the others. */
static void scan_added(Scan *s, bool remote) {
    for (const char *c = s->p->choices; c && *c && !stopped(s); ) {
        size_t n = strcspn(c, "\n");
        if (*c == '+' && n < P_MAX * 3) {
            char line[P_MAX * 3];
            wchar_t w[P_MAX];
            snprintf(line, sizeof line, "%.*s", (int)n - 1, c + 1);
            if (w_from_u8(w, countof(w), line, -1) > 0 && is_remote(w) == remote) try_folder(s, w, 0, true);
        }
        c += n + (c[n] == '\n');
    }
}

/* The usual folders for games, on each drive and in Program Files. */
static void scan_folders(Scan *s) {
    static const wchar_t *const on_drive[] = { L"Games", L"Game", L"GOG Games", L"My Games", L"PC Games", L"EA Games", L"Origin Games", L"Epic Games",
                                               L"Riot Games", L"Rockstar Games", L"Ubisoft Games" };
    static const wchar_t *const in_programs[] = { L"GOG Galaxy\\Games", L"EA Games", L"Origin Games", L"Epic Games", L"Rockstar Games",
                                                  L"Ubisoft\\Ubisoft Game Launcher\\games", L"Games" };
    wchar_t w[P_MAX];
    for (int i = 0; i < countof(s->p->xbox_drives) && s->p->xbox_drives[i]; i++)
        for (int k = 0; k < countof(on_drive) && !stopped(s); k++)
            if (join(w, s->p->xbox_drives[i], on_drive[k], NULL, NULL)) scan_parent(s, w);
    for (int i = 0; i < countof(s->p->programs) && s->p->programs[i]; i++)
        for (int k = 0; k < countof(in_programs) && !stopped(s); k++)
            if (join(w, s->p->programs[i], in_programs[k], NULL, NULL)) scan_parent(s, w);
    if (s->p->roaming && join(w, s->p->roaming, L"itch\\apps", NULL, NULL)) scan_parent(s, w);
}

GameList *games_scan(const GamesPlaces *p, volatile long *cancel, void (*part)(const GameList *, void *), void *user) {
    Scan s = { .p = p, .cancel = cancel, .list = calloc(1, sizeof(GameList)) };
    if (!s.list) return NULL;
    uint32_t quiet = plat_quiet_errors_begin();   /* a card reader without a card: no message of the system */
    for (int i = 0; i < 8 && !stopped(&s); i++) {
        switch (i) {
        case 0: scan_steam(&s, false); break;
        case 1: scan_epic(&s); break;
        case 2: scan_gog(&s); break;
        case 3: scan_xbox(&s); break;
        case 4: scan_manual(&s); scan_added(&s, false); break;   /* after the launchers: a folder of a known game is not added again */
        case 5: scan_folders(&s); break;
        case 6: scan_steam(&s, true); break;   /* last: a server that does not answer takes a long time */
        default: scan_added(&s, true); break;
        }
        if (part && i < 7 && s.list->n && !stopped(&s)) part(s.list, user);
    }
    plat_quiet_errors_end(quiet);
    free(s.played);
    return s.list;
}

/* ---- the places ------------------------------------------------------------------------------------------------- */

static void steam_place(GamesPlaces *p, const wchar_t *dir) {
    wchar_t w[P_MAX];
    if (!dir[0] || !path_normalize(w, countof(w), dir) || !is_dir(w)) return;
    path_disk_case(w, countof(w));   /* the registry has the path in small letters */
#ifndef _WIN32
    PlatFile *f = plat_file_open(w, PLAT_OPEN_ATTRS | PLAT_OPEN_DIR);   /* ~/.steam/steam is a link to one of the others */
    if (f) { wchar_t real[P_MAX]; if (plat_file_final_path(f, real, countof(real))) wcscpy(w, real); plat_file_close(f); }
#endif
    for (int i = 0; i < GAMES_PLACES; i++) {
        if (!p->steam[i]) { p->steam[i] = w_dup(w); return; }
        if (!plat_path_cmp(p->steam[i], w)) return;
    }
}

#ifdef _WIN32
static wchar_t *under_env(const wchar_t *env, const wchar_t *rest) {
    wchar_t base[P_MAX], w[P_MAX];
    if (plat_env_get(env, base, countof(base)) <= 0) return NULL;
    return join(w, base, rest, NULL, NULL) ? w_dup(w) : NULL;
}
#endif

void games_places_system(GamesPlaces *p) {
    memset(p, 0, sizeof *p);
    wchar_t w[P_MAX];
#ifdef _WIN32
    if (plat_reg_string(PLAT_REG_USER, L"Software\\Valve\\Steam", L"SteamPath", false, w, countof(w))) steam_place(p, w);
    if (plat_reg_string(PLAT_REG_MACHINE, L"SOFTWARE\\WOW6432Node\\Valve\\Steam", L"InstallPath", false, w, countof(w))) steam_place(p, w);
    p->epic = under_env(L"ProgramData", L"Epic\\EpicGamesLauncher\\Data\\Manifests");
    p->gog_galaxy = under_env(L"ProgramData", L"GOG.com\\Galaxy");
    wchar_t exe[P_MAX];
    if (plat_reg_string(PLAT_REG_MACHINE, L"SOFTWARE\\WOW6432Node\\GOG.com\\GalaxyClient\\paths", L"client", false, w, countof(w)) &&
        join(exe, w, L"GalaxyClient.exe", NULL, NULL)) p->gog_client = w_dup(exe);
    wchar_t *roots = calloc(countof(p->xbox_drives) * 260, sizeof *roots);
    int n = roots ? plat_drive_roots(roots, 260, countof(p->xbox_drives) - 1) : 0, k = 0;
    for (int i = 0; i < n; i++) {
        PlatDriveType t = plat_drive_type(roots + i * 260);
        if (t == PLAT_DRIVE_FIXED || t == PLAT_DRIVE_REMOVABLE) p->xbox_drives[k++] = w_dup(roots + i * 260);
    }
    free(roots);
    p->documents = plat_known_folder(PLAT_FOLDER_DOCUMENTS, PLAT_KNOWN_DONT_VERIFY);
    if (plat_reg_string(PLAT_REG_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\User Shell Folders",
                        L"{4C5C32FF-BB9D-43B0-B5B4-2D72E54EAAA4}", true, w, countof(w)) && w[0]) p->saved = w_dup(w);   /* a moved Saved Games */
    else p->saved = under_env(L"USERPROFILE", L"Saved Games");
    if (plat_env_get(L"APPDATA", w, countof(w)) > 0) p->roaming = w_dup(w);
    if (plat_env_get(L"LOCALAPPDATA", w, countof(w)) > 0) p->local = w_dup(w);
    p->locallow = under_env(L"USERPROFILE", L"AppData\\LocalLow");
    static const wchar_t *const programs[] = { L"ProgramFiles", L"ProgramFiles(x86)" };
    for (int i = 0, at = 0; i < countof(programs); i++) if (plat_env_get(programs[i], w, countof(w)) > 0) p->programs[at++] = w_dup(w);
#else
    static const wchar_t *const places[] = { L".steam/steam", L".local/share/Steam", L".var/app/com.valvesoftware.Steam/.local/share/Steam",
                                             L"snap/steam/common/.local/share/Steam" };
    wchar_t home[P_MAX] = L"";
    if (plat_env_get(L"HOME", home, countof(home)) > 0)
        for (int i = 0; i < countof(places); i++) if (join(w, home, places[i], NULL, NULL)) steam_place(p, w);
    if (home[0]) p->xbox_drives[0] = w_dup(home);   /* ~/Games and ~/GOG Games: the home folder has the place of a drive */
#endif
}

void games_places_folder(GamesPlaces *p, const wchar_t *root) {
    memset(p, 0, sizeof *p);
    wchar_t w[P_MAX];
#define AT(field, rel) if (join(w, root, rel, NULL, NULL)) p->field = w_dup(w)
    if (join(w, root, L"Steam", NULL, NULL)) steam_place(p, w);
    AT(epic, L"Epic");
    AT(gog_games, L"GOG");
    AT(gog_galaxy, L"Galaxy");
    AT(xbox_drives[0], L"Xbox");
    AT(documents, L"User\\Documents");
    AT(saved, L"User\\Saved Games");
    AT(roaming, L"User\\AppData\\Roaming");
    AT(local, L"User\\AppData\\Local");
    AT(locallow, L"User\\AppData\\LocalLow");
#undef AT
}

void games_places_free(GamesPlaces *p) {
    for (int i = 0; i < GAMES_PLACES; i++) free(p->steam[i]);
    for (int i = 0; i < countof(p->xbox_drives); i++) free(p->xbox_drives[i]);
    for (int i = 0; i < countof(p->programs); i++) free(p->programs[i]);
    free(p->choices);
    free(p->epic); free(p->gog_games); free(p->gog_galaxy); free(p->gog_client);
    free(p->documents); free(p->saved); free(p->roaming); free(p->local); free(p->locallow);
    memset(p, 0, sizeof *p);
}

/* ---- the worker -------------------------------------------------------------------------------------------------- */

static struct {
    PlatLock lock;
    PlatThread *th;
    PlatAtomic cancel, running;
    GameList *ready;           /* under the lock */
    bool whole;                /* one scan is complete: later scans give only the whole list */
    void (*wake)(void);
    wchar_t *root;
    char *choices;             /* for the next scan; the worker reads it only while it runs */
} W;

static void give(GameList *l) {
    if (!l) return;
    plat_lock(&W.lock);
    GameList *old = W.ready;
    W.ready = l;
    plat_unlock(&W.lock);
    games_free(old);
    if (W.wake && !plat_atomic_get(&W.cancel)) W.wake();
}

static void give_part(const GameList *l, void *user) { (void)user; give(games_copy(l)); }

static unsigned worker(void *arg) {
    (void)arg;
    plat_thread_priority(NULL, PLAT_PRIORITY_BELOW_NORMAL);
    GamesPlaces p;
    if (W.root) games_places_folder(&p, W.root);
    else games_places_system(&p);
    p.choices = W.choices ? dup8(W.choices) : NULL;
    GameList *l = games_scan(&p, &W.cancel, W.whole ? NULL : give_part, NULL);
    games_places_free(&p);
    if (plat_atomic_get(&W.cancel)) games_free(l);
    else { W.whole = true; give(l); }
    plat_atomic_set(&W.running, 0);
    if (W.wake && !plat_atomic_get(&W.cancel)) W.wake();   /* one more frame, which sees the end of the scan */
    return 0;
}

void games_start(const wchar_t *root, const char *choices, void (*wake)(void)) {
    if (plat_atomic_get(&W.running) || plat_atomic_get(&W.cancel)) return;
    if (W.th) { plat_thread_join(W.th, PLAT_FOREVER); plat_thread_free(W.th); W.th = NULL; }   /* it ended: `running` is 0 */
    if (!W.root && root) W.root = w_dup(root);
    free(W.choices);
    W.choices = choices ? dup8(choices) : NULL;
    W.wake = wake;
    plat_atomic_set(&W.running, 1);
    W.th = plat_thread_start(worker, NULL);
    if (!W.th) plat_atomic_set(&W.running, 0);
}

bool games_running(void) { return plat_atomic_get(&W.running) != 0; }

GameList *games_take(void) {
    plat_lock(&W.lock);
    GameList *l = W.ready;
    W.ready = NULL;
    plat_unlock(&W.lock);
    return l;
}

void games_quit(void) {
    plat_atomic_set(&W.cancel, 1);
    if (!W.th) return;
    if (!plat_thread_join(W.th, 2000)) return;   /* a drive does not answer: the thread ends with the process */
    plat_thread_free(W.th);
    W.th = NULL;
    games_free(games_take());
    free(W.root);
    free(W.choices);
    W.root = NULL;
    W.choices = NULL;
}
