/* explorer.c: the process of the taskbar (plat_explorer.h, docs/plans/m26-explorer-relief.md, section 5.2). */
#include "win.h"
#include "../plat_explorer.h"

#include <psapi.h>
#include <restartmanager.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <wchar.h>

/* PROCESS_MEMORY_COUNTERS_EX2 of newer SDKs. Windows 11 22H2 and later fill it. */
typedef struct Counters {
    DWORD cb, faults;
    SIZE_T peak_ws, ws, qpp, qp, qpnp, qnp, pagefile, peak_pagefile, private_bytes, private_ws;
    ULONG64 shared_commit;
} Counters;

static DWORD shell_pid(void) {
    DWORD pid = 0;
    HWND w = GetShellWindow();
    if (w) GetWindowThreadProcessId(w, &pid);
    return pid;
}

/* The desktop and the taskbar are there. */
static bool shell_ready(void) { return shell_pid() && FindWindowW(L"Shell_TrayWnd", NULL); }

static int64_t age_of(HANDLE p) {
    FILETIME start, end, kernel, user, now;
    if (!GetProcessTimes(p, &start, &end, &kernel, &user)) return 0;
    GetSystemTimeAsFileTime(&now);
    uint64_t a = win_ft(start), b = win_ft(now);
    return b > a ? (int64_t)((b - a) / 10000000) : 0;
}

bool plat_explorer_read(PlatExplorer *out) {
    memset(out, 0, sizeof *out);
    DWORD pid = shell_pid();
    HANDLE p = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : NULL;
    if (!p) return false;
    out->pid = pid;
    Counters c = { .cb = sizeof c };
    bool ok = GetProcessMemoryInfo(p, (PROCESS_MEMORY_COUNTERS *)&c, sizeof c) != 0;
    if (ok) { out->ram = c.private_ws; out->bytes = c.private_bytes; }
    else {
        PROCESS_MEMORY_COUNTERS_EX old = { .cb = sizeof old };
        ok = GetProcessMemoryInfo(p, (PROCESS_MEMORY_COUNTERS *)&old, sizeof old) != 0;
        out->bytes = old.PrivateUsage;
    }
    DWORD handles = 0;
    if (GetProcessHandleCount(p, &handles)) out->handles = handles;
    FILETIME start, end, kernel, user;
    if (GetProcessTimes(p, &start, &end, &kernel, &user)) out->cpu_ms = (win_ft(kernel) + win_ft(user)) / 10000;
    out->age = age_of(p);
    CloseHandle(p);
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W e = { .dwSize = sizeof e };
        for (BOOL more = Process32FirstW(snap, &e); more; more = Process32NextW(snap, &e))
            if (e.th32ProcessID == pid) { out->threads = e.cntThreads; break; }
        CloseHandle(snap);
    }
    return ok;
}

static BOOL CALLBACK window_look(HWND h, LPARAM lp) {
    PlatExplorerNow *now = (PlatExplorerNow *)lp;
    wchar_t cls[64];
    if (!IsWindowVisible(h) || !GetClassNameW(h, cls, 64)) return TRUE;
    if (!wcscmp(cls, L"OperationStatusWindow")) now->copy_window = true;
    else if (!wcscmp(cls, L"CabinetWClass") || !wcscmp(cls, L"ExploreWClass")) now->folder_window = true;
    return TRUE;
}

bool plat_explorer_now(PlatExplorerNow *out) {
    memset(out, 0, sizeof *out);
    DWORD pid = shell_pid();
    HANDLE p = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : NULL;
    if (!p) return false;
    IO_COUNTERS a = { 0 }, b = { 0 };
    bool ok = GetProcessIoCounters(p, &a) != 0;
    if (ok) {
        Sleep(2000);
        ok = GetProcessIoCounters(p, &b) != 0;
    }
    if (ok) out->io = b.ReadTransferCount - a.ReadTransferCount + b.WriteTransferCount - a.WriteTransferCount;
    CloseHandle(p);
    QUERY_USER_NOTIFICATION_STATE s;
    if (!ok || FAILED(SHQueryUserNotificationState(&s))) return false;
    out->screen_free = s == QUNS_NOT_PRESENT || s == QUNS_ACCEPTS_NOTIFICATIONS || s == QUNS_QUIET_TIME;
    EnumWindows(window_look, (LPARAM)out);
    return true;
}

static bool elevated(void) {
    HANDLE t;
    TOKEN_ELEVATION e = { 0 };
    DWORD n;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) return true;
    bool yes = !GetTokenInformation(t, TokenElevation, &e, sizeof e, &n) || e.TokenIsElevated;
    CloseHandle(t);
    return yes;
}

/* Waits until the shell is there, up to ms. */
static bool wait_ready(int ms) {
    for (int i = 0; i < ms; i += 100) {
        if (shell_ready()) return true;
        Sleep(100);
    }
    return shell_ready();
}

static void start_shell(void) {
    wchar_t exe[MAX_PATH], win[MAX_PATH];
    if (!GetWindowsDirectoryW(win, MAX_PATH - 20)) return;
    swprintf(exe, MAX_PATH, L"%ls\\explorer.exe", win);
    STARTUPINFOW si = { .cb = sizeof si };
    PROCESS_INFORMATION pi;
    if (CreateProcessW(exe, NULL, NULL, NULL, FALSE, 0, NULL, win, &si, &pi)) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
}

typedef DWORD(WINAPI *RmStartFn)(DWORD *, DWORD, WCHAR[]);
typedef DWORD(WINAPI *RmEndFn)(DWORD);
typedef DWORD(WINAPI *RmRegisterFn)(DWORD, UINT, LPCWSTR[], UINT, RM_UNIQUE_PROCESS[], UINT, LPCWSTR[]);
typedef DWORD(WINAPI *RmShutdownFn)(DWORD, ULONG, RM_WRITE_STATUS_CALLBACK);
typedef DWORD(WINAPI *RmRestartFn)(DWORD, DWORD, RM_WRITE_STATUS_CALLBACK);

PlatErr plat_explorer_restart(bool force) {
    if (elevated()) return PLAT_ERR_ACCESS_DENIED;
    HANDLE one = CreateMutexW(NULL, FALSE, L"Local\\ConquerorExplorerRestart");
    if (!one) return (PlatErr)GetLastError();
    DWORD w = WaitForSingleObject(one, 0);
    if (w != WAIT_OBJECT_0 && w != WAIT_ABANDONED) { CloseHandle(one); return PLAT_ERR_BUSY; }

    PlatErr err = PLAT_ERR_SUCCESS;
    DWORD pid = shell_pid();
    HANDLE p = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE | (force ? PROCESS_TERMINATE : 0), FALSE, pid) : NULL;
    if (pid && !p) err = (PlatErr)GetLastError();
    HMODULE m = p ? LoadLibraryExW(L"rstrtmgr.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32) : NULL;
    DWORD session = 0;
    bool rm = false;
    RmEndFn rm_end = NULL;
    RmRestartFn rm_restart = NULL;
    if (m) {
        RmStartFn rm_start = (RmStartFn)(void *)GetProcAddress(m, "RmStartSession");
        RmRegisterFn rm_register = (RmRegisterFn)(void *)GetProcAddress(m, "RmRegisterResources");
        RmShutdownFn rm_shutdown = (RmShutdownFn)(void *)GetProcAddress(m, "RmShutdown");
        rm_end = (RmEndFn)(void *)GetProcAddress(m, "RmEndSession");
        rm_restart = (RmRestartFn)(void *)GetProcAddress(m, "RmRestart");
        WCHAR key[CCH_RM_SESSION_KEY + 1] = { 0 };
        FILETIME end, kernel, user;
        RM_UNIQUE_PROCESS it = { .dwProcessId = pid };
        rm = rm_start && rm_register && rm_shutdown && rm_end && rm_restart && GetProcessTimes(p, &it.ProcessStartTime, &end, &kernel, &user) &&
             rm_start(&session, 0, key) == ERROR_SUCCESS;
        if (rm && rm_register(session, 0, NULL, 1, &it, 0, NULL) == ERROR_SUCCESS) rm_shutdown(session, 0, NULL);   /* 0: it can refuse */
    }
    if (p && WaitForSingleObject(p, 10000) == WAIT_TIMEOUT) {
        /* The taskbar can be gone while the process still ends. Then the user has no desktop, and a new one must not start next to the old
         * process (its taskbar didn't answer in a test), so the old process must end. */
        bool gone = !FindWindowW(L"Shell_TrayWnd", NULL);
        if (gone && !force) {
            CloseHandle(p);
            p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE | PROCESS_TERMINATE, FALSE, pid);
        }
        if (!gone && !force) err = PLAT_ERR_TIMEOUT;
        else if (p && WaitForSingleObject(p, gone ? 5000 : 0) == WAIT_TIMEOUT) {
            TerminateProcess(p, 1);              /* with 1, Windows starts the shell again by itself */
            WaitForSingleObject(p, 5000);
        }
    }
    if (p) CloseHandle(p);
    if (rm) {
        if (!shell_ready()) rm_restart(session, 0, NULL);
        rm_end(session);
    }
    if (m) FreeLibrary(m);
    if (!err) {
        bool back = wait_ready(5000);
        for (int i = 0; i < 2 && !back; i++) {
            start_shell();
            back = wait_ready(15000);
        }
        if (!back) err = PLAT_ERR_NOT_READY;
    }
    ReleaseMutex(one);
    CloseHandle(one);
    return err;
}
