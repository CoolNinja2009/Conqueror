/* mpvlib.c: see mpvlib.h. */
#include <stdio.h>

#include "../plat/plat_text.h"
#include "mpvlib.h"
#include "../plat/plat_file.h"
#include "../plat/plat_proc.h"

MpvLib M;

#ifdef _WIN32
#define LIBMPV L"libmpv-2.dll"
#else
#define LIBMPV L"libmpv.so.2"
#endif

static PlatLib *try_dir(const wchar_t *dir) {
    wchar_t dll[PLAT_PATH_MAX * 2];
    if (_snwprintf(dll, PLAT_PATH_MAX * 2, L"%ls" PLAT_SEPW LIBMPV, dir) < 0) return NULL;
    if (plat_attrs(dll) == PLAT_ATTR_INVALID) return NULL;
    return plat_lib_open(dll, PLAT_LIB_DLL_DIR | PLAT_LIB_DEFAULT);
}

static bool load_dir(const wchar_t *dir) {
    PlatLib *lib = NULL;
    if (dir) lib = try_dir(dir);
    else {
        wchar_t exe[PLAT_PATH_MAX * 2], here[PLAT_PATH_MAX * 2 + 8];
        if (!plat_exe_path(exe, PLAT_PATH_MAX * 2)) return false;
        wchar_t *slash = wcsrchr(exe, PLAT_SEP);
        if (!slash) return false;
        *slash = 0;
        lib = try_dir(exe);
        if (!lib) {
            _snwprintf(here, PLAT_PATH_MAX * 2 + 8, L"%ls" PLAT_SEPW L"mpv", exe);
            here[PLAT_PATH_MAX * 2 + 7] = 0;
            lib = try_dir(here);
        }
#ifndef _WIN32
        if (!lib) lib = plat_lib_open(LIBMPV, 0);
#endif
    }
    if (!lib) return false;
#define LOAD(r, n, a) if (!(M.n = (r (*) a)(void (*)(void))plat_lib_symbol(lib, #n))) return false;
    MPVLIB_FUNCS(LOAD)
#undef LOAD
#define LOAD(r, n, a) M.n = (r (*) a)(void (*)(void))plat_lib_symbol(lib, #n);
    MPVLIB_RENDER_FUNCS(LOAD)
#undef LOAD
    return M.mpv_client_api_version() >= MPV_MAKE_VERSION(2, 0);
}

/* The default folders are tried one time only. Each later call gives the first result, so M is written one time
 * while the threads of thumbs.c and the video editor preview use it. Call it on the UI thread. */
bool mpvlib_load(const wchar_t *dir) {
    static int first;   /* 0: not tried, 1: loaded, -1: not there */
    if (dir) return load_dir(dir);
    if (!first) first = load_dir(NULL) ? 1 : -1;
    return first > 0;
}
