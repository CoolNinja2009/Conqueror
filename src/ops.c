/* ops.c: name checks, New folder, Rename, and Delete, Copy and Move through the shell. See ops.h. */
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "ops.h"
#include "fastdelete.h"
#include "fastbin.h"
#include "remote.h"
#include "remoteview.h"
#include "addr.h"
#include "rpath.h"
#include "util.h"

#include "plat/plat.h"
#include "plat/plat_link.h"
#include "plat/plat_instant.h"
#include "plat/plat_seed.h"
#include "plat/plat_fileop.h"
#include "plat/plat_copy.h"

/* ---- names ----------------------------------------------------------------------------------------------- */

#ifdef _WIN32
static bool reserved_stem(const wchar_t *name) {
    static const wchar_t *const fixed[] = { L"CON", L"PRN", L"AUX", L"NUL" };
    size_t n = 0;
    while (name[n] && name[n] != L'.') n++;
    while (n && name[n - 1] == L' ') n--;   /* "CON .txt" is CON too */
    for (int i = 0; i < 4; i++)
        if (n == 3 && !_wcsnicmp(name, fixed[i], 3)) return true;
    /* COM1-COM9 and LPT1-LPT9, and the superscript ¹ ² ³, which Windows reserves as well */
    wchar_t d = n == 4 ? name[3] : 0;
    bool digit = (d >= L'1' && d <= L'9') || d == 0x00B9 || d == 0x00B2 || d == 0x00B3;
    if (digit && (!_wcsnicmp(name, L"COM", 3) || !_wcsnicmp(name, L"LPT", 3))) return true;
    return false;
}
#endif

OpsName ops_check_name(const wchar_t *name) {
    if (!name) return OPS_NAME_EMPTY;
    size_t n = wcslen(name), spaces = 0;
    while (spaces < n && name[spaces] == L' ') spaces++;
    if (spaces == n) return OPS_NAME_EMPTY;
#ifndef _WIN32
    /* Only the separator is not possible, and a name has at most 255 bytes. */
    if (wcschr(name, PLAT_SEP)) return OPS_NAME_CHARS;
    if (!wcscmp(name, L".") || !wcscmp(name, L"..")) return OPS_NAME_DOTS;
    return plat_utf16_to_utf8(name, (int)n, NULL, 0) > 255 ? OPS_NAME_LONG : OPS_NAME_OK;
#else
    for (size_t i = 0; i < n; i++)
        if (name[i] < 32 || wcschr(L"\\/:*?\"<>|", name[i])) return OPS_NAME_CHARS;
    if (!wcscmp(name, L".") || !wcscmp(name, L"..") || name[n - 1] == L' ' || name[n - 1] == L'.') return OPS_NAME_DOTS;
    if (reserved_stem(name)) return OPS_NAME_RESERVED;
    if (n > 255) return OPS_NAME_LONG;
    return OPS_NAME_OK;
#endif
}

static bool remote_exists(const wchar_t *path);

static bool exists(const wchar_t *path) {
    if (rpath_is_remote(path)) return remote_exists(path);
    wchar_t api[32768];
    path_for_api(api, countof(api), path);
    return plat_attrs(api) != PLAT_ATTR_INVALID || plat_last_error() == PLAT_ERR_SHARING_VIOLATION;
}

/* Whether a delete removed path. A drive or a share that went away also gives "not found", so the root of the volume must
 * answer too. "Access denied" is the answer for a deleted file that another program still has open (FAT32, exFAT, shares).
 * *error: why the item does not count as removed, 0 when it is there. */
static bool gone(const wchar_t *path, uint32_t *error) {
    *error = 0;
    if (rpath_is_remote(path)) return !remote_exists(path);
    wchar_t api[32768], root[32768];
    path_for_api(api, countof(api), path);
    if (plat_attrs(api) != PLAT_ATTR_INVALID) return false;
    uint32_t e = plat_last_error();
    if (e == PLAT_ERR_FILE_NOT_FOUND || e == PLAT_ERR_PATH_NOT_FOUND || e == PLAT_ERR_ACCESS_DENIED) {
        if (plat_volume_root(api, root, countof(root)) && plat_attrs(root) != PLAT_ATTR_INVALID) return true;
        uint32_t r = plat_last_error();
        if (e != PLAT_ERR_ACCESS_DENIED && (r == PLAT_ERR_ACCESS_DENIED || r == PLAT_ERR_SHARING_VIOLATION)) return true;
        *error = r ? r : e;
    } else if (e != PLAT_ERR_SHARING_VIOLATION) *error = e;
    return false;
}

/* "name (2).ext" for keep-both. */
static void numbered(const wchar_t *name, int k, wchar_t *out, int cap) {
    const wchar_t *dot = wcsrchr(name, L'.');
    if (!dot || dot == name) { _snwprintf(out, (size_t)cap, L"%ls (%d)", name, k); }
    else _snwprintf(out, (size_t)cap, L"%.*ls (%d)%ls", (int)(dot - name), name, k, dot);
    out[cap - 1] = 0;
}

bool ops_free_name(const wchar_t *dir, const wchar_t *base, wchar_t *out, int cap) {
    wchar_t name[300], full[32768];
    for (int i = 1; i < 1000; i++) {
        if (i == 1) _snwprintf(name, countof(name), L"%ls", base);
        else numbered(base, i, name, countof(name));
        name[countof(name) - 1] = 0;
        if (!path_join(full, countof(full), dir, name)) return false;
        if (!exists(full)) {
            if ((int)wcslen(name) >= cap) return false;
            wcscpy(out, name);
            return true;
        }
    }
    return false;
}

/* ---- New folder and Rename --------------------------------------------------------------------------------- */

static uint32_t remote_new_folder(const wchar_t *full);
static uint32_t remote_new_data(const wchar_t *full, const void *data, uint32_t count);
static uint32_t rq_rename(const wchar_t *path, const wchar_t *to);

uint32_t ops_new_folder(const wchar_t *dir, const wchar_t *name) {
    if (ops_check_name(name) != OPS_NAME_OK) return PLAT_ERR_INVALID_NAME;
    wchar_t full[32768], api[32768];
    if (!path_join(full, countof(full), dir, name)) return PLAT_ERR_FILENAME_EXCED_RANGE;
    if (rpath_is_remote(full)) return remote_new_folder(full);
    path_for_api(api, countof(api), full);
    return plat_make_dir(api) ? 0 : plat_last_error();
}

uint32_t ops_new_data(const wchar_t *dir, const wchar_t *name, const void *data, uint32_t count) {
    if (ops_check_name(name) != OPS_NAME_OK) return PLAT_ERR_INVALID_NAME;
    wchar_t dest[32768], api[32768], temp[32768];
    if (!path_join(dest, countof(dest), dir, name)) return PLAT_ERR_FILENAME_EXCED_RANGE;
    if (rpath_is_remote(dest)) return remote_new_data(dest, data, count);
    wchar_t id[39], leaf[64];
    if (!plat_guid_text(id)) return PLAT_ERR_GEN_FAILURE;
    swprintf(leaf, countof(leaf), L".Conqueror-%ls.tmp", id);
    if (!path_join(temp, countof(temp), dir, leaf)) return PLAT_ERR_FILENAME_EXCED_RANGE;
    /* the final name, for the rename through the open handle */
    wchar_t *final = malloc(sizeof api);
    if (!final) return PLAT_ERR_NOT_ENOUGH_MEMORY;
    path_for_api(final, countof(api), dest);
    path_for_api(api, countof(api), temp);
    PlatFile *h = plat_file_open(api, PLAT_OPEN_WRITE | PLAT_OPEN_DELETE | PLAT_CREATE_NEW);
    uint32_t error = 0;
    if (!h) error = plat_last_error();
    else {
        uint32_t written = 0;
        if (!plat_file_write(h, data, count, &written)) error = plat_last_error();
        else if (written != count) error = PLAT_ERR_WRITE_FAULT;
        else if (!plat_file_flush(h) || !plat_file_rename(h, final, false))
            error = plat_last_error();
        if (error) plat_file_delete_on_close(h, true);
        plat_file_close(h);
    }
    free(final);
    return error;
}

uint32_t ops_new_text(const wchar_t *dir, const wchar_t *name, const wchar_t *text) {
    int count = plat_fileop_utf8_strict(text, -1, NULL, 0);
    if (!count) return plat_last_error();
    char *utf8 = malloc((size_t)count);
    if (!utf8) return PLAT_ERR_NOT_ENOUGH_MEMORY;
    int converted = plat_fileop_utf8_strict(text, -1, utf8, count);
    uint32_t error = converted ? ops_new_data(dir, name, utf8, (uint32_t)converted - 1) : plat_last_error();
    free(utf8);
    return error;
}

uint32_t ops_new_shortcut(const wchar_t *dir, const wchar_t *target, wchar_t *made, int cap) {
    if (!dir || !target || rpath_is_remote(dir) || rpath_is_remote(target)) return PLAT_ERR_NOT_SUPPORTED;
    wchar_t base[300], name[320], full[32768];
#ifdef _WIN32
#define LINK_END L".lnk"
    if (path_is_root(target)) _snwprintf(base, countof(base), L"%lc - Shortcut", target[0]);   /* a drive */
    else _snwprintf(base, countof(base), L"%ls - Shortcut", path_leaf(target));
#else
#define LINK_END L""
    const wchar_t *leaf = path_leaf(target);
    _snwprintf(base, countof(base), L"%ls - Link", *leaf && !plat_is_sep(*leaf) ? leaf : L"Root");
#endif
    base[countof(base) - 1] = 0;
    for (int i = 1; i < 1000; i++) {
        if (i == 1) _snwprintf(name, countof(name), L"%ls" LINK_END, base);
        else _snwprintf(name, countof(name), L"%ls (%d)" LINK_END, base, i);
        name[countof(name) - 1] = 0;
        if (!path_join(full, countof(full), dir, name)) return PLAT_ERR_FILENAME_EXCED_RANGE;
        if (exists(full)) continue;
        uint32_t e = plat_link_create(full, target);
        if (!e && made && (int)wcslen(full) < cap) wcscpy(made, full);
        return e;
    }
    return PLAT_ERR_FILE_EXISTS;
}

uint32_t ops_rename(const wchar_t *path, const wchar_t *new_name) {
    if (ops_check_name(new_name) != OPS_NAME_OK) return PLAT_ERR_INVALID_NAME;
    wchar_t parent[32768], to[32768], from_api[32768], to_api[32768];
    if (path_is_root(path) || !path_parent(path, parent, countof(parent))) return PLAT_ERR_ACCESS_DENIED;
    if (!path_join(to, countof(to), parent, new_name)) return PLAT_ERR_FILENAME_EXCED_RANGE;
    if (!wcscmp(path_leaf(path), new_name)) return 0;   /* unchanged */
    if (rpath_is_remote(path)) return rq_rename(path, to);
    path_for_api(from_api, countof(from_api), path);
    path_for_api(to_api, countof(to_api), to);
    /* never replaces: a move without PLAT_MOVE_REPLACE fails on a taken name, and a change of case alone (the same
     * item) goes through */
    return plat_move(from_api, to_api, 0) ? 0 : plat_last_error();
}

/* ---- identity, and folders inside folders --------------------------------------------------------------------- */

bool ops_identity(const wchar_t *path, OpsId *id) {
    wchar_t api[32768];
    path_for_api(api, countof(api), path);
    PlatFile *h = plat_file_open(api, PLAT_OPEN_ATTRS | PLAT_SHARE_ALL | PLAT_OPEN_DIR | PLAT_OPEN_NO_FOLLOW);
    if (!h) return false;
    OpsId found;
    bool ok = plat_fileop_index(h, &found.volume, &found.file, NULL);
    plat_file_close(h);
    if (!ok) return false;
    *id = found;
    return true;
}

bool ops_same(OpsId a, OpsId b) { return (a.volume || a.file) && a.volume == b.volume && a.file == b.file; }

bool ops_taken(const wchar_t *dir, const wchar_t *leaf) {
    wchar_t full[32768];
    return path_join(full, countof(full), dir, leaf) && exists(full);
}

bool ops_inside(const wchar_t *dir, const wchar_t *path) {
    size_t n = wcslen(path);
    while (n > PLAT_ROOT_LEN && plat_is_sep(path[n - 1])) n--;
    if (plat_path_ncmp(dir, path, n)) return false;
    wchar_t next = dir[n];
    return next == 0 || plat_is_sep(next) || path[n - 1] == PLAT_SEP;
}

uint32_t ops_remove_new_folder(const wchar_t *path, OpsId id) {
    wchar_t api[32768];
    path_for_api(api, countof(api), path);
    PlatFile *h = plat_file_open(api, PLAT_OPEN_DELETE | PLAT_OPEN_ATTRS | PLAT_SHARE_READ | PLAT_SHARE_WRITE |
                                      PLAT_OPEN_DIR | PLAT_OPEN_NO_FOLLOW);
    if (!h) return plat_last_error();
    OpsId found;
    uint32_t attrs, result;
    if (!plat_fileop_index(h, &found.volume, &found.file, &attrs)) result = plat_last_error();
    else if (!(attrs & PLAT_ATTR_DIRECTORY) || (attrs & PLAT_ATTR_REPARSE_POINT) || !ops_same(found, id))
        result = PLAT_ERR_FILE_NOT_FOUND;
    else result = plat_file_delete_on_close(h, true) ? 0 : plat_last_error();
    plat_file_close(h);
    return result;
}

/* ---- jobs: Delete, Copy and Move through the shell --------------------------------------------------------------- */

typedef enum JobKind { JOB_DELETE = PLAT_FILEOP_DELETE, JOB_COPY = PLAT_FILEOP_COPY, JOB_MOVE = PLAT_FILEOP_MOVE } JobKind;

typedef struct JobItem {
    wchar_t *path, *dir, *name;   /* name NULL: it keeps its own */
    wchar_t *now;                 /* done: where it is now */
    OpsItemState state;
    uint32_t error;
    OpsId id, expected;
    bool queued, reported;        /* handed to the shell; the shell said how it went */
    bool moved;                   /* one rename did it, and id is known: there is nothing to check afterwards */
    bool free_named;              /* same_targets gave it a free name */
    bool alone, ran;              /* see web_pages; it was in a run of the system's engine */
    bool taken;                   /* OPS_SKIP: the name was taken when its turn came */
    bool partial;                 /* a folder that the stop of the user left with a part of its files */
    int missing;                  /* items inside this folder that failed */
    wchar_t *miss_path;           /* the first one, and its error */
    uint32_t miss_error;
    uint32_t src_loc, dst_loc;    /* remote jobs: the location ids of the source and the destination (0: local) */
} JobItem;

struct OpsJob {
    JobKind kind;
    JobItem *items;
    PlatFileOpItem *ops;          /* the same items, as the shell gets them */
    int count;
    bool recycle;
    OpsConflict how;
    OpsId expected_destination;
    void *owner;
    void (*wake)(void);
    PlatThread *thread;
    PlatAtomic finished, cancel, current, items_done, work_total, work_done;
    long fast_work;               /* the part of the work (of WORK) that the fast engine did */
    uint64_t woke;                /* when it last woke the window */
    FastStats stats;
    FastFigures before_run;       /* the figures at the start of this run of the system's engine */
    int near;                     /* the item that item_of found last */
    OpsResult result;
    bool refused;                 /* `before` refused an item, and the shell then leaves the items after it */
    bool remote;                  /* a source or the destination is a remote location: remote_worker does it */
};

static unsigned remote_worker(void *arg);
static void same_targets(OpsJob *j);

/* The progress sink: which top-level item is being worked on, how each one ended, and a way to stop. The shell
 * also reports the items inside a folder it copies; of those, only the failures count (miss). An item that the shell did not
 * get (skip) is not its item, also when it is inside a folder that the shell copies. */
static int item_of(OpsJob *j, const wchar_t *p) {
    if (!p) return -1;
    /* The shell goes through the items in their order, so the search starts at the last one. With 20,000 items, a search from the
     * first one takes longer than the work itself. */
    for (int k = 0; k < j->count; k++) {
        int i = (j->near + k) % j->count;
        if (!j->ops[i].skip && !plat_path_cmp(p, j->items[i].path)) return j->near = i;
    }
    return -1;
}

static JobItem *folder_of(OpsJob *j, const wchar_t *path) {   /* the item that has this path inside it */
    for (int i = 0; path && i < j->count; i++)
        if (!j->ops[i].skip && ops_inside(path, j->items[i].path)) return &j->items[i];
    return NULL;
}

static PlatResult keep_going(OpsJob *j) {
    return plat_atomic_get(&j->cancel) ? PLAT_RESULT_CANCELLED : 0;
}

static bool item_matches(const JobItem *it, OpsId destination) {
    OpsId id;
    if ((it->expected.volume || it->expected.file) &&
        (!ops_identity(it->path, &id) || !ops_same(id, it->expected))) return false;
    return !(destination.volume || destination.file) ||
           (ops_identity(it->dir, &id) && ops_same(id, destination));
}

/* An item inside a folder failed. The shell continues with the others and gives the folder as made, so the job keeps it. */
static void miss(OpsJob *j, const wchar_t *path, uint32_t error) {
    JobItem *it = folder_of(j, path);
    if (it && !it->missing++) {
        it->miss_path = w_dup(path);
        it->miss_error = error;
    }
}

static bool is_folder(const wchar_t *path) {
    wchar_t api[32768];
    path_for_api(api, countof(api), path);
    uint32_t a = plat_attrs(api);
    return a != PLAT_ATTR_INVALID && (a & PLAT_ATTR_DIRECTORY);
}

/* The name of a copy or a move is taken now. */
static bool name_taken(const JobItem *it) {
    wchar_t *target = malloc(32768 * sizeof *target);
    bool taken = target && path_join(target, 32768, it->dir, it->name ? it->name : path_leaf(it->path)) && exists(target);
    free(target);
    return taken;
}

static PlatResult before(void *user, const PlatChar *path) {
    OpsJob *j = user;
    int i = item_of(j, path);
    if (i >= 0) {
        plat_atomic_set(&j->current, i);
        JobItem *it = &j->items[i];
        if (!item_matches(it, j->expected_destination)) return PLAT_RESULT_FROM_ERR(PLAT_ERR_FILE_NOT_FOUND);
        /* precheck looked at the start of the job. The engine would replace what came since, and nothing would bring that back. */
        if (j->kind != JOB_DELETE && j->how == OPS_SKIP && name_taken(it)) {
            it->taken = j->refused = true;
            it->state = OPS_ITEM_SKIPPED;
            return PLAT_RESULT_FROM_ERR(PLAT_ERR_FILE_EXISTS);
        }
    }
    return keep_going(j);
}

static PlatResult after(void *user, const PlatChar *path, PlatResult hr, PlatFileOpMade *made) {
    OpsJob *j = user;
    int i = item_of(j, path);
    if (i < 0) {
        if (j->kind != JOB_DELETE && PLAT_FAILED(hr) && plat_fileop_err_of(hr) != PLAT_ERR_CANCELLED) miss(j, path, plat_fileop_err_of(hr));
        return keep_going(j);
    }
    JobItem *it = &j->items[i];
    it->reported = true;
    plat_atomic_inc(&j->items_done);
    if (it->taken) {
        it->state = OPS_ITEM_SKIPPED;
    } else if (hr == PLAT_RESULT_CANCELLED) {
        it->state = OPS_ITEM_PENDING;
    } else if (PLAT_FAILED(hr)) {
        it->state = OPS_ITEM_FAILED;
        it->error = plat_fileop_err_of(hr);
    } else if (j->kind == JOB_DELETE) {
        /* made: the item in the Recycle Bin. A permanent delete has none, and its now stays NULL. */
        wchar_t *p = made && j->recycle ? plat_fileop_made_path(made) : NULL;
        if (p) {
            free(it->now);
            it->now = p;
        }
        it->state = hr == 0 ? OPS_ITEM_DONE : OPS_ITEM_SKIPPED;
    } else if (made) {
        wchar_t *p = plat_fileop_made_path(made);
        if (p) {
            free(it->now);
            it->now = p;
        }
        it->state = OPS_ITEM_DONE;
    } else {
        it->state = OPS_ITEM_SKIPPED;   /* a success that made nothing: the shell passed over it */
    }
    return keep_going(j);
}

/* The engine of Linux gives these. A second run counts from the end of the run before it. */
static void figures(void *user, const PlatFileOpFigures *g) {
    OpsJob *j = user;
    const FastFigures *b = &j->before_run;
    plat_lock(&j->stats.lock);
    FastFigures *f = &j->stats.f;
    f->counted = true;
    f->items = j->count;
    f->bytes = b->bytes + g->bytes;
    f->bytes_total = b->bytes + g->bytes_total;
    f->files = b->files + g->files;
    f->files_total = b->files + g->files_total;
    f->failed = b->failed + g->failed;
    if (!b->failed) wcscpy(f->failed_name, g->failed_name);
    f->now[0] = (FastFile){ .busy = g->file[0] != 0, .size = g->size, .done = g->done };
    wcscpy(f->now[0].name, g->file);
    plat_unlock(&j->stats.lock);
}

#define WORK 10000                /* the progress of a job that both engines can do */

static void progress(void *user, uint32_t total, uint32_t done) {
    OpsJob *j = user;
    if (j->fast_work) {           /* the shell has the rest */
        if (total) plat_atomic_set(&j->work_done, j->fast_work + (long)((uint64_t)(WORK - j->fast_work) * (done < total ? done : total) / total));
    } else {
        plat_atomic_set(&j->work_total, (long)total);
        plat_atomic_set(&j->work_done, (long)done);
    }
    if (j->wake) j->wake();
}

static void queued(void *user, int i, PlatResult hr) {
    OpsJob *j = user;
    JobItem *it = &j->items[i];
    if (PLAT_SUCCEEDED(hr)) it->queued = true;
    else { it->state = OPS_ITEM_FAILED; it->error = plat_fileop_err_of(hr); }
}

/* Copy and move: what can be settled before the shell starts. */
static void precheck(OpsJob *j, JobItem *it) {
    wchar_t target[32768], api[32768];
    const wchar_t *leaf = it->name ? it->name : path_leaf(it->path);
    if (path_is_root(it->path)) { it->state = OPS_ITEM_FAILED; it->error = PLAT_ERR_ACCESS_DENIED; return; }
    if (!item_matches(it, j->expected_destination)) {
        it->state = OPS_ITEM_FAILED;
        it->error = PLAT_ERR_FILE_NOT_FOUND;
        return;
    }
    if (!path_join(target, countof(target), it->dir, leaf)) {
        it->state = OPS_ITEM_FAILED;
        it->error = PLAT_ERR_FILENAME_EXCED_RANGE;
        return;
    }
    path_for_api(api, countof(api), it->path);
    uint32_t a = plat_attrs(api);
    if (a == PLAT_ATTR_INVALID) { it->state = OPS_ITEM_FAILED; it->error = plat_last_error(); return; }
    if ((a & PLAT_ATTR_DIRECTORY) && ops_inside(it->dir, it->path)) { it->state = OPS_ITEM_INTO_ITSELF; return; }
    bool onto_itself = !plat_path_cmp(target, it->path);
    if (onto_itself && (j->kind == JOB_MOVE || j->how != OPS_KEEP_BOTH)) { it->state = OPS_ITEM_SKIPPED; return; }
    if (j->how == OPS_SKIP && exists(target)) { it->state = OPS_ITEM_SKIPPED; return; }
}

/* ---- the fast engine for new files (fastcopy.c) -------------------------------------------------------------------- */

static PlatAtomic engine;         /* 0: not known yet, 1: both, 2: only the shell */
void ops_use_shell(bool on) { plat_atomic_set(&engine, on ? 2 : 1); }

static bool only_shell(void) {
    if (!plat_atomic_get(&engine)) {
        wchar_t v[16] = L"";
        ops_use_shell(plat_env_get(L"CONQUEROR_COPY_ENGINE", v, countof(v)) && !_wcsicmp(v, L"shell"));
    }
    return plat_atomic_get(&engine) == 2 || !plat_copy_available();
}

typedef struct Fast { OpsJob *j; FastItem *f; int *item, n; } Fast;

static bool fast_start(void *user, int i) {
    Fast *x = user;
    if (!item_matches(&x->j->items[x->item[i]], x->j->expected_destination)) return false;
    plat_atomic_set(&x->j->current, x->item[i]);
    return true;
}

static void fast_finish(void *user, int i) {
    Fast *x = user;
    JobItem *it = &x->j->items[x->item[i]];
    it->now = w_dup(x->f[i].to);
    it->state = OPS_ITEM_DONE;
    plat_atomic_inc(&x->j->items_done);
    wchar_t api[1024];
    if (wcslen(x->f[i].to) + 8 < countof(api)) {
        path_for_api(api, countof(api), x->f[i].to);
        plat_copy_tell(api, x->f[i].folder);
    }
}

static void fast_progress(void *user, uint64_t done, uint64_t total) {
    Fast *x = user;
    OpsJob *j = x->j;
    if (!j->fast_work) {          /* the part of an engine is its part of the items */
        FastFigures s;
        fastcopy_stats(&j->stats, &s);
        j->fast_work = (long)((uint64_t)WORK * (uint64_t)s.items / (uint64_t)x->n);
        if (!j->fast_work) j->fast_work = 1;
        plat_atomic_set(&j->work_total, WORK);
    }
    plat_atomic_set(&j->work_done, (long)((double)j->fast_work * ((double)done / (double)total)));
    uint64_t now = plat_ticks_ms();
    if (j->wake && (now - j->woke >= 15 || done == total)) { j->woke = now; j->wake(); }   /* small files come faster than frames */
}

/* Copies the items that need nothing special. The others stay pending, for the shell. */
static void fast_copy(OpsJob *j) {
    Fast x = { .j = j };
    x.f = calloc((size_t)j->count, sizeof *x.f);
    x.item = calloc((size_t)j->count, sizeof *x.item);
    wchar_t *target = malloc(32768 * sizeof *target);
    for (int i = 0; x.f && x.item && target && i < j->count; i++) {
        JobItem *it = &j->items[i];
        if (it->state != OPS_ITEM_PENDING || !path_join(target, 32768, it->dir, it->name ? it->name : path_leaf(it->path))) continue;
        x.f[x.n].from = it->path;
        x.f[x.n].to = w_dup(target);
        if (x.f[x.n].to) x.item[x.n++] = i;
    }
    FastHost host = { &x, &j->cancel, fast_start, fast_finish, fast_progress, &j->stats };
    fastcopy_run(x.f, x.n, &host);
    for (int i = 0; i < x.n; i++) {
        JobItem *it = &j->items[x.item[i]];
        it->missing = x.f[i].missing;
        it->miss_path = x.f[i].miss_path;
        it->miss_error = x.f[i].miss_error;
        if (x.f[i].end == FAST_STOPPED) {                          /* a part of a folder is there, so Undo must know it */
            it->now = w_dup(x.f[i].to);
            it->state = OPS_ITEM_DONE;
            it->partial = true;
            j->result.aborted = true;
        }
        free((void *)x.f[i].to);
    }
    free(x.f);
    free(x.item);
    free(target);
}

static void delete_progress(void *user, uint64_t done, uint64_t total) {
    OpsJob *j = user;
    plat_atomic_set(&j->work_total, WORK);
    plat_atomic_set(&j->work_done, (long)((double)WORK * ((double)done / (double)total)));
    uint64_t now = plat_ticks_ms();
    if (j->wake && now - j->woke >= 15) { j->woke = now; j->wake(); }
}

/* A permanent delete of local items. What is still there afterwards stays pending, for the shell. */
static void fast_delete(OpsJob *j) {
    const wchar_t **paths = malloc((size_t)j->count * sizeof *paths);
    if (!paths) return;
    for (int i = 0; i < j->count; i++) paths[i] = j->items[i].path;
    fastdelete_run(paths, j->count, &(FastDeleteHost){ j, &j->cancel, delete_progress });
    free((void *)paths);
    for (int i = 0; i < j->count; i++) {
        uint32_t error;
        if (!gone(j->items[i].path, &error)) continue;
        j->items[i].state = OPS_ITEM_DONE;
        plat_atomic_inc(&j->items_done);
    }
}

/* An item is ready, in an engine that does one after the other. */
static void item_ready(OpsJob *j, JobItem *it) {
    it->state = OPS_ITEM_DONE;
    j->fast_work = (long)((int64_t)WORK * plat_atomic_inc(&j->items_done) / j->count);   /* the shell counts on from here */
    if (!j->fast_work) j->fast_work = 1;
    plat_atomic_set(&j->work_total, WORK);
    plat_atomic_set(&j->work_done, j->fast_work);
    uint64_t now = plat_ticks_ms();
    if (j->wake && now - j->woke >= 15) { j->woke = now; j->wake(); }
}

static void recycled(void *user, int i, const wchar_t *now) {
    OpsJob *j = user;
    j->items[i].now = w_dup(now);
    item_ready(j, &j->items[i]);
}

/* A delete to the Recycle Bin with one rename for each item. What is still there afterwards stays pending, for the shell. */
static void fast_recycle(OpsJob *j) {
    const wchar_t **paths = malloc((size_t)j->count * sizeof *paths);
    if (!paths) return;
    for (int i = 0; i < j->count; i++) paths[i] = j->items[i].path;
    fastbin_run(paths, j->count, &(FastBinHost){ j, &j->cancel, recycled });
    free((void *)paths);
}

/* A move on one volume is one rename. The rename never replaces an item, so a taken name stays for the shell, and also all else that
 * is not simple: a link, a cloud file, a web page with its folder, a short name, a folder with other permissions. */
static void fast_move(OpsJob *j) {
    enum { CAP = 32768, SPECIAL = PLAT_ATTR_REPARSE_POINT | PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_OPEN | PLAT_ATTR_RECALL_ON_DATA_ACCESS |
                                  PLAT_ATTR_PINNED | PLAT_ATTR_UNPINNED | PLAT_ATTR_ENCRYPTED };
    wchar_t *target = malloc(3 * CAP * sizeof *target), *api = target ? target + CAP : NULL, *from = target ? api + CAP : NULL;
    const wchar_t *to = NULL;     /* the last pair of folders, and if they give the same permissions */
    bool same = false;
    int told = 0;
    if (from) from[0] = 0;
    for (int i = 0; target && i < j->count && !plat_atomic_get(&j->cancel); i++) {
        JobItem *it = &j->items[i];
        const wchar_t *leaf = path_leaf(it->path);
        if (it->state != OPS_ITEM_PENDING || wcschr(leaf, L'~') || !path_join(target, CAP, it->dir, it->name ? it->name : leaf) ||
            !item_matches(it, j->expected_destination)) continue;
        size_t n = (size_t)(leaf - it->path);
        if (n >= CAP) continue;
        if (!to || wcscmp(to, it->dir) || wcslen(from) != n || wmemcmp(from, it->path, n)) {
            wmemcpy(from, it->path, n);
            from[n] = 0;
            to = it->dir;
            same = plat_move_same_access(from, to);
        }
        if (!same) continue;
        path_for_api(api, CAP, it->path);
        PlatFile *f = plat_file_open(api, PLAT_OPEN_DELETE | PLAT_OPEN_ATTRS | PLAT_OPEN_SYNC | PLAT_SHARE_ALL | PLAT_OPEN_DIR | PLAT_OPEN_NO_FOLLOW);
        if (!f) continue;
        uint32_t attrs;
        OpsId id;
        path_for_api(api, CAP, target);
        plat_atomic_set(&j->current, i);
        bool ok = plat_fileop_index(f, &id.volume, &id.file, &attrs) && !(attrs & SPECIAL) && !fastdelete_leaves(it->path, attrs) &&
                  plat_file_rename(f, api, false);
        plat_file_close(f);
        if (!ok) continue;
        it->now = w_dup(target);
        it->id = id;
        it->moved = it->now != NULL;
        item_ready(j, it);
        if (told++ < 64) plat_move_tell(it->path, target, (attrs & PLAT_ATTR_DIRECTORY) != 0);
    }
    free(target);
}

static void tally(OpsJob *j) {
    OpsResult *r = &j->result;
    r->done = r->failed = r->skipped = r->missing = r->partial = 0;
    for (int i = 0; i < j->count; i++) {
        switch (j->items[i].state) {
        case OPS_ITEM_DONE: r->done++; r->missing += j->items[i].missing; r->partial += j->items[i].partial; break;
        case OPS_ITEM_FAILED: r->failed++; break;
        case OPS_ITEM_SKIPPED:
        case OPS_ITEM_INTO_ITSELF: r->skipped++; break;
        default: if (!r->aborted) r->failed++; break;
        }
    }
}

/* A move to a different volume copies the bytes. */
static bool other_volume(const JobItem *it) {
    wchar_t from[1024], to[1024];
    return !plat_volume_root(it->path, from, countof(from)) || !plat_volume_root(it->dir, to, countof(to)) || _wcsicmp(from, to) != 0;
}

static int by_path(const void *a, const void *b) { return plat_path_cmp((*(JobItem *const *)a)->path, (*(JobItem *const *)b)->path); }

/* The shell takes the folder "page_files" together with "page.htm", and the page with the folder. When the job has both, the folder
 * would come two times. Then each of them goes alone. */
static void web_pages(OpsJob *j) {
    JobItem **s = NULL, key = { 0 }, *want = &key;
    for (int i = 0; PLAT_ROOT_LEN != 1 && i < j->count; i++) {
        const wchar_t *path = j->items[i].path, *dot = wcsrchr(path_leaf(path), L'.');
        if (!dot || (_wcsicmp(dot, L".htm") && _wcsicmp(dot, L".html"))) continue;
        if (!s) {                 /* only a job with a page needs the sorted list */
            if (!(s = malloc((size_t)j->count * sizeof *s))) return;
            for (int k = 0; k < j->count; k++) s[k] = &j->items[k];
            qsort(s, (size_t)j->count, sizeof *s, by_path);
        }
        size_t n = (size_t)(dot - path);
        wchar_t *folder = malloc((n + 8) * sizeof *folder);
        for (int k = 0; folder && k < 2; k++) {
            wmemcpy(folder, path, n);
            wcscpy(folder + n, k ? L".files" : L"_files");
            key.path = folder;
            JobItem **hit = bsearch(&want, s, (size_t)j->count, sizeof *s, by_path);
            if (hit) (*hit)->alone = j->items[i].alone = true;
        }
        free(folder);
    }
    free(s);
}

static unsigned job_worker(void *arg) {
    OpsJob *j = arg;
    OpsResult *r = &j->result;
    if (j->kind != JOB_DELETE)
        for (int i = 0; i < j->count; i++) precheck(j, &j->items[i]);
    same_targets(j);
    if (j->kind == JOB_COPY && !only_shell()) fast_copy(j);
    if (j->kind == JOB_DELETE && !only_shell()) { if (j->recycle) fast_recycle(j); else fast_delete(j); }
    if (j->kind == JOB_MOVE && !only_shell()) fast_move(j);

    /* The shell cannot copy a file whose bytes are still on their way (instant files). */
    if (j->kind != JOB_DELETE)
        for (int i = 0; i < j->count && !plat_atomic_get(&j->cancel); i++)
            if (j->items[i].state == OPS_ITEM_PENDING && (j->kind == JOB_COPY || other_volume(&j->items[i])))
                plat_instant_finish(j->items[i].path, &j->cancel);

    /* The shell reads "name." or "name " as "name", and would act on that item. Such an item does not go to it. */
    for (int i = 0; i < j->count && !plat_atomic_get(&j->cancel); i++) {
        JobItem *it = &j->items[i];
        if (it->state != OPS_ITEM_PENDING) continue;
        bool dotted = path_dotted(it->path) || (it->dir && path_dotted(it->dir));
        if (!dotted && it->name && *it->name && PLAT_ROOT_LEN != 1) {
            wchar_t last = it->name[wcslen(it->name) - 1];
            dotted = last == L'.' || last == L' ';
        }
        if (dotted) { it->state = OPS_ITEM_FAILED; it->error = PLAT_ERR_INVALID_NAME; }
    }

    /* Only the items still pending go to the shell. It ends at an item whose name was taken in the meantime, so the items after
     * that one get a new run. The items that go alone have a run of their own. */
    PlatResult hr = 0;
    bool more;
    web_pages(j);
    do {
        int pending = 0;
        bool alone = false, failed = false;
        more = false;
        for (int i = 0; i < j->count; i++) {
            JobItem *it = &j->items[i];
            bool wait = it->state == OPS_ITEM_PENDING && !it->ran;
            if (wait && !pending) alone = it->alone;
            j->ops[i].skip = !wait || it->alone != alone;
            j->ops[i].alone = it->alone;
            pending += !j->ops[i].skip;
            more = more || (wait && it->alone != alone);
        }
        j->refused = false;
        if (!pending) break;
        if ((j->kind != JOB_DELETE || !j->recycle) && plat_atomic_get(&j->cancel)) { r->aborted = true; break; }
        bool init = plat_thread_os_begin(PLAT_APARTMENT_UI), stop = false;
        PlatFileOpSink sink = { j, &j->cancel, queued, before, after, progress, figures };
        fastcopy_stats(&j->stats, &j->before_run);
        PlatResult h = plat_fileop_run((PlatFileOpKind)j->kind, j->recycle, j->how == OPS_KEEP_BOTH, j->owner, j->ops, j->count, &sink, &stop);
        if (init) plat_thread_os_end();
        for (int i = 0; !j->refused && i < j->count; i++) {
            if (j->ops[i].skip) continue;
            j->items[i].ran = true;
            failed = failed || j->items[i].state == OPS_ITEM_FAILED || j->items[i].missing;
        }
        if (!j->refused) {
            r->aborted = r->aborted || stop;
            if (PLAT_FAILED(h)) hr = h;
            if (stop && !failed) more = false;      /* the user stopped it */
        }
        /* The shell gives a folder as made before its files. */
        int last = (int)plat_atomic_get(&j->current);
        if (j->kind == JOB_COPY && plat_atomic_get(&j->cancel) && PLAT_FAILED(h) && last >= 0 && j->items[last].state == OPS_ITEM_DONE &&
            is_folder(j->items[last].path)) j->items[last].partial = true;
    } while (j->refused || more);
    /* The shell also says "aborted" when an item failed. That is not a stop: the window must name the item. */
    if (j->kind != JOB_DELETE && r->aborted && !plat_atomic_get(&j->cancel))
        for (int i = 0; i < j->count; i++)
            if (j->items[i].state == OPS_ITEM_FAILED || j->items[i].missing) r->aborted = false;

    /* what's on disk is what counts, whatever the shell reported */
    for (int i = 0; i < j->count; i++) {
        JobItem *it = &j->items[i];
        if (it->moved) continue;
        if (j->kind == JOB_DELETE) {
            uint32_t error;
            if (gone(it->path, &error)) it->state = OPS_ITEM_DONE;
            else if ((it->state == OPS_ITEM_DONE && !error) || (it->state == OPS_ITEM_PENDING && !r->aborted)) {
                it->state = OPS_ITEM_FAILED;   /* error: the volume went away after the engine removed the item */
                if (!it->error) it->error = error ? error : PLAT_ERR_ACCESS_DENIED;
            }
            continue;
        }
        if (it->state == OPS_ITEM_DONE) {
            if (!it->now || !exists(it->now)) { it->state = OPS_ITEM_FAILED; it->error = PLAT_ERR_FILE_NOT_FOUND; }
            else if (j->kind == JOB_MOVE && plat_path_cmp(it->now, it->path) && exists(it->path)) {
                it->state = OPS_ITEM_FAILED;   /* a folder merged with one already there, with some of it left */
                it->error = PLAT_ERR_DIR_NOT_EMPTY;
            } else {
                ops_identity(it->now, &it->id);
            }
        } else if (it->state == OPS_ITEM_PENDING && it->queued && !r->aborted) {
            it->state = OPS_ITEM_FAILED;   /* queued, and the shell never said */
            it->error = PLAT_FAILED(hr) ? plat_fileop_err_of(hr) : PLAT_ERR_GEN_FAILURE;
        }
    }
    tally(j);
    r->error = PLAT_FAILED(hr) && hr != PLAT_RESULT_CANCELLED ? (uint32_t)hr : 0;
    plat_atomic_set(&j->finished, 1);
    if (j->wake) j->wake();
    return 0;
}

static void job_free(OpsJob *j) {
    for (int i = 0; j->items && i < j->count; i++) {
        JobItem *it = &j->items[i];
        free(it->path);
        free(it->dir);
        free(it->name);
        free(it->now);
        free(it->miss_path);
    }
    free(j->items);
    free(j->ops);
    free(j);
}

static OpsJob *job_start(OpsJob *j) {
    for (int i = 0; i < j->count; i++) {
        JobItem *it = &j->items[i];
        j->ops[i] = (PlatFileOpItem){ it->path, it->dir, it->name, false, false };
    }
    /* Remote items: their locations must be connected now (the UI thread knows them); the worker uses the ids. */
    for (int i = 0; i < j->count; i++) {
        JobItem *it = &j->items[i];
        char inner[ADDR_MAX * 3];
        uint32_t caps;
        bool src = rpath_is_remote(it->path), dst = it->dir && rpath_is_remote(it->dir);
        if (!src && !dst) continue;
        j->remote = true;
        if (src && !remoteview_target(it->path, &it->src_loc, &caps, inner, sizeof inner)) it->src_loc = 0;
        if (dst && !remoteview_target(it->dir, &it->dst_loc, &caps, inner, sizeof inner)) it->dst_loc = 0;
    }
    j->thread = plat_thread_start(j->remote ? remote_worker : job_worker, j);
    if (!j->thread) { job_free(j); return NULL; }
    return j;
}

static OpsJob *job_new(JobKind kind, int count, void *owner, void (*wake)(void)) {
    OpsJob *j = calloc(1, sizeof *j);
    if (!j) return NULL;
    j->items = calloc((size_t)count, sizeof *j->items);
    j->ops = calloc((size_t)count, sizeof *j->ops);
    if (!j->items || !j->ops) { free(j->items); free(j->ops); free(j); return NULL; }
    j->kind = kind;
    j->count = count;
    j->owner = owner;
    j->wake = wake;
    j->current = -1;
    j->result.count = count;
    return j;
}

OpsJob *ops_delete(const wchar_t *const *paths, int count, bool recycle, void *owner, void (*wake)(void)) {
    if (count <= 0) return NULL;
    for (int i = 0; i < count; i++)
        if (!paths[i] || !paths[i][0] || path_is_root(paths[i])) return NULL;   /* never a whole drive */
    OpsJob *j = job_new(JOB_DELETE, count, owner, wake);
    if (!j) return NULL;
    j->recycle = recycle;
    for (int i = 0; i < count; i++)
        if (!(j->items[i].path = w_dup(paths[i]))) { job_free(j); return NULL; }
    return job_start(j);
}

OpsJob *ops_transfer_checked(const wchar_t *const *paths, const wchar_t *const *dirs, const wchar_t *const *names,
                             int count, bool move, OpsConflict how, void *owner, void (*wake)(void),
                             const OpsId *expected, OpsId destination) {
    if (count <= 0 || !paths || !dirs) return NULL;
    for (int i = 0; i < count; i++)
        if (!paths[i] || !paths[i][0] || !dirs[i] || !dirs[i][0]) return NULL;
    OpsJob *j = job_new(move ? JOB_MOVE : JOB_COPY, count, owner, wake);
    if (!j) return NULL;
    j->how = how;
    j->expected_destination = destination;
    for (int i = 0; i < count; i++) {
        JobItem *it = &j->items[i];
        it->path = w_dup(paths[i]);
        it->dir = w_dup(dirs[i]);
        if (expected) it->expected = expected[i];
        if (names && names[i]) it->name = w_dup(names[i]);
        if (!it->path || !it->dir || (names && names[i] && !it->name)) { job_free(j); return NULL; }
    }
    return job_start(j);
}

OpsJob *ops_transfer(const wchar_t *const *paths, const wchar_t *const *dirs, const wchar_t *const *names, int count,
                     bool move, OpsConflict how, void *owner, void (*wake)(void)) {
    return ops_transfer_checked(paths, dirs, names, count, move, how, owner, wake, NULL, (OpsId){ 0 });
}

void ops_cancel(OpsJob *j) {
    if (j) plat_atomic_set(&j->cancel, 1);
}

void ops_progress(OpsJob *j, OpsProgress *p) {
    memset(p, 0, sizeof *p);
    if (!j) return;
    long total = plat_atomic_get(&j->work_total), done = plat_atomic_get(&j->work_done);
    p->items_done = (int)plat_atomic_get(&j->items_done);
    p->current = (int)plat_atomic_get(&j->current);
    if (total > 0) p->fraction = (double)done / (double)total;
    else p->fraction = j->count ? (double)p->items_done / (double)j->count : 0;
    if (p->fraction > 1) p->fraction = 1;
}

bool ops_figures(OpsJob *j, FastFigures *f) {
    memset(f, 0, sizeof *f);
    if (j) fastcopy_stats(&j->stats, f);
    return f->counted;
}

OpsItemState ops_item(OpsJob *j, int i, const wchar_t **now, uint32_t *error, OpsId *id) {
    if (!j || i < 0 || i >= j->count || !plat_atomic_get(&j->finished)) return OPS_ITEM_PENDING;
    JobItem *it = &j->items[i];
    if (now) *now = it->state == OPS_ITEM_DONE ? it->now : NULL;
    if (error) *error = it->error;
    if (id) *id = it->id;
    return it->state;
}

int ops_missing(OpsJob *j, int i, const wchar_t **path, uint32_t *error) {
    bool ok = j && i >= 0 && i < j->count && plat_atomic_get(&j->finished);
    if (path) *path = ok ? j->items[i].miss_path : NULL;
    if (error) *error = ok ? j->items[i].miss_error : 0;
    return ok ? j->items[i].missing : 0;
}

bool ops_free_named(OpsJob *j, int i) {
    return j && i >= 0 && i < j->count && plat_atomic_get(&j->finished) && j->items[i].free_named;
}

bool ops_finished(OpsJob *j, OpsResult *r) {
    if (!j || !plat_atomic_get(&j->finished)) return false;
    if (r) *r = j->result;
    return true;
}
static void parent_changed(const wchar_t *path) {
    wchar_t parent[ADDR_MAX];
    if (rpath_is_remote(path) && path_parent(path, parent, countof(parent))) remoteview_changed(parent);
}

void ops_free(OpsJob *j) {
    if (!j) return;
    plat_thread_join(j->thread, PLAT_FOREVER);
    plat_thread_free(j->thread);
    for (int i = 0; j->remote && i < j->count; i++) {     /* nothing watches a remote folder */
        parent_changed(j->items[i].path);
        if (j->items[i].dir) remoteview_changed(j->items[i].dir);
    }
    job_free(j);
}

/* ---- remote locations ---------------------------------------------------------------------------------------------
 * Items in remote locations (remoteview.h) go through ConquerorRemote.exe (remote.h). The quick calls (New folder,
 * Rename, a name check) run on the UI thread and wait for one answer from the location. Delete, Copy and Move run
 * on remote_worker. A move deletes its source only after the copy is complete and its size is checked. A transfer
 * that the network breaks continues from where it stopped, up to three times. */

/* The connected location and the path in it, for the quick calls (UI thread). */
static bool remote_at(const wchar_t *path, uint32_t *loc, char *inner, int cap) {
    uint32_t caps;
    return remoteview_target(path, loc, &caps, inner, cap);
}

static bool remote_exists(const wchar_t *path) {
    uint32_t loc;
    char inner[ADDR_MAX * 3], name[512];
    RemoteEntry e;
    if (!remote_at(path, &loc, inner, sizeof inner)) return true;   /* not known: never say that a name is free */
    return remote_stat(loc, inner, &e, name, sizeof name, NULL) != REMOTE_E_NOT_FOUND;
}

static uint32_t remote_new_folder(const wchar_t *full) {
    uint32_t loc;
    char inner[ADDR_MAX * 3];
    if (!remote_at(full, &loc, inner, sizeof inner)) return PLAT_ERR_NETWORK_UNREACHABLE;
    int rc = remote_mkdir(loc, inner, NULL);
    parent_changed(full);
    return rc == REMOTE_OK ? 0 : rc == REMOTE_E_EXISTS ? PLAT_ERR_ALREADY_EXISTS : remoteview_error(rc);
}

static uint32_t remote_new_data(const wchar_t *full, const void *data, uint32_t count) {
    uint32_t loc;
    char inner[ADDR_MAX * 3];
    if (!remote_at(full, &loc, inner, sizeof inner)) return PLAT_ERR_NETWORK_UNREACHABLE;
    if (remote_exists(full)) return PLAT_ERR_ALREADY_EXISTS;
    uint64_t size = 0;
    uint32_t at = 0;
    do {
        uint32_t n = count - at > REMOTE_CHUNK ? REMOTE_CHUNK : count - at;
        uint8_t flags = (at == 0 ? REMOTE_W_BEGIN : 0) | (at + n == count ? REMOTE_W_END : 0);
        int rc = remote_write(loc, inner, at, flags, (const uint8_t *)data + at, n, &size, NULL);
        if (rc != REMOTE_OK) return remoteview_error(rc);
        if (size != (uint64_t)at + n) return PLAT_ERR_GEN_FAILURE;
        at += n;
    } while (at < count);
    parent_changed(full);
    return 0;
}

static uint32_t rq_rename(const wchar_t *path, const wchar_t *to) {
    uint32_t loc, loc2;
    char from_in[ADDR_MAX * 3], to_in[ADDR_MAX * 3];
    if (!remote_at(path, &loc, from_in, sizeof from_in) || !remote_at(to, &loc2, to_in, sizeof to_in))
        return PLAT_ERR_NETWORK_UNREACHABLE;
    int rc = remote_rename(loc, from_in, to_in, NULL);
    parent_changed(path);
    parent_changed(to);
    return rc == REMOTE_OK ? 0 : rc == REMOTE_E_EXISTS ? PLAT_ERR_ALREADY_EXISTS : remoteview_error(rc);
}

/* One side of a transfer: a local path, or a location id and the path in it. */
typedef struct Side {
    uint32_t loc;                 /* 0: local */
    wchar_t *path;                /* the full path (a remote one is "sftp://host/a/b") */
    char inner[ADDR_MAX * 3];     /* remote: "/a/b" */
} Side;

static bool side_of(Side *s, uint32_t loc, const wchar_t *path) {
    s->loc = rpath_is_remote(path) ? loc : 0;
    s->path = (wchar_t *)path;
    s->inner[0] = 0;
    if (!s->loc) return !rpath_is_remote(path);
    char url[1024];
    return rpath_split(path, url, sizeof url, s->inner, sizeof s->inner);
}

typedef struct Meta {
    bool dir;
    uint64_t size;
} Meta;

/* 0, PLAT_ERR_FILE_NOT_FOUND, or another error. */
/* A seed is a link on Linux. The copy gets its bytes, as in Windows. */
static void seed_as_file(const wchar_t *path, uint32_t *attrs, uint64_t *size) {
    PlatSeedId id;
    if (!plat_seed_read(path, &id)) return;
    *attrs &= ~(uint32_t)(PLAT_ATTR_REPARSE_POINT | PLAT_ATTR_DIRECTORY);
    *size = id.size;
}

static uint32_t side_stat(const Side *s, Meta *m) {
    if (s->loc) {
        RemoteEntry e;
        char name[512];
        int rc = remote_stat(s->loc, s->inner, &e, name, sizeof name, NULL);
        if (rc != REMOTE_OK) return rc == REMOTE_E_NOT_FOUND ? PLAT_ERR_FILE_NOT_FOUND : remoteview_error(rc);
        m->dir = e.kind == REMOTE_DIR;
        m->size = e.size;
        return 0;
    }
    wchar_t api[32768];
    PlatStat st;
    path_for_api(api, countof(api), s->path);
    if (!plat_stat(api, &st)) return plat_last_error() == PLAT_ERR_PATH_NOT_FOUND ? PLAT_ERR_FILE_NOT_FOUND : plat_last_error();
    if (st.attrs & PLAT_ATTR_REPARSE_POINT) seed_as_file(s->path, &st.attrs, &st.size);
    m->dir = (st.attrs & PLAT_ATTR_DIRECTORY) != 0;
    m->size = st.size;
    return 0;
}

typedef struct Target { wchar_t *path; int i; } Target;

static int by_target(const void *a, const void *b) {
    const Target *x = a, *y = b;
    int c = plat_path_cmp(x->path, y->path);
    return c ? c : (x->i > y->i) - (x->i < y->i);
}

static bool target_free(const JobItem *it, const Target *t, int n, const wchar_t *path) {
    for (int i = 0; i < n; i++) if (!plat_path_cmp(t[i].path, path)) return false;
    Side s;
    Meta m;
    return side_of(&s, it->dst_loc, path) && side_stat(&s, &m) == PLAT_ERR_FILE_NOT_FOUND;
}

/* Replace is the answer for an item that was there before the job. Two items of the job with one name (search results) must not
 * replace each other: with a move, the first one would be gone. The second one gets a free name. */
static void same_targets(OpsJob *j) {
    if (j->kind == JOB_DELETE || j->how != OPS_REPLACE || j->count < 2) return;
    Target *t = calloc((size_t)j->count, sizeof *t);
    wchar_t *path = malloc(32768 * sizeof *path), alt[600];
    int n = 0;
    bool ok = t && path;
    for (int i = 0; ok && i < j->count; i++) {
        JobItem *it = &j->items[i];
        if (it->state != OPS_ITEM_PENDING || !path_join(path, 32768, it->dir, it->name ? it->name : path_leaf(it->path))) continue;
        ok = (t[n].path = w_dup(path)) != NULL;
        if (ok) t[n++].i = i;
    }
    if (ok) qsort(t, (size_t)n, sizeof *t, by_target);
    for (int a = 0, b; ok && a < n; a = b) {
        const JobItem *one = &j->items[t[a].i];
        int k = 2;
        for (b = a + 1; b < n && !plat_path_cmp(t[a].path, t[b].path); b++) {
            JobItem *it = &j->items[t[b].i];
            /* the same item again. On a server, "Readme" and "README" are two items */
            if (rpath_is_remote(it->path) ? !wcscmp(one->path, it->path) : !plat_path_cmp(one->path, it->path)) { it->state = OPS_ITEM_SKIPPED; continue; }
            const wchar_t *leaf = it->name ? it->name : path_leaf(it->path);
            wchar_t *name = NULL;
            for (; k < 1000 && !name; k++) {
                numbered(leaf, k, alt, countof(alt));
                if (path_join(path, 32768, it->dir, alt) && target_free(it, t, n, path)) name = w_dup(alt);
            }
            if (!name) { it->state = OPS_ITEM_FAILED; it->error = PLAT_ERR_ALREADY_EXISTS; continue; }
            free(it->name);
            it->name = name;
            it->free_named = true;
            j->ops[t[b].i].name = name;
        }
    }
    for (int i = 0; !ok && i < j->count; i++)
        if (j->items[i].state == OPS_ITEM_PENDING) { j->items[i].state = OPS_ITEM_FAILED; j->items[i].error = PLAT_ERR_NOT_ENOUGH_MEMORY; }
    for (int i = 0; i < n; i++) free(t[i].path);
    free(t);
    free(path);
}

static uint32_t side_mkdir(const Side *s) {
    if (s->loc) {
        int rc = remote_mkdir(s->loc, s->inner, NULL);
        return rc == REMOTE_OK || rc == REMOTE_E_EXISTS ? 0 : remoteview_error(rc);
    }
    wchar_t api[32768];
    path_for_api(api, countof(api), s->path);
    return plat_make_dir(api) || plat_last_error() == PLAT_ERR_ALREADY_EXISTS ? 0 : plat_last_error();
}

static uint32_t side_delete(const Side *s, bool dir) {
    if (s->loc) {
        int rc = remote_delete(s->loc, s->inner, true, NULL);
        return rc == REMOTE_OK ? 0 : remoteview_error(rc);
    }
    wchar_t api[32768];
    path_for_api(api, countof(api), s->path);
    if (dir) { plat_delete_tree_quiet(api); return plat_attrs(api) == PLAT_ATTR_INVALID ? 0 : PLAT_ERR_ACCESS_DENIED; }
    if (plat_delete_file(api)) return 0;
    uint32_t e = plat_last_error(), a = plat_attrs(api);
    if (e != PLAT_ERR_ACCESS_DENIED || a == PLAT_ATTR_INVALID || !(a & PLAT_ATTR_READONLY)) return e;
    a &= PLAT_ATTR_READONLY | PLAT_ATTR_HIDDEN | PLAT_ATTR_SYSTEM;
    /* a move takes a read-only file too, as in Explorer */
    if (plat_set_attrs(api, a == PLAT_ATTR_READONLY ? PLAT_ATTR_NORMAL : a & ~(uint32_t)PLAT_ATTR_READONLY) && plat_delete_file(api)) return 0;
    plat_set_attrs(api, a);
    return e;
}

static void add_done(OpsJob *j, uint64_t bytes) {
    plat_atomic_add(&j->work_done, (long)(bytes >> 10));   /* KiB: the counters are 32 bits */
}

/* ---- copying one file -------------------------------------------------------------------------------------- */

typedef struct Copy {
    OpsJob *j;
    PlatFile *local;              /* download: the file being written */
    const Side *dst;              /* remote to remote: the destination */
    uint64_t sent;                /* remote to remote: bytes the destination has */
    uint8_t *buf;                 /* remote to remote: one chunk to send with the next */
    uint32_t buf_n;
    int rc;
    uint64_t total;
} Copy;

static bool write_local(const void *data, uint32_t n, uint64_t offset, void *user) {
    (void)offset;
    Copy *c = user;
    if (plat_atomic_get(&c->j->cancel)) return false;
    if (!plat_file_write_all(c->local, data, n)) { c->rc = REMOTE_E_INTERNAL; return false; }
    add_done(c->j, n);
    return true;
}

/* Remote to remote: each chunk goes to the destination when the next arrives, so the last one carries
 * REMOTE_W_END. */
static bool relay(const void *data, uint32_t n, uint64_t offset, void *user) {
    (void)offset;
    Copy *c = user;
    if (plat_atomic_get(&c->j->cancel)) return false;
    if (c->buf_n) {
        uint64_t size;
        int rc = remote_write(c->dst->loc, c->dst->inner, c->sent, c->sent == 0 ? REMOTE_W_BEGIN : 0, c->buf, c->buf_n,
                              &size, NULL);
        if (rc != REMOTE_OK || size != c->sent + c->buf_n) { c->rc = rc != REMOTE_OK ? rc : REMOTE_E_INTERNAL; return false; }
        c->sent = size;
        add_done(c->j, c->buf_n);
    }
    memcpy(c->buf, data, n);
    c->buf_n = n;
    return true;
}

static bool retry(int rc) { return rc == REMOTE_E_OFFLINE || rc == REMOTE_E_GONE; }

/* Copies the file src to dst (replacing a file there). Returns 0 or an error; PLAT_ERR_CANCELLED-like
 * cancellation gives PLAT_ERR_OPERATION_ABORTED. */
static uint32_t copy_file(OpsJob *j, const Side *src, const Side *dst, uint64_t size) {
    Copy c = { .j = j, .total = size };
    if (src->loc && !dst->loc) {   /* download: to "<name>.conqpart", then into place */
        wchar_t part[32768], api[32768], dapi[32768];
        _snwprintf(part, countof(part), L"%ls.conqpart", dst->path);
        part[countof(part) - 1] = 0;
        path_for_api(api, countof(api), part);
        path_for_api(dapi, countof(dapi), dst->path);
        c.local = plat_file_open(api, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS | PLAT_OPEN_SEQUENTIAL);
        if (!c.local) return plat_last_error();
        uint64_t at = 0;
        int rc = REMOTE_OK;
        for (int tries = 0; tries < 4; tries++) {
            uint64_t before;
            plat_file_size(c.local, &before);
            at = before;
            rc = remote_read(src->loc, src->inner, at, UINT64_MAX, write_local, &c, NULL);
            if (c.rc) rc = c.rc;
            if (!retry(rc)) break;
            plat_sleep(1000u << tries);   /* the network: wait, then continue from the bytes we have */
        }
        uint64_t got = 0;
        plat_file_size(c.local, &got);
        plat_file_close(c.local);
        if (rc == REMOTE_OK && got != size) rc = REMOTE_E_INTERNAL;
        if (rc != REMOTE_OK) {
            plat_delete_file(api);
            return rc == REMOTE_E_CANCELLED ? PLAT_ERR_OPERATION_ABORTED : remoteview_error(rc);
        }
        if (plat_move(api, dapi, PLAT_MOVE_REPLACE)) return 0;
        uint32_t e = plat_last_error();
        plat_delete_file(api);         /* the name belongs to a folder or to a file in use: no part stays */
        return e;
    }
    if (!src->loc && dst->loc) {   /* upload: chunks; the process puts the file in place after the last one */
        wchar_t api[32768];
        path_for_api(api, countof(api), src->path);
        PlatFile *f = plat_file_open(api, PLAT_OPEN_READ | PLAT_SHARE_READ | PLAT_OPEN_SEQUENTIAL);
        if (!f) return plat_last_error();
        uint8_t *buf = malloc(REMOTE_CHUNK);
        if (!buf) { plat_file_close(f); return PLAT_ERR_NOT_ENOUGH_MEMORY; }
        uint64_t at = 0, has = 0;
        int rc = REMOTE_OK, tries = 0;
        bool begun = false;
        for (;;) {
            if (plat_atomic_get(&j->cancel)) { rc = REMOTE_E_CANCELLED; break; }
            uint32_t n = 0;
            plat_file_seek(f, (int64_t)at, PLAT_SEEK_SET, NULL);
            if (size - at > 0 && !plat_file_read(f, buf, (uint32_t)(size - at > REMOTE_CHUNK ? REMOTE_CHUNK : size - at), &n)) {
                rc = REMOTE_E_INTERNAL;
                break;
            }
            if (!n && at < size) { rc = REMOTE_E_INTERNAL; break; }   /* the file became shorter: its end never comes */
            bool last = at + n >= size;
            uint8_t flags = (begun ? 0 : REMOTE_W_BEGIN) | (last ? REMOTE_W_END : 0);
            rc = remote_write(dst->loc, dst->inner, at, flags, buf, n, &has, NULL);
            if (retry(rc) && tries < 3) {
                plat_sleep(1000u << tries++);
                /* The process kept the chunks it has: an empty chunk at the size it reports asks for that size. */
                if (rc == REMOTE_E_GONE) {   /* a new process has nothing: start again */
                    begun = false;
                    at = 0;
                } else if (remote_write(dst->loc, dst->inner, at, 0, buf, 0, &has, NULL) == REMOTE_OK) at = has;
                continue;
            }
            if (rc != REMOTE_OK) break;
            begun = true;
            if (has != at + n) { at = has; continue; }   /* the process has another size: continue from it */
            add_done(j, n);
            at += n;
            if (last) break;
        }
        free(buf);
        plat_file_close(f);
        return rc == REMOTE_OK ? 0 : rc == REMOTE_E_CANCELLED ? PLAT_ERR_OPERATION_ABORTED : remoteview_error(rc);
    }
    if (src->loc && dst->loc) {   /* remote to remote, through this process */
        c.dst = dst;
        c.buf = malloc(REMOTE_CHUNK);
        if (!c.buf) return PLAT_ERR_NOT_ENOUGH_MEMORY;
        int rc = remote_read(src->loc, src->inner, 0, UINT64_MAX, relay, &c, NULL);
        if (c.rc) rc = c.rc;
        if (rc == REMOTE_OK) {
            uint64_t has;
            rc = remote_write(dst->loc, dst->inner, c.sent, (c.sent == 0 ? REMOTE_W_BEGIN : 0) | REMOTE_W_END, c.buf,
                              c.buf_n, &has, NULL);
            if (rc == REMOTE_OK && has != size) rc = REMOTE_E_INTERNAL;
            add_done(j, c.buf_n);
        }
        free(c.buf);
        return rc == REMOTE_OK ? 0 : rc == REMOTE_E_CANCELLED ? PLAT_ERR_OPERATION_ABORTED : remoteview_error(rc);
    }
    return PLAT_ERR_NOT_SUPPORTED;   /* local to local is the shell's work */
}

static int by_name(const void *a, const void *b) { return plat_path_cmp(*(const wchar_t *const *)a, *(const wchar_t *const *)b); }

/* Two names of a server can be one name on this disk ("Readme" and "README"). The second file would replace the first one. */
static bool names_meet(wchar_t *const *names, int n) {
    const wchar_t **s = malloc((size_t)(n ? n : 1) * sizeof *s);
    if (!s) return true;
    for (int i = 0; i < n; i++) s[i] = names[i];
    qsort((void *)s, (size_t)n, sizeof *s, by_name);
    bool meet = false;
    for (int i = 1; i < n && !meet; i++) meet = !plat_path_cmp(s[i - 1], s[i]);
    free((void *)s);
    return meet;
}

/* What one level of folders needs. It is not on the stack: a few levels would fill the 1 MB of a thread. */
typedef struct Level {
    wchar_t from[32768], to[32768];
    Side src, dst;
} Level;

/* Copies src (a file, or a folder and everything in it) to dst, merging with a folder there. */
static uint32_t copy_tree(OpsJob *j, const Side *src, const Side *dst, const Meta *m) {
#ifdef _WIN32
    /* a name of a server with ":" would be a hidden stream of another file here */
    if (src->loc && !dst->loc && ops_check_name(path_leaf(dst->path)) == OPS_NAME_CHARS) return PLAT_ERR_INVALID_NAME;
#endif
    if (!m->dir) return copy_file(j, src, dst, m->size);
    uint32_t err = side_mkdir(dst);
    if (err) return err;
    Level *v = malloc(sizeof *v);
    if (!v) return PLAT_ERR_NOT_ENOUGH_MEMORY;
    /* the names in src: from the location, or from the disk */
    wchar_t **names = NULL;
    Meta *metas = NULL;
    int n = 0, cap = 0;
    bool skipped = false;   /* an entry that this copy does not copy */
    if (src->loc) {
        RemoteListing l;
        int rc = remote_list(src->loc, src->inner, &l, NULL);
        if (rc != REMOTE_OK) { free(v); return remoteview_error(rc); }
        names = calloc((size_t)l.count + 1, sizeof *names);
        metas = calloc((size_t)l.count + 1, sizeof *metas);
        if (!names || !metas) err = PLAT_ERR_NOT_ENOUGH_MEMORY;
        for (int i = 0; !err && i < l.count; i++) {
            wchar_t w[1024];
            if (w_from_u8(w, countof(w), l.items[i].name, -1) <= 0 || l.items[i].kind == REMOTE_LINK) { skipped = true; continue; }
            metas[n] = (Meta){ l.items[i].kind == REMOTE_DIR, l.items[i].size };
            if ((names[n] = w_dup(w)) != NULL) n++;
            else err = PLAT_ERR_NOT_ENOUGH_MEMORY;
        }
        remote_listing_free(&l);
        if (!err && !dst->loc && names_meet(names, n)) err = PLAT_ERR_ALREADY_EXISTS;
    } else {
        path_for_api(v->from, countof(v->from), src->path);
        PlatDir *d = plat_dir_open(v->from, 0);
        if (!d) { err = plat_last_error(); free(v); return err; }
        PlatDirEntry e;
        bool end = false;
        while (!err && !(end = !plat_dir_next(d, &e))) {
            if (!wcscmp(e.name, L".") || !wcscmp(e.name, L"..")) continue;
            if ((e.attrs & PLAT_ATTR_REPARSE_POINT) && path_join(v->from, countof(v->from), src->path, e.name)) seed_as_file(v->from, &e.attrs, &e.size);
            if (e.attrs & PLAT_ATTR_REPARSE_POINT) { skipped = true; continue; }   /* links and junctions stay here */
            if (n == cap) {
                cap = cap ? cap * 2 : 64;
                wchar_t **nn = realloc(names, sizeof *nn * (size_t)cap);
                Meta *nm = realloc(metas, sizeof *nm * (size_t)cap);
                if (nn) names = nn;
                if (nm) metas = nm;
                if (!nn || !nm) { err = PLAT_ERR_NOT_ENOUGH_MEMORY; break; }
            }
            metas[n] = (Meta){ (e.attrs & PLAT_ATTR_DIRECTORY) != 0, e.size };
            if ((names[n] = w_dup(e.name)) != NULL) n++;
            else err = PLAT_ERR_NOT_ENOUGH_MEMORY;
        }
        /* a list that broke off is not the whole folder, and a move deletes the folder afterwards */
        if (end && plat_last_error() != PLAT_ERR_NO_MORE_FILES) err = plat_last_error();
        plat_dir_close(d);
    }
    for (int i = 0; i < n && !err; i++) {
        if (plat_atomic_get(&j->cancel)) { err = PLAT_ERR_OPERATION_ABORTED; break; }
        if (!path_join(v->from, countof(v->from), src->path, names[i]) || !path_join(v->to, countof(v->to), dst->path, names[i]) ||
            !side_of(&v->src, src->loc, v->from) || !side_of(&v->dst, dst->loc, v->to)) { err = PLAT_ERR_FILENAME_EXCED_RANGE; break; }
        err = copy_tree(j, &v->src, &v->dst, &metas[i]);
    }
    /* A move must not delete the source when an entry stayed there. */
    if (!err && skipped && j->kind == JOB_MOVE) err = PLAT_ERR_NOT_SUPPORTED;
    for (int i = 0; i < n; i++) free(names[i]);
    free(names);
    free(metas);
    free(v);
    return err;
}

static void remote_item(OpsJob *j, JobItem *it) {
    Side src, dst;
    if (!side_of(&src, it->src_loc, it->path)) { it->state = OPS_ITEM_FAILED; it->error = PLAT_ERR_NETWORK_UNREACHABLE; return; }
    if ((rpath_is_remote(it->path) && !it->src_loc)) { it->state = OPS_ITEM_FAILED; it->error = PLAT_ERR_NETWORK_UNREACHABLE; return; }
    Meta m;
    uint32_t err = side_stat(&src, &m);
    if (err) { it->state = OPS_ITEM_FAILED; it->error = err; return; }

    if (j->kind == JOB_DELETE) {
        err = side_delete(&src, m.dir);
        it->state = err ? OPS_ITEM_FAILED : OPS_ITEM_DONE;
        it->error = err;
        return;
    }
    if (rpath_is_remote(it->dir) && !it->dst_loc) { it->state = OPS_ITEM_FAILED; it->error = PLAT_ERR_NETWORK_UNREACHABLE; return; }
    const wchar_t *name = it->name ? it->name : path_leaf(it->path);
    wchar_t target[32768], alt[600];
    if (!path_join(target, countof(target), it->dir, name) || !side_of(&dst, it->dst_loc, target)) {
        it->state = OPS_ITEM_FAILED;
        it->error = PLAT_ERR_FILENAME_EXCED_RANGE;
        return;
    }
    if (ops_inside(it->dir, it->path)) { it->state = OPS_ITEM_INTO_ITSELF; return; }
    bool same_place = !wcscmp(target, it->path);
    if (same_place && j->kind == JOB_MOVE) { it->state = OPS_ITEM_SKIPPED; return; }
    Meta there;
    uint32_t taken = side_stat(&dst, &there);
    if (taken == 0 || same_place) {
        if (j->how == OPS_SKIP) { it->state = OPS_ITEM_SKIPPED; return; }
        if (j->how == OPS_KEEP_BOTH || same_place) {
            for (int k = 2; k < 1000 && taken == 0; k++) {
                numbered(name, k, alt, countof(alt));
                if (!path_join(target, countof(target), it->dir, alt) || !side_of(&dst, it->dst_loc, target)) break;
                taken = side_stat(&dst, &there);
            }
            if (taken == 0) { it->state = OPS_ITEM_FAILED; it->error = PLAT_ERR_ALREADY_EXISTS; return; }
        }
    } else if (taken != PLAT_ERR_FILE_NOT_FOUND) {
        it->state = OPS_ITEM_FAILED;
        it->error = taken;
        return;
    }
    /* A move in one location is a rename there. */
    if (j->kind == JOB_MOVE && src.loc && src.loc == dst.loc && taken == PLAT_ERR_FILE_NOT_FOUND) {
        int rc = remote_rename(src.loc, src.inner, dst.inner, NULL);
        if (rc == REMOTE_OK) {
            it->state = OPS_ITEM_DONE;
            it->now = w_dup(target);
            add_done(j, m.size);
            return;
        }
        if (rc != REMOTE_E_UNSUPPORTED) { it->state = OPS_ITEM_FAILED; it->error = remoteview_error(rc); return; }
    }
    err = copy_tree(j, &src, &dst, &m);
    if (!err) {
        /* the copy counts when the destination is there with the size of the source */
        Meta got;
        err = side_stat(&dst, &got);
        if (!err && (got.dir != m.dir || (!m.dir && got.size != m.size))) err = PLAT_ERR_GEN_FAILURE;
    }
    if (!err && j->kind == JOB_MOVE) err = side_delete(&src, m.dir);
    if (err == PLAT_ERR_OPERATION_ABORTED) { it->state = OPS_ITEM_PENDING; j->result.aborted = true; return; }
    it->state = err ? OPS_ITEM_FAILED : OPS_ITEM_DONE;
    it->error = err;
    if (!err) it->now = w_dup(target);
}

static unsigned remote_worker(void *arg) {
    OpsJob *j = arg;
    /* the size of the work, in KiB: the files at the top level (a folder counts when it is done) */
    long total = 0;
    for (int i = 0; i < j->count; i++) {
        Side s;
        Meta m;
        if (side_of(&s, j->items[i].src_loc, j->items[i].path) && !side_stat(&s, &m) && !m.dir) total += (long)(m.size >> 10);
    }
    plat_atomic_set(&j->work_total, total);
    same_targets(j);
    for (int i = 0; i < j->count && !j->result.aborted; i++) {
        if (plat_atomic_get(&j->cancel)) { j->result.aborted = true; break; }
        plat_atomic_set(&j->current, i);
        if (j->items[i].state == OPS_ITEM_PENDING) remote_item(j, &j->items[i]);
        plat_atomic_inc(&j->items_done);
    }
    tally(j);
    plat_atomic_set(&j->finished, 1);
    if (j->wake) j->wake();
    return 0;
}
