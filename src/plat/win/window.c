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

void plat_window_front(void) {
    HWND w = main_window();
    if (!w) return;
    if (IsIconic(w)) ShowWindow(w, SW_RESTORE);
    SetForegroundWindow(w);
}
