/* dialogs.c: the registration of ConquerorDialog.dll for the Open and Save dialogs of other apps (plat_dialogs.h). */
#include "win.h"
#include "../plat_dialogs.h"

#include <stdio.h>
#include <wchar.h>

#ifndef CONQUEROR_VERSION_W
#define CONQUEROR_VERSION_W L"0.0.0"
#endif

static const wchar_t *const classes[2] = {
    L"{DC1C5A9C-E88A-4dde-A5A1-60F82A20AEF7}",   /* FileOpenDialog */
    L"{C0B4E2F3-BA21-4773-8DBA-335EC946EB8B}",   /* FileSaveDialog */
};
#define SPOTS 4   /* two classes, each for 64-bit and 32-bit apps */

static wchar_t test_root[200];

void plat_dialogs_test_root(const PlatChar *root) {
    if (root) wcsncpy_s(test_root, 200, root, _TRUNCATE);
    else test_root[0] = 0;
}

/* The class key of a spot, or its InprocServer32 key. */
static void spot_key(wchar_t *out, int cap, int i, bool server) {
    swprintf(out, (size_t)cap, L"%ls\\%lsCLSID\\%ls%ls", test_root[0] ? test_root : L"Software\\Classes", i & 2 ? L"WOW6432Node\\" : L"",
             classes[i & 1], server ? L"\\InprocServer32" : L"");
}
static void own_key(wchar_t *out, int cap, const wchar_t *sub) {
    swprintf(out, (size_t)cap, L"%ls\\%ls", test_root[0] ? test_root : L"Software\\Conqueror\\Dialogs", sub);
}

static HANDLE lock(void) {
    HANDLE mx = CreateMutexW(NULL, FALSE, L"Local\\ConquerorDialogsSetup");
    if (mx) WaitForSingleObject(mx, 5000);
    return mx;
}
static void unlock(HANDLE mx) { if (mx) { ReleaseMutex(mx); CloseHandle(mx); } }

static bool key_exists(const wchar_t *key) {
    HKEY h;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, key, 0, KEY_READ, &h) != ERROR_SUCCESS) return false;
    RegCloseKey(h);
    return true;
}
static bool read_text(const wchar_t *key, const wchar_t *name, wchar_t *out, int cap) {
    DWORD n = (DWORD)cap * sizeof(wchar_t);
    return RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND, NULL, out, &n) == ERROR_SUCCESS;
}
static LSTATUS write_text(const wchar_t *key, const wchar_t *name, const wchar_t *v) {
    return RegSetKeyValueW(HKEY_CURRENT_USER, key, name, REG_SZ, v, (DWORD)((wcslen(v) + 1) * sizeof(wchar_t)));
}

static bool folder_of_program(wchar_t *out, int cap) {
    DWORD n = GetModuleFileNameW(NULL, out, (DWORD)cap);
    wchar_t *slash = n && n < (DWORD)cap ? wcsrchr(out, L'\\') : NULL;
    if (!slash) return false;
    slash[1] = 0;
    return true;
}
/* The DLL of this version for a spot. False when the file is not there. */
static bool dll_path(wchar_t *out, int cap, bool x86) {
    wchar_t dir[MAX_PATH * 2];
    if (!folder_of_program(dir, MAX_PATH * 2)) return false;
    swprintf(out, (size_t)cap, L"%lsConquerorDialog%ls-%ls.dll", dir, x86 ? L"32" : L"", CONQUEROR_VERSION_W);
    return GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES;
}
static bool is_ours(const wchar_t *path) {
    const wchar_t *leaf = wcsrchr(path, L'\\');
    return _wcsnicmp(leaf ? leaf + 1 : path, L"ConquerorDialog", 15) == 0;
}

bool plat_dialogs_available(void) {
    wchar_t p[MAX_PATH * 3];
    return dll_path(p, MAX_PATH * 3, false);
}

PlatDialogsState plat_dialogs_state(void) {
    wchar_t saved[300], key[300], v[MAX_PATH * 3];
    own_key(saved, 300, L"Saved");
    if (!key_exists(saved)) return PLAT_DIALOGS_OFF;
    for (int i = 0; i < SPOTS; i++) {
        spot_key(key, 300, i, true);
        bool have = read_text(key, NULL, v, MAX_PATH * 3) && is_ours(v);
        if (!have && i >= 2) continue;   /* the 32-bit part is optional */
        if (!have || GetFileAttributesW(v) == INVALID_FILE_ATTRIBUTES) return PLAT_DIALOGS_RESET;
    }
    return PLAT_DIALOGS_ON;
}

/* The threading model of the class of Windows. */
static void real_model(int i, wchar_t *out, int cap) {
    wchar_t key[200];
    DWORD n = (DWORD)cap * sizeof(wchar_t);
    swprintf(key, 200, L"Software\\Classes\\CLSID\\%ls\\InprocServer32", classes[i & 1]);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, L"ThreadingModel", RRF_RT_REG_SZ, NULL, out, &n) != ERROR_SUCCESS)
        wcscpy_s(out, (size_t)cap, L"Apartment");
}

/* The saved copy of a spot is a copy of its whole class key (usually there is none), so the undo is exact. */
static LSTATUS save_spot(int i, const wchar_t *saved) {
    wchar_t key[300], to[330];
    spot_key(key, 300, i, false);
    swprintf(to, 330, L"%ls\\%d", saved, i);
    HKEY src, dst;
    LSTATUS st = RegOpenKeyExW(HKEY_CURRENT_USER, key, 0, KEY_READ, &src);
    if (st == ERROR_FILE_NOT_FOUND) return ERROR_SUCCESS;
    if (st != ERROR_SUCCESS) return st;
    wchar_t server[MAX_PATH * 3], sk[300];
    spot_key(sk, 300, i, true);
    if (read_text(sk, NULL, server, MAX_PATH * 3) && is_ours(server)) { RegCloseKey(src); return ERROR_SUCCESS; }   /* not an earlier value */
    st = RegCreateKeyExW(HKEY_CURRENT_USER, to, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &dst, NULL);
    if (st == ERROR_SUCCESS) { st = RegCopyTreeW(src, NULL, dst); RegCloseKey(dst); }
    RegCloseKey(src);
    return st;
}

static LSTATUS restore_spot(int i, const wchar_t *saved) {
    wchar_t key[300], from[330], server[MAX_PATH * 3];
    spot_key(key, 300, i, true);
    if (read_text(key, NULL, server, MAX_PATH * 3) && !is_ours(server)) return ERROR_SUCCESS;   /* a later choice for another program: it stays */
    spot_key(key, 300, i, false);
    swprintf(from, 330, L"%ls\\%d", saved, i);
    LSTATUS st = RegDeleteTreeW(HKEY_CURRENT_USER, key);
    if (st != ERROR_SUCCESS && st != ERROR_FILE_NOT_FOUND) return st;
    HKEY src, dst;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, from, 0, KEY_READ, &src) != ERROR_SUCCESS) return ERROR_SUCCESS;
    st = RegCreateKeyExW(HKEY_CURRENT_USER, key, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &dst, NULL);
    if (st == ERROR_SUCCESS) { st = RegCopyTreeW(src, NULL, dst); RegCloseKey(dst); }
    RegCloseKey(src);
    return st;
}

static PlatErr set_locked(void) {
    wchar_t dll[MAX_PATH * 3], saved[300], key[300], model[40];
    if (!dll_path(dll, MAX_PATH * 3, false)) return PLAT_ERR_FILE_NOT_FOUND;
    own_key(saved, 300, L"Saved");
    LSTATUS st = ERROR_SUCCESS;
    if (!key_exists(saved)) {
        HKEY h;
        st = RegCreateKeyExW(HKEY_CURRENT_USER, saved, 0, NULL, 0, KEY_WRITE, NULL, &h, NULL);
        if (st != ERROR_SUCCESS) return (PlatErr)st;
        RegCloseKey(h);
        for (int i = 0; i < SPOTS && st == ERROR_SUCCESS; i++) st = save_spot(i, saved);
        if (st != ERROR_SUCCESS) { RegDeleteTreeW(HKEY_CURRENT_USER, saved); return (PlatErr)st; }
    }
    for (int i = 0; i < SPOTS && st == ERROR_SUCCESS; i++) {
        if (!dll_path(dll, MAX_PATH * 3, i >= 2)) { st = restore_spot(i, saved); continue; }
        spot_key(key, 300, i, true);
        real_model(i, model, 40);
        st = write_text(key, NULL, dll);
        if (st == ERROR_SUCCESS) st = write_text(key, L"ThreadingModel", model);
    }
    return (PlatErr)st;
}

static PlatErr undo_locked(void) {
    wchar_t saved[300];
    own_key(saved, 300, L"Saved");
    if (!key_exists(saved)) return PLAT_ERR_SUCCESS;
    for (int i = 0; i < SPOTS; i++) {
        LSTATUS st = restore_spot(i, saved);
        if (st != ERROR_SUCCESS) return (PlatErr)st;   /* the saved copy stays: the undo can run again */
    }
    return (PlatErr)RegDeleteTreeW(HKEY_CURRENT_USER, saved);
}

PlatErr plat_dialogs_set(void) {
    HANDLE mx = lock();
    PlatErr e = set_locked();
    unlock(mx);
    return e;
}
PlatErr plat_dialogs_undo(void) {
    HANDLE mx = lock();
    PlatErr e = undo_locked();
    unlock(mx);
    return e;
}

/* Setup gives a helper that still runs a different name (FREE_OPEN in cmake/NSIS.template.in). A delete fails while it runs. */
static void delete_old_helpers(const wchar_t *dir) {
    wchar_t pattern[MAX_PATH * 3], path[MAX_PATH * 3];
    WIN32_FIND_DATAW fd;
    swprintf(pattern, MAX_PATH * 3, L"%lsConquerorOpen.old*.exe", dir);
    HANDLE f = FindFirstFileW(pattern, &fd);
    if (f == INVALID_HANDLE_VALUE) return;
    do {
        swprintf(path, MAX_PATH * 3, L"%ls%ls", dir, fd.cFileName);
        DeleteFileW(path);
    } while (FindNextFileW(f, &fd));
    FindClose(f);
}

void plat_dialogs_repair(void) {
    wchar_t saved[300], key[300], v[MAX_PATH * 3], dll[MAX_PATH * 3], dir[MAX_PATH * 2], pattern[MAX_PATH * 3];
    HANDLE mx = lock();
    own_key(saved, 300, L"Saved");
    if (key_exists(saved)) {
        spot_key(key, 300, 0, true);
        bool have = read_text(key, NULL, v, MAX_PATH * 3), exists = have && GetFileAttributesW(v) != INVALID_FILE_ATTRIBUTES;
        bool mine = dll_path(dll, MAX_PATH * 3, false), same_dir = false;
        if (mine && have) {
            wchar_t *a = wcsrchr(v, L'\\'), *b = wcsrchr(dll, L'\\');
            same_dir = a && b && a - v == b - dll && !_wcsnicmp(v, dll, (size_t)(b - dll));
        }
        /* another copy of Conqueror that still has its DLL keeps the setting */
        if (mine && (!exists || (same_dir && _wcsicmp(v, dll)))) set_locked();
        else if (!mine && !exists) undo_locked();
    }
    if (folder_of_program(dir, MAX_PATH * 2)) delete_old_helpers(dir);
    if (folder_of_program(dir, MAX_PATH * 2) && (dll_path(dll, MAX_PATH * 3, false))) {
        WIN32_FIND_DATAW fd;
        swprintf(pattern, MAX_PATH * 3, L"%lsConquerorDialog*.dll", dir);
        HANDLE f = FindFirstFileW(pattern, &fd);
        if (f != INVALID_HANDLE_VALUE) {
            do {
                const wchar_t *dash = wcschr(fd.cFileName, L'-');
                wchar_t want[80], path[MAX_PATH * 3];
                swprintf(want, 80, L"-%ls.dll", CONQUEROR_VERSION_W);
                if (!dash || !_wcsicmp(dash, want)) continue;
                swprintf(path, MAX_PATH * 3, L"%ls%ls", dir, fd.cFileName);
                bool named = false;
                for (int i = 0; i < SPOTS; i++) {
                    spot_key(key, 300, i, true);
                    named = named || (read_text(key, NULL, v, MAX_PATH * 3) && !_wcsicmp(v, path));
                }
                if (!named) DeleteFileW(path);   /* fails while a program has it loaded; the next start tries again */
            } while (FindNextFileW(f, &fd));
            FindClose(f);
        }
    }
    unlock(mx);
}

/* ---- the programs on the list ---------------------------------------------------------------------------------------- */

#define APP_EXCLUDED 0x80000000u   /* the same values as in apps/dialog_shim.c */
#define APP_FAILURES 2

void plat_dialogs_apps(PlatDialogsApp fn, void *ctx) {
    wchar_t key[300], name[MAX_PATH * 2];
    HKEY h;
    own_key(key, 300, L"Apps");
    if (RegOpenKeyExW(HKEY_CURRENT_USER, key, 0, KEY_READ, &h) != ERROR_SUCCESS) return;
    for (DWORD i = 0;; i++) {
        DWORD n = MAX_PATH * 2, v = 0, size = sizeof v, type = 0;
        LSTATUS st = RegEnumValueW(h, i, name, &n, NULL, &type, (BYTE *)&v, &size);
        if (st != ERROR_SUCCESS) { if (st == ERROR_MORE_DATA) continue; break; }
        if (type == REG_DWORD && ((v & APP_EXCLUDED) || v >= APP_FAILURES)) fn(ctx, name, !(v & APP_EXCLUDED));
    }
    RegCloseKey(h);
}

PlatErr plat_dialogs_exclude(const PlatChar *exe, bool on) {
    wchar_t key[300];
    DWORD v = APP_EXCLUDED;
    own_key(key, 300, L"Apps");
    LSTATUS st = on ? RegSetKeyValueW(HKEY_CURRENT_USER, key, exe, REG_DWORD, &v, sizeof v) : RegDeleteKeyValueW(HKEY_CURRENT_USER, key, exe);
    return st == ERROR_FILE_NOT_FOUND && !on ? PLAT_ERR_SUCCESS : (PlatErr)st;
}
