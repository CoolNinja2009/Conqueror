/* admin_helper.c: ConquerorAdmin.exe, the elevated helper (docs/plans/m14-locked-files.md, section 5).
 *
 * Conqueror starts it as an administrator (the UAC prompt) for one copy, move, delete or rename that failed with
 * "access denied". It does that one operation with the same engine as Conqueror (plat_fileop_run, the shell's
 * IFileOperation), shows no window and exits. The words are in elevate.h. The exit code is 0, or the first Win32
 * error of an item (ERROR_INVALID_PARAMETER when the words are not a valid job).
 *
 * The helper does not need to run elevated: the test runs it as a normal process on a disposable folder. */
#include <windows.h>
#include <shellapi.h>
#include <stdbool.h>
#include <stdlib.h>
#include <wchar.h>

#include "../../plat.h"
#include "../../plat_fileop.h"
#include "elevate.h"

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
    uint32_t e = MoveFileExW(path, to, 0) ? 0 : GetLastError();
    free(to);
    return e;
}

static uint32_t run(const ElevJob *j) {
    if (j->op == ELEV_RENAME) return rename_item(j->paths[0], j->target);
    PlatFileOpItem *items = calloc((size_t)j->count, sizeof *items);
    if (!items) return ERROR_NOT_ENOUGH_MEMORY;
    bool any = false;
    for (int i = 0; i < j->count; i++) {
        items[i].path = j->paths[i];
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
    return e;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR line, int show) {
    (void)inst; (void)prev; (void)line; (void)show;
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
