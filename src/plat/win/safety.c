/* safety.c: the Restart Manager, the Recycle Bin folders, shadow copies, the elevated helper and the cloud pin
 * state (plat_safety.h, docs/plans/m14-locked-files.md).
 *
 * rstrtmgr.dll, cldapi.dll and the object directory functions of ntdll.dll load at the first use, from System32
 * only, so Conqueror starts when one of them is missing. */
#include "win.h"
#include <restartmanager.h>
#include <sddl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "../plat_safety.h"

static HMODULE system_dll(const wchar_t *name) {
    HMODULE m = GetModuleHandleW(name);
    return m ? m : LoadLibraryExW(name, NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
}

static wchar_t *wdup(const wchar_t *s) {
    size_t n = wcslen(s) + 1;
    wchar_t *d = malloc(n * sizeof *d);
    if (d) memcpy(d, s, n * sizeof *d);
    return d;
}

/* Adds s to a malloc list. False when there is no memory. */
static bool list_add(PlatChar ***list, int *n, const wchar_t *s) {
    PlatChar **l = realloc(*list, (size_t)(*n + 1) * sizeof *l);
    if (!l) return false;
    *list = l;
    if (!(l[*n] = wdup(s))) return false;
    (*n)++;
    return true;
}

/* ---- the Restart Manager --------------------------------------------------------------------------------------- */

typedef DWORD(WINAPI *RmStartSessionFn)(DWORD *, DWORD, WCHAR[]);
typedef DWORD(WINAPI *RmEndSessionFn)(DWORD);
typedef DWORD(WINAPI *RmRegisterResourcesFn)(DWORD, UINT, LPCWSTR[], UINT, RM_UNIQUE_PROCESS[], UINT, LPCWSTR[]);
typedef DWORD(WINAPI *RmGetListFn)(DWORD, UINT *, UINT *, RM_PROCESS_INFO[], LPDWORD);
typedef DWORD(WINAPI *RmShutdownFn)(DWORD, ULONG, RM_WRITE_STATUS_CALLBACK);

static struct {
    bool tried;
    RmStartSessionFn start;
    RmEndSessionFn end;
    RmRegisterResourcesFn reg;
    RmGetListFn list;
    RmShutdownFn shutdown;
} Rm;

static bool rm_load(void) {
    if (!Rm.tried) {
        Rm.tried = true;
        HMODULE m = system_dll(L"rstrtmgr.dll");
        if (m) {
            Rm.start = (RmStartSessionFn)(void *)GetProcAddress(m, "RmStartSession");
            Rm.end = (RmEndSessionFn)(void *)GetProcAddress(m, "RmEndSession");
            Rm.reg = (RmRegisterResourcesFn)(void *)GetProcAddress(m, "RmRegisterResources");
            Rm.list = (RmGetListFn)(void *)GetProcAddress(m, "RmGetList");
            Rm.shutdown = (RmShutdownFn)(void *)GetProcAddress(m, "RmShutdown");
        }
    }
    if (!Rm.start || !Rm.end || !Rm.reg || !Rm.list || !Rm.shutdown) {
        SetLastError(ERROR_PROC_NOT_FOUND);
        return false;
    }
    return true;
}

static PlatLockerKind kind_of(RM_APP_TYPE t) {
    switch (t) {
    case RmMainWindow: case RmOtherWindow: return PLAT_LOCKER_WINDOW;
    case RmService: return PLAT_LOCKER_SERVICE;
    case RmExplorer: return PLAT_LOCKER_EXPLORER;
    case RmConsole: return PLAT_LOCKER_CONSOLE;
    case RmCritical: return PLAT_LOCKER_CRITICAL;
    default: return PLAT_LOCKER_OTHER;
    }
}

int plat_lockers(const PlatChar *const *paths, int n, PlatLocker *out, int cap) {
    if (!rm_load()) return -1;
    if (!paths || n <= 0) return 0;
    DWORD session;
    WCHAR key[CCH_RM_SESSION_KEY + 1] = { 0 };
    DWORD e = Rm.start(&session, 0, key);
    if (e) { SetLastError(e); return -1; }
    int found = -1;
    e = Rm.reg(session, (UINT)n, (LPCWSTR *)paths, 0, NULL, 0, NULL);
    UINT need = 0, have = 0;
    RM_PROCESS_INFO *info = NULL;
    DWORD reasons = 0;
    for (int tries = 0; !e && tries < 4; tries++) {
        e = Rm.list(session, &need, &have, info, &reasons);
        if (e == ERROR_MORE_DATA) {
            free(info);
            have = need + 4;
            info = calloc(have, sizeof *info);
            if (!info) { e = ERROR_NOT_ENOUGH_MEMORY; break; }
            e = 0;
            continue;
        }
        if (e) break;
        if (!info) have = 0;   /* the first call with no buffer: nobody uses the files */
        found = (int)have;
        DWORD self = GetCurrentProcessId();
        for (UINT i = 0; i < have && (int)i < cap && out; i++) {
            PlatLocker *l = &out[i];
            memset(l, 0, sizeof *l);
            l->pid = info[i].Process.dwProcessId;
            l->started = win_ft(info[i].Process.ProcessStartTime);
            l->kind = kind_of(info[i].ApplicationType);
            l->self = l->pid == self;
            WideCharToMultiByte(CP_UTF8, 0, info[i].strAppName, -1, l->name, (int)sizeof l->name, NULL, NULL);
            l->name[sizeof l->name - 1] = 0;
        }
        break;
    }
    free(info);
    Rm.end(session);
    if (found < 0) SetLastError(e ? e : ERROR_GEN_FAILURE);
    return found;
}

/* The same process: the id and the start time. */
static bool same_process(DWORD pid, uint64_t started) {
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return false;
    FILETIME c, x, k, u;
    bool same = GetProcessTimes(p, &c, &x, &k, &u) && win_ft(c) == started;
    CloseHandle(p);
    return same;
}

typedef struct FindWin { DWORD pid; HWND found; } FindWin;

static BOOL CALLBACK find_window(HWND h, LPARAM lp) {
    FindWin *f = (FindWin *)lp;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != f->pid || !IsWindowVisible(h) || GetWindow(h, GW_OWNER)) return TRUE;
    f->found = h;
    return FALSE;
}

bool plat_locker_front(uint32_t pid, uint64_t started) {
    if (!same_process(pid, started)) return false;
    FindWin f = { pid, NULL };
    EnumWindows(find_window, (LPARAM)&f);
    if (!f.found) return false;
    if (IsIconic(f.found)) ShowWindow(f.found, SW_RESTORE);
    return SetForegroundWindow(f.found) != 0;
}

uint32_t plat_locker_close(uint32_t pid, uint64_t started) {
    if (!rm_load()) return GetLastError();
    if (pid == GetCurrentProcessId()) return ERROR_ACCESS_DENIED;   /* never this process */
    DWORD session;
    WCHAR key[CCH_RM_SESSION_KEY + 1] = { 0 };
    DWORD e = Rm.start(&session, 0, key);
    if (e) return e;
    RM_UNIQUE_PROCESS p = { pid, win_to_ft(started) };
    e = Rm.reg(session, 0, NULL, 1, &p, 0, NULL);
    /* no RmForceShutdown: a program that refuses (unsaved work) stays open, and the result says so */
    if (!e) e = Rm.shutdown(session, 0, NULL);
    Rm.end(session);
    return e;
}

/* The processes of this session with one of the names. */
static int named_processes(const char *const *names, int n, DWORD *pids, bool *runs, int cap) {
    int found = 0;
    memset(runs, 0, (size_t)n * sizeof *runs);
    DWORD mine = 0, shell = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &mine);
    if (GetShellWindow()) GetWindowThreadProcessId(GetShellWindow(), &shell);   /* never the desktop and the taskbar */
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W e = { sizeof e };
    for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e)) {
        DWORD s = 0;
        if (e.th32ProcessID == GetCurrentProcessId() || e.th32ProcessID == shell || !ProcessIdToSessionId(e.th32ProcessID, &s) || s != mine) continue;
        char name[MAX_PATH * 3];
        if (!WideCharToMultiByte(CP_UTF8, 0, e.szExeFile, -1, name, sizeof name, NULL, NULL)) continue;
        size_t len = strlen(name), bare = len > 4 && !_stricmp(name + len - 4, ".exe") ? len - 4 : len;
        for (int i = 0; i < n; i++) {
            size_t k = strlen(names[i]);
            if ((k != len && k != bare) || _strnicmp(names[i], name, k)) continue;
            runs[i] = true;
            if (found < cap) pids[found++] = e.th32ProcessID;
            break;
        }
    }
    CloseHandle(snap);
    return found;
}

typedef struct CloseWins { const DWORD *pids; int n; } CloseWins;
static BOOL CALLBACK close_window(HWND w, LPARAM p) {
    const CloseWins *c = (const CloseWins *)p;
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    if (!IsWindowVisible(w) || GetWindow(w, GW_OWNER)) return TRUE;
    for (int i = 0; i < c->n; i++)
        if (c->pids[i] == pid) { PostMessageW(w, WM_CLOSE, 0, 0); break; }
    return TRUE;
}

int plat_apps_close(const char *const *names, int n, uint32_t wait_ms, PlatAtomic *stop) {
    enum { CAP = 512, TRY_MS = 6000 };
    DWORD *pids = malloc(CAP * sizeof *pids);
    bool *runs = calloc((size_t)(n > 0 ? n : 1), sizeof *runs);
    int left = 0;
    if (pids && runs && n > 0) {
        CloseWins c = { pids, named_processes(names, n, pids, runs, CAP) };
        if (c.n) EnumWindows(close_window, (LPARAM)&c);
        ULONGLONG t0 = GetTickCount64();
        bool asked = false;
        while ((c.n = named_processes(names, n, pids, runs, CAP)) > 0 && GetTickCount64() - t0 < wait_ms && !plat_atomic_get(stop)) {
            if (!asked && GetTickCount64() - t0 > TRY_MS && rm_load()) {   /* an app in the notification area has no window */
                asked = true;
                DWORD session;
                WCHAR key[CCH_RM_SESSION_KEY + 1] = { 0 };
                if (!Rm.start(&session, 0, key)) {
                    RM_UNIQUE_PROCESS *p = calloc((size_t)c.n, sizeof *p);
                    UINT np = 0;
                    for (int i = 0; p && i < c.n; i++) {
                        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pids[i]);
                        FILETIME a, b2, k, u;
                        if (h && GetProcessTimes(h, &a, &b2, &k, &u)) { p[np].dwProcessId = pids[i]; p[np++].ProcessStartTime = a; }
                        if (h) CloseHandle(h);
                    }
                    if (np && !Rm.reg(session, 0, NULL, np, p, 0, NULL)) Rm.shutdown(session, 0, NULL);   /* no force */
                    free(p);
                    Rm.end(session);
                }
            }
            Sleep(150);
        }
        for (int i = 0; i < n; i++) left += runs[i];
    }
    free(pids);
    free(runs);
    return left;
}

/* ---- the Recycle Bin folders ------------------------------------------------------------------------------------- */

int plat_recycle_bins(PlatChar ***out) {
    *out = NULL;
    int n = 0;
    HANDLE token = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return 0;
    BYTE buf[256];
    DWORD got = 0;
    wchar_t *sid = NULL;
    if (GetTokenInformation(token, TokenUser, buf, sizeof buf, &got))
        ConvertSidToStringSidW(((TOKEN_USER *)buf)->User.Sid, &sid);
    CloseHandle(token);
    if (!sid) return 0;
    UINT quiet = SetErrorMode(SEM_FAILCRITICALERRORS);
    DWORD drives = GetLogicalDrives();
    for (int d = 0; d < 26; d++) {
        if (!(drives & (1u << d))) continue;
        wchar_t root[4] = { (wchar_t)(L'A' + d), L':', L'\\', 0 };
        UINT type = GetDriveTypeW(root);
        if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE) continue;
        wchar_t dir[MAX_PATH];
        _snwprintf(dir, MAX_PATH, L"%ls$Recycle.Bin\\%ls", root, sid);
        dir[MAX_PATH - 1] = 0;
        DWORD a = GetFileAttributesW(dir);
        if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (!list_add(out, &n, dir)) break;
    }
    SetErrorMode(quiet);
    LocalFree(sid);
    return n;
}

int plat_recycle_list(const PlatChar *bin, PlatRecycledFn fn, void *user) { (void)bin; (void)fn; (void)user; return -1; }

void plat_recycle_changed(void) {
    /* SHUpdateRecycleBinIcon is in shell32 but not in the headers of our target version */
    HMODULE m = GetModuleHandleW(L"shell32.dll");
    void(WINAPI *update)(void) = m ? (void(WINAPI *)(void))(void *)GetProcAddress(m, "SHUpdateRecycleBinIcon") : NULL;
    if (update) update();
    LPITEMIDLIST bin = NULL;
    if (SUCCEEDED(SHGetSpecialFolderLocation(NULL, CSIDL_BITBUCKET, &bin)) && bin) {
        SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_IDLIST, bin, NULL);
        CoTaskMemFree(bin);
    }
}

/* ---- snapshots ------------------------------------------------------------------------------------------------- */

typedef struct NtUnicode { USHORT Length, MaximumLength; PWSTR Buffer; } NtUnicode;
typedef struct NtObjAttr {
    ULONG Length;
    HANDLE RootDirectory;
    NtUnicode *ObjectName;
    ULONG Attributes;
    PVOID SecurityDescriptor, SecurityQualityOfService;
} NtObjAttr;
typedef struct NtDirInfo { NtUnicode Name, TypeName; } NtDirInfo;
typedef LONG(NTAPI *NtOpenDirectoryObjectFn)(HANDLE *, ACCESS_MASK, NtObjAttr *);
typedef LONG(NTAPI *NtQueryDirectoryObjectFn)(HANDLE, PVOID, ULONG, BOOLEAN, BOOLEAN, ULONG *, ULONG *);
typedef LONG(NTAPI *NtCloseFn)(HANDLE);
#define DIRECTORY_QUERY_ 0x0001
#define STATUS_MORE_ENTRIES_ 0x00000105L

static DWORD volume_serial(const wchar_t *root) {
    DWORD serial = 0;
    if (!GetVolumeInformationW(root, NULL, 0, &serial, NULL, NULL, NULL, 0)) return 0;
    return serial;
}

int plat_snapshot_roots(const PlatChar *path, PlatChar *volume, int cap, PlatChar ***out) {
    *out = NULL;
    if (volume && cap) volume[0] = 0;
    wchar_t vol[MAX_PATH];
    const wchar_t *p = path;
    if (!wcsncmp(p, L"\\\\?\\", 4) && p[4] && p[5] == L':') p += 4;
    if (!GetVolumePathNameW(p, vol, MAX_PATH)) return 0;
    if (volume && cap > (int)wcslen(vol)) wcscpy(volume, vol);
    DWORD serial = volume_serial(vol);
    if (!serial) return 0;
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    NtOpenDirectoryObjectFn open_dir = nt ? (NtOpenDirectoryObjectFn)(void *)GetProcAddress(nt, "NtOpenDirectoryObject") : NULL;
    NtQueryDirectoryObjectFn query = nt ? (NtQueryDirectoryObjectFn)(void *)GetProcAddress(nt, "NtQueryDirectoryObject") : NULL;
    NtCloseFn nt_close = nt ? (NtCloseFn)(void *)GetProcAddress(nt, "NtClose") : NULL;
    if (!open_dir || !query || !nt_close) return 0;
    wchar_t name[] = L"\\Device";
    NtUnicode us = { (USHORT)(wcslen(name) * sizeof(wchar_t)), (USHORT)sizeof name, name };
    NtObjAttr oa = { sizeof oa, NULL, &us, 0x40 /* OBJ_CASE_INSENSITIVE */, NULL, NULL };
    HANDLE dir;
    if (open_dir(&dir, DIRECTORY_QUERY_, &oa) < 0) return 0;
    static const wchar_t prefix[] = L"HarddiskVolumeShadowCopy";
    const size_t pl = wcslen(prefix);
    ULONG context = 0, len = 0;
    BYTE *buf = malloc(64 * 1024);
    int n = 0;
    for (bool first = true; buf;) {
        LONG st = query(dir, buf, 64 * 1024, FALSE, first ? TRUE : FALSE, &context, &len);
        first = false;
        if (st < 0) break;
        for (NtDirInfo *e = (NtDirInfo *)buf; e->Name.Buffer; e++) {
            size_t nl = e->Name.Length / sizeof(wchar_t);
            if (nl <= pl || nl > 64 || _wcsnicmp(e->Name.Buffer, prefix, pl)) continue;
            wchar_t root[128];
            _snwprintf(root, 128, L"\\\\?\\GLOBALROOT\\Device\\%.*ls\\", (int)nl, e->Name.Buffer);
            root[127] = 0;
            if (volume_serial(root) == serial && !list_add(out, &n, root)) break;
        }
        if (st != STATUS_MORE_ENTRIES_) break;
    }
    free(buf);
    nt_close(dir);
    return n;
}

uint32_t plat_copy_version(const PlatChar *from, const PlatChar *to) {
    return CopyFileExW(from, to, NULL, NULL, NULL, COPY_FILE_FAIL_IF_EXISTS) ? 0 : GetLastError();
}

/* ---- the elevated helper --------------------------------------------------------------------------------------- */

uint32_t plat_run_elevated(const PlatChar *exe, const PlatChar *params, void *owner, uint32_t *exit_code) {
    if (exit_code) *exit_code = 0;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);   /* ShellExecuteEx wants COM */
    SHELLEXECUTEINFOW si = { sizeof si };
    si.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    si.hwnd = (HWND)owner;
    si.lpVerb = L"runas";
    si.lpFile = exe;
    si.lpParameters = params;
    si.nShow = SW_HIDE;
    DWORD e = 0;
    if (!ShellExecuteExW(&si)) e = GetLastError();
    else if (!si.hProcess) e = ERROR_GEN_FAILURE;
    else {
        WaitForSingleObject(si.hProcess, INFINITE);
        DWORD code = 0;
        if (!GetExitCodeProcess(si.hProcess, &code)) e = GetLastError();
        else if (exit_code) *exit_code = code;
        CloseHandle(si.hProcess);
    }
    CoUninitialize();
    return e;
}

PlatProc *plat_start_elevated(const PlatChar *exe, const PlatChar *params, void *owner, bool plain, uint32_t *err) {
    HRESULT com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    SHELLEXECUTEINFOW si = { sizeof si };
    si.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    si.hwnd = (HWND)owner;
    si.lpVerb = plain ? L"open" : L"runas";
    si.lpFile = exe;
    si.lpParameters = params;
    si.nShow = SW_HIDE;
    DWORD e = 0;
    PlatProc *p = NULL;
    if (!ShellExecuteExW(&si)) e = GetLastError();
    else if (!si.hProcess) e = ERROR_GEN_FAILURE;
    else if ((p = calloc(1, sizeof *p)) != NULL) {
        p->h = si.hProcess;
        p->pid = GetProcessId(si.hProcess);
    } else {
        CloseHandle(si.hProcess);   /* the helper ends by itself: no server takes its pipes */
        e = ERROR_NOT_ENOUGH_MEMORY;
    }
    if (SUCCEEDED(com)) CoUninitialize();
    if (err) *err = e;
    return p;
}

/* The pipe is in the no-wait mode until its client is there, so a test for the client never blocks. */
PlatFile *plat_admin_pipe(const PlatChar *name, bool host_reads) {
    (void)host_reads;   /* two directions: the end of a one-way pipe that only reads cannot change its wait mode below */
    HANDLE h = CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_NOWAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 1 << 16,
                                1 << 16, 0, NULL);
    return h == INVALID_HANDLE_VALUE ? NULL : win_file(h);
}

int plat_admin_pipe_ready(PlatFile *pipe, uint32_t pid) {
    if (!pipe) return -1;
    if (!ConnectNamedPipe(pipe->h, NULL)) {
        DWORD e = GetLastError();
        if (e == ERROR_PIPE_LISTENING) return 0;
        if (e != ERROR_PIPE_CONNECTED && e != ERROR_NO_DATA) return -1;   /* no data: the client came and went */
    } else {
        return 0;   /* the no-wait mode: the pipe now listens */
    }
    ULONG client = 0;
    if (!GetNamedPipeClientProcessId(pipe->h, &client) || client != pid) return -1;
    DWORD mode = PIPE_READMODE_BYTE | PIPE_WAIT;
    return SetNamedPipeHandleState(pipe->h, &mode, NULL, NULL) ? 1 : -1;
}

/* True when the process has the user of this process. */
static bool same_user(DWORD pid) {
    BYTE a[SECURITY_MAX_SID_SIZE + sizeof(TOKEN_USER)], b[SECURITY_MAX_SID_SIZE + sizeof(TOKEN_USER)];
    bool same = false;
    DWORD n = 0;
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid), theirs = NULL, mine = NULL;
    if (proc && OpenProcessToken(proc, TOKEN_QUERY, &theirs) && OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &mine) &&
        GetTokenInformation(theirs, TokenUser, a, sizeof a, &n) && GetTokenInformation(mine, TokenUser, b, sizeof b, &n))
        same = EqualSid(((TOKEN_USER *)a)->User.Sid, ((TOKEN_USER *)b)->User.Sid) != 0;
    if (mine) CloseHandle(mine);
    if (theirs) CloseHandle(theirs);
    if (proc) CloseHandle(proc);
    return same;
}

PlatFile *plat_admin_pipe_open(const PlatChar *name, bool host_reads) {
    if (wcsncmp(name, L"\\\\.\\pipe\\", 9)) { SetLastError(ERROR_INVALID_NAME); return NULL; }   /* never a file */
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE h = CreateFileW(name, host_reads ? GENERIC_WRITE : GENERIC_READ, 0, &sa, OPEN_EXISTING,
                           SECURITY_SQOS_PRESENT | SECURITY_ANONYMOUS, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    ULONG server = 0;
    if (!GetNamedPipeServerProcessId(h, &server) || !same_user(server)) {
        CloseHandle(h);
        SetLastError(ERROR_ACCESS_DENIED);
        return NULL;
    }
    return win_file(h);
}

bool plat_is_elevated(void) {
    HANDLE token = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION te = { 0 };
    DWORD got = 0;
    bool yes = GetTokenInformation(token, TokenElevation, &te, sizeof te, &got) && te.TokenIsElevated;
    CloseHandle(token);
    return yes;
}

/* ---- cloud files ----------------------------------------------------------------------------------------------- */

/* The cloud files API (cldapi.h), declared here: the SDK header needs a newer target version than ours. */
typedef enum { CF_PIN_STATE_UNSPECIFIED_ = 0, CF_PIN_STATE_PINNED_ = 1, CF_PIN_STATE_UNPINNED_ = 2 } CfPin;
#define CF_SET_PIN_FLAG_RECURSE_ 0x1
#define CF_SYNC_ROOT_INFO_BASIC_ 0
typedef HRESULT(WINAPI *CfGetSyncRootInfoByPathFn)(LPCWSTR, int, PVOID, DWORD, DWORD *);
typedef HRESULT(WINAPI *CfSetPinStateFn)(HANDLE, int, int, OVERLAPPED *);

static struct {
    bool tried;
    CfGetSyncRootInfoByPathFn root_info;
    CfSetPinStateFn set_pin;
} Cf;

static bool cf_load(void) {
    if (!Cf.tried) {
        Cf.tried = true;
        HMODULE m = system_dll(L"cldapi.dll");
        if (m) {
            Cf.root_info = (CfGetSyncRootInfoByPathFn)(void *)GetProcAddress(m, "CfGetSyncRootInfoByPath");
            Cf.set_pin = (CfSetPinStateFn)(void *)GetProcAddress(m, "CfSetPinState");
        }
    }
    return Cf.root_info && Cf.set_pin;
}

static bool cloud_root_ask(const wchar_t *path) {
    BYTE info[1024];   /* CF_SYNC_ROOT_BASIC_INFO: an id and a variable-length identity */
    DWORD got = 0;
    HRESULT hr = Cf.root_info(path, CF_SYNC_ROOT_INFO_BASIC_, info, sizeof info, &got);
    if (FAILED(hr) && hr != HRESULT_FROM_WIN32(ERROR_MORE_DATA)) return false;
    /* the roots of instant files and of seeds ("Conqueror", "Conqueror Seeds") are no cloud: all is on this PC */
    struct { DWORD status; WCHAR name[256], version[256]; } who = { 0 };         /* CF_SYNC_ROOT_PROVIDER_INFO */
    return FAILED(Cf.root_info(path, 2 /* CF_SYNC_ROOT_INFO_PROVIDER */, &who, sizeof who, &got)) || wcsncmp(who.name, L"Conqueror", 9);
}

/* CfGetSyncRootInfoByPath of Windows (10.0.26300) opens the own process and does not close that handle, in each call. Thus the
 * answers for the folders used last stay here for some minutes, and the visits of the same folders do not add handles. */
bool plat_cloud_root(const PlatChar *path) {
    enum { KEEP = 64, KEEP_MS = 5 * 60 * 1000 };
    static struct { wchar_t *path; ULONGLONG at; bool in; } known[KEEP];
    static int next;
    static SRWLOCK lock = SRWLOCK_INIT;
    if (!path || !path[0] || !cf_load()) return false;
    const ULONGLONG now = GetTickCount64();
    AcquireSRWLockExclusive(&lock);
    int i = 0;
    while (i < KEEP && !(known[i].path && !wcscmp(known[i].path, path))) i++;
    const bool have = i < KEEP && now - known[i].at < KEEP_MS;
    bool in = have && known[i].in;
    ReleaseSRWLockExclusive(&lock);
    if (have) return in;
    in = cloud_root_ask(path);           /* without the lock: a network folder can take seconds */
    wchar_t *copy = _wcsdup(path);
    if (!copy) return in;
    AcquireSRWLockExclusive(&lock);
    for (i = 0; i < KEEP && !(known[i].path && !wcscmp(known[i].path, path)); i++) {}
    if (i == KEEP) { i = next; next = (next + 1) % KEEP; }
    free(known[i].path);
    known[i].path = copy;
    known[i].at = now;
    known[i].in = in;
    ReleaseSRWLockExclusive(&lock);
    return in;
}

uint32_t plat_cloud_pin(const PlatChar *path, bool keep) {
    if (!cf_load()) return ERROR_PROC_NOT_FOUND;
    /* CfSetPinState also sets the attribute of a file outside a sync root, where no provider acts on it */
    if (!plat_cloud_root(path)) return 376;   /* ERROR_CLOUD_FILE_NOT_IN_SYNC_ROOT */
    DWORD a = GetFileAttributesW(path);
    if (a == INVALID_FILE_ATTRIBUTES) return GetLastError();
    bool dir = (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
    /* attribute access only: the open does not download the file */
    HANDLE h = CreateFileW(path, FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE |
                           FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_FLAG_OPEN_REPARSE_POINT | (dir ? FILE_FLAG_BACKUP_SEMANTICS : 0), NULL);
    if (h == INVALID_HANDLE_VALUE) return GetLastError();
    HRESULT hr = Cf.set_pin(h, keep ? CF_PIN_STATE_PINNED_ : CF_PIN_STATE_UNPINNED_, dir ? CF_SET_PIN_FLAG_RECURSE_ : 0, NULL);
    CloseHandle(h);
    if (SUCCEEDED(hr)) return 0;
    return HRESULT_FACILITY(hr) == FACILITY_WIN32 ? (uint32_t)HRESULT_CODE(hr) : (uint32_t)hr;
}
