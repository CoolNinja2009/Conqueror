/* admin_helper.c: ConquerorAdmin.exe, the elevated helper (docs/plans/m14-locked-files.md, section 5).
 *
 * Conqueror starts it as an administrator (the UAC prompt) for one copy, move, delete or rename that failed with
 * "access denied". It does that one operation with the same engine as Conqueror (plat_fileop_run, the shell's
 * IFileOperation), shows no window and exits. It also restores items from the Recycle Bin and runs the clean of
 * ravager.exe with administrator rights, a session of the disk manager (../disks_admin.c), and a session of the large items of
 * Windows (winclean_admin.c). The words are in
 * elevate.h. The exit code is 0, or the first Win32 error of an item (ERROR_INVALID_PARAMETER when the words are
 * not a valid job).
 *
 * The helper does not need to run elevated: the test runs it as a normal process on a disposable folder. */
#include <windows.h>
#include <shellapi.h>
#include <stdbool.h>
#include <stdlib.h>
#include <wchar.h>

#include "../../plat.h"
#include "../../plat_fileop.h"
#include "../../plat_safety.h"
#include "../../plat_launch.h"
#include "../disks_engine.h"
#include "elevate.h"
#include "util.h"
#include "../winclean_admin.h"

typedef struct Run { uint32_t first_error; } Run;

static uint32_t win32_of(PlatResult hr) { return plat_fileop_err_of(hr); }

static void queued(void *user, int i, PlatResult hr) {
    (void)i;
    Run *r = user;
    if (hr < 0 && !r->first_error) r->first_error = win32_of(hr);
}

static PlatResult before(void *user, const PlatChar *path) { (void)user; (void)path; return 0; }

static PlatResult after(void *user, const PlatChar *path, PlatResult hr, PlatFileOpMade *made) {
    (void)path; (void)made;
    Run *r = user;
    /* COPYENGINE_S_* results are successes with notes (an item skipped, a name changed) */
    if (hr < 0 && !r->first_error) r->first_error = win32_of(hr);
    return 0;
}

static void progress(void *user, uint32_t total, uint32_t done) { (void)user; (void)total; (void)done; }

/* Whether dir already holds an item with the leaf name of path. */
static bool taken(const wchar_t *dir, const wchar_t *path) {
    const wchar_t *leaf = wcsrchr(path, L'\\');
    leaf = leaf ? leaf + 1 : path;
    size_t dl = wcslen(dir), ll = wcslen(leaf);
    wchar_t *p = malloc((dl + ll + 2) * sizeof *p);
    if (!p) return false;
    wcscpy(p, dir);
    if (dl && p[dl - 1] != L'\\') wcscat(p, L"\\");
    wcscat(p, leaf);
    bool yes = GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
    free(p);
    return yes;
}

static uint32_t rename_item(const wchar_t *path, const wchar_t *name) {
    if (wcspbrk(name, L"\\/:*?\"<>|") || !name[0]) return ERROR_INVALID_NAME;
    const wchar_t *slash = wcsrchr(path, L'\\');
    if (!slash) return ERROR_INVALID_PARAMETER;
    size_t dl = (size_t)(slash - path) + 1;
    wchar_t *to = malloc((dl + wcslen(name) + 1) * sizeof *to);
    if (!to) return ERROR_NOT_ENOUGH_MEMORY;
    wmemcpy(to, path, dl);
    wcscpy(to + dl, name);
    wchar_t from_api[32768], to_api[32768];   /* the long form: a dot or a space at the end of a name stays */
    path_for_api(from_api, 32768, path);
    path_for_api(to_api, 32768, to);
    uint32_t e = MoveFileExW(from_api, to_api, 0) ? 0 : GetLastError();
    free(to);
    return e;
}

/* Pairs: the path in the Recycle Bin and the original path. All pairs run. The first error is the result. */
static uint32_t restore(const ElevJob *j) {
    uint32_t first = 0;
    for (int i = 0; i + 1 < j->count; i += 2) {
        wchar_t to[32768];
        path_for_api(to, 32768, j->paths[i + 1]);
        uint32_t e = plat_recycle_restore(j->paths[i], to);
        if (e && !first) first = e;
    }
    return first;
}

static bool arg(wchar_t *cmd, size_t cap, const wchar_t *text) {
    int n = (int)wcslen(cmd);
    return win_arg_append(cmd, (int)cap, &n, text);
}

/* Runs the ravager.exe that is next to this program. Its output goes to the pipe of Conqueror. */
static uint32_t clean(const ElevJob *j) {
    wchar_t name[256], exe[MAX_PATH * 4];
    if (wcslen(j->target) + 5 >= 256) return ERROR_INVALID_NAME;
    DWORD len = GetModuleFileNameW(NULL, exe, MAX_PATH * 4);
    wchar_t *slash = len && len < MAX_PATH * 4 - 16 ? wcsrchr(exe, L'\\') : NULL;
    if (!slash) return ERROR_PATH_NOT_FOUND;
    wcscpy(slash + 1, L"ravager.exe");
    if (j->count == 2 && !SetEnvironmentVariableW(L"RAVAGER_DATA_DIR", j->paths[1])) return GetLastError();
    swprintf(name, 256, L"%ls-out", j->target);
    PlatFile *out = plat_admin_pipe_open(name, true);
    if (!out) return GetLastError();
    swprintf(name, 256, L"%ls-in", j->target);
    PlatFile *in = plat_admin_pipe_open(name, false);
    uint32_t e = in ? 0 : GetLastError();
    PlatFile *nul = plat_file_open(L"NUL", PLAT_OPEN_WRITE | PLAT_SHARE_READ | PLAT_SHARE_WRITE | PLAT_OPEN_INHERIT);
    size_t cap = 32000;
    wchar_t *cmd = calloc(cap, sizeof *cmd);
    if (!e && (!cmd || !nul)) e = ERROR_NOT_ENOUGH_MEMORY;
    if (!e && !(arg(cmd, cap, exe) && arg(cmd, cap, L"clean") && arg(cmd, cap, L"--from") && arg(cmd, cap, j->paths[0]) &&
                arg(cmd, cap, L"--json") && arg(cmd, cap, L"--stdin-cancel") && (!j->review || arg(cmd, cap, L"--review"))))
        e = ERROR_FILENAME_EXCED_RANGE;
    if (!e) {
        PlatProcSpec spec = { .exe = exe, .cmdline = cmd, .flags = PLAT_PROC_NO_WINDOW | PLAT_PROC_INHERIT,
                              .std_in = in, .std_out = out, .std_err = nul };
        bool create_failed = false;
        PlatProc *p = plat_launch_helper(&spec, &create_failed);
        if (!p) e = GetLastError() ? GetLastError() : ERROR_GEN_FAILURE;
        plat_file_close(out);   /* only ravager.exe keeps the pipes: they break when it ends */
        plat_file_close(in);
        out = in = NULL;
        if (p) {
            plat_wait(p, PLAT_FOREVER);
            uint32_t code = 0;
            e = plat_proc_exit_code(p, &code) ? code : ERROR_GEN_FAILURE;
            plat_proc_free(p);
        }
    }
    if (out) plat_file_close(out);
    if (in) plat_file_close(in);
    if (nul) plat_file_close(nul);
    free(cmd);
    return e;
}

static uint32_t run(const ElevJob *j) {
    if (j->op == ELEV_RESTORE) return restore(j);
    if (j->op == ELEV_CLEAN) return clean(j);
    if (j->op == ELEV_WINDOWS) return windows_session(j->target);
    if (j->op == ELEV_DISKS) return wd_session(j->target, &wd_engine_hashes, wd_reader_hash, wd_writer_hash);
    if (j->op == ELEV_RENAME) return rename_item(j->paths[0], j->target);
    PlatFileOpItem *items = calloc((size_t)j->count, sizeof *items);
    if (!items) return ERROR_NOT_ENOUGH_MEMORY;
    bool any = false, dotted = false;
    for (int i = 0; i < j->count; i++) {
        items[i].path = j->paths[i];
        /* the shell reads "name." as "name", another item (job_worker in ops.c) */
        if (path_dotted(j->paths[i]) || (j->target && path_dotted(j->target))) { items[i].skip = dotted = true; continue; }
        if (j->op == ELEV_COPY || j->op == ELEV_MOVE) {
            items[i].dir = j->target;
            items[i].skip = j->how == ELEV_SKIP && taken(j->target, j->paths[i]);
        }
        any = any || !items[i].skip;
    }
    uint32_t e = 0;
    if (any) {
        bool com = plat_thread_os_begin(PLAT_APARTMENT_UI);
        Run r = { 0 };
        PlatAtomic cancel = 0;
        PlatFileOpSink sink = { &r, &cancel, queued, before, after, progress };
        PlatFileOpKind kind = j->op == ELEV_COPY ? PLAT_FILEOP_COPY : j->op == ELEV_MOVE ? PLAT_FILEOP_MOVE
                                                                                          : PLAT_FILEOP_DELETE;
        bool aborted = false;
        PlatResult hr = plat_fileop_run(kind, j->op == ELEV_RECYCLE, j->how == ELEV_KEEP_BOTH, NULL, items, j->count,
                                        &sink, &aborted);
        e = r.first_error ? r.first_error : hr < 0 ? win32_of(hr) : aborted ? ERROR_CANCELLED : 0;
        if (com) plat_thread_os_end();
    }
    free(items);
    return !e && dotted ? ERROR_INVALID_NAME : e;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR line, int show) {
    (void)inst; (void)prev; (void)line; (void)show;
    plat_lib_safe_search();     /* DLLs only from System32: a normal user can often write to the folder of this program */
    plat_quiet_all_errors();
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return ERROR_NOT_ENOUGH_MEMORY;
    ElevJob j;
    uint32_t e = ERROR_INVALID_PARAMETER;
    if (argc > 1 && elev_parse(argc - 1, (const wchar_t *const *)argv + 1, &j)) {
        e = run(&j);
        elev_free(&j);
    }
    LocalFree(argv);
    return (int)e;
}
