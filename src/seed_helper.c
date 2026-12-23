/* seed_helper.c: ConquerorSeeds, the program that gives the bytes of the seeds (seedserve.h). It starts at sign-in while there are
 * seeds, and it needs no processor time when nothing happens. It has no window and no rights of an administrator.
 *
 *   ConquerorSeeds --state <state folder>                        works until no seed and no job is left
 *   ConquerorSeeds --state <state folder> --count                the exit code is the number of seeds (100: 100 or more, 254: not known)
 *   ConquerorSeeds --state <state folder> --quit                 ends the helper. No program can open a seed until it starts again
 *   ConquerorSeeds --state <state folder> --bring-back <path>    a file, or all seeds in a folder. It stops the shrinks there first
 *   ConquerorSeeds --state <state folder> --bring-back-all       stops all shrinks first. The exit code is 0 when no seed is left
 *
 * Without --state it uses the state folder of the installed Conqueror. The setup program uses --count, --quit and --bring-back-all. */
#include <stdlib.h>
#include <wchar.h>

#include "db.h"
#include "plat/plat_file.h"
#include "plat/plat_instant.h"
#include "plat/plat_proc.h"
#include "seedserve.h"
#include "util.h"

int main(void) {   /* a window program without a window: cmake/seeds.cmake gives the entry point */
    int n = 0, at = 1;
    wchar_t **args = plat_args(&n);
    if (!args) return 255;
    const wchar_t *state = NULL;
    static wchar_t own[SEEDS_PATH], exe[32768];
    if (n >= 3 && !wcscmp(args[1], L"--state") && args[2][0]) { state = args[2]; at = 3; }
    else { db_state_dir(own, countof(own)); state = own; }
    if (!state[0]) return 255;
    plat_quiet_all_errors();
    plat_lib_safe_search();
    static PlatAtomic quit;
    SeedServeOptions o = { .quit = &quit };
    plat_instant_watch_end(&quit);
    if (plat_exe_path(exe, countof(exe))) o.exe = exe;
    int code = 255;
    if (at == n) code = seeds_serve(state, &o);
    else if (at + 1 == n && !wcscmp(args[at], L"--count")) { const int k = seeds_on_disk(state); code = k < 0 ? 254 : k > 100 ? 100 : k; }
    else if (at + 1 == n && !wcscmp(args[at], L"--quit")) code = seeds_end_helper(state, 60000) ? 0 : 1;
    else if (at + 1 == n && !wcscmp(args[at], L"--bring-back-all")) code = seeds_bring_back(state, NULL, &o) ? 1 : 0;
    else if (at + 2 == n && !wcscmp(args[at], L"--bring-back") && args[at + 1][0]) {
        static wchar_t full[SEEDS_PATH];
        code = plat_full_path(args[at + 1], full, countof(full)) && !seeds_bring_back(state, full, &o) ? 0 : 1;
    }
    plat_args_free(args);
    return code;
}
