/* player_ipc.c: the external player's pipe, its windows and program checks (plat_player_ipc.h). */
#include "win.h"

#include <shlwapi.h>

#include "../plat_player_ipc.h"

bool plat_player_pipe_server(PlatFile *pipe, uint32_t *pid) {
    ULONG server = 0;
    if (!pipe || !GetNamedPipeServerProcessId(win_handle(pipe), &server)) return false;
    *pid = server;
    return true;
}

void plat_player_pipe_wait(const PlatChar *name, uint32_t ms) { WaitNamedPipeW(name, ms); }

bool plat_player_pipe_write(PlatFile *pipe, PlatEvent *io, const void *data, uint32_t n) {
    HANDLE h = win_handle(pipe);
    OVERLAPPED ov = { 0 };
    ov.hEvent = win_handle(io);
    DWORD put = 0;
    if (!WriteFile(h, data, n, NULL, &ov) && GetLastError() != ERROR_IO_PENDING) return false;
    return GetOverlappedResult(h, &ov, &put, TRUE) && put == n;
}

int plat_player_pipe_read(PlatFile *pipe, PlatEvent *io, PlatEvent *stop, void *buf, uint32_t cap) {
    HANDLE h = win_handle(pipe), ev = win_handle(io);
    OVERLAPPED ov = { 0 };
    ov.hEvent = ev;
    ResetEvent(ev);
    DWORD got = 0;
    if (!ReadFile(h, buf, cap, NULL, &ov) && GetLastError() != ERROR_IO_PENDING) return 0;
    HANDLE waits[2] = { ev, win_handle(stop) };
    DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
    if (w != WAIT_OBJECT_0) {
        CancelIoEx(h, &ov);
        GetOverlappedResult(h, &ov, &got, TRUE);
        return -1;
    }
    if (!GetOverlappedResult(h, &ov, &got, FALSE) || !got) return 0;
    return (int)got;
}

static BOOL CALLBACK close_window(HWND w, LPARAM pid) {
    DWORD owner = 0;
    GetWindowThreadProcessId(w, &owner);
    if (owner == (DWORD)pid && IsWindowVisible(w) && !GetWindow(w, GW_OWNER)) PostMessageW(w, WM_CLOSE, 0, 0);
    return TRUE;
}

void plat_player_close_windows(uint32_t pid) { EnumWindows(close_window, (LPARAM)pid); }

bool plat_player_is_program(const PlatChar *path) {
    DWORD type;
    return GetBinaryTypeW(path, &type) && (type == SCS_32BIT_BINARY || type == SCS_64BIT_BINARY);
}

bool plat_player_open_with(const PlatChar *ext, PlatChar *out, int cap) {
    DWORD n = (DWORD)cap;
    return SUCCEEDED(AssocQueryStringW(ASSOCF_INIT_IGNOREUNKNOWN, ASSOCSTR_EXECUTABLE, ext, L"open", out, &n));
}
