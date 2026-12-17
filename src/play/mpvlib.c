/* mpvlib.c: see mpvlib.h. */
#include <stdio.h>

#include "mpvlib.h"
#include "../plat/plat_file.h"
#include "../plat/plat_proc.h"

MpvLib M;

static PlatLib *try_dir(const wchar_t *dir) {
    wchar_t dll[PLAT_PATH_MAX * 2];
    if (_snwprintf(dll, PLAT_PATH_MAX * 2, L"%ls\\libmpv-2.dll", dir) < 0) return NULL;
    if (plat_attrs(dll) == PLAT_ATTR_INVALID) return NULL;
    return plat_lib_open(dll, PLAT_LIB_DLL_DIR | PLAT_LIB_DEFAULT);
}

bool mpvlib_load(const wchar_t *dir) {
    PlatLib *lib = NULL;
    if (dir) lib = try_dir(dir);
    else {
        wchar_t exe[PLAT_PATH_MAX * 2], here[PLAT_PATH_MAX * 2 + 8];
        if (!plat_exe_path(exe, PLAT_PATH_MAX * 2)) return false;
        wchar_t *slash = wcsrchr(exe, L'\\');
        if (!slash) return false;
        *slash = 0;
        lib = try_dir(exe);
        if (!lib) {
            _snwprintf(here, PLAT_PATH_MAX * 2 + 8, L"%ls\\mpv", exe);
            here[PLAT_PATH_MAX * 2 + 7] = 0;
            lib = try_dir(here);
        }
    }
    if (!lib) return false;
#define LOAD(r, n, a) if (!(M.n = (r (*) a)(void (*)(void))plat_lib_symbol(lib, #n))) return false;
    MPVLIB_FUNCS(LOAD)
#undef LOAD
    return M.mpv_client_api_version() >= MPV_MAKE_VERSION(2, 0);
}
