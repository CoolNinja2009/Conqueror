/* mpvlib.c: see mpvlib.h. */
#include <windows.h>

#include <stdio.h>

#include "mpvlib.h"

MpvLib M;

static HMODULE try_dir(const wchar_t *dir) {
    wchar_t dll[MAX_PATH * 2];
    if (_snwprintf(dll, MAX_PATH * 2, L"%ls\\libmpv-2.dll", dir) < 0) return NULL;
    if (GetFileAttributesW(dll) == INVALID_FILE_ATTRIBUTES) return NULL;
    return LoadLibraryExW(dll, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
}

bool mpvlib_load(const wchar_t *dir) {
    HMODULE lib = NULL;
    if (dir) lib = try_dir(dir);
    else {
        wchar_t exe[MAX_PATH * 2], here[MAX_PATH * 2 + 8];
        DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH * 2);
        if (!n || n >= MAX_PATH * 2) return false;
        wchar_t *slash = wcsrchr(exe, L'\\');
        if (!slash) return false;
        *slash = 0;
        lib = try_dir(exe);
        if (!lib) {
            _snwprintf(here, MAX_PATH * 2 + 8, L"%ls\\mpv", exe);
            here[MAX_PATH * 2 + 7] = 0;
            lib = try_dir(here);
        }
    }
    if (!lib) return false;
#define LOAD(r, n, a) if (!(M.n = (r (*) a)(void (*)(void))GetProcAddress(lib, #n))) return false;
    MPVLIB_FUNCS(LOAD)
#undef LOAD
    return M.mpv_client_api_version() >= MPV_MAKE_VERSION(2, 0);
}
