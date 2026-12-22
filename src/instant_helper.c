/* instant_helper.c: ConquerorInstant, the program that does the copies of instant files (instant.h). Conqueror starts it
 * for a job, and it lives on when Conqueror closes. It has no window, no network code and no rights of an administrator.
 *
 *   ConquerorInstant --state <state folder>              does the jobs and ends when none is left
 *   ConquerorInstant --state <state folder> --jobs       the exit code is the number of jobs that have not ended
 *   ConquerorInstant --state <state folder> --quit       ends the helper. The jobs continue at the next start
 *   ConquerorInstant --state <state folder> --stop-all   stops all jobs. The exit code is the number that could not end
 *
 * The setup program uses the last three (cmake/NSIS.template.in).
 *
 * CONQUEROR_INSTANT_LIMIT=<KB per second> makes the source slow, for tests and demonstrations. */
#include <stdlib.h>
#include <wchar.h>

#include "instant.h"
#include "plat/plat_file.h"
#include "plat/plat_instant.h"
#include "plat/plat_proc.h"

int main(void) {   /* a window program without a window: CMakeLists.txt gives the entry point */
    int n = 0;
    wchar_t **args = plat_args(&n);
    if (!args || n < 3 || n > 4 || wcscmp(args[1], L"--state") || !args[2][0]) return 255;
    if (n == 4 && !wcscmp(args[3], L"--jobs")) return instant_unended(args[2]);
    if (n == 4 && !wcscmp(args[3], L"--quit")) return instant_end_helper(args[2], 20000) ? 0 : 1;
    bool stop = n == 4 && !wcscmp(args[3], L"--stop-all");
    if (n == 4 && !stop) return 255;
    plat_quiet_all_errors();
    plat_lib_safe_search();
    static wchar_t exe[32768], limit[32];
    static PlatAtomic quit;
    InstantOptions o = { .quit = &quit };
    plat_instant_watch_end(&quit);
    if (plat_exe_path(exe, 32768)) o.exe = exe;
    if (plat_env_get(L"CONQUEROR_INSTANT_LIMIT", limit, 32)) o.limit_kb = (uint32_t)wcstoul(limit, NULL, 10);
    int code = stop ? instant_stop_all(args[2], &o, 60000) : instant_serve(args[2], &o);
    plat_args_free(args);
    return code;
}
