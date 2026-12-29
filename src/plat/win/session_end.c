/* session_end.c: see plat_session.h. The hold is a subclass of the main window: Windows lets only a program with a visible window keep
 * the session, and the window of Bare stays as it is. */
#include <windows.h>
#include <commctrl.h>
#include <stdlib.h>

#include "../plat_session.h"

enum { HOLD_ID = 0x5348 };

/* tests/test_session_end.c puts a false function here. No test calls the real one. */
static BOOL WINAPI exit_real(UINT flags, DWORD reason) { return ExitWindowsEx(flags, reason); }
static BOOL (WINAPI *exit_windows)(UINT, DWORD) = exit_real;

static struct {
    HWND w;
    bool on, tried;
    PlatEnd how;
    void (*wake)(void);
} H;

static LRESULT CALLBACK hold_proc(HWND w, UINT m, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref) {
    (void)ref;
    if (m == WM_QUERYENDSESSION && H.on && plat_session_may_hold((uint64_t)(uint32_t)lp)) {
        H.tried = true;
        H.how = (uint32_t)lp & ENDSESSION_LOGOFF ? PLAT_END_SIGNOUT : PLAT_END_OFF;
        if (H.wake) H.wake();
        return FALSE;
    }
    if (m == WM_NCDESTROY) {
        RemoveWindowSubclass(w, hold_proc, id);
        H.w = NULL;
    }
    return DefSubclassProc(w, m, wp, lp);
}

static BOOL CALLBACK find_window(HWND w, LPARAM out) {
    if (!IsWindowVisible(w) || GetWindow(w, GW_OWNER)) return TRUE;
    *(HWND *)out = w;
    return FALSE;
}

static void hold_on(HWND w, const char *why, void (*wake)(void)) {
    wchar_t text[256];
    if (!MultiByteToWideChar(CP_UTF8, 0, why, -1, text, 256)) text[0] = 0;
    text[255] = 0;
    if (!SetWindowSubclass(w, hold_proc, HOLD_ID, 0)) return;
    H.w = w;
    H.on = true;
    H.wake = wake;
    ShutdownBlockReasonDestroy(w);
    ShutdownBlockReasonCreate(w, text);
}

void plat_session_hold(const char *why, void (*wake)(void)) {
    static char shown[256];
    if (!why) {
        if (H.on && H.w) ShutdownBlockReasonDestroy(H.w);
        H.on = false;
        shown[0] = 0;
        return;
    }
    if (H.on && H.w && !strncmp(shown, why, sizeof shown - 1)) return;
    HWND w = H.w;
    if (!w) EnumThreadWindows(GetCurrentThreadId(), find_window, (LPARAM)&w);
    if (!w) return;                                   /* no window yet: the next call */
    strncpy_s(shown, sizeof shown, why, _TRUNCATE);
    hold_on(w, why, wake);
}

bool plat_session_tried(PlatEnd *how) {
    if (!H.tried) return false;
    H.tried = false;
    if (how) *how = H.how;
    return true;
}

bool plat_session_is_ending(void) { return GetSystemMetrics(SM_SHUTTINGDOWN) != 0; }

bool plat_session_end(PlatEnd how) {
    if (plat_test_run()) return true;                 /* a hidden test never ends the session */
    HANDLE t;
    TOKEN_PRIVILEGES p = { .PrivilegeCount = 1 };
    if (how != PLAT_END_SIGNOUT) {
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &t)) return false;
        p.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        if (LookupPrivilegeValueW(NULL, L"SeShutdownPrivilege", &p.Privileges[0].Luid)) AdjustTokenPrivileges(t, FALSE, &p, 0, NULL, NULL);
        CloseHandle(t);
    }
    plat_session_hold(NULL, NULL);                    /* our own end must not wait for our own hold */
    UINT flags = how == PLAT_END_RESTART ? EWX_REBOOT : how == PLAT_END_SIGNOUT ? EWX_LOGOFF : EWX_POWEROFF;
    return exit_windows(flags, SHTDN_REASON_MAJOR_APPLICATION | SHTDN_REASON_FLAG_PLANNED) != 0;
}
