/* window.c: the place of the main window on the screen (plat_window.h). */
#include "win.h"

#include "../plat_window.h"

static BOOL CALLBACK find_main(HWND w, LPARAM out) {
    if (!IsWindowVisible(w) || GetWindow(w, GW_OWNER)) return TRUE;
    *(HWND *)out = w;
    return FALSE;
}

static HWND main_window(void) {
    HWND w = NULL;
    EnumThreadWindows(GetCurrentThreadId(), find_main, (LPARAM)&w);
    return w;
}

void plat_window_cursor(int *sx, int *sy) {
    POINT p = { 0, 0 };
    GetCursorPos(&p);
    *sx = p.x;
    *sy = p.y;
}

void plat_window_place(int sx, int sy, float lx, float ly) {
    HWND w = main_window();
    if (!w) return;
    if (IsZoomed(w)) ShowWindow(w, SW_RESTORE);
    RECT r;
    if (!GetWindowRect(w, &r)) return;
    float k = (float)GetDpiForWindow(w) / 96.0f;
    if (k <= 0) k = 1;
    int width = r.right - r.left, height = r.bottom - r.top;
    int x = sx - (int)(lx * k), y = sy - (int)(ly * k);
    /* keep the window on the work area of the monitor that holds the point */
    POINT p = { sx, sy };
    MONITORINFO mi = { .cbSize = sizeof mi };
    if (GetMonitorInfoW(MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST), &mi)) {
        RECT a = mi.rcWork;
        if (x + width > a.right) x = a.right - width;
        if (y + height > a.bottom) y = a.bottom - height;
        if (x < a.left) x = a.left;
        if (y < a.top) y = a.top;
    }
    SetWindowPos(w, NULL, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

bool plat_window_front(void) {
    HWND w = main_window();
    if (!w) return false;
    if (IsIconic(w)) ShowWindow(w, SW_RESTORE);
    if (GetForegroundWindow() == w) return true;
    /* While the user works in another program, Windows refuses SetForegroundWindow to a program that the user did
     * not just use (for example one that a background helper started). An empty mouse input (no move, no button)
     * makes this process the one that sent the last input. Do not attach to the input of the active window: when
     * the thread lets it go again, Windows can give the front back to that window. */
    INPUT none = { .type = INPUT_MOUSE };
    SendInput(1, &none, sizeof none);
    BringWindowToTop(w);
    if (SetForegroundWindow(w) && GetForegroundWindow() == w) return true;
    /* Windows still refused: it lets a window take the front while the Alt key is down. The Alt press goes to the
     * active program and the release comes to this window, so neither of them opens its menu. */
    INPUT alt[2] = { { .type = INPUT_KEYBOARD, .ki = { .wVk = VK_MENU } },
                     { .type = INPUT_KEYBOARD, .ki = { .wVk = VK_MENU, .dwFlags = KEYEVENTF_KEYUP } } };
    SendInput(1, &alt[0], sizeof alt[0]);
    SetForegroundWindow(w);
    SendInput(1, &alt[1], sizeof alt[1]);
    return GetForegroundWindow() == w;
}

static BOOL CALLBACK find_frame(HWND w, LPARAM out) {
    if (GetWindow(w, GW_OWNER) || !(GetWindowLongPtrW(w, GWL_STYLE) & WS_THICKFRAME)) return TRUE;
    *(HWND *)out = w;
    return FALSE;
}

void plat_window_own(int64_t owner) {
    HWND w = NULL, o = (HWND)(intptr_t)owner;
    EnumThreadWindows(GetCurrentThreadId(), find_frame, (LPARAM)&w);
    if (!w) return;
    if (o && !IsWindow(o)) o = NULL;
    if (o) SetWindowLongPtrW(w, GWLP_HWNDPARENT, (LONG_PTR)o);
    RECT r, a;
    POINT p;
    GetCursorPos(&p);
    MONITORINFO mi = { .cbSize = sizeof mi };
    HMONITOR m = o ? MonitorFromWindow(o, MONITOR_DEFAULTTONEAREST) : MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST);
    if (!GetWindowRect(w, &r) || !GetMonitorInfoW(m, &mi)) return;
    if (!o || IsIconic(o) || !GetWindowRect(o, &a)) a = mi.rcWork;
    int width = r.right - r.left, height = r.bottom - r.top;
    int x = (a.left + a.right - width) / 2, y = (a.top + a.bottom - height) / 2;
    if (x + width > mi.rcWork.right) x = mi.rcWork.right - width;
    if (y + height > mi.rcWork.bottom) y = mi.rcWork.bottom - height;
    if (x < mi.rcWork.left) x = mi.rcWork.left;
    if (y < mi.rcWork.top) y = mi.rcWork.top;
    SetWindowPos(w, NULL, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

/* F11: the window covers its whole monitor with no frame, or goes back to where it was. */
static struct { bool on; WINDOWPLACEMENT place; LONG_PTR style; } full;

bool plat_window_fullscreen_on(void) { return full.on; }

bool plat_window_fullscreen(void) {
    HWND w = main_window();
    if (!w) return full.on;
    if (!full.on) {
        MONITORINFO mi = { .cbSize = sizeof mi };
        full.place.length = sizeof full.place;
        if (!GetWindowPlacement(w, &full.place) || !GetMonitorInfoW(MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST), &mi))
            return false;
        full.style = GetWindowLongPtrW(w, GWL_STYLE);
        SetWindowLongPtrW(w, GWL_STYLE, full.style & ~(LONG_PTR)(WS_CAPTION | WS_THICKFRAME));
        RECT r = mi.rcMonitor;
        SetWindowPos(w, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
        full.on = true;
    } else {
        SetWindowLongPtrW(w, GWL_STYLE, full.style);
        SetWindowPlacement(w, &full.place);
        SetWindowPos(w, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        full.on = false;
    }
    return full.on;
}

/* The quit steps can wait for threads and helper processes. Windows does not hide an owned window with its owner,
 * so each visible window of the thread is hidden. The list is in Z order: an owned window comes before its owner. */
static BOOL CALLBACK hide_one(HWND w, LPARAM unused) {
    (void)unused;
    if (IsWindowVisible(w)) ShowWindow(w, SW_HIDE);
    return TRUE;
}

void plat_window_hide(void) { EnumThreadWindows(GetCurrentThreadId(), hide_one, 0); }

/* ---- a window of another program ---- */

#define MARK L"ConquerorDialog"

bool plat_window_hide_other(int64_t window) {
    HWND w = (HWND)(intptr_t)window;
    LONG_PTR ex = GetWindowLongPtrW(w, GWL_EXSTYLE);
    if (ex & WS_EX_LAYERED) return false;   /* the program uses the transparency itself */
    SetLastError(0);
    if (!SetWindowLongPtrW(w, GWL_EXSTYLE, ex | WS_EX_LAYERED) && GetLastError()) return false;
    if (SetPropW(w, MARK, (HANDLE)(intptr_t)1) && SetLayeredWindowAttributes(w, 0, 0, LWA_ALPHA)) return true;
    RemovePropW(w, MARK);
    SetWindowLongPtrW(w, GWL_EXSTYLE, ex);
    return false;
}

int plat_window_hidden(int64_t window) { return (int)(intptr_t)GetPropW((HWND)(intptr_t)window, MARK); }

void plat_window_give_back(int64_t window) {
    HWND w = (HWND)(intptr_t)window;
    if (!IsWindow(w) || plat_window_hidden(window) != 1) return;
    EnableWindow(w, TRUE);
    SetLayeredWindowAttributes(w, 0, 255, LWA_ALPHA);
    SetWindowLongPtrW(w, GWL_EXSTYLE, GetWindowLongPtrW(w, GWL_EXSTYLE) & ~(LONG_PTR)WS_EX_LAYERED);
    SetPropW(w, MARK, (HANDLE)(intptr_t)2);   /* the last step: the helper and the picker can both be here, and one can end */
    RedrawWindow(w, NULL, NULL, RDW_ERASE | RDW_INVALIDATE | RDW_FRAME | RDW_ALLCHILDREN);
}
