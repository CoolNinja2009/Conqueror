/* fm.c: Conqueror as the default file manager, the Windows code (plat_fm.h, docs/notes/default-fm.md).
 *
 * The values: (default) and DelegateExecute of three command keys, under Software\Classes of HKCU (this user) or
 * HKLM (every user). An empty DelegateExecute makes the shell run the command line in place of the Explorer verb
 * handler. The saved copy is under Software\Conqueror\DefaultFM\Saved of the same root: for each value, its type
 * and data (or REG_NONE when there was no value), and for each key, the first part of its path that did not exist
 * (the undo deletes that part when it is empty). */
#define COBJMACROS
#include "win.h"
#include "../plat_fm.h"

#include <shlobj.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <wchar.h>

/* ---- the keys ------------------------------------------------------------------------------------------- */

#define WINE_CLSID L"CLSID\\{52205fd8-5dfb-447d-801a-d0b52f2e83e1}\\shell\\opennewwindow\\command"
static const wchar_t *const fm_keys[3] = {
    L"Folder\\shell\\open\\command",
    L"Folder\\shell\\explore\\command",
    WINE_CLSID,
};
#define KEY_COUNT 3

static wchar_t test_root[200];   /* plat_fm_test_root */

void plat_fm_test_root(const PlatChar *root) {
    if (root) wcsncpy_s(test_root, 200, root, _TRUNCATE);
    else test_root[0] = 0;
}

static HKEY scope_hive(PlatFmScope s) { return test_root[0] || s == PLAT_FM_USER ? HKEY_CURRENT_USER : HKEY_LOCAL_MACHINE; }

/* The full subkey of a classes key, or of the saved copy. */
static void classes_key(wchar_t *out, int cap, const wchar_t *sub) {
    if (test_root[0]) swprintf(out, cap, L"%ls\\Classes\\%ls", test_root, sub);
    else swprintf(out, cap, L"Software\\Classes\\%ls", sub);
}
static void saved_key(wchar_t *out, int cap) {
    if (test_root[0]) swprintf(out, cap, L"%ls\\Saved", test_root);
    else swprintf(out, cap, L"Software\\Conqueror\\DefaultFM\\Saved");
}

/* The command line that a key gets: the launcher with the folder, or alone for Win+E. */
static void command_for(int k, const wchar_t *launcher, wchar_t *out, int cap) {
    if (k == 2) swprintf(out, cap, L"\"%ls\"", launcher);
    else swprintf(out, cap, L"\"%ls\" \"%%1\"", launcher);
}

static bool value_is(HKEY hive, const wchar_t *key, const wchar_t *name, const wchar_t *want) {
    wchar_t got[1200];
    DWORD size = sizeof got;
    LSTATUS st = RegGetValueW(hive, key, name, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND, NULL, got, &size);
    return st == ERROR_SUCCESS && _wcsicmp(got, want) == 0;
}

static bool saved_exists(HKEY hive) {
    wchar_t sk[300];
    saved_key(sk, 300);
    HKEY h;
    if (RegOpenKeyExW(hive, sk, 0, KEY_READ, &h) != ERROR_SUCCESS) return false;
    RegCloseKey(h);
    return true;
}

PlatFmState plat_fm_state(PlatFmScope scope, const PlatChar *launcher) {
    HKEY hive = scope_hive(scope);
    if (!saved_exists(hive)) return PLAT_FM_OFF;
    for (int k = 0; k < KEY_COUNT; k++) {
        wchar_t key[400], cmd[1100];
        classes_key(key, 400, fm_keys[k]);
        command_for(k, launcher, cmd, 1100);
        if (!value_is(hive, key, NULL, cmd) || !value_is(hive, key, L"DelegateExecute", L"")) return PLAT_FM_RESET;
    }
    return PLAT_FM_ON;
}

/* Saves one value (type and data in one REG_BINARY, or REG_NONE when there is none) under the name. */
static LSTATUS save_value(HKEY saved, HKEY hive, const wchar_t *key, const wchar_t *name, const wchar_t *as) {
    BYTE buf[4 + 4096];
    DWORD type = 0, size = sizeof buf - 4;
    LSTATUS st = RegGetValueW(hive, key, name, RRF_RT_ANY | RRF_NOEXPAND, &type, buf + 4, &size);
    if (st != ERROR_SUCCESS) return RegSetValueExW(saved, as, 0, REG_NONE, NULL, 0);   /* none (or unreadable) */
    memcpy(buf, &type, 4);
    return RegSetValueExW(saved, as, 0, REG_BINARY, buf, 4 + size);
}

static LSTATUS restore_value(HKEY saved, HKEY hive, const wchar_t *key, const wchar_t *name, const wchar_t *as) {
    BYTE buf[4 + 4096];
    DWORD type = 0, size = sizeof buf;
    LSTATUS st = RegQueryValueExW(saved, as, NULL, &type, buf, &size);
    if (st != ERROR_SUCCESS) return ERROR_SUCCESS;   /* not saved: leave it */
    HKEY h;
    if (type == REG_NONE || size < 4) {   /* there was no value: remove ours */
        if (RegOpenKeyExW(hive, key, 0, KEY_SET_VALUE, &h) != ERROR_SUCCESS) return ERROR_SUCCESS;
        st = RegDeleteValueW(h, name);
        RegCloseKey(h);
        return st == ERROR_FILE_NOT_FOUND ? ERROR_SUCCESS : st;
    }
    DWORD t;
    memcpy(&t, buf, 4);
    st = RegCreateKeyExW(hive, key, 0, NULL, 0, KEY_SET_VALUE, NULL, &h, NULL);
    if (st != ERROR_SUCCESS) return st;
    st = RegSetValueExW(h, name, 0, t, buf + 4, size - 4);
    RegCloseKey(h);
    return st;
}

/* The first part of key (from the classes root) that does not exist, or "" when the key exists. */
static void first_missing(HKEY hive, const wchar_t *sub, wchar_t *out, int cap) {
    out[0] = 0;
    wchar_t part[400] = L"";
    const wchar_t *p = sub;
    while (*p) {
        const wchar_t *e = wcschr(p, L'\\');
        size_t n = e ? (size_t)(e - sub) : wcslen(sub);
        wcsncpy_s(part, 400, sub, n);
        wchar_t key[500];
        classes_key(key, 500, part);
        HKEY h;
        if (RegOpenKeyExW(hive, key, 0, KEY_READ, &h) != ERROR_SUCCESS) { wcsncpy_s(out, cap, part, _TRUNCATE); return; }
        RegCloseKey(h);
        if (!e) break;
        p = e + 1;
    }
}

static void tell_shell(void) { SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL); }

/* True when the command of the key starts a ConquerorOpen.exe: a set from before whose saved copy is gone (for
 * example, an older uninstaller deleted it in an update). That value is not an earlier value to put back. */
static bool command_is_ours(HKEY hive, const wchar_t *key, bool *there) {
    wchar_t v[1100];
    DWORD size = sizeof v;
    LSTATUS st = RegGetValueW(hive, key, NULL, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND, NULL, v, &size);
    if (there) *there = st != ERROR_FILE_NOT_FOUND;   /* also a value that is too long for us */
    if (st != ERROR_SUCCESS) return false;
    _wcslwr_s(v, 1100);
    return wcsstr(v, L"conqueroropen.exe") != NULL;
}

PlatErr plat_fm_set(PlatFmScope scope, const PlatChar *launcher) {
    HKEY hive = scope_hive(scope);
    wchar_t sk[300];
    saved_key(sk, 300);
    if (!saved_exists(hive)) {   /* keep the values from before the first set, not our own */
        HKEY saved;
        LSTATUS st = RegCreateKeyExW(hive, sk, 0, NULL, 0, KEY_WRITE, NULL, &saved, NULL);
        if (st != ERROR_SUCCESS) return (PlatErr)st;
        for (int k = 0; k < KEY_COUNT && st == ERROR_SUCCESS; k++) {
            wchar_t key[400], as[16], made[400];
            classes_key(key, 400, fm_keys[k]);
            bool ours = command_is_ours(hive, key, NULL);
            swprintf(as, 16, L"k%d.default", k);
            st = ours ? RegSetValueExW(saved, as, 0, REG_NONE, NULL, 0) : save_value(saved, hive, key, NULL, as);
            swprintf(as, 16, L"k%d.delegate", k);
            if (st == ERROR_SUCCESS)
                st = ours ? RegSetValueExW(saved, as, 0, REG_NONE, NULL, 0) : save_value(saved, hive, key, L"DelegateExecute", as);
            first_missing(hive, fm_keys[k], made, 400);
            if (ours) {   /* the undo removes our values and then each empty key, up to the first part */
                const wchar_t *e = wcschr(fm_keys[k], L'\\');
                wcsncpy_s(made, 400, fm_keys[k], e ? (size_t)(e - fm_keys[k]) : _TRUNCATE);
            }
            swprintf(as, 16, L"k%d.made", k);
            if (st == ERROR_SUCCESS)
                st = RegSetValueExW(saved, as, 0, REG_SZ, (const BYTE *)made, (DWORD)((wcslen(made) + 1) * sizeof(wchar_t)));
        }
        RegCloseKey(saved);
        if (st != ERROR_SUCCESS) { RegDeleteTreeW(hive, sk); RegDeleteKeyW(hive, sk); return (PlatErr)st; }
    }
    for (int k = 0; k < KEY_COUNT; k++) {
        wchar_t key[400], cmd[1100];
        classes_key(key, 400, fm_keys[k]);
        command_for(k, launcher, cmd, 1100);
        HKEY h;
        LSTATUS st = RegCreateKeyExW(hive, key, 0, NULL, 0, KEY_SET_VALUE, NULL, &h, NULL);
        if (st != ERROR_SUCCESS) return (PlatErr)st;
        st = RegSetValueExW(h, NULL, 0, REG_SZ, (const BYTE *)cmd, (DWORD)((wcslen(cmd) + 1) * sizeof(wchar_t)));
        if (st == ERROR_SUCCESS) st = RegSetValueExW(h, L"DelegateExecute", 0, REG_SZ, (const BYTE *)L"", sizeof(wchar_t));
        RegCloseKey(h);
        if (st != ERROR_SUCCESS) return (PlatErr)st;
    }
    tell_shell();
    return PLAT_ERR_SUCCESS;
}

/* Deletes key and its parents up to (and with) made, each only when it has no subkeys and no values. */
static void delete_made(HKEY hive, const wchar_t *sub, const wchar_t *made) {
    if (!made[0]) return;
    wchar_t part[400];
    wcsncpy_s(part, 400, sub, _TRUNCATE);
    size_t stop = wcslen(made);
    for (;;) {
        wchar_t key[500];
        classes_key(key, 500, part);
        HKEY h;
        if (RegOpenKeyExW(hive, key, 0, KEY_READ, &h) == ERROR_SUCCESS) {
            DWORD subs = 0, values = 0;
            RegQueryInfoKeyW(h, NULL, NULL, NULL, &subs, NULL, NULL, &values, NULL, NULL, NULL, NULL);
            RegCloseKey(h);
            if (subs || values) return;
            RegDeleteKeyW(hive, key);
        }
        if (wcslen(part) <= stop) return;
        wchar_t *slash = wcsrchr(part, L'\\');
        if (!slash) return;
        *slash = 0;
    }
}

PlatErr plat_fm_undo(PlatFmScope scope) {
    HKEY hive = scope_hive(scope);
    wchar_t sk[300];
    saved_key(sk, 300);
    HKEY saved;
    LSTATUS st = RegOpenKeyExW(hive, sk, 0, KEY_READ, &saved);
    if (st == ERROR_FILE_NOT_FOUND) return PLAT_ERR_SUCCESS;
    if (st != ERROR_SUCCESS) return (PlatErr)st;
    LSTATUS first = ERROR_SUCCESS;
    for (int k = 0; k < KEY_COUNT; k++) {
        wchar_t key[400], as[16], made[400] = L"";
        classes_key(key, 400, fm_keys[k]);
        bool there;
        if (!command_is_ours(hive, key, &there) && there) continue;   /* a later choice for another file manager: it stays */
        swprintf(as, 16, L"k%d.default", k);
        st = restore_value(saved, hive, key, NULL, as);
        if (st != ERROR_SUCCESS && first == ERROR_SUCCESS) first = st;
        swprintf(as, 16, L"k%d.delegate", k);
        st = restore_value(saved, hive, key, L"DelegateExecute", as);
        if (st != ERROR_SUCCESS && first == ERROR_SUCCESS) first = st;
        swprintf(as, 16, L"k%d.made", k);
        DWORD size = sizeof made;
        if (RegGetValueW(saved, NULL, as, RRF_RT_REG_SZ, NULL, made, &size) == ERROR_SUCCESS) delete_made(hive, fm_keys[k], made);
    }
    RegCloseKey(saved);
    if (first != ERROR_SUCCESS) return (PlatErr)first;   /* keep the saved copy: the undo can run again */
    RegDeleteKeyW(hive, sk);
    if (!test_root[0]) {   /* Software\Conqueror\DefaultFM, when empty */
        HKEY h;
        if (RegOpenKeyExW(hive, L"Software\\Conqueror\\DefaultFM", 0, KEY_READ, &h) == ERROR_SUCCESS) {
            DWORD subs = 0, values = 0;
            RegQueryInfoKeyW(h, NULL, NULL, NULL, &subs, NULL, NULL, &values, NULL, NULL, NULL, NULL);
            RegCloseKey(h);
            if (!subs && !values) RegDeleteKeyW(hive, L"Software\\Conqueror\\DefaultFM");
        }
    }
    tell_shell();
    return PLAT_ERR_SUCCESS;
}

/* ---- the paths ------------------------------------------------------------------------------------------ */

#define CLSID_PC   L"{20D04FE0-3AEA-1069-A2D8-08002B30309D}"
#define CLSID_HOME L"{f874310e-b6b7-47dc-bc84-b9e6b38f5903}"
#define CLSID_QA   L"{679f85cb-0220-4080-b29b-5540cc05aab6}"

PlatFmTarget plat_fm_classify(const PlatChar *path) {
    if (!path || !path[0]) return PLAT_FM_TO_HOME;
    const wchar_t *p = path;
    if (_wcsnicmp(p, L"shell:", 6) == 0) {
        p += 6;
        if (_wcsicmp(p, L"MyComputerFolder") == 0) return PLAT_FM_TO_PC;
        if (_wcsnicmp(p, L"::", 2) != 0) {
            /* a known folder by name (shell:Downloads): Conqueror shows it when it is a folder of the disk */
            PIDLIST_ABSOLUTE pidl = NULL;
            wchar_t fs[MAX_PATH * 4];
            bool folder = false;
            if (SUCCEEDED(SHParseDisplayName(path, NULL, &pidl, 0, NULL))) {
                if (SHGetPathFromIDListEx(pidl, fs, MAX_PATH * 4, GPFIDL_DEFAULT)) {
                    DWORD a = GetFileAttributesW(fs);
                    folder = a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
                }
                CoTaskMemFree(pidl);
            }
            return folder ? PLAT_FM_TO_FOLDER : PLAT_FM_TO_EXPLORER;
        }
    }
    if (_wcsnicmp(p, L"::", 2) == 0) {
        p += 2;
        if (_wcsicmp(p, CLSID_PC) == 0) return PLAT_FM_TO_PC;
        if (_wcsicmp(p, CLSID_HOME) == 0 || _wcsicmp(p, CLSID_QA) == 0) return PLAT_FM_TO_HOME;
        return PLAT_FM_TO_EXPLORER;
    }
    DWORD a = GetFileAttributesW(path);
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) return PLAT_FM_TO_FOLDER;
    return PLAT_FM_TO_EXPLORER;
}

/* ---- the shared memory: the Explorer marker and the last folder ------------------------------------------- */

typedef struct FmShared {
    wchar_t marked[1024];
    ULONGLONG marked_at;      /* GetTickCount64 */
    wchar_t folder[1024];
} FmShared;

static FmShared *shared_map(void) {
    static FmShared *view;
    static bool tried;
    if (view || tried) return view;
    tried = true;
    HANDLE m = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, sizeof(FmShared), L"Local\\ConquerorFm");
    if (!m) return NULL;
    view = MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(FmShared));   /* the handle stays open while we run */
    return view;
}

static HANDLE shared_lock(void) {
    HANDLE mx = CreateMutexW(NULL, FALSE, L"Local\\ConquerorFmLock");
    if (mx) WaitForSingleObject(mx, 500);
    return mx;
}
static void shared_unlock(HANDLE mx) {
    if (!mx) return;
    ReleaseMutex(mx);
    CloseHandle(mx);
}

bool plat_fm_explorer_marked(const PlatChar *path) {
    FmShared *s = shared_map();
    if (!s || !path) return false;
    HANDLE mx = shared_lock();
    bool hit = s->marked[0] && GetTickCount64() - s->marked_at < 8000 && _wcsicmp(s->marked, path) == 0;
    shared_unlock(mx);
    return hit;
}

bool plat_fm_explorer_recent(void) {
    FmShared *s = shared_map();
    if (!s) return false;
    HANDLE mx = shared_lock();
    bool hit = s->marked_at && GetTickCount64() - s->marked_at < 8000;
    shared_unlock(mx);
    return hit;
}

static void mark_explorer(const wchar_t *path) {
    FmShared *s = shared_map();
    if (!s) return;
    HANDLE mx = shared_lock();
    wcsncpy_s(s->marked, 1024, path, _TRUNCATE);
    s->marked_at = GetTickCount64();
    shared_unlock(mx);
}

void plat_fm_publish_folder(const PlatChar *path) {
    FmShared *s = shared_map();
    if (!s || !path) return;
    HANDLE mx = shared_lock();
    wcsncpy_s(s->folder, 1024, path, _TRUNCATE);
    shared_unlock(mx);
}

bool plat_fm_last_folder(PlatChar *out, int cap) {
    FmShared *s = shared_map();
    if (!s || cap <= 0) return false;
    HANDLE mx = shared_lock();
    wcsncpy_s(out, (size_t)cap, s->folder, _TRUNCATE);
    shared_unlock(mx);
    return out[0] != 0;
}

/* The late "Show in folder" item: a mapping of its own, because a helper of an older version can still hold
 * Local\ConquerorFm with the old size (a larger view of that mapping fails). */
typedef struct FmSelect {
    wchar_t folder[1024];
    wchar_t name[MAX_PATH * 2];
    ULONGLONG at;   /* GetTickCount64; 0: taken */
} FmSelect;

static FmSelect *select_map(void) {
    static FmSelect *view;
    static bool tried;
    if (view || tried) return view;
    tried = true;
    HANDLE m = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, sizeof(FmSelect), L"Local\\ConquerorFmSelect");
    if (!m) return NULL;
    view = MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(FmSelect));   /* the handle stays open while we run */
    return view;
}

void plat_fm_post_select(const PlatChar *folder, const PlatChar *name) {
    FmSelect *s = select_map();
    if (!s || !folder || !name || !name[0]) return;
    HANDLE mx = shared_lock();
    wcsncpy_s(s->folder, 1024, folder, _TRUNCATE);
    wcsncpy_s(s->name, MAX_PATH * 2, name, _TRUNCATE);
    s->at = GetTickCount64();
    shared_unlock(mx);
}

bool plat_fm_take_select(const PlatChar *folder, PlatChar *name, int cap) {
    FmSelect *s = select_map();
    if (!s || !folder || cap <= 0) return false;
    HANDLE mx = shared_lock();
    bool hit = s->at && GetTickCount64() - s->at < 15000 && _wcsicmp(s->folder, folder) == 0;
    if (hit) {
        wcsncpy_s(name, (size_t)cap, s->name, _TRUNCATE);
        s->at = 0;
    }
    shared_unlock(mx);
    return hit;
}

bool plat_fm_select_taken(void) {
    FmSelect *s = select_map();
    if (!s) return true;
    HANDLE mx = shared_lock();
    bool taken = s->at == 0;
    shared_unlock(mx);
    return taken;
}

/* ---- Explorer --------------------------------------------------------------------------------------------- */

/* Explorer's own open verb of a folder, in a class key of ours (Windows has the same values under
 * HKLM\Software\Classes\Folder\shell\open). ShellExecuteEx with this key (SEE_MASK_CLASSKEY) runs the Explorer verb
 * handler even when the Folder verb sends folder opens to the launcher, also with the setting for every user. */
#define EXPLORER_CLASS L"Software\\Conqueror\\ExplorerFolder"

static HKEY explorer_class(void) {
    HKEY cmd;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, EXPLORER_CLASS L"\\shell\\open\\command", 0, NULL, 0, KEY_SET_VALUE, NULL, &cmd,
                        NULL) != ERROR_SUCCESS)
        return NULL;
    const wchar_t *exe = L"%SystemRoot%\\Explorer.exe", *delegate = L"{11dbb47c-a525-400b-9e80-a54615a090c0}";
    RegSetValueExW(cmd, NULL, 0, REG_EXPAND_SZ, (const BYTE *)exe, (DWORD)((wcslen(exe) + 1) * sizeof(wchar_t)));
    RegSetValueExW(cmd, L"DelegateExecute", 0, REG_SZ, (const BYTE *)delegate, (DWORD)((wcslen(delegate) + 1) * sizeof(wchar_t)));
    RegCloseKey(cmd);
    HKEY cls;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, EXPLORER_CLASS, 0, KEY_READ, &cls) != ERROR_SUCCESS) return NULL;
    return cls;
}

bool plat_fm_open_in_explorer(const PlatChar *path) {
    mark_explorer(path ? path : L"");
    HRESULT init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    bool ok = false;
    PIDLIST_ABSOLUTE pidl = NULL;
    HKEY cls = explorer_class();
    if (path && path[0] && cls && SUCCEEDED(SHParseDisplayName(path, NULL, &pidl, 0, NULL))) {
        SHELLEXECUTEINFOW sei = { sizeof sei };
        sei.fMask = SEE_MASK_IDLIST | SEE_MASK_CLASSKEY | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
        sei.lpVerb = L"open";
        sei.lpIDList = pidl;
        sei.hkeyClass = cls;
        sei.nShow = SW_SHOWNORMAL;
        ok = ShellExecuteExW(&sei) != 0;
        CoTaskMemFree(pidl);
    }
    if (cls) RegCloseKey(cls);
    if (SUCCEEDED(init)) CoUninitialize();
    if (ok) return true;
    wchar_t args[1100];
    if (path && path[0]) swprintf(args, 1100, L"\"%ls\"", path);
    else args[0] = 0;
    return (INT_PTR)ShellExecuteW(NULL, L"open", L"explorer.exe", args[0] ? args : NULL, NULL, SW_SHOWNORMAL) > 32;
}

/* ---- the helper -------------------------------------------------------------------------------------------- */

bool plat_fm_launcher_path(PlatChar *out, int cap) {
    DWORD n = GetModuleFileNameW(NULL, out, (DWORD)cap);
    if (!n || n >= (DWORD)cap) return false;
    wchar_t *slash = wcsrchr(out, L'\\');
    if (!slash) return false;
    slash[1] = 0;
    return wcscat_s(out, (size_t)cap, L"ConquerorOpen.exe") == 0;
}

bool plat_fm_run_helper(const PlatChar *args, bool elevated, uint32_t *exit_code) {
    wchar_t exe[MAX_PATH * 2];
    if (!plat_fm_launcher_path(exe, MAX_PATH * 2)) return false;
    SHELLEXECUTEINFOW sei = { sizeof sei };
    sei.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI | (elevated ? SEE_MASK_NOCLOSEPROCESS : 0);
    sei.lpVerb = elevated ? L"runas" : L"open";
    sei.lpFile = exe;
    sei.lpParameters = args;
    sei.nShow = SW_HIDE;
    if (!ShellExecuteExW(&sei)) return false;
    if (elevated && sei.hProcess) {
        WaitForSingleObject(sei.hProcess, 60000);
        DWORD code = 1;
        GetExitCodeProcess(sei.hProcess, &code);
        CloseHandle(sei.hProcess);
        if (exit_code) *exit_code = code;
    } else if (exit_code) *exit_code = 0;
    return true;
}

#define RUN_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"

PlatErr plat_fm_set_autostart(bool on) {
    HKEY h;
    LSTATUS st = RegCreateKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &h, NULL);
    if (st != ERROR_SUCCESS) return (PlatErr)st;
    if (on) {
        wchar_t exe[MAX_PATH * 2], cmd[MAX_PATH * 2 + 40];
        if (!plat_fm_launcher_path(exe, MAX_PATH * 2)) { RegCloseKey(h); return PLAT_ERR_FILE_NOT_FOUND; }
        swprintf(cmd, MAX_PATH * 2 + 40, L"\"%ls\" --background", exe);
        st = RegSetValueExW(h, L"ConquerorOpen", 0, REG_SZ, (const BYTE *)cmd, (DWORD)((wcslen(cmd) + 1) * sizeof(wchar_t)));
    } else {
        st = RegDeleteValueW(h, L"ConquerorOpen");
        if (st == ERROR_FILE_NOT_FOUND) st = ERROR_SUCCESS;
    }
    RegCloseKey(h);
    return (PlatErr)st;
}

bool plat_fm_autostart(void) {
    DWORD size = 0;
    return RegGetValueW(HKEY_CURRENT_USER, RUN_KEY, L"ConquerorOpen", RRF_RT_REG_SZ, NULL, NULL, &size) == ERROR_SUCCESS;
}

/* ---- the options of the background helper ------------------------------------------------------------------- */

/* The setup program (cmake/NSIS.template.in) reads "Decided" too. */
static const wchar_t *const opt_names[] = { L"Watch", L"Tray", L"Jump", L"Decided", L"Asked", L"Keep", L"KeepLimit", L"KeepAsked", L"KeepDone", L"Drives" };

uint32_t plat_fm_option_value(PlatFmOpt o) {
    DWORD v = 0, size = sizeof v;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Conqueror\\DefaultFM", opt_names[o], RRF_RT_REG_DWORD, NULL, &v,
                     &size) != ERROR_SUCCESS)
        return 0;
    return v;
}

bool plat_fm_option(PlatFmOpt o) { return plat_fm_option_value(o) != 0; }
bool plat_fm_any_option(void) {
    static const PlatFmOpt o[] = { PLAT_FM_OPT_WATCH, PLAT_FM_OPT_TRAY, PLAT_FM_OPT_JUMP, PLAT_FM_OPT_KEEP, PLAT_FM_OPT_DRIVES };
    for (int i = 0; i < 5; i++) if (plat_fm_option(o[i])) return true;
    return false;
}

PlatErr plat_fm_set_option_value(PlatFmOpt o, uint32_t value) {
    HKEY h;
    LSTATUS st = RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Conqueror\\DefaultFM", 0, NULL, 0, KEY_SET_VALUE, NULL, &h, NULL);
    if (st != ERROR_SUCCESS) return (PlatErr)st;
    DWORD v = value;
    st = RegSetValueExW(h, opt_names[o], 0, REG_DWORD, (const BYTE *)&v, sizeof v);
    RegCloseKey(h);
    return (PlatErr)st;
}

PlatErr plat_fm_set_option(PlatFmOpt o, bool on) { return plat_fm_set_option_value(o, on); }

/* ---- settings of Windows that the helper changes, and their undo ------------------------------------------------------------------- */

#define NONE_BEFORE 0xFFFFFFFFu            /* the saved copy when there was no value */

/* Sets the value name of ...\Explorer\<sub> to 1 (on), or puts the earlier value back. saved: the name of the saved copy. */
static PlatErr take_value(const wchar_t *sub, const wchar_t *name, const wchar_t *saved_as, bool on) {
    wchar_t adv[300], own[300];
    if (test_root[0]) {
        swprintf(adv, 300, L"%ls\\%ls", test_root, sub);
        swprintf(own, 300, L"%ls\\DefaultFM", test_root);
    } else {
        swprintf(adv, 300, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\%ls", sub);
        wcscpy_s(own, 300, L"Software\\Conqueror\\DefaultFM");
    }
    DWORD before = 0, size = sizeof before;
    LSTATUS st = RegGetValueW(HKEY_CURRENT_USER, own, saved_as, RRF_RT_REG_DWORD, NULL, &before, &size);
    if (st != ERROR_SUCCESS && st != ERROR_FILE_NOT_FOUND) return (PlatErr)st;
    bool saved = st == ERROR_SUCCESS;
    if (saved == on) return PLAT_ERR_SUCCESS;

    DWORD now = 0;
    size = sizeof now;
    st = RegGetValueW(HKEY_CURRENT_USER, adv, name, RRF_RT_REG_DWORD, NULL, &now, &size);
    if (st != ERROR_SUCCESS && st != ERROR_FILE_NOT_FOUND) return (PlatErr)st;
    bool there = st == ERROR_SUCCESS;

    if (on) {   /* the saved copy first: without it there is no undo */
        before = there ? now : NONE_BEFORE;
        st = RegSetKeyValueW(HKEY_CURRENT_USER, own, saved_as, REG_DWORD, &before, sizeof before);
        if (st != ERROR_SUCCESS) return (PlatErr)st;
        DWORD one = 1;
        st = RegSetKeyValueW(HKEY_CURRENT_USER, adv, name, REG_DWORD, &one, sizeof one);
        if (st != ERROR_SUCCESS) RegDeleteKeyValueW(HKEY_CURRENT_USER, own, saved_as);
        return (PlatErr)st;
    }
    if (there && now == 1) {   /* another value is a later choice of the user: it stays */
        st = before == NONE_BEFORE ? RegDeleteKeyValueW(HKEY_CURRENT_USER, adv, name)
                                     : RegSetKeyValueW(HKEY_CURRENT_USER, adv, name, REG_DWORD, &before, sizeof before);
        if (st != ERROR_SUCCESS) return (PlatErr)st;   /* keep the saved copy: the undo can run again */
    }
    return (PlatErr)RegDeleteKeyValueW(HKEY_CURRENT_USER, own, saved_as);
}

PlatErr plat_fm_set_separate(bool on) { return take_value(L"Advanced", L"SeparateProcess", L"SeparateBefore", on); }
PlatErr plat_fm_set_autoplay_off(bool on) { return take_value(L"AutoplayHandlers", L"DisableAutoplay", L"AutoplayBefore", on); }
