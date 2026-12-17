/* ui.c: the UI's requests to the system outside its window, on Windows (plat_ui.h). */
#include "win.h"

#include <ole2.h>
#include <shellapi.h>

#include "../plat_ui.h"

static HRESULT ole_result = E_FAIL;

void plat_ui_thread_begin(void) {
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    ole_result = OleInitialize(NULL);
}

void plat_ui_thread_end(void) {
    if (SUCCEEDED(ole_result)) OleUninitialize();
    CoUninitialize();
}

void *plat_ui_owner(void) { return GetActiveWindow(); }

bool plat_ui_shell_open(const PlatChar *verb, const PlatChar *file, const PlatChar *args, const PlatChar *dir, bool owned) {
    return (INT_PTR)ShellExecuteW(owned ? GetActiveWindow() : NULL, verb, file, args, dir, SW_SHOWNORMAL) > 32;
}

bool plat_ui_mouse_button_held(void) {
    return (GetAsyncKeyState(VK_LBUTTON) & 0x8000) || (GetAsyncKeyState(VK_RBUTTON) & 0x8000);
}

bool plat_ui_menu_key_held(void) {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId() && (GetAsyncKeyState(VK_APPS) & 0x8000);
}

bool plat_ui_display_name(const PlatChar *path, PlatChar *out, int cap) {
    SHFILEINFOW fi;
    memset(&fi, 0, sizeof fi);
    if (cap <= 0 || !SHGetFileInfoW(path, 0, &fi, sizeof fi, SHGFI_DISPLAYNAME) || !fi.szDisplayName[0]) return false;
    wcsncpy(out, fi.szDisplayName, (size_t)cap - 1);
    out[cap - 1] = 0;
    return true;
}
