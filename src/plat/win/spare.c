/* spare.c: the process that is ready before the user starts Conqueror (plat_spare.h).
 *
 * The spare has a window of the class ConquerorSpare that never shows. While the spare gets ready the title is empty, so only
 * plat_spare_quit finds it. Then the title is a hash of the program file, the environment and the
 * rights, so a start finds only a spare that would do the same as the start itself. The command line comes with WM_COPYDATA. */
#include "win.h"

#include <stdio.h>
#include <wchar.h>

#include "../plat_proc.h"
#include "../plat_spare.h"

#define CLASS_NAME L"ConquerorSpare"
#define MAGIC 0x43515350u

typedef struct Call { FILETIME began; wchar_t dir[1024]; wchar_t line[8192]; } Call;

static struct {
    HANDLE mutex;
    HWND window;
    bool taken, quit;
    Call call;
} S;

static bool starts(const wchar_t *s, const wchar_t *with) { return !_wcsnicmp(s, with, wcslen(with)); }

static uint64_t mix(uint64_t h, const wchar_t *s) {
    for (; *s; s++) h = (h ^ *s) * 1099511628211ull;
    return (h ^ 0xFFFF) * 1099511628211ull;
}

static bool admin(void) {
    HANDLE t;
    TOKEN_ELEVATION e = { 0 };
    DWORD n;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) return false;
    GetTokenInformation(t, TokenElevation, &e, sizeof e, &n);
    CloseHandle(t);
    return e.TokenIsElevated != 0;
}

/* False: this process must not use a spare. A capture or a test plays its own clock and events. */
static bool make_key(wchar_t out[24]) {
    static const wchar_t *const never[] = { L"BARE_TEST", L"BARE_CAPTURE", L"BARE_RECORD", L"BARE_EVENTS", L"BARE_FIXED_DT", L"BARE_GPU_DEBUG", L"CONQUEROR_APPEARANCE",
                                            L"CONQUEROR_NO_SPARE" };
    wchar_t exe[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH * 2);
    if (!n || n >= MAX_PATH * 2 || admin()) return false;
    uint64_t h = 14695981039346656037ull;
    CharLowerBuffW(exe, n);
    h = mix(h, exe);
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (GetFileAttributesExW(exe, GetFileExInfoStandard, &a))   /* an update of the file never uses a spare of the old one */
        h = (h ^ a.ftLastWriteTime.dwLowDateTime ^ ((uint64_t)a.ftLastWriteTime.dwHighDateTime << 32) ^ a.nFileSizeLow) * 1099511628211ull;
    wchar_t *env = GetEnvironmentStringsW();
    bool ok = env != NULL;
    for (const wchar_t *e = env; e && *e; e += wcslen(e) + 1) {
        if (!starts(e, L"CONQUEROR_") && !starts(e, L"BARE_") && !starts(e, L"SPLORER_")) continue;
        for (size_t i = 0; i < ARRAYSIZE(never); i++) if (starts(e, never[i])) ok = false;
        h = mix(h, e);
    }
    if (env) FreeEnvironmentStringsW(env);
    swprintf(out, 24, L"%016llx", (unsigned long long)h);
    return ok;
}

bool plat_spare_hand(void) {
    static const wchar_t *const window[] = { L"--fm", L"--take-tab", L"--open", L"--disks", L"--job", L"--download" };
    wchar_t key[24];
    /* The first argument, without plat_args: that loads shell32, and this process must end in a few milliseconds. */
    const wchar_t *a1 = GetCommandLineW();
    if (*a1 == L'"') { a1 = wcschr(a1 + 1, L'"'); a1 = a1 ? a1 + 1 : L""; }
    else while (*a1 && *a1 != L' ' && *a1 != L'\t') a1++;
    while (*a1 == L' ' || *a1 == L'\t') a1++;
    if (*a1 == L'"') a1++;
    size_t len = wcscspn(a1, L" \t\"");
    bool usual = *a1 != L'-';
    for (size_t i = 0; !usual && i < ARRAYSIZE(window); i++) usual = len == wcslen(window[i]) && !wcsncmp(a1, window[i], len);
    if (!usual || !make_key(key)) return false;   /* the other options show no main window */
    HWND w = FindWindowW(CLASS_NAME, key);
    if (!w) return false;
    static Call c;
    FILETIME a, b, d;
    const wchar_t *line = GetCommandLineW();
    if (wcslen(line) >= ARRAYSIZE(c.line)) return false;
    wcscpy_s(c.line, ARRAYSIZE(c.line), line);
    DWORD n = GetCurrentDirectoryW(ARRAYSIZE(c.dir), c.dir);
    if (!n || n >= ARRAYSIZE(c.dir)) return false;
    GetProcessTimes(GetCurrentProcess(), &c.began, &a, &b, &d);
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    AllowSetForegroundWindow(pid);   /* the user started this process, so it can give the front away */
    COPYDATASTRUCT data = { .dwData = MAGIC, .cbData = (DWORD)(offsetof(Call, line) + (wcslen(c.line) + 1) * sizeof(wchar_t)), .lpData = &c };
    DWORD_PTR took = 0;
    return SendMessageTimeoutW(w, WM_COPYDATA, 0, (LPARAM)&data, SMTO_ABORTIFHUNG | SMTO_BLOCK, 1000, &took) && took == MAGIC;
}

static LRESULT CALLBACK spare_proc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_COPYDATA: {
        const COPYDATASTRUCT *d = (const COPYDATASTRUCT *)lp;
        if (S.taken || S.quit || d->dwData != MAGIC || d->cbData <= offsetof(Call, line) || d->cbData > sizeof S.call) return 0;
        memcpy(&S.call, d->lpData, d->cbData);
        S.call.dir[ARRAYSIZE(S.call.dir) - 1] = 0;
        S.call.line[(d->cbData - offsetof(Call, line)) / sizeof(wchar_t) - 1] = 0;
        S.taken = true;
        return MAGIC;
    }
    case WM_CLOSE: S.quit = true; return 0;
    case WM_QUERYENDSESSION: return TRUE;
    case WM_ENDSESSION: if (wp) S.quit = true; return 0;
    case WM_POWERBROADCAST: if (wp == PBT_APMRESUMEAUTOMATIC) S.quit = true; return TRUE;   /* the device can be lost: the next start makes a new spare */
    }
    return DefWindowProcW(w, m, wp, lp);
}

static bool make_window(void) {
    WNDCLASSW wc = { .lpfnWndProc = spare_proc, .hInstance = GetModuleHandleW(NULL), .lpszClassName = CLASS_NAME };
    if (RegisterClassW(&wc)) S.window = CreateWindowExW(WS_EX_TOOLWINDOW, CLASS_NAME, L"", WS_POPUP, 0, 0, 0, 0, NULL, NULL, wc.hInstance, NULL);
    return S.window != NULL;
}

bool plat_spare_told_to_quit(void) {        /* its title stays empty, so no start gives it a command line */
    MSG m;
    if (!S.window) make_window();
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
    return S.quit;
}

bool plat_spare_claim(void) {
    wchar_t key[24], name[64];
    if (!make_key(key)) return false;
    swprintf(name, ARRAYSIZE(name), L"Local\\ConquerorSpare-%ls", key);
    S.mutex = CreateMutexW(NULL, FALSE, name);
    if (S.mutex && GetLastError() != ERROR_ALREADY_EXISTS) {
        if (make_window()) return true;
    }
    if (S.mutex) CloseHandle(S.mutex);
    S.mutex = NULL;
    return false;
}

bool plat_spare_wait(void) {
    wchar_t key[24];
    if (!S.window || !make_key(key)) return false;
    SetPriorityClass(GetCurrentProcess(), NORMAL_PRIORITY_CLASS);   /* plat_spare_start made it lower for the setup */
    SetWindowTextW(S.window, key);
    MSG m;
    while (!S.taken && !S.quit) {
        /* SendMessage calls spare_proc inside of this wait, without a message in the queue */
        MsgWaitForMultipleObjectsEx(0, NULL, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
            if (m.message == WM_QUIT) S.quit = true;
            DispatchMessageW(&m);
        }
    }
    DestroyWindow(S.window);
    UnregisterClassW(CLASS_NAME, GetModuleHandleW(NULL));
    CloseHandle(S.mutex);   /* the next spare can start */
    S.mutex = NULL;
    if (!S.taken) return false;
    plat_args_set(S.call.line);
    SetCurrentDirectoryW(S.call.dir);
    return true;
}

uint64_t plat_spare_began(void) {
    return S.taken ? ((uint64_t)S.call.began.dwHighDateTime << 32) | S.call.began.dwLowDateTime : 0;
}

void plat_spare_start(void) {
    wchar_t key[24], exe[MAX_PATH * 2], line[MAX_PATH * 2 + 16], dir[MAX_PATH];
    if (!make_key(key) || FindWindowW(CLASS_NAME, key) || !GetModuleFileNameW(NULL, exe, MAX_PATH * 2)) return;
    swprintf(line, ARRAYSIZE(line), L"\"%ls\" --spare", exe);
    if (!GetSystemDirectoryW(dir, MAX_PATH)) return;   /* its current folder must not hold a folder of the user */
    STARTUPINFOW si = { .cb = sizeof si };
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(exe, line, NULL, NULL, FALSE, BELOW_NORMAL_PRIORITY_CLASS, NULL, dir, &si, &pi)) return;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
}

static BOOL CALLBACK quit_one(HWND w, LPARAM lp) {
    wchar_t name[32], path[MAX_PATH * 2];
    DWORD pid = 0, n = MAX_PATH * 2;
    if (!GetClassNameW(w, name, 32) || wcscmp(name, CLASS_NAME)) return TRUE;
    GetWindowThreadProcessId(w, &pid);
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
    if (!p) return TRUE;
    if (QueryFullProcessImageNameW(p, 0, path, &n) && !_wcsicmp(path, (const wchar_t *)lp)) {
        PostMessageW(w, WM_CLOSE, 0, 0);
        WaitForSingleObject(p, 3000);   /* the program file is free then */
    }
    CloseHandle(p);
    return TRUE;
}

void plat_spare_quit(void) {
    wchar_t exe[MAX_PATH * 2];
    if (GetModuleFileNameW(NULL, exe, MAX_PATH * 2)) EnumWindows(quit_one, (LPARAM)exe);
}
