/* pcapps.c: the installed apps, the startup apps and the disk files of WSL and Docker (../plat_pcapps.h).
 *
 * The apps come from the Uninstall keys, as in Settings. The time of the last start comes from the key UserAssist of Explorer, which Microsoft does not
 * document: a value that does not have the known form is ignored, and the page then says that the time is not known. The switch of a startup app is
 * the value that Task Manager writes (StartupApproved, also not documented). Conqueror writes it only for an entry of this user, and it never changes the
 * entry itself, so Task Manager can turn it on again. All keys go through HKEY_CURRENT_USER and HKEY_LOCAL_MACHINE: a test maps them to a private hive. */
#include "win.h"

#include <shellapi.h>
#include <shlobj.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../util.h"
#include "../plat_file.h"
#include "../plat_paths.h"
#include "../plat_pcapps.h"

#define CV L"Software\\Microsoft\\Windows\\CurrentVersion\\"
#define CV32 L"Software\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\"
#define APPROVED CV L"Explorer\\StartupApproved\\"

static bool grow(void **p, int *cap, int need, size_t size) {
    if (need <= *cap) return true;
    int c = *cap ? *cap * 2 : 32;
    void *g = realloc(*p, (size_t)c * size);
    if (!g) return false;
    *p = g;
    *cap = c;
    return true;
}

/* A string value with its variables expanded, as UTF-8. "" when there is none. */
static char *text_of(HKEY k, const wchar_t *value) {
    DWORD type = 0, n = 0;
    char *out = NULL;
    if (RegQueryValueExW(k, value, NULL, &type, NULL, &n) == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ) && n && n < 1 << 16) {
        wchar_t *w = calloc(1, n + 2 * sizeof(wchar_t)), *e = NULL;
        if (w && RegQueryValueExW(k, value, NULL, &type, (BYTE *)w, &n) == ERROR_SUCCESS) {
            DWORD need = type == REG_EXPAND_SZ ? ExpandEnvironmentStringsW(w, NULL, 0) : 0;
            if (need && (e = malloc(need * sizeof *e)) != NULL && !ExpandEnvironmentStringsW(w, e, need)) { free(e); e = NULL; }
            out = u8_dup_w(e ? e : w);
        }
        free(e);
        free(w);
    }
    return out ? out : _strdup("");
}

static DWORD number_of(HKEY k, const wchar_t *value) {
    DWORD v = 0, n = sizeof v, type = 0;
    return RegQueryValueExW(k, value, NULL, &type, (BYTE *)&v, &n) == ERROR_SUCCESS && type == REG_DWORD ? v : 0;
}

/* ---- installed apps ---- */

static const struct { const char *word; HKEY root; const wchar_t *key; } places[] = {
    { "user", HKEY_CURRENT_USER, CV L"Uninstall" }, { "pc", HKEY_LOCAL_MACHINE, CV L"Uninstall" }, { "pc32", HKEY_LOCAL_MACHINE, CV32 L"Uninstall" },
};
#define PLACES 3

static int64_t date_of(const char *s) {   /* "20261121" */
    int y, m, d;
    if (strlen(s) != 8 || sscanf_s(s, "%4d%2d%2d", &y, &m, &d) != 3) return 0;
    SYSTEMTIME st = { .wYear = (WORD)y, .wMonth = (WORD)m, .wDay = (WORD)d };
    FILETIME ft;
    return SystemTimeToFileTime(&st, &ft) ? (int64_t)(win_ft(ft) / 10000000ull) - 11644473600ll : 0;
}

/* "C:\App\app.exe,0" or a quoted path: the path of the program. An icon file is not a program. */
static void program_only(char *s) {
    size_t n = strlen(s);
    if (n && s[0] == '"') { memmove(s, s + 1, n); s[strcspn(s, "\"")] = 0; }
    char *comma = strrchr(s, ',');
    if (comma && strspn(comma + 1, "-0123456789 ") == strlen(comma + 1)) *comma = 0;
    n = strlen(s);
    if (n < 5 || _stricmp(s + n - 4, ".exe")) s[0] = 0;
}

static bool read_app(HKEY parent, int place, const wchar_t *key, PcApp *a) {
    HKEY k;
    memset(a, 0, sizeof *a);
    if (RegOpenKeyExW(parent, key, 0, KEY_READ, &k) != ERROR_SUCCESS) return false;
    char *up = text_of(k, L"ParentKeyName"), *release = text_of(k, L"ReleaseType"), *date = text_of(k, L"InstallDate"), *u = u8_dup_w(key);
    a->name = text_of(k, L"DisplayName");
    a->uninstall = text_of(k, L"UninstallString");
    a->version = text_of(k, L"DisplayVersion");
    a->publisher = text_of(k, L"Publisher");
    a->folder = text_of(k, L"InstallLocation");
    a->program = text_of(k, L"DisplayIcon");
    a->msi = number_of(k, L"WindowsInstaller") == 1;
    a->system = place != 0;
    a->size = (uint64_t)number_of(k, L"EstimatedSize") << 10;
    a->installed = date ? date_of(date) : 0;
    size_t cap = u ? strlen(u) + 8 : 0;
    if (u && (a->id = malloc(cap)) != NULL) snprintf(a->id, cap, "%s:%s", places[place].word, u);
    bool ok = a->id && a->name && a->uninstall && a->version && a->publisher && a->folder && a->program && up && release && date;
    if (ok) {
        size_t n = strlen(a->folder);
        if (n > 1 && a->folder[0] == '"' && a->folder[n - 1] == '"') { memmove(a->folder, a->folder + 1, n); a->folder[n - 2] = 0; }
        program_only(a->program);
        ok = a->name[0] && (a->uninstall[0] || a->msi) && !up[0] && !release[0] && number_of(k, L"SystemComponent") != 1 && number_of(k, L"NoRemove") != 1;
    }
    free(up); free(release); free(date); free(u);
    RegCloseKey(k);
    return ok;
}

static void app_clear(PcApp *a) {
    free(a->id); free(a->name); free(a->version); free(a->publisher); free(a->folder); free(a->uninstall); free(a->program);
    memset(a, 0, sizeof *a);
}

/* "{GUID}\x" with the path of the known folder. */
static bool known_folder(wchar_t *path, size_t cap) {
    GUID g;
    wchar_t head[40], *base = NULL, full[1024];
    if (path[0] != L'{') return true;
    if (wcslen(path) < 39 || path[37] != L'}') return false;
    wmemcpy(head, path, 38);
    head[38] = 0;
    bool ok = SUCCEEDED(IIDFromString(head, &g)) && SUCCEEDED(SHGetKnownFolderPath(&g, KF_FLAG_DONT_VERIFY, NULL, &base)) &&
              wcslen(base) + wcslen(path + 38) < 1024 && swprintf_s(full, 1024, L"%ls%ls", base, path + 38) > 0 && wcslen(full) < cap;
    if (ok) wcscpy_s(path, cap, full);
    CoTaskMemFree(base);
    return ok;
}

typedef void (*UsedFn)(void *user, char *path, bool link, int64_t when);

/* Each start in UserAssist. path can change; a shortcut has no ".lnk". */
static void each_used(UsedFn fn, void *user) {
    static const wchar_t *const lists[] = { L"{CEBFF5CD-ACE2-4F4F-9178-9926F41749EA}", L"{F4E57C4B-2036-45F0-A9AB-443BCFE33D9F}" };
    for (int l = 0; l < 2; l++) {
        wchar_t key[200], name[1024], path[1200];
        BYTE data[256];
        HKEY k;
        swprintf_s(key, 200, CV L"Explorer\\UserAssist\\%ls\\Count", lists[l]);
        if (RegOpenKeyExW(HKEY_CURRENT_USER, key, 0, KEY_READ, &k) != ERROR_SUCCESS) continue;
        for (DWORD i = 0;; i++) {
            DWORD nl = 1024, dl = sizeof data, type = 0;
            LSTATUS r = RegEnumValueW(k, i, name, &nl, NULL, &type, data, &dl);
            int64_t when = 0;
            if (r == ERROR_MORE_DATA) continue;
            if (r != ERROR_SUCCESS) break;
            if (type != REG_BINARY || !pc_used_parse(name, data, dl, path, 1200, &when) || !known_folder(path, 1200)) continue;
            char *u = u8_dup_w(path);
            if (!u) continue;
            char *leaf = strrchr(u, '\\');
            size_t ln = leaf ? strlen(++leaf) : 0;
            bool link = l == 1 && ln > 4 && !_stricmp(leaf + ln - 4, ".lnk");
            if (link) leaf[ln - 4] = 0;    /* a shortcut has the name of its app */
            fn(user, u, link, when);
            free(u);
        }
        RegCloseKey(k);
    }
}

typedef struct UsedApps { PcApp *a; int n; } UsedApps;

static void used_app(void *user, char *path, bool link, int64_t when) {
    UsedApps *t = user;
    const char *leaf = strrchr(path, '\\');
    for (int j = 0; j < t->n; j++)
        if (when > t->a[j].last_used && (link ? !_stricmp(leaf + 1, t->a[j].name) : pc_app_owns(&t->a[j], path))) t->a[j].last_used = when;
}

static void read_used(PcApp *a, int n) { each_used(used_app, &(UsedApps){ a, n }); }

typedef struct UsedNames { void (*each)(void *user, const char *name, int64_t when); void *user; } UsedNames;

static void used_name(void *user, char *path, bool link, int64_t when) {
    UsedNames *t = user;
    const char *leaf = strrchr(path, '\\');
    (void)link;
    t->each(t->user, leaf ? leaf + 1 : path, when);
}

void plat_pc_app_uses(void (*each)(void *user, const char *name, int64_t when), void *user) { each_used(used_name, &(UsedNames){ each, user }); }

PcApp *plat_pc_apps(int *n_out) {
    PcApp *v = NULL;
    int n = 0, cap = 0;
    for (int p = 0; p < PLACES; p++) {
        HKEY k;
        if (RegOpenKeyExW(places[p].root, places[p].key, 0, KEY_READ, &k) != ERROR_SUCCESS) continue;
        for (DWORD i = 0;; i++) {
            wchar_t name[256];
            DWORD nl = 256;
            if (RegEnumKeyExW(k, i, name, &nl, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
            PcApp a;
            bool ok = read_app(k, p, name, &a) && grow((void **)&v, &cap, n + 1, sizeof *v);
            for (int j = 0; ok && j < n; j++)      /* one app with an entry in two places */
                ok = _stricmp(v[j].name, a.name) || strcmp(v[j].version, a.version) || _stricmp(v[j].uninstall, a.uninstall);
            if (ok) v[n++] = a;
            else app_clear(&a);
        }
        RegCloseKey(k);
    }
    read_used(v, n);
    *n_out = n;
    return v;
}

bool plat_pc_name_there(const char *name) {
    bool found = false;
    for (int p = 0; name && !found && p < PLACES; p++) {
        HKEY k;
        LSTATUS r = RegOpenKeyExW(places[p].root, places[p].key, 0, KEY_READ, &k);
        if (r == ERROR_FILE_NOT_FOUND) continue;
        if (r != ERROR_SUCCESS) return true;   /* nobody can tell */
        for (DWORD i = 0; !found; i++) {
            wchar_t key[256], w[512];
            DWORD nl = 256, size = sizeof w;
            if (RegEnumKeyExW(k, i, key, &nl, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
            if (RegGetValueW(k, key, L"DisplayName", RRF_RT_REG_SZ, NULL, w, &size) != ERROR_SUCCESS) continue;
            char *u = u8_dup_w(w);
            found = u && !_stricmp(u, name);
            free(u);
        }
        RegCloseKey(k);
    }
    return found;
}

bool plat_pc_app_there(const char *id) {
    for (int p = 0; id && p < PLACES; p++) {
        size_t wl = strlen(places[p].word);
        if (strncmp(id, places[p].word, wl) || id[wl] != ':' || !id[wl + 1]) continue;
        wchar_t *key = w_dup_u8(id + wl + 1);
        HKEY k, s;
        LSTATUS r = ERROR_NOT_ENOUGH_MEMORY;
        if (key && (r = RegOpenKeyExW(places[p].root, places[p].key, 0, KEY_READ, &k)) == ERROR_SUCCESS) {
            r = RegOpenKeyExW(k, key, 0, KEY_READ, &s);
            if (r == ERROR_SUCCESS) RegCloseKey(s);
            RegCloseKey(k);
        }
        free(key);
        return r != ERROR_FILE_NOT_FOUND && r != ERROR_KEY_DELETED;   /* an error is no proof that the app is gone */
    }
    return true;
}

static uint64_t bytes_below(const wchar_t *dir, PlatAtomic *stop, int depth) {
    uint64_t sum = 0;
    PlatDirEntry e;
    PlatDir *d = plat_dir_open(dir, PLAT_DIR_LARGE_FETCH);
    while (d && !plat_atomic_get(stop) && plat_dir_next(d, &e)) {
        if (!wcscmp(e.name, L".") || !wcscmp(e.name, L"..") || (e.attrs & PLAT_ATTR_REPARSE_POINT)) continue;
        if (!(e.attrs & PLAT_ATTR_DIRECTORY)) { sum += e.size; continue; }
        size_t cap = wcslen(dir) + wcslen(e.name) + 2;
        wchar_t *sub = depth < 64 ? malloc(cap * sizeof *sub) : NULL;
        if (sub) { swprintf_s(sub, cap, L"%ls\\%ls", dir, e.name); sum += bytes_below(sub, stop, depth + 1); free(sub); }
    }
    if (d) plat_dir_close(d);
    return sum;
}

uint64_t plat_pc_folder_bytes(const char *folder, PlatAtomic *stop) {
    wchar_t win[MAX_PATH] = L"";
    GetSystemWindowsDirectoryW(win, MAX_PATH);
    char *w8 = u8_dup_w(win);
    wchar_t *w = pc_folder_ok(folder, w8) ? w_dup_u8(folder) : NULL;
    uint64_t sum = w ? bytes_below(w, stop, 0) : 0;
    free(w);
    free(w8);
    return plat_atomic_get(stop) ? 0 : sum;
}

uint64_t plat_pc_update_bytes(PlatAtomic *stop) {
    wchar_t w[MAX_PATH + 40];
    UINT n = GetSystemWindowsDirectoryW(w, MAX_PATH);
    if (!n || n >= MAX_PATH) return 0;
    wcscat_s(w, MAX_PATH + 40, L"\\SoftwareDistribution\\Download");
    uint64_t sum = bytes_below(w, stop, 0);
    return plat_atomic_get(stop) ? 0 : sum;
}

static bool is_file(const char *path, void *user) {
    (void)user;
    wchar_t *w = w_dup_u8(path), full[MAX_PATH * 4];
    DWORD a = INVALID_FILE_ATTRIBUTES;
    if (w && w[0] && w[1] == L':') a = GetFileAttributesW(w);
    else if (w && wcslen(w) < MAX_PATH && !wcspbrk(w, L"\\/:") && GetSystemDirectoryW(full, MAX_PATH)) {   /* "rundll32.exe": only from the system folder, never from the search path */
        wcscat_s(full, MAX_PATH * 4, L"\\");
        if (!wcscat_s(full, MAX_PATH * 4, w)) a = GetFileAttributesW(full);   /* w is short: a longer one would end the program here */
    }
    free(w);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

PlatProc *plat_pc_uninstall(const PcApp *a, void *owner, uint32_t *err) {
    char exe[2048], args[4096];
    wchar_t wexe[2400] = L"", wargs[4096], dir[2048];
    const char *key = strchr(a->id, ':');
    *err = ERROR_FILE_NOT_FOUND;
    if (!pc_uninstall_split(a->uninstall, a->msi, key ? key + 1 : NULL, is_file, NULL, exe, sizeof exe, args, sizeof args)) return NULL;
    if (!strpbrk(exe, "\\:")) {
        UINT n = GetSystemDirectoryW(wexe, MAX_PATH);
        if (!n) return NULL;
        wexe[n] = L'\\';
        w_from_u8(wexe + n + 1, 2000, exe, -1);
    } else {
        w_from_u8(wexe, 2400, exe, -1);
    }
    w_from_u8(wargs, 4096, args, -1);
    wcsncpy_s(dir, 2048, wexe, _TRUNCATE);
    wchar_t *slash = wcsrchr(dir, L'\\');
    if (slash) *slash = 0;
    HRESULT com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    SHELLEXECUTEINFOW si = { sizeof si };
    si.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    si.hwnd = (HWND)owner;
    si.lpFile = wexe;
    si.lpParameters = wargs[0] ? wargs : NULL;
    si.lpDirectory = slash ? dir : NULL;
    si.nShow = SW_SHOWNORMAL;
    PlatProc *p = NULL;
    *err = 0;
    if (!ShellExecuteExW(&si)) *err = GetLastError();
    else if (!si.hProcess || !(p = calloc(1, sizeof *p))) { *err = ERROR_GEN_FAILURE; if (si.hProcess) CloseHandle(si.hProcess); }
    else { p->h = si.hProcess; p->pid = GetProcessId(si.hProcess); }
    if (SUCCEEDED(com)) CoUninitialize();
    return p;
}

/* ---- startup apps ---- */

static const struct { HKEY root; const wchar_t *key, *approved; } starts[] = {
    [PC_START_USER] = { HKEY_CURRENT_USER, CV L"Run", APPROVED L"Run" },
    [PC_START_PC] = { HKEY_LOCAL_MACHINE, CV L"Run", APPROVED L"Run" },
    [PC_START_PC32] = { HKEY_LOCAL_MACHINE, CV32 L"Run", APPROVED L"Run32" },
    [PC_START_FOLDER] = { HKEY_CURRENT_USER, NULL, APPROVED L"StartupFolder" },
    [PC_START_FOLDER_ALL] = { HKEY_LOCAL_MACHINE, NULL, APPROVED L"StartupFolder" },
};

static bool approved(PcStartKind kind, const wchar_t *name) {
    BYTE b[64];
    DWORD n = sizeof b, type = 0;
    HKEY k;
    bool on = true;
    if (RegOpenKeyExW(starts[kind].root, starts[kind].approved, 0, KEY_READ, &k) != ERROR_SUCCESS) return true;
    if (RegQueryValueExW(k, name, NULL, &type, b, &n) == ERROR_SUCCESS && type == REG_BINARY) on = pc_start_on(b, n);
    RegCloseKey(k);
    return on;
}

typedef struct Starts { PcStart *v; int n, cap; } Starts;

static void add_start(Starts *s, PcStartKind kind, const wchar_t *key, const wchar_t *command) {
    if (!key[0] || !grow((void **)&s->v, &s->cap, s->n + 1, sizeof *s->v)) return;
    PcStart *e = &s->v[s->n];
    memset(e, 0, sizeof *e);
    e->kind = kind;
    e->key = u8_dup_w(key);
    e->name = u8_dup_w(key);
    e->command = u8_dup_w(command);
    if (!e->key || !e->name || !e->command) { free(e->key); free(e->name); free(e->command); return; }
    size_t n = strlen(e->name);
    if (kind >= PC_START_FOLDER && n > 4 && !_stricmp(e->name + n - 4, ".lnk")) e->name[n - 4] = 0;
    e->on = approved(kind, key);
    e->mine = kind == PC_START_USER || kind == PC_START_FOLDER;
    s->n++;
}

static bool start_folder(PcStartKind kind, wchar_t *out) {
    wchar_t *p = NULL;
    bool ok = SUCCEEDED(SHGetKnownFolderPath(kind == PC_START_FOLDER ? &FOLDERID_Startup : &FOLDERID_CommonStartup, KF_FLAG_DONT_VERIFY, NULL, &p)) &&
              wcslen(p) < MAX_PATH;
    if (ok) wcscpy_s(out, MAX_PATH, p);
    CoTaskMemFree(p);
    return ok;
}

PcStart *plat_pc_starts(int *n) {
    Starts s = { 0 };
    for (int kind = PC_START_USER; kind <= PC_START_PC32; kind++) {
        HKEY k;
        if (RegOpenKeyExW(starts[kind].root, starts[kind].key, 0, KEY_READ, &k) != ERROR_SUCCESS) continue;
        for (DWORD i = 0;; i++) {
            wchar_t name[1024], data[4096];
            DWORD nl = 1024, dl = sizeof data - sizeof(wchar_t), type = 0;
            LSTATUS r = RegEnumValueW(k, i, name, &nl, NULL, &type, (BYTE *)data, &dl);
            if (r == ERROR_MORE_DATA) continue;
            if (r != ERROR_SUCCESS) break;
            data[dl / sizeof(wchar_t)] = 0;
            if (type == REG_SZ || type == REG_EXPAND_SZ) add_start(&s, (PcStartKind)kind, name, data);
        }
        RegCloseKey(k);
    }
    for (int kind = PC_START_FOLDER; kind <= PC_START_FOLDER_ALL; kind++) {
        wchar_t dir[MAX_PATH], full[MAX_PATH * 2];
        PlatDirEntry e;
        PlatDir *d = start_folder((PcStartKind)kind, dir) ? plat_dir_open(dir, 0) : NULL;
        while (d && plat_dir_next(d, &e)) {
            if ((e.attrs & PLAT_ATTR_DIRECTORY) || !_wcsicmp(e.name, L"desktop.ini")) continue;
            if (swprintf_s(full, MAX_PATH * 2, L"%ls\\%ls", dir, e.name) > 0) add_start(&s, (PcStartKind)kind, e.name, full);
        }
        if (d) plat_dir_close(d);
    }
    *n = s.n;
    return s.v;
}

uint32_t plat_pc_start_set(const PcStart *s, bool on) {
    if (s->kind != PC_START_USER && s->kind != PC_START_FOLDER) return ERROR_ACCESS_DENIED;
    wchar_t *key = w_dup_u8(s->key);
    if (!key) return ERROR_NOT_ENOUGH_MEMORY;
    HKEY k;
    LSTATUS r = ERROR_SUCCESS;
    if (s->kind == PC_START_USER) {        /* never a switch for an entry that is gone */
        if ((r = RegOpenKeyExW(HKEY_CURRENT_USER, starts[s->kind].key, 0, KEY_READ, &k)) == ERROR_SUCCESS) {
            r = RegQueryValueExW(k, key, NULL, NULL, NULL, NULL);
            RegCloseKey(k);
        }
    } else {
        wchar_t dir[MAX_PATH], full[MAX_PATH * 2];
        if (!start_folder(s->kind, dir) || swprintf_s(full, MAX_PATH * 2, L"%ls\\%ls", dir, key) < 0 || GetFileAttributesW(full) == INVALID_FILE_ATTRIBUTES)
            r = ERROR_FILE_NOT_FOUND;
    }
    if (r == ERROR_SUCCESS && (r = RegCreateKeyExW(HKEY_CURRENT_USER, starts[s->kind].approved, 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL)) == ERROR_SUCCESS) {
        BYTE b[12];
        FILETIME now;
        GetSystemTimeAsFileTime(&now);
        pc_start_bytes(on, win_ft(now), b);
        r = RegSetValueExW(k, key, 0, REG_BINARY, b, sizeof b);
        RegCloseKey(k);
    }
    free(key);
    return (uint32_t)r;
}

/* ---- the disk files of WSL and Docker ---- */

typedef struct Disks { PcDisk *v; int n, cap; } Disks;

static void add_disk(Disks *s, bool docker, const char *name, const wchar_t *path) {
    DWORD hi = 0, lo = GetCompressedFileSizeW(path, &hi);
    if (lo == INVALID_FILE_SIZE && GetLastError() != NO_ERROR) return;
    char *p = u8_dup_w(!wcsncmp(path, L"\\\\?\\", 4) ? path + 4 : path);
    for (int i = 0; p && i < s->n; i++) if (!_stricmp(s->v[i].path, p)) { free(p); return; }
    if (!p || !grow((void **)&s->v, &s->cap, s->n + 1, sizeof *s->v)) { free(p); return; }
    char *n = _strdup(name);
    if (!n) { free(p); return; }
    s->v[s->n++] = (PcDisk){ .docker = docker, .name = n, .path = p, .bytes = (uint64_t)hi << 32 | lo };
}

PcDisk *plat_pc_disks(int *n) {
    Disks s = { 0 };
    HKEY k, d;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, CV L"Lxss", 0, KEY_READ, &k) == ERROR_SUCCESS) {
        for (DWORD i = 0;; i++) {
            wchar_t name[256], full[1200];
            DWORD nl = 256;
            if (RegEnumKeyExW(k, i, name, &nl, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
            if (RegOpenKeyExW(k, name, 0, KEY_READ, &d) != ERROR_SUCCESS) continue;
            char *distro = text_of(d, L"DistributionName"), *base = text_of(d, L"BasePath"), *file = text_of(d, L"VhdFileName");
            wchar_t *wb = base ? w_dup_u8(base) : NULL, *wf = file ? w_dup_u8(file) : NULL;
            if (distro && wb && wb[0] && wf && swprintf_s(full, 1200, L"%ls\\%ls", wb, wf[0] ? wf : L"ext4.vhdx") > 0)
                add_disk(&s, !_strnicmp(distro, "docker-desktop", 14), !_strnicmp(distro, "docker-desktop", 14) ? "Docker Desktop" : distro, full);
            free(distro); free(base); free(file); free(wb); free(wf);
            RegCloseKey(d);
        }
        RegCloseKey(k);
    }
    static const wchar_t *const docker[] = { L"disk\\docker_data.vhdx", L"data\\ext4.vhdx" };
    wchar_t local[MAX_PATH], full[MAX_PATH * 2];
    DWORD ln = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
    for (int i = 0; ln && ln < MAX_PATH && i < 2; i++)
        if (swprintf_s(full, MAX_PATH * 2, L"%ls\\Docker\\wsl\\%ls", local, docker[i]) > 0) add_disk(&s, true, "Docker Desktop", full);
    *n = s.n;
    return s.v;
}
