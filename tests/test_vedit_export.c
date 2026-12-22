/* The failure tests of the export of the video editor (src/vedit/export.c, journal.c, run.c), with the real ffmpeg
 * and the fake tool tests/vedit_fake_ffmpeg.c (docs/plans/m13-export.md, section 2.8 and step 3).
 *
 * Each case has its own fixture folder %TEMP%\conq-vexp-<pid>\<case> with the source video and two other files
 * ("other.txt" and "other.mp4"), and its journal folder. Before the export, the test records the name, size,
 * write time and SHA-256 of each item. After the case, the common check is:
 * - each recorded item has the same name, size, write time and hash;
 * - no item is in the folder that was not there before, except the published file of a case that passes;
 * - no ".conqueror-edit-*" folder is in the folder;
 * - the journal folder is empty;
 * - no process that the case started still runs (each pid of the progress reports and of VEDIT_FAKE_PIDS).
 *
 * The crash cases start a copy of this program with "--child <fault> <source> <journal folder> <pids file>". The
 * child runs an export with a test fault that waits for ever. The test kills the child with TerminateProcess and
 * then runs vedit_recover.
 *
 * The replace cases send a fixture file to the Recycle Bin. The test restores it with plat_recycle_restore. At the
 * end, the test reads the "$I" files of the Recycle Bin of this user, and removes each item that came from the
 * fixture folder (this occurs only when a check failed).
 *
 * When the test does not find ffmpeg.exe or ffprobe.exe, it returns 77 (ctest shows the test as skipped). */
#include "test.h"
#include "vedit.h"
#include "plat_fileop.h"
#include "plat_proc.h"

#ifdef _WIN32
#include <aclapi.h>
#endif
#include "plat/plat_hash.h"
#ifdef _WIN32
#include <sddl.h>
#endif
#include <tlhelp32.h>
#include <stdio.h>
#include <stdlib.h>

#define S(x) ((int64_t)((x) * 1000000.0 + ((x) >= 0 ? 0.5 : -0.5)))   /* seconds to microseconds */
#define PATH_CAP (MAX_PATH * 2)

static wchar_t g_ffmpeg[VEDIT_PATH], g_ffprobe[VEDIT_PATH], g_fake[VEDIT_PATH], g_self[VEDIT_PATH];
static VeditCaps g_caps;
static wchar_t g_m8[PATH_CAP], g_m60[PATH_CAP];   /* the master videos: 8 s and 60 s */
static bool g_have_fake;

/* ---- helpers --------------------------------------------------------------------------------------------------- */

typedef struct Text { char *p; size_t n, cap; } Text;

static void text_add(void *user, const char *b, int n) {
    Text *t = user;
    if (t->n + (size_t)n + 1 > t->cap) {
        size_t nc = t->cap ? t->cap * 2 : 4096;
        while (nc < t->n + (size_t)n + 1) nc *= 2;
        char *p = realloc(t->p, nc);
        if (!p) return;
        t->p = p;
        t->cap = nc;
    }
    memcpy(t->p + t->n, b, (size_t)n);
    t->n += (size_t)n;
    t->p[t->n] = 0;
}

static int count_args(const wchar_t **args) {
    int n = 0;
    while (args[n]) n++;
    return n;
}

static int run_tool(const wchar_t *exe, const wchar_t **args, Text *out) {
    char tail[1024];
    int rc = vedit_run(exe, args, count_args(args), NULL, out ? text_add : NULL, out, NULL, tail, (int)sizeof tail);
    if (rc != 0) printf("  the tool failed (%d): %s\n", rc, tail);
    return rc;
}

static bool exists(const wchar_t *p) { return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }

static const wchar_t *leaf_of(const wchar_t *p) {
    const wchar_t *s = wcsrchr(p, L'\\');
    return s ? s + 1 : p;
}

static bool write_file(const wchar_t *path, const char *data) {
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD w = 0, n = (DWORD)strlen(data);
    bool ok = WriteFile(h, data, n, &w, NULL) && w == n;
    CloseHandle(h);
    return ok;
}

/* True when the file has exactly these bytes. */
static bool file_is(const wchar_t *path, const char *data) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    char buf[256];
    DWORD got = 0;
    bool ok = ReadFile(h, buf, sizeof buf, &got, NULL) && got == strlen(data) && !memcmp(buf, data, got);
    CloseHandle(h);
    return ok;
}

static bool sha256_file(const wchar_t *path, uint8_t out[32]) {
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;
    PlatHash *h = plat_hash_new(PLAT_HASH_SHA256);
    bool ok = h != NULL;
    static unsigned char buf[1 << 16];
    DWORD got = 0;
    while (ok && ReadFile(f, buf, sizeof buf, &got, NULL) && got) ok = plat_hash_add(h, buf, got);
    if (ok) ok = plat_hash_finish(h, out, 32) == 32;
    plat_hash_free(h);
    CloseHandle(f);
    return ok;
}

/* The number of items in a folder ("." and ".." not counted). */
static int items_in(const wchar_t *folder) {
    wchar_t pat[PATH_CAP];
    _snwprintf(pat, PATH_CAP, L"%ls\\*", folder);
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return 0;
    int n = 0;
    do if (wcscmp(fd.cFileName, L".") && wcscmp(fd.cFileName, L"..")) n++; while (FindNextFileW(f, &fd));
    FindClose(f);
    return n;
}

static int temp_dirs_in(const wchar_t *folder) {
    wchar_t pat[PATH_CAP];
    _snwprintf(pat, PATH_CAP, L"%ls\\.conqueror-edit-*", folder);
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return 0;
    int n = 0;
    do n++; while (FindNextFileW(f, &fd));
    FindClose(f);
    return n;
}

/* The names of the items in a folder, one after the other, for a compare. */
static void names_in(const wchar_t *folder, wchar_t *out, int cap) {
    out[0] = 0;
    wchar_t pat[PATH_CAP];
    _snwprintf(pat, PATH_CAP, L"%ls\\*", folder);
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return;
    int n = 0;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        int k = _snwprintf(out + n, (size_t)(cap - n - 1), L"%ls|", fd.cFileName);
        if (k > 0) n += k;
    } while (FindNextFileW(f, &fd) && n < cap - MAX_PATH - 2);
    out[n] = 0;
    FindClose(f);
}

static bool find_journal(const wchar_t *dir, wchar_t *out) {
    wchar_t pat[PATH_CAP];
    _snwprintf(pat, PATH_CAP, L"%ls\\vedit-*.job", dir);
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return false;
    _snwprintf(out, PATH_CAP, L"%ls\\%ls", dir, fd.cFileName);
    FindClose(f);
    return true;
}

/* ---- the processes that a case starts -------------------------------------------------------------------------- */

typedef struct Proc { HANDLE h; DWORD pid; } Proc;

/* True when the image of the process is one of the programs that the tests start. */
static bool our_program(HANDLE h) {
    wchar_t img[PATH_CAP];
    DWORD n = PATH_CAP;
    if (!QueryFullProcessImageNameW(h, 0, img, &n)) return false;
    const wchar_t *leaf = leaf_of(img);
    return !_wcsicmp(leaf, L"ffmpeg" PLAT_EXE) || !_wcsicmp(leaf, L"ffprobe" PLAT_EXE) ||
           !_wcsicmp(leaf, L"vedit_fake_ffmpeg" PLAT_EXE) || !_wcsicmp(leaf, L"test_vedit_export" PLAT_EXE);
}

/* ---- the fixture of a case ------------------------------------------------------------------------------------- */

typedef struct Item { wchar_t name[MAX_PATH]; bool dir, skip; uint64_t size, mtime; uint8_t sha[32]; } Item;

typedef struct Case {
    wchar_t dir[PATH_CAP], journal[PATH_CAP], source[PATH_CAP], pids[PATH_CAP];
    Item    items[8];
    int     nitems;
    Proc    procs[64];
    int     nprocs;
} Case;

static Item *item_named(Case *c, const wchar_t *name) {
    for (int i = 0; i < c->nitems; i++)
        if (!_wcsicmp(c->items[i].name, name)) return &c->items[i];
    return NULL;
}

/* Keeps a handle on the process, so that its id can not be used again before the check. A process that is not a
 * program of the tests (an id that was used again) is not kept. */
static void track_pid(Case *c, DWORD pid) {
    if (!pid || pid == GetCurrentProcessId()) return;
    for (int i = 0; i < c->nprocs; i++)
        if (c->procs[i].pid == pid) return;
    if (c->nprocs == (int)(sizeof c->procs / sizeof c->procs[0])) return;
    HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (h && !our_program(h)) { CloseHandle(h); h = NULL; }
    c->procs[c->nprocs].pid = pid;
    c->procs[c->nprocs].h = h;   /* NULL: the process ended before the test saw it */
    c->nprocs++;
}

/* Reads the ids in the pids file (one number on each line). */
static int read_pids(const wchar_t *path, DWORD *out, int max) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    char buf[4096];
    DWORD got = 0;
    ReadFile(h, buf, sizeof buf - 1, &got, NULL);
    CloseHandle(h);
    buf[got] = 0;
    int n = 0;
    for (char *s = buf; *s && n < max;) {
        char *end;
        unsigned long v = strtoul(s, &end, 10);
        if (end == s) { s++; continue; }
        if (v) out[n++] = (DWORD)v;
        s = end;
    }
    return n;
}

static void track_pid_file(Case *c) {
    DWORD pids[64];
    int n = read_pids(c->pids, pids, 64);
    for (int i = 0; i < n; i++) track_pid(c, pids[i]);
}

/* True when each process of the case ended within ms. */
static bool procs_ended(Case *c, DWORD ms) {
    DWORD t0 = GetTickCount();
    bool all = true;
    for (int i = 0; i < c->nprocs; i++) {
        if (!c->procs[i].h) continue;
        DWORD used = GetTickCount() - t0, left = used < ms ? ms - used : 0;
        if (WaitForSingleObject(c->procs[i].h, left) != WAIT_OBJECT_0) {
            printf("  process %lu still runs\n", (unsigned long)c->procs[i].pid);
            all = false;
        }
    }
    return all;
}

static bool record(Item *it, const wchar_t *path) {
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &a)) return false;
    it->dir = (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (it->dir) return true;
    it->size = ((uint64_t)a.nFileSizeHigh << 32) | a.nFileSizeLow;
    it->mtime = ((uint64_t)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
    return sha256_file(path, it->sha);
}

/* Records each item of the case folder. */
static void snapshot(Case *c) {
    c->nitems = 0;
    wchar_t pat[PATH_CAP];
    _snwprintf(pat, PATH_CAP, L"%ls\\*", c->dir);
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        if (c->nitems == (int)(sizeof c->items / sizeof c->items[0])) break;
        Item *it = &c->items[c->nitems];
        memset(it, 0, sizeof *it);
        wcsncpy(it->name, fd.cFileName, MAX_PATH - 1);
        wchar_t p[PATH_CAP];
        _snwprintf(p, PATH_CAP, L"%ls\\%ls", c->dir, fd.cFileName);
        CHECK(record(it, p));
        c->nitems++;
    } while (FindNextFileW(f, &fd));
    FindClose(f);
}

static bool item_same(Case *c, const Item *it) {
    wchar_t p[PATH_CAP];
    _snwprintf(p, PATH_CAP, L"%ls\\%ls", c->dir, it->name);
    Item now;
    memset(&now, 0, sizeof now);
    if (!record(&now, p) || now.dir != it->dir) return false;
    return it->dir || (now.size == it->size && now.mtime == it->mtime && !memcmp(now.sha, it->sha, 32));
}

static bool case_begin(Case *c, const wchar_t *name, const wchar_t *master) {
    memset(c, 0, sizeof *c);
    printf("  case %ls\n", name);
    fx_path(c->dir, name);
    _snwprintf(c->journal, PATH_CAP, L"%ls\\journal", c->dir);
    _snwprintf(c->source, PATH_CAP, L"%ls\\source.mp4", c->dir);
    _snwprintf(c->pids, PATH_CAP, L"%ls\\%ls.pids", fixture_root, name);
    DeleteFileW(c->pids);
    SetEnvironmentVariableW(L"VEDIT_FAKE_PIDS", c->pids);
    wchar_t p[PATH_CAP];
    _snwprintf(p, PATH_CAP, L"%ls\\other.mp4", c->dir);
    bool ok = CreateDirectoryW(c->dir, NULL) && CreateDirectoryW(c->journal, NULL) &&
              CopyFileW(master, c->source, TRUE) && CopyFileW(g_m8, p, TRUE);
    _snwprintf(p, PATH_CAP, L"%ls\\other.txt", c->dir);
    ok = ok && write_file(p, "Another file of the user. The export must not change it.\r\n");
    CHECK(ok);
    snapshot(c);
    CHECK(c->nitems == 4);
    return ok;
}

/* The common check (see the top of the file), then the clean-up of the case. published: the file that the case
 * made, or NULL. */
static void case_end(Case *c, const wchar_t *published) {
    for (int i = 0; i < c->nitems; i++) {
        if (c->items[i].skip) continue;
        bool same = item_same(c, &c->items[i]);
        if (!same) printf("  FAIL: %ls changed\n", c->items[i].name);
        CHECK(same);
    }
    wchar_t pat[PATH_CAP];
    _snwprintf(pat, PATH_CAP, L"%ls\\*", c->dir);
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW(pat, &fd);
    if (f != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            if (item_named(c, fd.cFileName)) continue;
            if (published && published[0] && !_wcsicmp(fd.cFileName, leaf_of(published))) continue;
            printf("  FAIL: a new item: %ls\n", fd.cFileName);
            CHECK(false);
        } while (FindNextFileW(f, &fd));
        FindClose(f);
    }
    if (published && published[0]) {
        wchar_t parent[PATH_CAP];
        wcscpy(parent, published);
        wchar_t *s = wcsrchr(parent, L'\\');
        if (s) *s = 0;
        CHECK(!_wcsicmp(parent, c->dir) && exists(published));
    }
    CHECK(temp_dirs_in(c->dir) == 0);
    CHECK(items_in(c->journal) == 0);
    track_pid_file(c);
    CHECK(procs_ended(c, 3000));
    for (int i = 0; i < c->nprocs; i++)
        if (c->procs[i].h) CloseHandle(c->procs[i].h);
    c->nprocs = 0;
    if (published && published[0]) DeleteFileW(published);
    fx_remove_tree(c->dir);
    DeleteFileW(c->pids);
    CHECK(!exists(c->dir));
}

/* ---- lists and plans ------------------------------------------------------------------------------------------- */

static bool scan_keys(VeditSource *s) {
    VeditScan *scan = vedit_probe_keys_start(g_ffprobe, s, NULL, NULL);
    if (!scan) return false;
    DWORD t0 = GetTickCount();
    while (vedit_probe_keys_state(scan) == VEDIT_SCAN_RUNNING && GetTickCount() - t0 < 60000) Sleep(10);
    bool ok = vedit_probe_keys_state(scan) == VEDIT_SCAN_DONE;
    vedit_probe_keys_stop(scan);
    return ok;
}

static VeditList *open_list(const wchar_t *path) {
    VeditSource s;
    char err[256];
    if (!vedit_probe_source(g_ffprobe, path, &s, NULL, err, (int)sizeof err)) {
        printf("  probe failed: %s\n", err);
        return NULL;
    }
    s.keys = vedit_keys_new();
    if (!scan_keys(&s)) { printf("  the keyframe scan failed\n"); vedit_keys_free(s.keys); return NULL; }
    VeditList *l = vedit_list_new();
    if (vedit_add_source(l, &s) < 0) { vedit_keys_free(s.keys); vedit_list_free(l); return NULL; }
    return l;
}

static int cmp64(const void *a, const void *b) {
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return x < y ? -1 : x > y;
}

/* Makes the timeline the source ranges [in, out) in this order (seconds from the start of the file). */
static bool arrange(VeditList *l, const double (*r)[2], int n) {
    const VeditSource *s = &l->sources[0];
    int64_t st = s->start_us, end = s->start_us + s->duration_us;
    int64_t cuts[32];
    int nc = 0;
    for (int i = 0; i < n; i++)
        for (int j = 0; j < 2; j++) {
            int64_t t = st + S(r[i][j]);
            if (t > st && t < end) cuts[nc++] = t;
        }
    qsort(cuts, (size_t)nc, sizeof cuts[0], cmp64);
    for (int i = 0; i < nc; i++) {
        if (i > 0 && cuts[i] == cuts[i - 1]) continue;
        if (!vedit_split(l, cuts[i] - st)) { printf("  split failed (%d)\n", l->why); return false; }
    }
    int k = l->nclips;
    int64_t tol = vedit_min_clip_us(s) / 2;
    for (int i = 0; i < n; i++) {
        int64_t in = st + S(r[i][0]), out = st + S(r[i][1]);
        int c = -1;
        for (int j = 0; j < k; j++)
            if (llabs(l->clips[j].in_us - in) <= tol && llabs(l->clips[j].out_us - out) <= tol) c = j;
        if (c < 0 || !vedit_copy(l, c) || !vedit_paste(l, vedit_length(l))) { printf("  range %d not found\n", i); return false; }
    }
    for (int i = 0; i < k; i++) vedit_delete(l, 0);
    return l->nclips == n;
}

/* A plan for the source of the case, with the target in the case folder. r NULL: all of the source. */
static VeditPlan *make_plan(const wchar_t *source, const wchar_t *folder, bool encode, const double (*r)[2], int n) {
    VeditList *l = open_list(source);
    CHECK(l != NULL);
    if (!l) return NULL;
    bool ok = !r || arrange(l, r, n);
    CHECK(ok);
    VeditPlan *p = ok ? vedit_plan_new() : NULL;
    if (p) {
        VeditOptions o = { 0 };
        o.encode = encode;
        o.preset = VEDIT_HIGH;
        o.folder = folder;
        char err[256] = "";
        ok = vedit_plan_build(l, &o, &g_caps, g_ffmpeg, p, err, (int)sizeof err);
        if (!ok) printf("  the plan failed: %s\n", err);
        CHECK(ok);
        if (!ok) { vedit_plan_free(p); free(p); p = NULL; }
    }
    vedit_list_free(l);   /* the UI lets go of the source: the plan has copies of the paths */
    return p;
}

static void free_plan(VeditPlan *p) {
    if (!p) return;
    vedit_plan_free(p);
    free(p);
}

/* Changes the argument after key in step s. */
static bool set_arg_after(VeditStep *s, const wchar_t *key, const wchar_t *value) {
    for (int i = 0; i + 1 < s->argc; i++)
        if (!wcscmp(s->argv[i], key)) {
            free(s->argv[i + 1]);
            s->argv[i + 1] = _wcsdup(value);
            return s->argv[i + 1] != NULL;
        }
    return false;
}

/* Puts two arguments before the last argument (the output) of step s. */
static bool insert_before_output(VeditStep *s, const wchar_t *a, const wchar_t *b) {
    wchar_t **v = realloc(s->argv, sizeof *v * (size_t)(s->argc + 2));
    if (!v) return false;
    s->argv = v;
    v[s->argc + 1] = v[s->argc - 1];
    v[s->argc - 1] = _wcsdup(a);
    v[s->argc] = _wcsdup(b);
    s->argc += 2;
    return v[s->argc - 3] && v[s->argc - 2];
}

/* ---- the run of a case ----------------------------------------------------------------------------------------- */

enum { ACT_NONE, ACT_STOP, ACT_KILL, ACT_MAKE_FINAL, ACT_DELETE_SOURCE, ACT_LOCK_OUT, ACT_DENY_ADD };

typedef struct Deny Deny;
static bool deny_add(const wchar_t *dir, Deny *d);
static Deny *g_deny;   /* ACT_DENY_ADD: the deny entry of the case */

static const char FINAL_BYTES[] = "The test made this file with the final name during the export.";

typedef struct Ctx {
    Case            *c;
    const VeditPlan *p;
    int              act;
    volatile long    stop;
    bool             acted, act_ok;
    DWORD            acted_at, last_try;
    int              reports;
    bool             had_pid;
    HANDLE           lock;      /* ACT_LOCK_OUT: a handle on the output with no delete sharing */
    bool             blocked;   /* ACT_DENY_ADD: the deny entry stops a new file in the folder */
} Ctx;

static void on_progress(void *user, const VeditProgress *p) {
    Ctx *x = user;
    x->reports++;
    if (p->pid) { x->had_pid = true; track_pid(x->c, p->pid); }
    DWORD now = GetTickCount();
    switch (x->act) {
    case ACT_STOP:
    case ACT_KILL:
        /* the first progress of the encode */
        if (!x->acted && p->pid && p->phase == VEDIT_PHASE_RUN && p->done_us > 0) {
            x->acted = true;
            x->acted_at = now;
            if (x->act == ACT_STOP) { x->stop = 1; x->act_ok = true; }
            else x->act_ok = plat_proc_kill_tree_id(p->pid, 1);
        }
        break;
    case ACT_MAKE_FINAL:
        if (!x->acted && p->pid) {
            x->acted = true;
            x->act_ok = write_file(x->p->final_path, FINAL_BYTES);
        }
        break;
    case ACT_DELETE_SOURCE:
        /* during the last step: again each 50 ms until it works */
        if (!x->act_ok && p->pid && p->step == p->nsteps - 1 && (!x->acted || now - x->last_try >= 50)) {
            x->acted = true;
            x->last_try = now;
            x->act_ok = DeleteFileW(x->c->source) != 0;
        }
        break;
    case ACT_LOCK_OUT:
    case ACT_DENY_ADD:
        /* the output passed the check, and the replace did not start */
        if (!x->acted && p->phase == VEDIT_PHASE_PUBLISH) {
            x->acted = true;
            if (x->act == ACT_LOCK_OUT) {
                x->lock = CreateFileW(x->p->temp_files[x->p->ntemp - 1], GENERIC_READ, FILE_SHARE_READ, NULL,
                                      OPEN_EXISTING, 0, NULL);
                x->act_ok = x->lock != INVALID_HANDLE_VALUE;
            } else {
                x->act_ok = deny_add(x->c->dir, g_deny);
                wchar_t probe[PATH_CAP];
                _snwprintf(probe, PATH_CAP, L"%ls\\probe.txt", x->c->dir);
                x->blocked = x->act_ok && !write_file(probe, "x");
                if (x->act_ok && !x->blocked) DeleteFileW(probe);
            }
        }
        break;
    default:
        break;
    }
}

static VeditExportOptions options(Case *c, bool replace) {
    VeditExportOptions o = { 0 };
    o.ffprobe = g_ffprobe;
    o.journal_dir = c->journal;
    o.replace = replace;
    return o;
}

static VeditExportState run_case(Case *c, const VeditPlan *p, int act, bool replace, Ctx *x, VeditResult *r) {
    memset(x, 0, sizeof *x);
    x->c = c;
    x->p = p;
    x->act = act;
    VeditExportOptions o = options(c, replace);
    VeditExportState st = vedit_export_run(p, &o, &x->stop, on_progress, x, r);
    printf("    state %d: %s%s%ls\n", (int)st, r->err[0] ? r->err : "(no text)", r->done_path[0] ? " -> " : "",
           r->done_path);
    if (st != VEDIT_EXPORT_DONE) CHECK(r->done_path[0] == 0 && r->err[0] && !r->replaced);
    return st;
}

static bool probe_ok(const wchar_t *path, int64_t *duration) {
    VeditSource s;
    char err[256];
    bool ok = vedit_probe_source(g_ffprobe, path, &s, NULL, err, (int)sizeof err);
    if (!ok) printf("  probe of %ls: %s\n", path, err);
    if (ok && duration) *duration = s.duration_us;
    return ok;
}

/* Deletes a fixture item from the Recycle Bin: the $R item and its $I file. Only for a failed restore. */
static void drop_recycled(const wchar_t *recycled) {
    wchar_t i_path[PATH_CAP];
    wcsncpy(i_path, recycled, PATH_CAP - 1);
    i_path[PATH_CAP - 1] = 0;
    wchar_t *leaf = wcsrchr(i_path, L'\\');
    if (!leaf || wcsncmp(leaf, L"\\$R", 3) != 0 || !wcsstr(i_path, L"\\$Recycle.Bin\\")) return;
    leaf[2] = L'I';
    DWORD a = GetFileAttributesW(recycled);
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) fx_remove_tree(recycled);
    else { SetFileAttributesW(recycled, FILE_ATTRIBUTE_NORMAL); DeleteFileW(recycled); }
    DeleteFileW(i_path);
}

/* Restores the recycled source of the case to "restored.mp4", checks that it has the recorded bytes, then puts it
 * back at the path of the source in place of the new video. After this, the common check sees the source as
 * before. */
static void restore_source(Case *c, const wchar_t *recycled) {
    wchar_t back[PATH_CAP];
    _snwprintf(back, PATH_CAP, L"%ls\\restored.mp4", c->dir);
#ifdef _WIN32
    CHECK(wcsstr(recycled, L":\\$Recycle.Bin\\") != NULL && wcsstr(recycled, L"\\$R") != NULL);
#else
    CHECK(wcsstr(recycled, L"/files/") != NULL && wcsstr(recycled, L"Trash") != NULL);
#endif
    uint32_t e = plat_recycle_restore(recycled, back);
    CHECK(e == 0);
    if (e) { printf("  the restore failed: %u\n", e); drop_recycled(recycled); return; }
    Item *src = item_named(c, L"source.mp4"), now;
    memset(&now, 0, sizeof now);
    CHECK(src && record(&now, back) && now.size == src->size && now.mtime == src->mtime &&
          !memcmp(now.sha, src->sha, 32));
    CHECK(DeleteFileW(c->source));   /* the new video, which the test made */
    CHECK(MoveFileExW(back, c->source, 0));
}

/* ---- the deny entry of cases 5 and 14 -------------------------------------------------------------------------- */

#ifdef _WIN32
struct Deny { PSECURITY_DESCRIPTOR old_sd; PACL old_dacl, new_dacl; };

/* A deny entry for FILE_ADD_FILE and FILE_ADD_SUBDIRECTORY on a folder, for the user of this process. */
static bool deny_add(const wchar_t *dir, Deny *d) {
    memset(d, 0, sizeof *d);
    if (GetNamedSecurityInfoW(dir, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, &d->old_dacl, NULL,
                              &d->old_sd) != ERROR_SUCCESS)
        return false;
    HANDLE tok;
    BYTE buf[512];
    DWORD got = 0;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return false;
    BOOL ok = GetTokenInformation(tok, TokenUser, buf, sizeof buf, &got);
    CloseHandle(tok);
    if (!ok) return false;
    EXPLICIT_ACCESSW ea;
    memset(&ea, 0, sizeof ea);
    ea.grfAccessPermissions = FILE_ADD_FILE | FILE_ADD_SUBDIRECTORY;
    ea.grfAccessMode = DENY_ACCESS;
    ea.grfInheritance = NO_INHERITANCE;
    ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    ea.Trustee.TrusteeType = TRUSTEE_IS_USER;
    ea.Trustee.ptstrName = (LPWSTR)((TOKEN_USER *)buf)->User.Sid;
    if (SetEntriesInAclW(1, &ea, d->old_dacl, &d->new_dacl) != ERROR_SUCCESS) return false;
    return SetNamedSecurityInfoW((LPWSTR)dir, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, d->new_dacl,
                                 NULL) == ERROR_SUCCESS;
}

static void deny_remove(const wchar_t *dir, Deny *d) {
    if (d->old_dacl)
        SetNamedSecurityInfoW((LPWSTR)dir, SE_FILE_OBJECT,
                              DACL_SECURITY_INFORMATION | UNPROTECTED_DACL_SECURITY_INFORMATION, NULL, NULL,
                              d->old_dacl, NULL);
    if (d->new_dacl) LocalFree(d->new_dacl);
    if (d->old_sd) LocalFree(d->old_sd);
    memset(d, 0, sizeof *d);
}
#else
struct Deny { mode_t old; };

static bool deny_add(const wchar_t *dir, Deny *d) {
    struct stat st;
    memset(d, 0, sizeof *d);
    if (stat(wx(dir), &st)) return false;
    d->old = st.st_mode & 07777;
    return chmod(wx(dir), 0555) == 0;
}

static void deny_remove(const wchar_t *dir, Deny *d) {
    if (d->old) chmod(wx(dir), d->old);
    memset(d, 0, sizeof *d);
}
#endif

/* ---- the cases ------------------------------------------------------------------------------------------------- */

static Case g_case;
static VeditResult g_res;

static const double R13[1][2] = { { 1, 3 } };

/* 1. ffmpeg fails: an encode with "-c:v nosuchcodec". */
TEST(case_ffmpeg_error) {
    Case *c = &g_case;
    if (case_begin(c, L"01-ffmpeg-error", g_m8)) {
        VeditPlan *p = make_plan(c->source, c->dir, true, NULL, 0);
        if (p) {
            /* The step and each alternative (the next encoders): all fail. */
            for (VeditStep *st = &p->steps[0]; st; st = st->alt) CHECK(set_arg_after(st, L"-c:v", L"nosuchcodec"));
            Ctx x;
            CHECK(run_case(c, p, ACT_NONE, false, &x, &g_res) == VEDIT_EXPORT_FAILED);
            /* The text has the line of ffmpeg that tells why, not the last line ("Error opening output files:
             * Encoder not found"). */
            CHECK(strstr(g_res.err, "ffmpeg: Unknown encoder 'nosuchcodec'") != NULL);
            CHECK(x.had_pid);
            free_plan(p);
        }
    }
    case_end(c, NULL);
}

/* 1b. The first encoder fails and the next one makes the video (the fall back of the hardware export). The plan
 * of the processor has two encoders (OpenH264, then Media Foundation). */
TEST(case_fallback) {
    Case *c = &g_case;
    if (case_begin(c, L"01b-fallback", g_m8)) {
        VeditPlan *p = make_plan(c->source, c->dir, true, NULL, 0);
        if (p && !p->steps[0].alt) printf("    skipped: ffmpeg has one encoder only\n");
        if (p && p->steps[0].alt) {
            VeditEnc first = p->steps[0].enc, next = p->steps[0].alt->enc;
            CHECK(set_arg_after(&p->steps[0], L"-c:v", L"nosuchcodec"));
            Ctx x;
            CHECK(run_case(c, p, ACT_NONE, false, &x, &g_res) == VEDIT_EXPORT_DONE);
            CHECK(g_res.failed_enc == first && g_res.enc == next && g_res.err[0] == 0);
            int64_t d = 0;
            CHECK(probe_ok(g_res.done_path, &d) && llabs(d - S(8)) < S(0.5));
            case_end(c, g_res.done_path);
            free_plan(p);
            return;
        }
        free_plan(p);
    }
    case_end(c, NULL);
}

/* 2. Cancel at the first progress of an encode of a 60 s video: STOPPED within 3 s. */
TEST(case_cancel) {
    Case *c = &g_case;
    if (case_begin(c, L"02-cancel", g_m60)) {
        VeditPlan *p = make_plan(c->source, c->dir, true, NULL, 0);
        if (p) {
            Ctx x;
            CHECK(run_case(c, p, ACT_STOP, false, &x, &g_res) == VEDIT_EXPORT_STOPPED);
            DWORD ms = GetTickCount() - x.acted_at;
            printf("    stopped %lu ms after the stop\n", (unsigned long)ms);
            CHECK(x.acted && ms < 3000);
            CHECK(strstr(g_res.err, "stopped") != NULL);
            CHECK(procs_ended(c, 0));   /* ffmpeg ended before the export returned */
            free_plan(p);
        }
    }
    case_end(c, NULL);
}

/* 3. A kill of ffmpeg from outside (plat_proc_kill_tree_id) at the first progress: FAILED. */
TEST(case_outside_kill) {
    Case *c = &g_case;
    if (case_begin(c, L"03-outside-kill", g_m60)) {
        VeditPlan *p = make_plan(c->source, c->dir, true, NULL, 0);
        if (p) {
            Ctx x;
            CHECK(run_case(c, p, ACT_KILL, false, &x, &g_res) == VEDIT_EXPORT_FAILED);
            CHECK(x.acted && x.act_ok);
            free_plan(p);
        }
    }
    case_end(c, NULL);
}

/* 4. The process tree: the fake tool in mode hang starts a child. A stop after 500 ms ends both. */
TEST(case_tree_kill) {
    Case *c = &g_case;
    if (!g_have_fake) return;
    if (case_begin(c, L"04-tree-kill", g_m8)) {
        VeditPlan *p = make_plan(c->source, c->dir, false, R13, 1);
        if (p) {
            wcscpy(p->ffmpeg, g_fake);
            SetEnvironmentVariableW(L"VEDIT_FAKE_MODE", L"hang");
            VeditExportOptions o = options(c, false);
            VeditExport *xp = vedit_export_start(p, &o);
            CHECK(xp != NULL);
            if (!xp) free_plan(p);
            else {
                VeditProgress prog = { 0 };
                DWORD t0 = GetTickCount();
                while (vedit_export_poll(xp, &prog, NULL) == VEDIT_EXPORT_RUNNING && (!prog.pid || prog.done_us == 0) &&
                       GetTickCount() - t0 < 20000)
                    Sleep(5);
                CHECK(prog.pid != 0 && prog.done_us > 0);
                track_pid(c, prog.pid);
                Sleep(500);
                track_pid_file(c);
                int alive = 0;
                for (int i = 0; i < c->nprocs; i++)
                    if (c->procs[i].h && WaitForSingleObject(c->procs[i].h, 0) == WAIT_TIMEOUT) alive++;
                printf("    %d processes run before the stop\n", alive);
                CHECK(alive >= 2);   /* the fake tool and its child */
                t0 = GetTickCount();
                vedit_export_stop(xp);
                VeditExportState st;
                while ((st = vedit_export_poll(xp, NULL, &g_res)) == VEDIT_EXPORT_RUNNING && GetTickCount() - t0 < 15000)
                    Sleep(5);
                DWORD ms = GetTickCount() - t0;
                printf("    state %d after %lu ms: %s\n", (int)st, (unsigned long)ms, g_res.err);
                CHECK(st == VEDIT_EXPORT_STOPPED && ms < 3000);
                CHECK(g_res.done_path[0] == 0);
                CHECK(procs_ended(c, 1000));   /* the child too */
                vedit_export_free(xp);   /* frees the plan */
            }
            SetEnvironmentVariableW(L"VEDIT_FAKE_MODE", NULL);
        }
    }
    case_end(c, NULL);
}

/* 5. The target folder is read-only for this user (a deny entry): FAILED with the folder text. */
TEST(case_read_only) {
    Case *c = &g_case;
    if (case_begin(c, L"05-read-only", g_m8)) {
        VeditPlan *p = make_plan(c->source, c->dir, false, R13, 1);
        if (p) {
            Deny d;
            bool denied = deny_add(c->dir, &d);
            CHECK(denied);
            wchar_t probe[PATH_CAP];
            _snwprintf(probe, PATH_CAP, L"%ls\\probe.txt", c->dir);
            bool blocked = denied && !write_file(probe, "x");
            if (denied && !blocked) {
                printf("    skipped: the deny entry does not stop this account\n");
                DeleteFileW(probe);
            }
            if (blocked) {
                Ctx x;
                CHECK(run_case(c, p, ACT_NONE, false, &x, &g_res) == VEDIT_EXPORT_FAILED);
                CHECK(strstr(g_res.err, "can not write to this folder") != NULL);
            }
            deny_remove(c->dir, &d);   /* also when a check failed */
            free_plan(p);
        }
    }
    case_end(c, NULL);
}

/* 6. A full disk: the fault NO_SPACE (the check of the free space sees 0 bytes), and the fake tool in mode
 * nospace (a partial file, then the error of ffmpeg). */
TEST(case_disk_full) {
    Case *c = &g_case;
    if (case_begin(c, L"06a-no-space-check", g_m8)) {
        VeditPlan *p = make_plan(c->source, c->dir, false, R13, 1);
        if (p) {
            vedit_export_test_fault(VEDIT_FAULT_NO_SPACE);
            Ctx x;
            CHECK(run_case(c, p, ACT_NONE, false, &x, &g_res) == VEDIT_EXPORT_FAILED);
            vedit_export_test_fault(VEDIT_FAULT_NONE);
            CHECK(strstr(g_res.err, "enough free space") != NULL);
            CHECK(!x.had_pid);   /* no step started */
            free_plan(p);
        }
    }
    case_end(c, NULL);
    if (!g_have_fake) return;
    if (case_begin(c, L"06b-no-space-fake", g_m8)) {
        VeditPlan *p = make_plan(c->source, c->dir, false, R13, 1);
        if (p) {
            wcscpy(p->ffmpeg, g_fake);
            SetEnvironmentVariableW(L"VEDIT_FAKE_MODE", L"nospace");
            Ctx x;
            CHECK(run_case(c, p, ACT_NONE, false, &x, &g_res) == VEDIT_EXPORT_FAILED);
            SetEnvironmentVariableW(L"VEDIT_FAKE_MODE", NULL);
            CHECK(strstr(g_res.err, "enough free space") != NULL);
            CHECK(x.had_pid);
            free_plan(p);
        }
    }
    case_end(c, NULL);
}

/* 7. A file with the final name appears during the export: DONE with the next free name, and the file of the test
 * keeps its bytes. */
TEST(case_name_appears) {
    Case *c = &g_case;
    wchar_t done[VEDIT_PATH] = L"";
    if (case_begin(c, L"07-name-appears", g_m8)) {
        VeditPlan *p = make_plan(c->source, c->dir, false, R13, 1);
        if (p) {
            wchar_t final_path[VEDIT_PATH];
            wcscpy(final_path, p->final_path);
            Ctx x;
            CHECK(run_case(c, p, ACT_MAKE_FINAL, false, &x, &g_res) == VEDIT_EXPORT_DONE);
            CHECK(x.acted && x.act_ok);
            CHECK(_wcsicmp(g_res.done_path, final_path) != 0);
            CHECK_WSTR(leaf_of(g_res.done_path), L"source (edited 2).mp4");
            CHECK(file_is(final_path, FINAL_BYTES));
            int64_t d = 0;
            CHECK(probe_ok(g_res.done_path, &d) && llabs(d - S(2)) <= S(0.2));
            wcscpy(done, g_res.done_path);
            DeleteFileW(final_path);   /* the file of the test */
            free_plan(p);
        }
    }
    case_end(c, done);
}

/* 8. The source is deleted during the last step of a copy with two clips (three steps): FAILED. */
TEST(case_source_deleted) {
    Case *c = &g_case;
    if (case_begin(c, L"08-source-deleted", g_m8)) {
        static const double r[2][2] = { { 1, 2 }, { 4, 6 } };
        VeditPlan *p = make_plan(c->source, c->dir, false, r, 2);
        if (p) {
            CHECK(p->nsteps == 3);
            Ctx x;
            CHECK(run_case(c, p, ACT_DELETE_SOURCE, false, &x, &g_res) == VEDIT_EXPORT_FAILED);
            CHECK(x.acted && x.act_ok);
            CHECK(!exists(c->source));
            Item *src = item_named(c, L"source.mp4");
            if (src) src->skip = true;   /* the test deleted it */
            free_plan(p);
        }
    }
    case_end(c, NULL);
}

/* 9. A truncated output: "-fs 20000" before the output of an encode (ffmpeg ends with code 0). The check refuses
 * it. */
TEST(case_truncated) {
    Case *c = &g_case;
    if (case_begin(c, L"09-truncated", g_m8)) {
        VeditPlan *p = make_plan(c->source, c->dir, true, NULL, 0);
        if (p) {
            CHECK(p->nsteps == 1);
            CHECK(insert_before_output(&p->steps[0], L"-fs", L"20000"));
            Ctx x;
            CHECK(run_case(c, p, ACT_NONE, false, &x, &g_res) == VEDIT_EXPORT_FAILED);
            CHECK(strstr(g_res.err, "did not pass the check") != NULL);
            free_plan(p);
        }
    }
    case_end(c, NULL);
}

/* 10. The fake tool in mode crash (1 MB, then code 3) and in mode noout (code 0, no output): FAILED. */
TEST(case_fake_crash_noout) {
    if (!g_have_fake) return;
    Case *c = &g_case;
    static const struct { const wchar_t *name, *mode; const char *text; } k[2] = {
        { L"10a-fake-crash", L"crash", "ffmpeg stopped" },
        { L"10b-fake-noout", L"noout", "made no output" },
    };
    for (int i = 0; i < 2; i++) {
        if (case_begin(c, k[i].name, g_m8)) {
            VeditPlan *p = make_plan(c->source, c->dir, false, R13, 1);
            if (p) {
                wcscpy(p->ffmpeg, g_fake);
                SetEnvironmentVariableW(L"VEDIT_FAKE_MODE", k[i].mode);
                Ctx x;
                CHECK(run_case(c, p, ACT_NONE, false, &x, &g_res) == VEDIT_EXPORT_FAILED);
                SetEnvironmentVariableW(L"VEDIT_FAKE_MODE", NULL);
                CHECK(strstr(g_res.err, k[i].text) != NULL);
                CHECK(x.had_pid);
                free_plan(p);
            }
        }
        case_end(c, NULL);
    }
}

/* ---- 11. a crash of Conqueror ---------------------------------------------------------------------------------- */

typedef struct Rec { int cleaned, published, live, refused, kept; wchar_t path[VEDIT_PATH]; } Rec;

static void rec_report(void *user, VeditRecoverWhat what, const wchar_t *journal, const wchar_t *published) {
    Rec *r = user;
    (void)journal;
    switch (what) {
    case VEDIT_RECOVER_CLEANED:   r->cleaned++; break;
    case VEDIT_RECOVER_PUBLISHED: r->published++; break;
    case VEDIT_RECOVER_LIVE:      r->live++; break;
    case VEDIT_RECOVER_REFUSED:   r->refused++; break;
    case VEDIT_RECOVER_KEPT:      r->kept++; break;
    }
    if (published) { wcsncpy(r->path, published, VEDIT_PATH - 1); r->path[VEDIT_PATH - 1] = 0; }
}

/* The child: an export with a fault that waits for ever. It writes the pid of each ffmpeg to the pids file. */
static void child_progress(void *user, const VeditProgress *p) {
    static DWORD last;
    if (!p->pid || p->pid == last) return;
    last = p->pid;
    HANDLE h = CreateFileW((const wchar_t *)user, FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    char line[32];
    int n = snprintf(line, sizeof line, "%lu\n", (unsigned long)p->pid);
    DWORD w;
    WriteFile(h, line, (DWORD)n, &w, NULL);
    CloseHandle(h);
}

static int child_main(const wchar_t *fault, const wchar_t *source, const wchar_t *journal, const wchar_t *pids) {
    if (!vedit_tools(g_ffmpeg, g_ffprobe, VEDIT_PATH) || !vedit_caps(g_ffmpeg, &g_caps)) return 4;
    VeditFault f = !wcscmp(fault, L"run") ? VEDIT_FAULT_HANG_RUN : !wcscmp(fault, L"publish") ? VEDIT_FAULT_HANG_PUBLISH
                 : !wcscmp(fault, L"replaced") ? VEDIT_FAULT_HANG_REPLACED : VEDIT_FAULT_NONE;
    if (f == VEDIT_FAULT_NONE) return 4;
    bool encode = f == VEDIT_FAULT_HANG_RUN;
    VeditPlan *p = make_plan(source, NULL, encode, encode ? NULL : R13, encode ? 0 : 1);
    if (!p) return 4;
    vedit_export_test_fault(f);
    VeditExportOptions o = { 0 };
    o.ffprobe = g_ffprobe;
    o.journal_dir = journal;
    o.replace = f == VEDIT_FAULT_HANG_REPLACED;
    VeditExportState st = vedit_export_run(p, &o, NULL, child_progress, (void *)pids, &g_res);
    printf("child: the export returned %d: %s\n", (int)st, g_res.err);   /* the fault did not hold it */
    return 3;
}

/* Starts the child and waits until its journal has the state `want` (and, for state 1, until ffmpeg runs). */
static void crash_case(const wchar_t *name, const wchar_t *fault, const wchar_t *master, int want) {
    Case *c = &g_case;
    wchar_t published[VEDIT_PATH] = L"";
    VeditJournalData *jd = calloc(1, sizeof *jd);
    CHECK(jd != NULL);
    if (jd && case_begin(c, name, master)) {
        static wchar_t cmd[PATH_CAP * 5];
        _snwprintf(cmd, PATH_CAP * 5, L"\"%ls\" --child %ls \"%ls\" \"%ls\" \"%ls\"", g_self, fault, c->source, c->journal,
                   c->pids);
        STARTUPINFOW si;
        memset(&si, 0, sizeof si);
        si.cb = sizeof si;
        PROCESS_INFORMATION pi;
        bool started = CreateProcessW(g_self, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi) != 0;
        CHECK(started);
        if (started) {
            CloseHandle(pi.hThread);
            track_pid(c, pi.dwProcessId);
            wchar_t jpath[PATH_CAP] = L"";
            DWORD ff[16];
            int nff = 0;
            bool reached = false;
            DWORD t0 = GetTickCount();
            while (GetTickCount() - t0 < 120000) {
                if (WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0) { printf("    the child ended early\n"); break; }
                nff = read_pids(c->pids, ff, 16);
                for (int i = 0; i < nff; i++) track_pid(c, ff[i]);
                if (!jpath[0]) find_journal(c->journal, jpath);
                if (jpath[0] && vedit_journal_read(jpath, jd) && jd->state == want && (want != VEDIT_JOURNAL_WRITING || nff > 0)) {
                    reached = true;
                    break;
                }
                Sleep(20);
            }
            CHECK(reached);
            if (reached && want == VEDIT_JOURNAL_WRITING) {
                /* The fault holds the child at the first progress of ffmpeg; ffmpeg goes on. */
                Sleep(1500);
                CHECK(vedit_journal_read(jpath, jd) && jd->state == VEDIT_JOURNAL_WRITING);
                HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, ff[0]);
                CHECK(h && WaitForSingleObject(h, 0) == WAIT_TIMEOUT);   /* ffmpeg runs */
                if (h) CloseHandle(h);
            }
            if (reached && want != VEDIT_JOURNAL_REPLACED) {
                /* A live export: the recovery skips its journal and changes no file. */
                wchar_t before[4096], after[4096];
                names_in(jd->temp_dir, before, 4096);
                Rec rec = { 0 };
                CHECK(vedit_recover(c->journal, rec_report, &rec) == 0);
                CHECK(rec.live == 1 && rec.cleaned == 0 && rec.published == 0 && rec.refused == 0);
                names_in(jd->temp_dir, after, 4096);
                CHECK(exists(jpath) && exists(jd->temp_dir) && before[0] && !wcscmp(before, after));
                CHECK(item_same(c, item_named(c, L"source.mp4")));
            }
            CHECK(WaitForSingleObject(pi.hProcess, 0) == WAIT_TIMEOUT);   /* the child still waits */
            TerminateProcess(pi.hProcess, 1);
            CHECK(WaitForSingleObject(pi.hProcess, 10000) == WAIT_OBJECT_0);
            CloseHandle(pi.hProcess);
            /* The job object of the child ends ffmpeg. */
            CHECK(procs_ended(c, 5000));
            if (reached) {
                CHECK(exists(jpath));   /* the crash left the journal */
                Rec rec = { 0 };
                int handled = vedit_recover(c->journal, rec_report, &rec);
                printf("    recovery: %d handled, %d cleaned, %d published, %d kept: %ls\n", handled, rec.cleaned,
                       rec.published, rec.kept, rec.path);
                CHECK(handled == 1 && rec.kept == 0 && rec.refused == 0 && rec.live == 0);
                CHECK(!exists(jd->temp_dir));
                int64_t d = 0;
                if (want == VEDIT_JOURNAL_WRITING) {
                    CHECK(rec.cleaned == 1 && rec.published == 0);
                } else if (want == VEDIT_JOURNAL_PUBLISHING) {
                    CHECK(rec.published == 1 && !_wcsicmp(rec.path, jd->final_path));
                    CHECK(probe_ok(rec.path, &d) && llabs(d - S(2)) <= S(0.2));
                    wcscpy(published, rec.path);
                } else {
                    /* The output is at the path of the original; the original is in the Recycle Bin. */
                    CHECK(rec.published == 1 && !_wcsicmp(rec.path, c->source));
                    CHECK(probe_ok(c->source, &d) && llabs(d - S(2)) <= S(0.2));
                    CHECK(jd->recycled[0] != 0);
                    if (jd->recycled[0]) restore_source(c, jd->recycled);
                }
            }
        }
    }
    free(jd);
    case_end(c, published);
}

TEST(case_crash) {
    crash_case(L"11a-crash-run", L"run", g_m60, VEDIT_JOURNAL_WRITING);
    crash_case(L"11b-crash-publish", L"publish", g_m8, VEDIT_JOURNAL_PUBLISHING);
    crash_case(L"11c-crash-replaced", L"replaced", g_m8, VEDIT_JOURNAL_REPLACED);
}

/* 12. Replace: DONE, the new video is at the path of the original, the original is in the Recycle Bin. A restore
 * to a new name gives the bytes of the original. */
TEST(case_replace) {
    Case *c = &g_case;
    if (case_begin(c, L"12-replace", g_m8)) {
        VeditPlan *p = make_plan(c->source, c->dir, false, R13, 1);
        if (p) {
            wchar_t fallback[VEDIT_PATH];
            wcscpy(fallback, p->final_path);
            Ctx x;
            CHECK(run_case(c, p, ACT_NONE, true, &x, &g_res) == VEDIT_EXPORT_DONE);
            CHECK(g_res.replaced && !g_res.replace_fell_back && !g_res.original_deleted && g_res.err[0] == 0);
            CHECK_WSTR(g_res.done_path, c->source);
            CHECK(!exists(fallback));
            int64_t d = 0;
            CHECK(probe_ok(c->source, &d) && llabs(d - S(2)) <= S(0.2));
            printf("    recycled: %ls\n", g_res.recycled);
            CHECK(g_res.recycled[0] != 0);
            if (g_res.recycled[0]) restore_source(c, g_res.recycled);
            free_plan(p);
        }
    }
    case_end(c, NULL);
}

/* 13. Replace while another handle has the original open without delete sharing: the recycle fails, the new video
 * gets the fallback name, and the original keeps its bytes. */
#ifdef _WIN32      /* a lock does not stop a move on Linux */
TEST(case_replace_locked) {
    Case *c = &g_case;
    wchar_t done[VEDIT_PATH] = L"";
    if (case_begin(c, L"13-replace-locked", g_m8)) {
        VeditPlan *p = make_plan(c->source, c->dir, false, R13, 1);
        if (p) {
            HANDLE h = CreateFileW(c->source, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
            CHECK(h != INVALID_HANDLE_VALUE);
            Ctx x;
            CHECK(run_case(c, p, ACT_NONE, true, &x, &g_res) == VEDIT_EXPORT_DONE);
            if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
            CHECK(!g_res.replaced && g_res.replace_fell_back && !g_res.original_deleted && g_res.recycled[0] == 0);
            CHECK(!_wcsicmp(g_res.done_path, p->final_path));
            CHECK(strstr(g_res.err, "Recycle Bin") != NULL);
            int64_t d = 0;
            CHECK(probe_ok(g_res.done_path, &d) && llabs(d - S(2)) <= S(0.2));
            wcscpy(done, g_res.done_path);
            free_plan(p);
        }
    }
    case_end(c, done);
}
#endif

/* 14a. Replace, and the output can get no name after the original went to the Recycle Bin: the test holds a handle
 * on the output with no delete sharing, so that both moves fail. The export puts the original back at its path and
 * fails. The handle also stops the delete of the output, so the journal stays; the recovery then removes the
 * output. */
#ifdef _WIN32      /* a lock does not stop a move on Linux */
TEST(case_replace_out_locked) {
    Case *c = &g_case;
    if (case_begin(c, L"14a-replace-out-locked", g_m8)) {
        VeditPlan *p = make_plan(c->source, c->dir, false, R13, 1);
        if (p) {
            Ctx x;
            CHECK(run_case(c, p, ACT_LOCK_OUT, true, &x, &g_res) == VEDIT_EXPORT_FAILED);
            CHECK(x.acted && x.act_ok);
            if (x.lock && x.lock != INVALID_HANDLE_VALUE) CloseHandle(x.lock);
            CHECK(strstr(g_res.err, "could not move the new video") != NULL);
            CHECK(strstr(g_res.err, "The original is back at its path.") != NULL);
            CHECK(g_res.recycled[0] == 0 && !g_res.original_deleted && !g_res.replace_fell_back);
            CHECK(item_same(c, item_named(c, L"source.mp4")));   /* the original is back, with its bytes */
            wchar_t jpath[PATH_CAP];
            if (find_journal(c->journal, jpath)) {
                /* the output stayed for 10 s: the journal tells the recovery to delete it */
                CHECK(strstr(g_res.err, "next start") != NULL);
                Rec rec = { 0 };
                CHECK(vedit_recover(c->journal, rec_report, &rec) == 1);
                CHECK(rec.cleaned == 1 && rec.published == 0 && rec.kept == 0);
            }
            free_plan(p);
        }
    }
    case_end(c, NULL);
}
#endif

/* 14b. Replace, and the output can get no name after the original went to the Recycle Bin: the test adds a deny
 * entry for new files on the folder, so that both moves and the restore of the original fail. The output is then
 * the only copy of the video: it stays in the temporary folder with the journal (state 4). The recovery puts it at
 * the path of the original. */
TEST(case_replace_folder_denied) {
    Case *c = &g_case;
    if (case_begin(c, L"14b-replace-folder-denied", g_m8)) {
        VeditPlan *p = make_plan(c->source, c->dir, false, R13, 1);
        if (p) {
            wchar_t temp_out[VEDIT_PATH], temp_dir[VEDIT_PATH], fallback[VEDIT_PATH];
            wcscpy(temp_out, p->temp_files[p->ntemp - 1]);
            wcscpy(temp_dir, p->temp_dir);
            wcscpy(fallback, p->final_path);
            Deny d;
            memset(&d, 0, sizeof d);
            g_deny = &d;
            Ctx x;
            VeditExportState st = run_case(c, p, ACT_DENY_ADD, true, &x, &g_res);
            bool blocked = x.blocked;
            CHECK(x.acted && x.act_ok);
            if (!blocked) printf("    skipped: the deny entry does not stop this account\n");
            if (blocked) {
                /* the state before the remove of the deny entry */
                CHECK(st == VEDIT_EXPORT_FAILED);
                CHECK(strstr(g_res.err, "could not move the new video") != NULL);
#ifdef _WIN32
                CHECK(strstr(g_res.err, "The original is in the Recycle Bin.") != NULL);
                CHECK(strstr(g_res.err, "hidden folder .conqueror-edit-") != NULL);
                CHECK(g_res.recycled[0] != 0 && !g_res.original_deleted);
                CHECK(!exists(c->source) && !exists(fallback));
                CHECK(exists(temp_out));   /* the new video stays */
                int64_t dur = 0;
                CHECK(probe_ok(temp_out, &dur) && llabs(dur - S(2)) <= S(0.2));
                wchar_t jpath[PATH_CAP];
                VeditJournalData *jd = calloc(1, sizeof *jd);
                CHECK(jd && find_journal(c->journal, jpath) && vedit_journal_read(jpath, jd) &&
                      jd->state == VEDIT_JOURNAL_REPLACED && !_wcsicmp(jd->recycled, g_res.recycled));
                free(jd);
#else
                /* the Trash cannot take the original out of this folder either: it stays at its path */
                printf("    text: %s\n", g_res.err);
                CHECK(g_res.recycled[0] == 0 && !g_res.original_deleted && !g_res.replaced && !exists(fallback));
                CHECK(item_same(c, item_named(c, L"source.mp4")) && !exists(temp_out));
#endif
            }
            deny_remove(c->dir, &d);   /* also when a check failed */
            g_deny = NULL;
            if (blocked) {
                Rec rec = { 0 };
                CHECK(vedit_recover(c->journal, rec_report, &rec) == 1);
#ifdef _WIN32
                CHECK(rec.published == 1 && rec.kept == 0 && !_wcsicmp(rec.path, c->source));
                int64_t dur = 0;
                CHECK(probe_ok(c->source, &dur) && llabs(dur - S(2)) <= S(0.2));
#else
                CHECK(rec.cleaned == 1 && rec.published == 0 && rec.kept == 0);
#endif
                CHECK(!exists(temp_dir));
            } else {
                CHECK(st == VEDIT_EXPORT_DONE && g_res.replaced);
            }
            if (g_res.recycled[0]) restore_source(c, g_res.recycled);
            free_plan(p);
        }
    }
    case_end(c, NULL);
}

/* ---- the end checks -------------------------------------------------------------------------------------------- */

#ifdef _WIN32
/* Counts the items of the Recycle Bin of this user on the volume of the fixture that came from the fixture folder,
 * and removes them. */
static int bin_items_of_fixture(void) {
    wchar_t vol[MAX_PATH], *sid = NULL;
    if (!GetVolumePathNameW(fixture_root, vol, MAX_PATH)) return -1;
    HANDLE tok;
    BYTE buf[512];
    DWORD got = 0;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return -1;
    BOOL ok = GetTokenInformation(tok, TokenUser, buf, sizeof buf, &got);
    CloseHandle(tok);
    if (!ok || !ConvertSidToStringSidW(((TOKEN_USER *)buf)->User.Sid, &sid)) return -1;
    wchar_t bin[PATH_CAP], pat[PATH_CAP];
    _snwprintf(bin, PATH_CAP, L"%ls$Recycle.Bin\\%ls", vol, sid);
    LocalFree(sid);
    _snwprintf(pat, PATH_CAP, L"%ls\\$I*", bin);
    size_t rl = wcslen(fixture_root);
    int n = 0;
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return 0;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        wchar_t ip[PATH_CAP];
        _snwprintf(ip, PATH_CAP, L"%ls\\%ls", bin, fd.cFileName);
        HANDLE h = CreateFileW(ip, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) continue;
        static BYTE data[8192];
        DWORD len = 0;
        ReadFile(h, data, sizeof data - 2, &len, NULL);
        CloseHandle(h);
        data[len] = data[len + 1] = 0;
        if (len < 28) continue;
        int64_t version;
        memcpy(&version, data, 8);
        const wchar_t *orig = (const wchar_t *)(data + (version == 2 ? 28 : 24));
        if (_wcsnicmp(orig, fixture_root, rl) != 0 || orig[rl] != L'\\') continue;
        n++;
        printf("  a fixture item in the Recycle Bin: %ls\n", orig);
        wchar_t rp[PATH_CAP];
        _snwprintf(rp, PATH_CAP, L"%ls\\$R%ls", bin, fd.cFileName + 2);
        drop_recycled(rp);
        DeleteFileW(ip);
    } while (FindNextFileW(f, &fd));
    FindClose(f);
    return n;
}
#else
/* The items in the Trash folders that came from the fixture folder. The test removes none. */
static int bin_items_of_fixture(void) {
    char line[PATH_MAX];
    int n = 0;
    snprintf(line, sizeof line, "grep -l -r '%s' /tmp/.Trash-%u/info \"${XDG_DATA_HOME:-$HOME/.local/share}/Trash/info\" 2>/dev/null",
             wx(leaf_of(fixture_root)), (unsigned)getuid());
    FILE *f = popen(line, "r");
    while (f && fgets(line, sizeof line, f)) { n++; printf("  a fixture item in the Trash: %s", line); }
    if (f) pclose(f);
    return n;
}
#endif

/* No ffmpeg.exe, ffprobe.exe or vedit_fake_ffmpeg.exe that the tests started still runs. */
static int children_left(void) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return -1;
    PROCESSENTRY32W e;
    e.dwSize = sizeof e;
    int n = 0;
    DWORD me = GetCurrentProcessId();
    if (Process32FirstW(snap, &e)) {
        do {
            bool fake = !_wcsnicmp(e.szExeFile, L"vedit_fake_ffmp", 15);
            bool tool = !_wcsicmp(e.szExeFile, L"ffmpeg" PLAT_EXE) || !_wcsicmp(e.szExeFile, L"ffprobe" PLAT_EXE);
            if (fake || (tool && e.th32ParentProcessID == me)) {
                printf("  still runs: %ls (%lu)\n", e.szExeFile, (unsigned long)e.th32ProcessID);
                n++;
            }
        } while (Process32NextW(snap, &e));
    }
    CloseHandle(snap);
    return n;
}

TEST(end_checks) {
    int n = children_left();
    for (int i = 0; i < 30 && n > 0; i++) { Sleep(100); n = children_left(); }
    CHECK(n == 0);
    CHECK(bin_items_of_fixture() == 0);
}

/* ---- the graphics card (docs/notes/video-editor.md, section "Hardware export") ---------------------------------- */

static VeditCaps g_hw;   /* g_caps with the result of the test encodes */

static const char *codec_name(VeditCodec c) { return c == VEDIT_HEVC ? "hevc" : c == VEDIT_AV1 ? "av1" : "h264"; }

/* An encode of all of the source with these options; the export must make a video of the codec in 8 s. */
static void hw_export(const wchar_t *name, const wchar_t *master, VeditCodec codec, VeditEnc force, bool hwdec_expect) {
    Case *c = &g_case;
    if (!case_begin(c, name, master)) { case_end(c, NULL); return; }
    VeditList *l = open_list(c->source);
    CHECK(l != NULL);
    VeditPlan *p = l ? vedit_plan_new() : NULL;
    if (p) {
        VeditOptions o = { 0 };
        o.encode = true;
        o.preset = VEDIT_BALANCED;
        o.folder = c->dir;
        o.codec = codec;
        o.force = force;
        char err[256] = "";
        bool ok = vedit_plan_build(l, &o, &g_hw, g_ffmpeg, p, err, (int)sizeof err);
        if (!ok) printf("    the plan failed: %s\n", err);
        CHECK(ok);
        if (ok) {
            bool has_hwdec = false;
            for (int i = 0; i < p->steps[0].argc; i++)
                if (!wcscmp(p->steps[0].argv[i], L"-hwaccel")) has_hwdec = true;
            CHECK(has_hwdec == hwdec_expect);
            Ctx x;
            DWORD t0 = GetTickCount();
            VeditExportState st = run_case(c, p, ACT_NONE, false, &x, &g_res);
            const VeditEncInfo *want = vedit_enc_info(p->steps[0].enc), *got = vedit_enc_info(g_res.enc);
            printf("    %s with %s: %lu ms%s\n", vedit_codec_label(codec), got ? got->name : "?",
                   (unsigned long)(GetTickCount() - t0), g_res.failed_enc ? " (after a fall back)" : "");
            CHECK(st == VEDIT_EXPORT_DONE);
            /* force: no alternative, so the encoder of the step made it */
            if (force) CHECK(g_res.enc == force && want && got == want);
            VeditSource s;
            char perr[256];
            bool probed = st == VEDIT_EXPORT_DONE && vedit_probe_source(g_ffprobe, g_res.done_path, &s, NULL, perr, 256);
            CHECK(probed);
            if (probed) {
                CHECK(!strcmp(s.vcodec, codec_name(codec)) && s.has_audio && llabs(s.duration_us - S(8)) < S(0.5));
                if (strcmp(s.vcodec, codec_name(codec))) printf("    the codec is %s\n", s.vcodec);
            }
        }
    }
    if (l) vedit_list_free(l);
    case_end(c, g_res.done_path[0] ? g_res.done_path : NULL);
    g_res.done_path[0] = 0;
    free_plan(p);
}

/* The test encodes on this PC, then an export with each encoder that passed, and an automatic choice for each
 * format. On a PC with no card that can encode, only the processor cases run. */
TEST(case_hardware) {
    g_hw = g_caps;
    DWORD t0 = GetTickCount();
    vedit_hw_probe(g_ffmpeg, &g_hw, NULL);
    printf("  the test encodes took %lu ms; Direct3D 12 adapter %d; GPU decode %s\n", (unsigned long)(GetTickCount() - t0),
           g_hw.d3d12_adapter, g_hw.hwdec ? "yes" : "no");
    CHECK(g_hw.hw_tested);
    CHECK(GetTickCount() - t0 < 120000);
    int n = 0;
    for (int e = VEDIT_ENC_NONE + 1; e < VEDIT_ENC_COUNT; e++) {
        if (!vedit_enc_hardware((VeditEnc)e) || !g_hw.listed[e]) continue;
        const VeditEncInfo *i = vedit_enc_info((VeditEnc)e);
        printf("    %-14s %s\n", i->name, g_hw.works[e] == 1 ? "works" : "failed");
        CHECK(g_hw.works[e] == 0 || g_hw.works[e] == 1);
    }
    for (int e = VEDIT_ENC_NONE + 1; e < VEDIT_ENC_COUNT; e++) {
        if (!vedit_enc_hardware((VeditEnc)e) || g_hw.works[e] != 1) continue;
        const VeditEncInfo *i = vedit_enc_info((VeditEnc)e);
        wchar_t name[64];
        _snwprintf(name, 64, L"12-hw-%hs", i->name);
        name[63] = 0;
        hw_export(name, g_m8, i->codec, (VeditEnc)e, false);
        n++;
    }
    printf("  %d hardware encoders made a video\n", n);
    /* The automatic choice for each format (the card first, the processor when no card can). */
    for (int c = 0; c < VEDIT_CODECS; c++) {
        VeditEnc pick[4];
        if (vedit_pick_encoders(&g_hw, (VeditCodec)c, true, pick, 4) == 0) {
            printf("    no encoder for %s\n", vedit_codec_label((VeditCodec)c));
            continue;
        }
        wchar_t name[64];
        _snwprintf(name, 64, L"13-auto-%hs", codec_name((VeditCodec)c));
        hw_export(name, g_m8, (VeditCodec)c, VEDIT_ENC_NONE, false);
    }
}

/* GPU decode: an HEVC source (made by a card) decodes with -hwaccel d3d11va, and the export still makes the video. */
TEST(case_hw_decode) {
    VeditEnc hevc[4];
    int n = vedit_pick_encoders(&g_hw, VEDIT_HEVC, true, hevc, 4);
    if (!g_hw.hwdec || n == 0 || !vedit_enc_hardware(hevc[0])) {
        printf("  skipped: no GPU decode or no HEVC encoder on this PC\n");
        return;
    }
    wchar_t m[PATH_CAP], enc[40];
    fx_path(m, L"masters\\hevc8.mp4");
    _snwprintf(enc, 40, L"%hs", vedit_enc_info(hevc[0])->name);
    const wchar_t *args[] = { L"-nostdin", L"-v", L"error", L"-f", L"lavfi", L"-i", L"testsrc2=size=640x360:rate=30",
                              L"-f", L"lavfi", L"-i", L"sine=frequency=440:sample_rate=48000", L"-t", L"8",
                              L"-pix_fmt", L"yuv420p", L"-c:v", enc, L"-g", L"30", L"-c:a", L"aac", m, NULL };
    bool made = run_tool(g_ffmpeg, args, NULL) == 0 && exists(m);
    CHECK(made);
    if (made) hw_export(L"14-hw-decode", m, VEDIT_H264, VEDIT_ENC_NONE, true);
}

/* ---- main ------------------------------------------------------------------------------------------------------ */

static bool make_video(const wchar_t *path, const wchar_t *size, const wchar_t *seconds) {
    const wchar_t *args[] = { L"-nostdin", L"-v", L"error", L"-f", L"lavfi", L"-i", size, L"-f", L"lavfi", L"-i",
                              L"aevalsrc=sin(2*PI*(220+40*t)*t):sample_rate=48000", L"-t", seconds, L"-c:v", L"mpeg4",
                              L"-g", L"30", L"-bf", L"2", L"-sc_threshold", L"0", L"-q:v", L"5", L"-c:a", L"aac",
                              L"-b:a", L"96k", path, NULL };
    return run_tool(g_ffmpeg, args, NULL) == 0 && exists(path);
}

int wmain(int argc, wchar_t **argv) {
    if (argc == 6 && !wcscmp(argv[1], L"--child")) return child_main(argv[2], argv[3], argv[4], argv[5]);

    bool found = vedit_tools(g_ffmpeg, g_ffprobe, VEDIT_PATH);
    printf("ffmpeg:  %ls\nffprobe: %ls\n", g_ffmpeg[0] ? g_ffmpeg : L"(not found)", g_ffprobe[0] ? g_ffprobe : L"(not found)");
    if (!found) {
        printf("skipped: ffmpeg.exe or ffprobe.exe was not found\n");
        return 77;
    }
    CHECK(vedit_caps(g_ffmpeg, &g_caps));
    GetModuleFileNameW(NULL, g_self, VEDIT_PATH);
    wcscpy(g_fake, g_self);
    wchar_t *slash = wcsrchr(g_fake, L'\\');
    if (slash) wcscpy(slash + 1, L"vedit_fake_ffmpeg" PLAT_EXE);
    g_have_fake = exists(g_fake);
    CHECK(g_have_fake);
    printf("fake:    %ls\n", g_fake);

    /* The fixture root: %TEMP%\conq-vexp-<pid>. */
    wchar_t tmp[MAX_PATH], root[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    _snwprintf(root, MAX_PATH, L"%lsconq-vexp-%lu", tmp, GetCurrentProcessId());
    fx_remove_tree(root);
    CreateDirectoryW(root, NULL);
    if (!GetLongPathNameW(root, fixture_root, MAX_PATH)) wcscpy(fixture_root, root);
    printf("fixture: %ls\n", fixture_root);
    wchar_t state[PATH_CAP];
    fx_path(state, L"state");
    CreateDirectoryW(state, NULL);
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", state);   /* never the real state of Conqueror */
    fx_dir(L"masters");
    fx_path(g_m8, L"masters\\m8.mp4");
    fx_path(g_m60, L"masters\\m60.mp4");
    bool made = make_video(g_m8, L"testsrc2=size=320x240:rate=30", L"8") &&
                make_video(g_m60, L"testsrc2=size=640x360:rate=30", L"60");
    CHECK(made);

    if (made) {
        RUN(case_ffmpeg_error);
        RUN(case_fallback);
        RUN(case_cancel);
        RUN(case_outside_kill);
        RUN(case_tree_kill);
        RUN(case_read_only);
        RUN(case_disk_full);
        RUN(case_name_appears);
        RUN(case_source_deleted);
        RUN(case_truncated);
        RUN(case_fake_crash_noout);
        RUN(case_crash);
        RUN(case_replace);
#ifdef _WIN32
        RUN(case_replace_locked);
        RUN(case_replace_out_locked);
#endif
        RUN(case_replace_folder_denied);
        RUN(case_hardware);
        RUN(case_hw_decode);
    }
    RUN(end_checks);
    fx_end();
    CHECK(!exists(fixture_root));
    return TEST_EXIT();
}
#ifndef _WIN32
int main(int argc, char **argv) { return wmain(argc, wx_args(argc, argv)); }
#endif
