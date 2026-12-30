/* toolfind.c: see toolfind.h. */
#include "toolfind.h"

#include <stdlib.h>

#include "plat/plat_base.h"
#include "plat/plat_file.h"
#include "plat/plat_proc.h"
#include "plat/plat_text.h"

#define CAP 4096
#define VARIABLE 32768

static bool is_file(const wchar_t *p) {
    uint32_t a = plat_attrs(p);
    return a != PLAT_ATTR_INVALID && !(a & PLAT_ATTR_DIRECTORY);
}

/* dir, then more (or L""), then the name of the program. */
static bool in_dir(const wchar_t *dir, int len, const wchar_t *more, const wchar_t *name, wchar_t *out, int cap) {
    while (len && plat_is_sep(dir[len - 1])) len--;
    if (!len) return false;
    int n = swprintf(out, (size_t)cap, L"%.*ls%ls" PLAT_SEPW L"%ls" PLAT_EXE, len, dir, more, name);
    return n > 0 && n < cap && plat_is_abs(out) && is_file(out);
}

static bool in_variable(const wchar_t *variable, const wchar_t *more, const wchar_t *name, wchar_t *room, wchar_t *out, int cap) {
    int n = plat_env_get(variable, room, VARIABLE);
    return n > 0 && n < VARIABLE && in_dir(room, n, more, name, out, cap);
}

bool tool_find_in(const wchar_t *name, const wchar_t *env, const wchar_t *program, wchar_t *out, int cap) {
    wchar_t *room = malloc(sizeof *room * VARIABLE);
    if (!room) return false;
    int n = plat_env_get(env, room, VARIABLE);
    bool found = false;
    if (n > 0) {
        found = n < cap && n < VARIABLE && plat_is_abs(room) && is_file(room);
        if (found) wcscpy(out, room);
        free(room);
        return found;
    }
    const wchar_t *slash = program ? wcsrchr(program, PLAT_SEP) : NULL;
    if (slash) {
        int len = (int)(slash - program), up = len;
        while (up && !plat_is_sep(program[up - 1])) up--;
        found = in_dir(program, len, PLAT_SEPW L"tools", name, out, cap) || in_dir(program, len, L"", name, out, cap);
        if (!found && up > 1 && len - up == 6 && !wcsncmp(program + up, L"player", 6))   /* <app>\player\ConquerorPlayer.exe */
            found = in_dir(program, up - 1, PLAT_SEPW L"tools", name, out, cap) || in_dir(program, up - 1, L"", name, out, cap);
    }
#ifdef _WIN32
    found = found || in_variable(L"LOCALAPPDATA", L"\\Microsoft\\WinGet\\Links", name, room, out, cap) ||
            in_variable(L"ProgramFiles", L"\\WinGet\\Links", name, room, out, cap);
#else
    found = found || in_variable(L"HOME", L"/.local/bin", name, room, out, cap);
#endif
    n = found ? 0 : plat_env_get(L"PATH", room, VARIABLE);
    if (n > 0 && n < VARIABLE)
        for (const wchar_t *d = room; !found && *d;) {
            const wchar_t *end = wcschr(d, PLAT_PATH_LIST[0]);
            int len = end ? (int)(end - d) : (int)wcslen(d);
            found = in_dir(d, len, L"", name, out, cap);
            d += len + (end != NULL);
        }
    free(room);
    return found;
}

bool tool_find(const wchar_t *name, const wchar_t *env, wchar_t *out, int cap) {
    wchar_t program[CAP];
    if (plat_test_run() && plat_env_get(env, program, CAP) <= 0) return false;
    int n = plat_exe_path(program, CAP);
    return tool_find_in(name, env, n > 0 && n < CAP ? program : NULL, out, cap);
}
