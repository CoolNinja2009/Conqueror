/* taskbar.c: the taskbar button of the main window and the sleep of the PC (plat_taskbar.h). */
#include "win.h"

#include <shobjidl.h>

#include "../plat_taskbar.h"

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

void plat_taskbar_progress(PlatTaskbar state, int permille) {
    static ITaskbarList3 *bar;
    static bool tried;
    static PlatTaskbar last;
    static int amount = -1;
    static HWND of;
    if (plat_test_run()) return;
    HWND w = main_window();
    if (!w || (state == last && permille == amount && w == of)) return;
    if (!tried) {
        tried = true;   /* the thread of the window has COM for drag and drop */
        if (FAILED(CoCreateInstance(&CLSID_TaskbarList, NULL, CLSCTX_INPROC_SERVER, &IID_ITaskbarList3, (void **)&bar))) bar = NULL;
        if (bar && FAILED(bar->lpVtbl->HrInit(bar))) { bar->lpVtbl->Release(bar); bar = NULL; }
    }
    if (!bar) return;
    static const TBPFLAG flags[] = { TBPF_NOPROGRESS, TBPF_INDETERMINATE, TBPF_NORMAL, TBPF_ERROR };
    bar->lpVtbl->SetProgressState(bar, w, flags[state]);
    if (state == PLAT_TASKBAR_NORMAL || state == PLAT_TASKBAR_ERROR)
        bar->lpVtbl->SetProgressValue(bar, w, (ULONGLONG)(permille < 0 ? 0 : permille > 1000 ? 1000 : permille), 1000);
    last = state;
    amount = permille;
    of = w;
}

void plat_taskbar_attention(void) {
    HWND w = main_window();
    if (plat_test_run() || !w || GetForegroundWindow() == w) return;
    FLASHWINFO f = { sizeof f, w, FLASHW_TRAY | FLASHW_TIMERNOFG, 2, 0 };
    FlashWindowEx(&f);
}

void plat_taskbar_keep_awake(bool on) {
    static bool now;
    if (on == now || plat_test_run()) return;
    now = on;
    SetThreadExecutionState(on ? ES_CONTINUOUS | ES_SYSTEM_REQUIRED : ES_CONTINUOUS);
}
