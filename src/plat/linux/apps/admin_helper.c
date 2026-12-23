/* admin_helper.c: ConquerorAdmin, the elevated helper of Linux (docs/plans/m14-locked-files.md, section 5).
 *
 * Conqueror starts it with pkexec for one copy, move, delete or rename that failed with "access denied". The helper does
 * that one operation with the same engine as Conqueror, and exits. The words are in elevate.h. The exit code is 0, or the
 * first error of an item. An exit code of Linux has 8 bits, so a larger error becomes PLAT_ERR_GEN_FAILURE.
 *
 * "ConquerorAdmin disks <socket>" is another job: the copy of partitions for the Disks view (disks_admin.c).
 *
 * It refuses the Trash, restore and clean jobs: as root they would use the Trash of root and not that of the user.
 * The helper also runs without root. The test starts it as a normal process on a disposable folder. */
#include "../../plat.h"
#include "../../plat_fileop.h"
#include "elevate.h"
#include "util.h"
#include "../disks_lx.h"

#include <stdlib.h>
#include <sys/stat.h>

static void keep_first(uint32_t *first, PlatResult r) { if (r < 0 && !*first) *first = plat_fileop_err_of(r); }
static void queued(void *user, int i, PlatResult r) { (void)i; keep_first(user, r); }
static PlatResult before(void *user, const PlatChar *path) { (void)user; (void)path; return 0; }
static PlatResult after(void *user, const PlatChar *path, PlatResult r, PlatFileOpMade *made) {
    (void)path; (void)made;
    keep_first(user, r);
    return 0;
}
static void progress(void *user, uint32_t total, uint32_t done) { (void)user; (void)total; (void)done; }

static bool there(const wchar_t *dir, const wchar_t *name) {
    wchar_t p[PLAT_LONG_PATH_MAX];
    return path_join(p, PLAT_LONG_PATH_MAX, dir, name) && plat_attrs(p) != PLAT_ATTR_INVALID;
}

static uint32_t rename_item(const wchar_t *path, const wchar_t *name) {
    wchar_t dir[PLAT_LONG_PATH_MAX], to[PLAT_LONG_PATH_MAX];
    if (!name[0] || wcschr(name, L'/') || !wcscmp(name, L".") || !wcscmp(name, L"..")) return PLAT_ERR_INVALID_NAME;
    if (!path_parent(path, dir, PLAT_LONG_PATH_MAX) || !path_join(to, PLAT_LONG_PATH_MAX, dir, name)) return PLAT_ERR_INVALID_PARAMETER;
    return plat_move(path, to, 0) ? 0 : plat_last_error();
}

static uint32_t run(const ElevJob *j) {
    for (int i = 0; i < j->count; i++) if (j->paths[i][0] != L'/') return PLAT_ERR_INVALID_PARAMETER;
    if (j->op == ELEV_RENAME) return rename_item(j->paths[0], j->target);
    if (j->op != ELEV_COPY && j->op != ELEV_MOVE && j->op != ELEV_DELETE) return PLAT_ERR_NOT_SUPPORTED;
    if (j->op != ELEV_DELETE && j->target[0] != L'/') return PLAT_ERR_INVALID_PARAMETER;
    PlatFileOpItem *items = calloc((size_t)j->count, sizeof *items);
    if (!items) return PLAT_ERR_NOT_ENOUGH_MEMORY;
    bool any = false;
    for (int i = 0; i < j->count; i++) {
        items[i].path = j->paths[i];
        if (j->op != ELEV_DELETE) {
            items[i].dir = j->target;
            items[i].skip = j->how == ELEV_SKIP && there(j->target, path_leaf(j->paths[i]));
        }
        any = any || !items[i].skip;
    }
    uint32_t first = 0;
    if (any) {
        PlatAtomic cancel = 0;
        PlatFileOpSink sink = { &first, &cancel, queued, before, after, progress };
        PlatFileOpKind kind = j->op == ELEV_COPY ? PLAT_FILEOP_COPY : j->op == ELEV_MOVE ? PLAT_FILEOP_MOVE : PLAT_FILEOP_DELETE;
        bool aborted = false;
        PlatResult r = plat_fileop_run(kind, false, j->how == ELEV_KEEP_BOTH, NULL, items, j->count, &sink, &aborted);
        if (!first) first = r < 0 ? plat_fileop_err_of(r) : aborted ? PLAT_ERR_CANCELLED : 0;
    }
    free(items);
    return first;
}

int main(int argc, char **argv) {
    uint32_t e = PLAT_ERR_INVALID_PARAMETER;
    umask(022);
    wchar_t **w = calloc((size_t)argc + 1, sizeof *w);
    for (int i = 1; w && i < argc; i++) if (!(w[i] = w_dup_u8(argv[i]))) return PLAT_ERR_NOT_ENOUGH_MEMORY;
    ElevJob j;
    if (argc == 3 && !strcmp(argv[1], "disks")) e = (uint32_t)lx_disks_admin(argv[2]);
    else if (w && argc > 1 && elev_parse(argc - 1, (const wchar_t *const *)w + 1, &j)) {
        e = run(&j);
        elev_free(&j);
    }
    for (int i = 1; w && i < argc; i++) free(w[i]);
    free(w);
    return e > 125 && e != PLAT_ERR_ALREADY_EXISTS ? (int)PLAT_ERR_GEN_FAILURE : (int)e;    /* 126 and 127 are answers of pkexec */
}
