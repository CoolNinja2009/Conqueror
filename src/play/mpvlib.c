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

static bool lib_in(const wchar_t *dir, const wchar_t *sub, wchar_t *out, int cap) {
    int n = _snwprintf(out, (size_t)cap, L"%ls%ls" PLAT_SEPW LIBMPV, dir, sub);
    if (n < 0 || n >= cap) return false;
    uint32_t a = plat_attrs(out);
    return a != PLAT_ATTR_INVALID && !(a & PLAT_ATTR_DIRECTORY);
}

bool mpvlib_find(const wchar_t *app, wchar_t *out, int cap) {
    return lib_in(app, PLAT_SEPW L"mpv", out, cap) || lib_in(app, L"", out, cap);
}

static PlatLib *try_dir(const wchar_t *dir) {
    wchar_t dll[PLAT_PATH_MAX * 2];
    return mpvlib_find(dir, dll, PLAT_PATH_MAX * 2) ? plat_lib_open(dll, PLAT_LIB_DLL_DIR | PLAT_LIB_DEFAULT) : NULL;
}

static bool load_dir(const wchar_t *dir) {
    PlatLib *lib = NULL;
    if (dir) lib = try_dir(dir);
    else {
        wchar_t exe[PLAT_PATH_MAX * 2];
        if (!plat_exe_path(exe, PLAT_PATH_MAX * 2)) return false;
        wchar_t *slash = wcsrchr(exe, PLAT_SEP);
        if (!slash) return false;
        *slash = 0;
        lib = try_dir(exe);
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

/* The default folders are tried until the file is there, and then one time only. Each later call gives the first result, so M is written one time
 * while the threads of thumbs.c and the video editor preview use it. Call it on the UI thread. */
bool mpvlib_load(const wchar_t *dir) {
    static int first;   /* 0: not tried or no file yet, 1: loaded, -1: not usable */
    if (dir) return load_dir(dir);
#ifdef _WIN32
    if (!first) {       /* a download can bring the file later (mediaget.h) */
        wchar_t exe[PLAT_PATH_MAX * 2], dll[PLAT_PATH_MAX * 2];
        wchar_t *slash = plat_exe_path(exe, PLAT_PATH_MAX * 2) > 0 ? wcsrchr(exe, PLAT_SEP) : NULL;
        if (!slash) return false;
        *slash = 0;
        if (!mpvlib_find(exe, dll, PLAT_PATH_MAX * 2)) return false;
    }
#endif
    if (!first) first = load_dir(NULL) ? 1 : -1;
    return first > 0;
}
