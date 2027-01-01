/* win.h: shared by the Windows implementation of the platform layer (src/plat/win/). Only files in src/plat/
 * include it. */
#ifndef CONQUEROR_PLAT_WIN_H
#define CONQUEROR_PLAT_WIN_H

#include <windows.h>
#include <objbase.h>

#include "../plat.h"

bool clip_private_text(const wchar_t *text);   /* clip.c: the clipboard of a hidden test */

/* Each object that can be waited for starts with its handle, so plat_wait_any reads the handle of any of them. */
typedef struct WinObj { HANDLE h; } WinObj;
struct PlatFile   { HANDLE h; };
struct PlatEvent  { HANDLE h; };
struct PlatThread { HANDLE h; };
struct PlatProc   { HANDLE h; HANDLE thread; HANDLE job; DWORD pid; };

/* The handle of an object (INVALID_HANDLE_VALUE for NULL), and a new object for a handle (NULL for
 * INVALID_HANDLE_VALUE or NULL; the object owns the handle). */
static inline HANDLE win_handle(const void *o) { return o ? ((const WinObj *)o)->h : INVALID_HANDLE_VALUE; }
PlatFile  *win_file(HANDLE h);
PlatEvent *win_event(HANDLE h);
/* Frees the object but keeps the handle open (when the handle goes to another owner). */
HANDLE     win_file_release(PlatFile *f);

/* The main window of this thread, or NULL before it shows. The window of a file dialog belongs to a window of the app that asked
 * (plat_window_own), so an owner in a different thread is allowed. A window that this thread owns is a menu or a popup. */
static inline BOOL CALLBACK win_main_one(HWND w, LPARAM out) {
    HWND owner = GetWindow(w, GW_OWNER);
    if (!IsWindowVisible(w) || (owner && GetWindowThreadProcessId(owner, NULL) == GetCurrentThreadId())) return TRUE;
    *(HWND *)out = w;
    return FALSE;
}
static inline HWND win_main_window(void) {
    HWND w = NULL;
    EnumThreadWindows(GetCurrentThreadId(), win_main_one, (LPARAM)&w);
    return w;
}

/* A file time as one number, and back. */
static inline uint64_t win_ft(FILETIME ft) { return ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime; }
static inline FILETIME win_to_ft(uint64_t t) { FILETIME f = { (DWORD)t, (DWORD)(t >> 32) }; return f; }

#endif
