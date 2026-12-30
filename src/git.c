/* git.c: the git state of folders (see git.h). */
#include "git.h"
#include "gitlog.h"
#include "util.h"
#include "plat/plat.h"
#include "plat/plat_launch.h"
#include "plat/plat_watch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ROOT_MAX 1024
#define RUN_TIMEOUT_MS 20000
#define QUIET_MS 400          /* a run starts when no change came for this long */
#define MIN_GAP_MS 2000       /* and at most once in this time */
#define RETRY_MS 5000         /* the first wait after a failed run */
#define UNUSED_MS 30000       /* a repository that no tab showed for this long loses its watch and its result */
#define MAX_REPOS 32
#define ROOT_MS 10000         /* a cached repository root is looked up again after this long */
#define NONE_MS 2000          /* and "not in a repository" after this long, for a `git init`. On a network drive only
                                 git_look_again does it: the walk is on the UI thread, and a server can be away */

const char *git_state_word(GitState s) {
    static const char *const w[GIT_STATE_COUNT] = { "", "Ignored", "Untracked", "Added", "Renamed", "Modified",
                                                     "Modified", "Conflict" };
    return s >= 0 && s < GIT_STATE_COUNT ? w[s] : "";
}

/* ---- the parser ----------------------------------------------------------------------------------------------- */

static GitState state_of_xy(char x, char y) {
    if ((x == 'D' && y == 'D') || (x == 'A' && y == 'A') || x == 'U' || y == 'U') return GIT_CONFLICT;
    if (x == 'A') return y == 'D' ? GIT_DELETED : GIT_ADDED;
    if (y == 'D') return GIT_DELETED;
    if (y == 'M' || y == 'T') return GIT_MODIFIED;
    if (y == 'A') return GIT_ADDED;   /* git add -N: the index has the name only */
    if (x == 'R' || x == 'C' || y == 'R' || y == 'C') return GIT_RENAMED;
    if (x == 'D') return GIT_DELETED;
    if (x == 'M' || x == 'T') return GIT_MODIFIED;
    return GIT_CLEAN;
}

/* The text after n fields separated by one space. NULL when the record has fewer. */
static const char *after_fields(const char *r, const char *end, int n) {
    while (n > 0 && r < end) {
        if (*r == ' ') n--;
        r++;
    }
    return n == 0 ? r : NULL;
}

typedef struct Items { GitItem *v; int n, cap; } Items;

static bool add_item(Items *a, const char *path, int len, GitState st, bool dir) {
    if (len > 0 && path[len - 1] == '/') { len--; dir = true; }
    if (len <= 0) return true;
    if (a->n == a->cap) {
        int cap = a->cap ? a->cap * 2 : 64;
        GitItem *v = realloc(a->v, sizeof *v * (size_t)cap);
        if (!v) return false;
        a->v = v;
        a->cap = cap;
    }
    char *p = malloc((size_t)len + 1);
    if (!p) return false;
    memcpy(p, path, (size_t)len);
    p[len] = 0;
    a->v[a->n++] = (GitItem){ p, (uint8_t)st, dir };
    return true;
}

static int cmp_item(const void *a, const void *b) { return strcmp(((const GitItem *)a)->path, ((const GitItem *)b)->path); }

static void copy_field(char *out, int cap, const char *s, const char *end) {
    int n = (int)(end - s);
    if (n >= cap) n = cap - 1;
    if (n < 0) n = 0;
    memcpy(out, s, (size_t)n);
    out[n] = 0;
}

/* The folders above each changed item get the strongest state of the items below them. */
static bool make_dirs(GitStatus *s) {
    Items d = { 0 };
    /* Sorted paths keep all children of a folder together. Remember its index
     * for each depth instead of allocating one copy per changed child. */
    int *stack = NULL, cap = 0, used = 0;
    for (int i = 0; i < s->count; i++) {
        GitState st = (GitState)s->items[i].state;
        if (st < GIT_UNTRACKED) continue;
        if (st != GIT_UNTRACKED) s->tracked_changes++;
        if (st == GIT_DELETED) st = GIT_MODIFIED;
        if (st > s->root_state) s->root_state = st;
        const char *p = s->items[i].path;
        int depth = 0;
        for (const char *slash = strchr(p, '/'); slash; slash = strchr(slash + 1, '/')) {
            int len = (int)(slash - p);
            if (depth < used) {
                GitItem *prev = &d.v[stack[depth]];
                if (!strncmp(prev->path, p, (size_t)len) && !prev->path[len]) {
                    if (st > prev->state) prev->state = (uint8_t)st;
                    depth++;
                    continue;
                }
                used = depth;
            }
            if (depth == cap) {
                cap = cap ? cap * 2 : 16;
                int *larger = realloc(stack, (size_t)cap * sizeof *stack);
                if (!larger) goto failed;
                stack = larger;
            }
            if (!add_item(&d, p, len, st, true)) goto failed;
            stack[depth++] = d.n - 1;
        }
        used = depth;
    }
    free(stack);
    if (d.n) qsort(d.v, (size_t)d.n, sizeof *d.v, cmp_item);
    s->dirs = d.v;
    s->dir_count = d.n;
    return true;
failed:
    free(stack);
    for (int k = 0; k < d.n; k++) free(d.v[k].path);
    free(d.v);
    return false;
}

GitStatus *git_parse(const char *out, int len) {
    GitStatus *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    Items a = { 0 };
    bool ok = true;
    const char *p = out, *end = out + (len > 0 ? len : 0);
    while (ok && p < end) {
        const char *r = p, *e = memchr(p, 0, (size_t)(end - p));
        if (!e) break;
        p = e + 1;
        if (e - r < 2) continue;
        if (r[0] == '#') {
            static const char oid[] = "# branch.oid ", head[] = "# branch.head ", up[] = "# branch.upstream ",
                              ab[] = "# branch.ab ";
            if (!strncmp(r, oid, sizeof oid - 1)) {
                const char *v = r + sizeof oid - 1;
                if (strncmp(v, "(initial)", 9)) copy_field(s->oid, (int)sizeof s->oid, v, e);
            } else if (!strncmp(r, head, sizeof head - 1)) {
                const char *v = r + sizeof head - 1;
                if (!strncmp(v, "(detached)", 10)) s->detached = true;
                else copy_field(s->branch, (int)sizeof s->branch, v, e);
            } else if (!strncmp(r, up, sizeof up - 1)) {
                copy_field(s->upstream, (int)sizeof s->upstream, r + sizeof up - 1, e);
            } else if (!strncmp(r, ab, sizeof ab - 1)) {
                int x = 0, y = 0;
                if (sscanf(r + sizeof ab - 1, "+%d -%d", &x, &y) == 2) { s->ahead = x; s->behind = y; s->has_ab = true; }
            }
            continue;
        }
        if (r[1] != ' ') continue;
        const char *path = NULL;
        GitState st = GIT_CLEAN;
        switch (r[0]) {
        case '1': case '2': {
            if (e - r < 4) break;
            st = state_of_xy(r[2], r[3]);
            path = after_fields(r, e, r[0] == '1' ? 8 : 9);
            if (r[0] == '2' && p < end) {   /* the original path of a rename is the next record */
                const char *e2 = memchr(p, 0, (size_t)(end - p));
                p = e2 ? e2 + 1 : end;
            }
            break;
        }
        case 'u': st = GIT_CONFLICT; path = after_fields(r, e, 10); break;
        case '?': st = GIT_UNTRACKED; path = r + 2; break;
        case '!': st = GIT_IGNORED; path = r + 2; break;
        default: break;
        }
        if (path && path < e && st != GIT_CLEAN) {
            ok = add_item(&a, path, (int)(e - path), st, false);
            if (st == GIT_CONFLICT) s->conflicts++;
            else if (st == GIT_UNTRACKED) s->untracked++;
            else if (r[0] == '1' || r[0] == '2') {
                s->staged += r[2] != '.';
                s->unstaged += r[3] != '.';
            }
        }
    }
    s->items = a.v;
    s->count = a.n;
    if (s->count) qsort(s->items, (size_t)s->count, sizeof *s->items, cmp_item);
    if (!ok || !make_dirs(s)) { git_status_free(s); return NULL; }
    return s;
}

void git_status_free(GitStatus *s) {
    if (!s) return;
    for (int i = 0; i < s->count; i++) free(s->items[i].path);
    for (int i = 0; i < s->dir_count; i++) free(s->dirs[i].path);
    free(s->items);
    free(s->dirs);
    free(s);
}

static const GitItem *find(const GitItem *v, int n, const char *path, int len) {
    int lo = 0, hi = n - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        int c = strncmp(v[mid].path, path, (size_t)len);
        if (c == 0) c = v[mid].path[len] ? 1 : 0;
        if (c == 0) return &v[mid];
        if (c < 0) lo = mid + 1;
        else hi = mid - 1;
    }
    return NULL;
}

GitState git_state(const GitStatus *s, const char *rel, bool dir) {
    if (!s || !rel) return GIT_CLEAN;
    int len = (int)strlen(rel);
    const GitItem *it = len ? find(s->items, s->count, rel, len) : NULL;
    if (it) return (GitState)it->state;
    /* in an untracked or ignored folder: the folder's state */
    for (int k = len - 1; k > 0; k--) {
        if (rel[k] != '/') continue;
        const GitItem *up = find(s->items, s->count, rel, k);
        if (up && up->dir && (up->state == GIT_UNTRACKED || up->state == GIT_IGNORED)) return (GitState)up->state;
    }
    if (dir) {
        if (!len) return s->root_state;
        const GitItem *d = find(s->dirs, s->dir_count, rel, len);
        if (d) return (GitState)d->state;
    }
    return GIT_CLEAN;
}

/* ---- running git -------------------------------------------------------------------------------------------- */

static wchar_t exe_path[ROOT_MAX];

const wchar_t *git_exe(void) { return exe_path; }

bool git_cmdline(const wchar_t *exe, const wchar_t *root, wchar_t *out, int cap) {
    int n = 0;
    out[0] = 0;
    static const wchar_t *const args[] = { L"--no-optional-locks", L"-c", L"core.quotepath=false",
                                           L"-c", L"core.fsmonitor=false", L"-c", L"core.hooksPath=NUL", L"status",
                                           L"--porcelain=v2", L"-z", L"--branch", L"--untracked-files=normal",
                                           L"--ignored=matching" };
    bool ok = win_arg_append(out, cap, &n, exe);
    /* "-C" and the root first: a root such as "C:\" ends in a backslash, which the quoting keeps */
    ok = ok && win_arg_append(out, cap, &n, L"-C") && win_arg_append(out, cap, &n, root);
    for (int i = 0; ok && i < countof(args); i++) ok = win_arg_append(out, cap, &n, args[i]);
    return ok;
}

/* Runs exe with the command line cl in cwd and reads its output (stdout only; stdin defaults to NUL, stderr is NUL). This is
 * the one read loop for git_run and git_exec. True when the process ran and ended: *out gets the output (it ends
 * with a 0 byte, free it) and *code the exit code. False when it did not start, ran longer than timeout_ms, wrote
 * more than max_bytes (0: no limit), *cancel became nonzero, or memory ran out; err gets the reason. All handles
 * are closed on each path, and a process that is not complete is killed. cl is freed. */
static bool run_capture(const wchar_t *exe, wchar_t *cl, const wchar_t *cwd, const char *input, uint32_t timeout_ms, size_t max_bytes,
                        const volatile long *cancel, char **out, size_t *out_len, uint32_t *code, char *err, int cap) {
    *out = NULL;
    *out_len = 0;
    *code = 1;
    PlatFile *out_r = NULL, *out_w = NULL, *nul = NULL, *nul_err = NULL;
    PlatProc *proc = NULL;
    bool ok = plat_pipe(&out_r, &out_w, 1 << 16, false, true);
    /* Fill a small pipe before launch. The complete request must fit without a reader. */
    if (ok && input && strlen(input) > 32768) {
        /* A large prefilled pipe would block before the child can read it. */
        wchar_t temp[1024], name[80], path[1200];
        uint64_t token = 0;
        size_t size = strlen(input);
        ok = size <= (16u << 20) && plat_temp_dir(temp, countof(temp)) && plat_random(&token, sizeof token);
        if (ok) {
            swprintf(name, countof(name), L"Conqueror-git-%llx.tmp", (unsigned long long)token);
            ok = path_join(path, countof(path), temp, name);
        }
        if (ok) nul = plat_file_open(path, PLAT_CREATE_NEW | PLAT_OPEN_INHERIT | PLAT_OPEN_READ |
                                    PLAT_OPEN_WRITE | PLAT_OPEN_DELETE | PLAT_OPEN_DELETE_ON_CLOSE);
        ok = nul && plat_file_write_all(nul, input, size) && plat_file_seek(nul, 0, PLAT_SEEK_SET, NULL);
    } else if (ok && input) {
        PlatFile *writer = NULL;
        size_t n = strlen(input);
        uint32_t sent = 0;
        ok = n <= 32768 && plat_pipe(&nul, &writer, 65536, true, false) &&
             plat_file_write(writer, input, (uint32_t)n, &sent) && sent == n;
        plat_file_close(writer);
    } else if (ok) {
        nul = plat_file_open(PL("NUL"), PLAT_OPEN_READ | PLAT_SHARE_READ | PLAT_SHARE_WRITE | PLAT_OPEN_INHERIT);
        ok = nul != NULL;
    }
    if (ok) ok = (nul_err = plat_file_open(PL("NUL"), PLAT_OPEN_WRITE | PLAT_SHARE_READ | PLAT_SHARE_WRITE |
                                                       PLAT_OPEN_INHERIT)) != NULL;
    if (ok) {
        PlatProcSpec spec = { .exe = exe, .cmdline = cl, .cwd = cwd,
                              .flags = PLAT_PROC_NO_WINDOW | PLAT_PROC_KILL_ON_CLOSE | PLAT_PROC_INHERIT | PLAT_PROC_LOW_PRIORITY,
                              .std_in = nul, .std_out = out_w, .std_err = nul_err };
        bool create_failed = false;
        proc = plat_launch_helper(&spec, &create_failed);
        ok = proc != NULL;
        if (!ok && err) snprintf(err, (size_t)cap, "git didn't start (error %lu)", (unsigned long)plat_last_error());
    } else if (err) {
        snprintf(err, (size_t)cap, "no pipe for git (error %lu)", (unsigned long)plat_last_error());
    }
    plat_file_close(out_w);
    plat_file_close(nul);
    plat_file_close(nul_err);
    free(cl);
    char *buf = NULL;
    size_t len = 0, bcap = 0;
    if (ok) {
        uint64_t start = plat_ticks_ms(), ended_at = 0;
        for (;;) {
            if (cancel && *cancel) {
                plat_proc_kill(proc, 1);
                ok = false;
                if (err) snprintf(err, (size_t)cap, "cancelled");
                break;
            }
            uint32_t avail = 0;
            bool more = plat_pipe_available(out_r, &avail);
            if (more && avail) {
                if (max_bytes && len + avail > max_bytes) {
                    plat_proc_kill(proc, 1);
                    ok = false;
                    if (err) snprintf(err, (size_t)cap, "git wrote more than %zu bytes", max_bytes);
                    break;
                }
                if (len + avail + 1 > bcap) {
                    size_t nc = bcap ? bcap * 2 : 1 << 16;
                    while (nc < len + avail + 1) nc *= 2;
                    char *b = realloc(buf, nc);
                    if (!b) {
                        plat_proc_kill(proc, 1);
                        ok = false;
                        if (err) snprintf(err, (size_t)cap, "no memory");
                        break;
                    }
                    buf = b;
                    bcap = nc;
                }
                uint32_t got = 0;
                if (!plat_file_read(out_r, buf + len, avail, &got)) break;
                len += got;
                continue;
            }
            if (!more) break;   /* the pipe broke: git ended and all of its output is read */
            uint32_t c;
            if (plat_proc_exit_code(proc, &c)) {   /* git ended, but a program that it started keeps the pipe */
                if (!ended_at) ended_at = plat_ticks_ms();
                else if (plat_ticks_ms() - ended_at > 500) break;
            }
            if (plat_ticks_ms() - start > timeout_ms) {
                plat_proc_kill(proc, 1);
                ok = false;
                if (err) snprintf(err, (size_t)cap, "git took more than %lu seconds", (unsigned long)(timeout_ms / 1000));
                break;
            }
            plat_wait(proc, 15);
        }
    }
    if (ok) {
        plat_wait(proc, 5000);
        plat_proc_exit_code(proc, code);
        if (!buf) buf = malloc(1);
        if (!buf) { ok = false; if (err) snprintf(err, (size_t)cap, "no memory"); }
        else buf[len] = 0;
    } else if (proc) {
        plat_wait(proc, 2000);   /* the kill: the process ends before the handle closes */
    }
    if (ok) { *out = buf; *out_len = len; }
    else free(buf);
    if (proc) plat_proc_free(proc);
    plat_file_close(out_r);
    return ok;
}

GitStatus *git_run(const wchar_t *exe, const wchar_t *root, char *err, int cap) {
    if (err && cap) err[0] = 0;
    wchar_t *cl = malloc(sizeof(wchar_t) * 32768);
    if (!cl || !git_cmdline(exe, root, cl, 32768)) { free(cl); if (err) snprintf(err, (size_t)cap, "no memory"); return NULL; }
    char *buf = NULL;
    size_t len = 0;
    uint32_t code = 1;
    if (!run_capture(exe, cl, root, NULL, RUN_TIMEOUT_MS, 0, NULL, &buf, &len, &code, err, cap)) return NULL;
    GitStatus *s = NULL;
    if (code != 0) {
        if (err) snprintf(err, (size_t)cap, "git status ended with code %lu", (unsigned long)code);
    } else {
        s = git_parse(buf, (int)len);
        if (!s && err) snprintf(err, (size_t)cap, "no memory");
    }
    free(buf);
    return s;
}

/* ---- a general run of git (git_exec) ------------------------------------------------------------------------- */

bool git_exec_input(const char *input, const wchar_t *root, const wchar_t *const *args, int argc, uint32_t timeout_ms, size_t max_bytes,
              const volatile long *cancel, GitOutput *out, char *err, int cap) {
    if (err && cap) err[0] = 0;
    memset(out, 0, sizeof *out);
    out->code = 1;
    if (!exe_path[0]) { if (err) snprintf(err, (size_t)cap, "git isn't installed"); return false; }
    if (!root || !root[0]) { if (err) snprintf(err, (size_t)cap, "no repository"); return false; }
    /* These options come before the arguments. A hostile repository config can not start a program through
     * fsmonitor, or change the output with colours, signatures or another encoding. */
    static const wchar_t *const base[] = { L"--no-optional-locks", L"-c", L"core.quotepath=false",
                                           L"-c", L"core.fsmonitor=false", L"-c", L"color.ui=false",
                                           L"-c", L"core.hooksPath=NUL", L"--no-replace-objects", L"--literal-pathspecs",
                                           L"-c", L"log.showSignature=false", L"-c", L"i18n.logOutputEncoding=UTF-8" };
    enum { CL_CAP = 32768 };
    wchar_t *cl = malloc(sizeof(wchar_t) * CL_CAP);
    if (!cl) { if (err) snprintf(err, (size_t)cap, "no memory"); return false; }
    int n = 0;
    cl[0] = 0;
    bool ok = win_arg_append(cl, CL_CAP, &n, exe_path) && win_arg_append(cl, CL_CAP, &n, L"-C") &&
              win_arg_append(cl, CL_CAP, &n, root);
    for (int i = 0; ok && i < countof(base); i++) ok = win_arg_append(cl, CL_CAP, &n, base[i]);
    for (int i = 0; ok && i < argc; i++) ok = args[i] && win_arg_append(cl, CL_CAP, &n, args[i]);
    if (!ok) { free(cl); if (err) snprintf(err, (size_t)cap, "the command line is too long"); return false; }
    if (cancel && *cancel) { free(cl); if (err) snprintf(err, (size_t)cap, "cancelled"); return false; }
    return run_capture(exe_path, cl, root, input, timeout_ms, max_bytes, cancel, &out->data, &out->len, &out->code, err, cap);
}

bool git_exec(const wchar_t *root, const wchar_t *const *args, int argc, uint32_t timeout_ms, size_t max_bytes,
              const volatile long *cancel, GitOutput *out, char *err, int cap) {
    return git_exec_input(NULL, root, args, argc, timeout_ms, max_bytes, cancel, out, err, cap);
}

void git_output_free(GitOutput *o) {
    if (!o) return;
    free(o->data);
    o->data = NULL;
    o->len = 0;
}


/* ---- the repositories (UI thread) ------------------------------------------------------------------------------ */

typedef struct Repo {
    wchar_t root[ROOT_MAX];
    GitStatus *st;
    uint64_t used_at;
    bool asked;               /* a run was asked for and no result came yet */
    bool failed;              /* the last run failed: no column (until a change or a refresh) */
} Repo;

typedef struct Result { wchar_t root[ROOT_MAX]; GitStatus *st; } Result;

/* Shared with the worker, under G.lock. */
typedef struct Job { wchar_t root[ROOT_MAX]; bool asked; } Job;

static struct {
    bool on;
    void (*wake)(void);
    PlatThread *th;
    PlatEvent *ev;            /* the worker looks at the jobs again */
    PlatLock lock;
    bool quit;
    Job wanted[MAX_REPOS];    /* the repositories to watch, and the runs asked for */
    int wanted_n;
    uint64_t wanted_gen;
    Result *results;
    int result_n, result_cap;

    /* UI thread only */
    Repo repos[MAX_REPOS];
    int repo_n;
    uint64_t revision;
    uint64_t last_prune;
    struct { wchar_t *folder; wchar_t *root; uint64_t at; bool far_away; } cache[128];   /* root "" : not in a repository. at 0: look again */
    int cache_next;
} G;

bool git_available(void) { return G.on; }
uint64_t git_revision(void) { return G.revision; }

/* Worker thread: a watch for each wanted root. */
typedef struct Watched {
    wchar_t root[ROOT_MAX];
    PlatWatch *w, *w2;        /* w2: the git folder of a linked worktree or submodule, which is outside the root */
    uint64_t dirty_at, last_run;
    bool dirty, run_now;
    int fails;                /* failed runs in a row: the next try waits longer */
} Watched;

static void post_result(const wchar_t *root, GitStatus *st) {
    plat_lock(&G.lock);
    if (G.result_n == G.result_cap) {
        int cap = G.result_cap ? G.result_cap * 2 : 8;
        Result *r = realloc(G.results, sizeof *r * (size_t)cap);
        if (!r) { plat_unlock(&G.lock); git_status_free(st); return; }
        G.results = r;
        G.result_cap = cap;
    }
    Result *r = &G.results[G.result_n++];
    wcsncpy(r->root, root, ROOT_MAX - 1);
    r->root[ROOT_MAX - 1] = 0;
    r->st = st;
    plat_unlock(&G.lock);
    if (G.wake) G.wake();
}

/* The git folder that a `.git` file names ("gitdir: <path>", absolute or relative to the root). False when `.git` is
 * a folder or can't be read. */
static bool linked_git_dir(const wchar_t *root, wchar_t *out, int cap) {
    wchar_t p[ROOT_MAX + 8], api[ROOT_MAX + 16], dir[ROOT_MAX], full[ROOT_MAX * 2];
    if (!path_join(p, countof(p), root, L".git")) return false;
    path_for_api(api, countof(api), p);
    uint32_t a = plat_attrs(api);
    if (a == PLAT_ATTR_INVALID || (a & PLAT_ATTR_DIRECTORY)) return false;
    PlatFile *f = plat_file_open(api, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    if (!f) return false;
    char text[ROOT_MAX * 3];
    uint32_t got = 0;
    bool ok = plat_file_read(f, text, sizeof text - 1, &got);
    plat_file_close(f);
    if (!ok) return false;
    text[got] = 0;
    if (strncmp(text, "gitdir:", 7)) return false;
    char *s = text + 7;
    while (*s == ' ') s++;
    s[strcspn(s, "\r\n")] = 0;
    if (!*s || w_from_u8(dir, countof(dir), s, -1) <= 0) return false;
    bool absolute = plat_is_sep(dir[0]) || plat_has_root(dir);
    if (!absolute && !path_join(full, countof(full), root, dir)) return false;
    int n = plat_full_path(absolute ? dir : full, out, cap);
    return n > 0 && n < cap;
}

static void unwatch(Watched *w) {
    if (w->w) plat_watch_close(w->w);
    if (w->w2) plat_watch_close(w->w2);
    w->w = w->w2 = NULL;
}

static unsigned worker(void *arg) {
    (void)arg;
    plat_thread_priority(NULL, PLAT_PRIORITY_BELOW_NORMAL);
    static Watched w[MAX_REPOS];
    int wn = 0;
    uint64_t seen_gen = 0;
    for (;;) {
        plat_lock(&G.lock);
        if (G.quit) { plat_unlock(&G.lock); break; }
        Job jobs[MAX_REPOS];
        int jn = 0;
        bool changed = G.wanted_gen != seen_gen;
        if (changed) {
            seen_gen = G.wanted_gen;
            jn = G.wanted_n;
            memcpy(jobs, G.wanted, sizeof jobs[0] * (size_t)jn);
            for (int i = 0; i < G.wanted_n; i++) G.wanted[i].asked = false;   /* taken */
        }
        plat_unlock(&G.lock);
        if (changed) {
            /* close the watches of roots that are not wanted now */
            for (int i = 0; i < wn;) {
                bool keep = false;
                for (int k = 0; k < jn && !keep; k++) keep = !wcscmp(w[i].root, jobs[k].root);
                if (keep) { i++; continue; }
                unwatch(&w[i]);
                w[i] = w[--wn];
            }
            for (int k = 0; k < jn; k++) {
                int i = 0;
                while (i < wn && wcscmp(w[i].root, jobs[k].root)) i++;
                if (i == wn) {
                    if (wn == MAX_REPOS) continue;
                    memset(&w[wn], 0, sizeof w[wn]);
                    wcscpy(w[wn].root, jobs[k].root);
                    wchar_t api[ROOT_MAX + 8];
                    path_for_api(api, countof(api), jobs[k].root);
                    w[wn].w = plat_watch_start(api, true, PLAT_WATCH_FILE_NAME | PLAT_WATCH_DIR_NAME | PLAT_WATCH_SIZE |
                                                              PLAT_WATCH_WRITE);
                    wchar_t gd[ROOT_MAX];
                    if (linked_git_dir(jobs[k].root, gd, ROOT_MAX)) {   /* a commit writes only there */
                        path_for_api(api, countof(api), gd);
                        w[wn].w2 = plat_watch_start(api, true, PLAT_WATCH_FILE_NAME | PLAT_WATCH_DIR_NAME | PLAT_WATCH_SIZE |
                                                                   PLAT_WATCH_WRITE);
                    }
                    w[wn].run_now = true;   /* a new root: the first result */
                    wn++;
                }
                if (jobs[k].asked) w[i].run_now = true;
            }
        }
        /* run what is due */
        uint64_t now = plat_ticks_ms();
        uint32_t timeout = PLAT_FOREVER;
        for (int i = 0; i < wn; i++) {
            bool due = w[i].run_now ||
                       (w[i].dirty && now >= w[i].dirty_at + QUIET_MS && now >= w[i].last_run + MIN_GAP_MS);
            if (due) {
                w[i].run_now = w[i].dirty = false;
                char err[160];
                GitStatus *st = git_run(exe_path, w[i].root, err, (int)sizeof err);
                w[i].last_run = plat_ticks_ms();
                post_result(w[i].root, st);   /* NULL: the run failed */
                if (st) w[i].fails = 0;
                else {
                    /* a slow or busy computer can stop a run (the time limit): try again after 5, 10, 20 ... 60 s */
                    int f = w[i].fails < 4 ? w[i].fails : 4;
                    uint64_t wait = (uint64_t)RETRY_MS << f;
                    w[i].fails++;
                    w[i].dirty = true;
                    w[i].dirty_at = w[i].last_run + (wait < 60000 ? wait : 60000) - QUIET_MS;
                }
                now = plat_ticks_ms();
            } else if (w[i].dirty) {
                uint64_t at = w[i].dirty_at + QUIET_MS, gap = w[i].last_run + MIN_GAP_MS;
                uint64_t when = at > gap ? at : gap;
                uint32_t left = when > now ? (uint32_t)(when - now) : 0;
                if (left < timeout) timeout = left;
            }
        }
        void *objs[64];       /* the limit of one wait */
        int map[64], n = 0;   /* 2 * repository, plus 1 for its second watch */
        objs[n] = G.ev;
        map[n++] = -1;
        for (int i = 0; i < wn; i++) {
            if (w[i].w && n < 64) { objs[n] = w[i].w; map[n++] = 2 * i; }
            if (w[i].w2 && n < 64) { objs[n] = w[i].w2; map[n++] = 2 * i + 1; }
        }
        int r = plat_wait_any(objs, n, timeout);
        if (r > 0 && r < n) {
            Watched *x = &w[map[r] / 2];
            PlatWatch **h = map[r] % 2 ? &x->w2 : &x->w;
            if (!plat_watch_next(*h)) { plat_watch_close(*h); *h = NULL; }
            x->dirty = true;
            x->dirty_at = plat_ticks_ms();   /* the quiet time starts again with each change */
        }
    }
    for (int i = 0; i < wn; i++) unwatch(&w[i]);
    return 0;
}

static bool log_tick(void);
static void log_stop(void);

void git_init(void (*wake)(void)) {
    if (G.on) return;
    G.wake = wake;
    if (!plat_search_path(NULL, PL("git"), PL(".exe"), exe_path, ROOT_MAX)) { exe_path[0] = 0; return; }
    plat_lock_init(&G.lock);
    G.ev = plat_event_new(false, false);
    if (!G.ev) return;
    G.th = plat_thread_start(worker, NULL);
    if (!G.th) { plat_event_free(G.ev); G.ev = NULL; return; }
    G.on = true;
}

void git_quit(void) {
    if (!G.on) return;
    log_stop();   /* the log thread first: it uses G.wake */
    plat_lock(&G.lock);
    G.quit = true;
    plat_unlock(&G.lock);
    plat_event_set(G.ev);
    plat_thread_join(G.th, 30000);
    plat_thread_free(G.th);
    plat_event_free(G.ev);
    for (int i = 0; i < G.result_n; i++) git_status_free(G.results[i].st);
    free(G.results);
    for (int i = 0; i < G.repo_n; i++) git_status_free(G.repos[i].st);
    for (int i = 0; i < countof(G.cache); i++) { free(G.cache[i].folder); free(G.cache[i].root); }
    memset(&G, 0, sizeof G);
}

/* Tells the worker which roots to watch now; asked: a run for that root is asked for too. */
static void publish_wanted(const wchar_t *asked) {
    plat_lock(&G.lock);
    bool keep_asked[MAX_REPOS];
    for (int i = 0; i < G.repo_n; i++) {   /* a request that the worker did not take yet stays */
        keep_asked[i] = false;
        for (int k = 0; k < G.wanted_n; k++)
            if (G.wanted[k].asked && !wcscmp(G.wanted[k].root, G.repos[i].root)) keep_asked[i] = true;
    }
    G.wanted_n = G.repo_n;
    for (int i = 0; i < G.repo_n; i++) {
        wcscpy(G.wanted[i].root, G.repos[i].root);
        G.wanted[i].asked = keep_asked[i] || (asked && !wcscmp(asked, G.repos[i].root));
    }
    G.wanted_gen++;
    plat_unlock(&G.lock);
    plat_event_set(G.ev);
}

static Repo *repo_of(const wchar_t *root, bool make) {
    for (int i = 0; i < G.repo_n; i++)
        if (!wcscmp(G.repos[i].root, root)) return &G.repos[i];
    if (!make) return NULL;
    if (G.repo_n == MAX_REPOS) {   /* full: the one used least lately goes */
        int old = 0;
        for (int i = 1; i < G.repo_n; i++) if (G.repos[i].used_at < G.repos[old].used_at) old = i;
        git_status_free(G.repos[old].st);
        G.repos[old] = G.repos[--G.repo_n];
    }
    Repo *r = &G.repos[G.repo_n++];
    memset(r, 0, sizeof *r);
    wcsncpy(r->root, root, ROOT_MAX - 1);
    return r;
}

bool git_tick(void) {
    if (!G.on) return false;
    bool changed = false;
    plat_lock(&G.lock);
    int n = G.result_n;
    Result *res = NULL;
    if (n) {
        res = malloc(sizeof *res * (size_t)n);
        if (res) memcpy(res, G.results, sizeof *res * (size_t)n);
        else for (int i = 0; i < n; i++) git_status_free(G.results[i].st);
        G.result_n = 0;
    }
    plat_unlock(&G.lock);
    for (int i = 0; res && i < n; i++) {
        Repo *r = repo_of(res[i].root, false);
        if (!r) { git_status_free(res[i].st); continue; }
        git_status_free(r->st);
        r->st = res[i].st;
        r->failed = res[i].st == NULL;
        r->asked = false;
        changed = true;
    }
    free(res);
    /* the repositories that no tab showed for a while: no watch and no result */
    uint64_t now = plat_ticks_ms();
    if (now - G.last_prune > 5000) {
        G.last_prune = now;
        bool gone = false;
        for (int i = 0; i < G.repo_n;) {
            if (now - G.repos[i].used_at > UNUSED_MS) {
                git_status_free(G.repos[i].st);
                G.repos[i] = G.repos[--G.repo_n];
                gone = true;
            } else {
                i++;
            }
        }
        if (gone) publish_wanted(NULL);
    }
    if (changed) G.revision++;
    if (log_tick()) changed = true;
    return changed;
}

static bool has_git_item(const wchar_t *dir) {
    wchar_t p[ROOT_MAX + 8], api[ROOT_MAX + 16];
    if (!path_join(p, countof(p), dir, L".git")) return false;
    path_for_api(api, countof(api), p);
    return plat_attrs(api) != PLAT_ATTR_INVALID;
}

bool git_root_of(const wchar_t *folder, wchar_t *root, int cap) {
    root[0] = 0;
    if (!G.on || !folder || !folder[0] || wcslen(folder) >= ROOT_MAX) return false;
    uint64_t now = plat_ticks_ms();
    int k = -1;
    for (int i = 0; i < countof(G.cache); i++)
        if (G.cache[i].folder && G.cache[i].root && !wcscmp(G.cache[i].folder, folder)) {
            uint64_t life = G.cache[i].root[0] ? ROOT_MS : NONE_MS;
            if (!G.cache[i].at || (!G.cache[i].far_away && now - G.cache[i].at >= life)) { k = i; break; }   /* look again, in the same entry */
            wcsncpy(root, G.cache[i].root, (size_t)cap - 1);
            root[cap - 1] = 0;
            return root[0] != 0;
        }
    wchar_t cur[ROOT_MAX], up[ROOT_MAX];
    wcscpy(cur, folder);
    for (int depth = 0; depth < 64; depth++) {
        if (has_git_item(cur)) { wcsncpy(root, cur, (size_t)cap - 1); root[cap - 1] = 0; break; }
        if (!path_parent(cur, up, ROOT_MAX)) break;
        wcscpy(cur, up);
    }
    if (k < 0) {
        k = G.cache_next;
        G.cache_next = (G.cache_next + 1) % countof(G.cache);
        free(G.cache[k].folder);
        G.cache[k].folder = w_dup(folder);
        G.cache[k].far_away = path_is_unc(folder) || (plat_drive_root(folder, up, ROOT_MAX) && plat_drive_type(up) == PLAT_DRIVE_REMOTE);
    }
    free(G.cache[k].root);
    G.cache[k].root = w_dup(root);
    G.cache[k].at = now;
    return root[0] != 0;
}

void git_look_again(void) {
    for (int i = 0; i < countof(G.cache); i++) G.cache[i].at = 0;
}

static void relative(const wchar_t *folder, const wchar_t *root, char *rel, int cap) {
    size_t n = wcslen(root);
    const wchar_t *r = folder + n;
    while (*r == PLAT_SEP) r++;
    u8_from_w(rel, cap, r, -1);
    for (char *c = rel; *c; c++) if (*c == PLAT_SEPC) *c = '/';
}

const GitStatus *git_folder(const wchar_t *folder, char *rel, int cap) {
    if (rel && cap) rel[0] = 0;
    wchar_t root[ROOT_MAX];
    if (!git_root_of(folder, root, ROOT_MAX)) return NULL;
    bool known = repo_of(root, false) != NULL;
    Repo *r = repo_of(root, true);
    r->used_at = plat_ticks_ms();
    if (!known) { r->asked = true; publish_wanted(root); }
    if (rel) relative(folder, root, rel, cap);
    return r->failed ? NULL : r->st;
}

void git_refresh(const wchar_t *folder) {
    wchar_t root[ROOT_MAX];
    if (!git_root_of(folder, root, ROOT_MAX)) return;
    Repo *r = repo_of(root, true);
    r->used_at = plat_ticks_ms();
    r->asked = true;
    publish_wanted(root);
}

/* ---- the log service (its own thread; see docs/plans/m14-git-timeline-strip.md, section 4.3) ---------------- */

#define LOG_BLOCK 256         /* the most hashes in one pass 2 run */

enum { LOG_PASS1 = 1, LOG_SIZES = 2, LOG_QUERY = 3 };

#define Q_MAX 16              /* the queries that wait */
#define Q_ARGS 16
#define Q_CHARS 2048

typedef struct LogJob {
    int kind;
    wchar_t root[ROOT_MAX];
    uint64_t gen, seq;        /* gen: the pass 1 that the job is for. seq: the number of a size block or a query */
    int n;
    char oid[LOG_BLOCK][41];
} LogJob;

typedef struct QueryJob {
    uint64_t ticket;
    wchar_t root[ROOT_MAX];
    int argc;
    int at[Q_ARGS];           /* the start of each argument in buf */
    wchar_t buf[Q_CHARS];
    size_t max_bytes;
} QueryJob;

typedef struct LogResult {
    int kind;
    wchar_t root[ROOT_MAX];
    uint64_t gen, seq;
    GitLog *log;              /* pass 1: NULL when it failed */
    GlSize *sizes;            /* a size block */
    int n;
    bool failed;
    GitOutput out;            /* a query */
} LogResult;

typedef struct QueryDone { uint64_t ticket; GitOutput out; bool failed; } QueryDone;

static struct {
    bool started;
    PlatThread *th;
    PlatEvent *ev;
    PlatLock lock;            /* the fields below, to "UI thread only" */
    bool quit;
    volatile long cancel;     /* git_exec of the job in progress reads it */
    LogJob pass1, sizes;      /* the jobs that wait; pass 1 goes first, then the queries */
    bool pass1_set, sizes_set;
    QueryJob q[Q_MAX];        /* the queries that wait, oldest first */
    int q_n;
    bool running;             /* the worker does a job now */
    bool run_query;           /* the job is a query for run_root */
    wchar_t run_root[ROOT_MAX];
    LogResult *res;
    int res_n, res_cap;

    /* UI thread only */
    wchar_t want_root[ROOT_MAX];
    uint64_t want_gen;
    int page;
    wchar_t root[ROOT_MAX];   /* the root of log (or of the failed pass 1) */
    GitLog *log;
    bool failed;
    uint64_t *sized_at;       /* for each commit of log: when its size arrived */
    uint64_t size_seq, size_busy;   /* size_busy: the block in flight, 0 when none */
    int req[LOG_BLOCK], req_n;      /* the indexes of that block */
    uint64_t revision;
    uint64_t q_ticket;              /* the last ticket */
    QueryDone *done;                /* the results that the UI did not take yet */
    int done_n, done_cap;
    uint64_t forgot[32];            /* the tickets to drop when their results come */
    int forgot_n;
} L;

static bool is_hex40(const char *s) {
    for (int i = 0; i < 40; i++)
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return false;
    return s[40] == 0;
}

/* Worker thread. */
static void log_post(LogResult *r) {
    plat_lock(&L.lock);
    if (L.res_n == L.res_cap) {
        int cap = L.res_cap ? L.res_cap * 2 : 4;
        LogResult *v = realloc(L.res, sizeof *v * (size_t)cap);
        if (!v) {
            plat_unlock(&L.lock);
            gl_free(r->log);
            free(r->sizes);
            git_output_free(&r->out);
            return;
        }
        L.res = v;
        L.res_cap = cap;
    }
    L.res[L.res_n++] = *r;
    plat_unlock(&L.lock);
    if (G.wake) G.wake();
}

static bool log_cancelled(void) { return L.cancel != 0; }

/* Worker thread: the owner run, the log run and the "not pushed" run. A cancelled job posts nothing: a new job
 * follows it. */
static void log_pass1(const LogJob *job) {
    char err[160];
    GitOutput o;
    const volatile long *c = &L.cancel;
    char me[256] = "";
    static const wchar_t *const a_owner[] = { L"config", L"--get", L"user.email" };
    if (git_exec(job->root, a_owner, countof(a_owner), 5000, 4096, c, &o, err, (int)sizeof err)) {
        if (o.code == 0) {   /* exit code 1: no e-mail */
            size_t n = o.len;
            while (n && (o.data[n - 1] == '\n' || o.data[n - 1] == '\r' || o.data[n - 1] == ' ')) n--;
            if (n < sizeof me) { memcpy(me, o.data, n); me[n] = 0; }
        }
        git_output_free(&o);
    }
    if (log_cancelled()) return;

    wchar_t skip[48], limit[24];
    swprintf(limit, countof(limit), L"%d", GIT_PAGE_SIZE + 1);
    swprintf(skip, countof(skip), L"--skip=%lld", (long long)job->n * GIT_PAGE_SIZE);
    const wchar_t *const a_log[] = { L"log", L"-z", L"--no-color", L"--date-order", L"--decorate=short",
                                            L"--format=%H%x1f%P%x1f%an%x1f%ae%x1f%at%x1f%ct%x1f%D%x1f%s",
                                            skip, L"-n", limit, L"HEAD", L"--branches", L"--remotes", L"--tags", L"--" };
    GitLog *log = NULL;
    if (git_exec(job->root, a_log, countof(a_log), 60000, (size_t)64 << 20, c, &o, err, (int)sizeof err)) {
        if (o.code == 0) {
            size_t end = 0;
            for (int i = 0; i < GIT_PAGE_SIZE && end < o.len; i++) {
                char *nul = memchr(o.data + end, 0, o.len - end);
                end = nul ? (size_t)(nul - o.data) + 1 : o.len;
            }
            log = gl_parse_log(o.data, end, me[0] ? me : NULL);
            if (log) { log->page = job->n; log->more = end < o.len; }
        } else {
            /* A repository with no commit: git log fails, and HEAD is not a commit (rev-parse gives code 1). */
            GitOutput h;
            static const wchar_t *const a_head[] = { L"rev-parse", L"--verify", L"-q", L"HEAD" };
            if (git_exec(job->root, a_head, countof(a_head), 5000, 4096, c, &h, err, (int)sizeof err) && h.code == 1)
                log = gl_parse_log("", 0, me[0] ? me : NULL);
            git_output_free(&h);
        }
        git_output_free(&o);
    }
    if (log_cancelled()) { gl_free(log); return; }

    if (log && log->n) {
        static const wchar_t *const a_up[] = { L"rev-list", L"HEAD", L"^@{upstream}", L"--" };
        if (git_exec(job->root, a_up, countof(a_up), 20000, (size_t)8 << 20, c, &o, err, (int)sizeof err)) {
            if (o.code == 0) gl_mark_unpushed(log, o.data, o.len);   /* a code that is not 0: no upstream */
            git_output_free(&o);
        }
        if (log_cancelled()) { gl_free(log); return; }
    }
    if (log) log->gen = job->gen;
    LogResult r = { .kind = LOG_PASS1, .gen = job->gen, .log = log, .failed = log == NULL };
    wcscpy(r.root, job->root);
    log_post(&r);
}

/* Worker thread: the sizes of a block of commits. It always posts a result, so that the UI can ask again. */
static void log_sizes(const LogJob *job) {
    LogResult r = { .kind = LOG_SIZES, .gen = job->gen, .seq = job->seq };
    wcscpy(r.root, job->root);
    static const wchar_t *const head[] = { L"log", L"--no-walk=unsorted", L"--no-color", L"--no-ext-diff",
                                           L"--no-textconv", L"--shortstat", L"--format=%x1e%H" };
    static wchar_t wh[LOG_BLOCK][41];
    static const wchar_t *args[countof(head) + LOG_BLOCK + 1];
    int argc = 0;
    for (int i = 0; i < countof(head); i++) args[argc++] = head[i];
    for (int i = 0; i < job->n; i++) {
        for (int k = 0; k <= 40; k++) wh[i][k] = (wchar_t)(unsigned char)job->oid[i][k];
        args[argc++] = wh[i];
    }
    args[argc++] = L"--";   /* the hashes are revisions, never paths */
    r.sizes = job->n ? malloc(sizeof *r.sizes * (size_t)job->n) : NULL;
    char err[160];
    GitOutput o;
    if (r.sizes && git_exec(job->root, args, argc, 30000, (size_t)4 << 20, &L.cancel, &o, err, (int)sizeof err)) {
        if (o.code == 0) r.n = gl_parse_shortstat(o.data, o.len, r.sizes, job->n);
        else r.failed = true;
        git_output_free(&o);
    } else {
        r.failed = true;
    }
    log_post(&r);
}

/* Worker thread: one query. It always posts a result. */
static void log_query(const QueryJob *q) {
    LogResult r = { .kind = LOG_QUERY, .seq = q->ticket };
    wcscpy(r.root, q->root);
    const wchar_t *args[Q_ARGS];
    for (int i = 0; i < q->argc; i++) args[i] = q->buf + q->at[i];
    char err[160];
    if (!git_exec(q->root, args, q->argc, 30000, q->max_bytes, &L.cancel, &r.out, err, (int)sizeof err)) {
        r.failed = true;
        r.out = (GitOutput){ 0 };
    }
    log_post(&r);
}

static unsigned log_worker(void *arg) {
    (void)arg;
    plat_thread_priority(NULL, PLAT_PRIORITY_BELOW_NORMAL);
    static LogJob job;     /* this thread only */
    static QueryJob qjob;
    for (;;) {
        plat_lock(&L.lock);
        if (L.quit) { plat_unlock(&L.lock); break; }
        int have = 1;
        if (L.pass1_set) { job = L.pass1; L.pass1_set = false; }
        else if (L.q_n) {
            qjob = L.q[0];
            memmove(L.q, L.q + 1, sizeof *L.q * (size_t)(L.q_n - 1));
            L.q_n--;
            have = 2;
        }
        else if (L.sizes_set) { job = L.sizes; L.sizes_set = false; }
        else have = 0;
        if (have) {
            L.running = true;
            L.cancel = 0;
            L.run_query = have == 2;
            if (L.run_query) wcscpy(L.run_root, qjob.root);
        }
        plat_unlock(&L.lock);
        if (!have) { plat_wait(L.ev, PLAT_FOREVER); continue; }
        if (have == 2) log_query(&qjob);
        else if (job.kind == LOG_PASS1) log_pass1(&job);
        else log_sizes(&job);
        plat_lock(&L.lock);
        L.running = false;
        plat_unlock(&L.lock);
    }
    return 0;
}

static bool log_start(void) {
    if (L.started) return true;
    if (!G.on) return false;
    plat_lock_init(&L.lock);
    L.ev = plat_event_new(false, false);
    if (!L.ev) return false;
    L.th = plat_thread_start(log_worker, NULL);
    if (!L.th) { plat_event_free(L.ev); L.ev = NULL; return false; }
    L.started = true;
    return true;
}

static void log_stop(void) {
    if (!L.started) return;
    plat_lock(&L.lock);
    L.quit = true;
    L.cancel = 1;   /* git_exec kills the git of the job in progress */
    plat_unlock(&L.lock);
    plat_event_set(L.ev);
    plat_thread_join(L.th, 30000);
    plat_thread_free(L.th);
    plat_event_free(L.ev);
    for (int i = 0; i < L.res_n; i++) { gl_free(L.res[i].log); free(L.res[i].sizes); git_output_free(&L.res[i].out); }
    free(L.res);
    for (int i = 0; i < L.done_n; i++) git_output_free(&L.done[i].out);
    free(L.done);
    gl_free(L.log);
    free(L.sized_at);
    memset(&L, 0, sizeof L);
}

void git_log_want(const wchar_t *root, bool again) {
    if (!root || !root[0] || wcslen(root) >= ROOT_MAX) return;
    if (!again && L.want_gen && !wcscmp(L.want_root, root)) return;
    if (!log_start()) return;
    if (wcscmp(L.want_root, root)) L.page = 0;
    L.want_gen++;
    if (root != L.want_root) wcscpy(L.want_root, root);
    bool dropped = false;
    plat_lock(&L.lock);
    L.pass1.kind = LOG_PASS1;
    wcscpy(L.pass1.root, root);
    L.pass1.gen = L.want_gen;
    L.pass1.n = L.page;
    L.pass1_set = true;
    if (L.sizes_set) { L.sizes_set = false; dropped = true; }   /* a block for the old log */
    /* The run in progress is for an old generation. A query of the same root has no generation: it runs to its end,
     * or a new commit would give the user a failed diff. */
    if (L.running && (!L.run_query || wcscmp(L.run_root, root))) L.cancel = 1;
    plat_unlock(&L.lock);
    plat_event_set(L.ev);
    if (dropped) L.size_busy = 0;
}

int git_log_page(int delta) {
    if (delta && L.want_root[0] && L.page + delta >= 0 && L.page + delta < 400000) {
        L.page += delta;
        git_log_want(L.want_root, true);
    }
    return L.page;
}

GitLog *git_log_get(const wchar_t *root, bool *failed) {
    if (failed) *failed = false;
    if (!root || (!L.log && !L.failed) || wcscmp(L.root, root)) return NULL;
    if (failed) *failed = L.failed;
    return L.log;
}

bool git_log_sizes_want(const GitLog *log, const int *idx, int n) {
    if (!L.started || !log || log != L.log || L.size_busy || !idx || n <= 0) return false;
    if (n > LOG_BLOCK) n = LOG_BLOCK;
    int m = 0;
    plat_lock(&L.lock);
    L.sizes.kind = LOG_SIZES;
    wcscpy(L.sizes.root, L.root);
    L.sizes.gen = log->gen;
    for (int i = 0; i < n; i++) {
        if (idx[i] < 0 || idx[i] >= log->n || !is_hex40(log->c[idx[i]].oid)) continue;
        memcpy(L.sizes.oid[m], log->c[idx[i]].oid, 41);
        L.req[m++] = idx[i];
    }
    L.sizes.n = m;
    if (m) {
        L.sizes.seq = ++L.size_seq;
        L.sizes_set = true;
    }
    plat_unlock(&L.lock);
    if (!m) return false;
    L.req_n = m;
    L.size_busy = L.size_seq;
    plat_event_set(L.ev);
    return true;
}

uint64_t git_log_sized_at(int idx) {
    return L.log && L.sized_at && idx >= 0 && idx < L.log->n ? L.sized_at[idx] : 0;
}

uint64_t git_log_revision(void) { return L.revision; }

/* UI thread: keeps the result of a query for git_query_take, or frees it when its ticket was forgotten. */
static void query_done(LogResult *r) {
    for (int k = 0; k < L.forgot_n; k++)
        if (L.forgot[k] == r->seq) {
            L.forgot[k] = L.forgot[--L.forgot_n];
            git_output_free(&r->out);
            return;
        }
    if (L.done_n == L.done_cap) {
        int cap = L.done_cap ? L.done_cap * 2 : 8;
        QueryDone *v = realloc(L.done, sizeof *v * (size_t)cap);
        if (!v) { git_output_free(&r->out); return; }
        L.done = v;
        L.done_cap = cap;
    }
    if (L.done_n >= 64) {   /* results that nobody takes: drop the oldest */
        git_output_free(&L.done[0].out);
        memmove(L.done, L.done + 1, sizeof *L.done * (size_t)(L.done_n - 1));
        L.done_n--;
    }
    L.done[L.done_n++] = (QueryDone){ r->seq, r->out, r->failed };
}

uint64_t git_query(const wchar_t *root, const wchar_t *const *args, int argc, size_t max_bytes) {
    if (!root || !root[0] || wcslen(root) >= ROOT_MAX || argc < 1 || argc > Q_ARGS) return 0;
    if (!log_start()) return 0;
    QueryJob q = { .argc = argc, .max_bytes = max_bytes ? max_bytes : (size_t)8 << 20 };
    wcscpy(q.root, root);
    int at = 0;
    for (int i = 0; i < argc; i++) {
        size_t n = wcslen(args[i]);
        if (at + (int)n + 1 > Q_CHARS) return 0;
        q.at[i] = at;
        memcpy(q.buf + at, args[i], sizeof(wchar_t) * (n + 1));
        at += (int)n + 1;
    }
    q.ticket = ++L.q_ticket;
    uint64_t dropped = 0;
    plat_lock(&L.lock);
    if (L.q_n == Q_MAX) {
        dropped = L.q[0].ticket;
        memmove(L.q, L.q + 1, sizeof *L.q * (size_t)(Q_MAX - 1));
        L.q_n--;
    }
    L.q[L.q_n++] = q;
    plat_unlock(&L.lock);
    plat_event_set(L.ev);
    if (dropped) {   /* the dropped query gives failed */
        LogResult r = { .kind = LOG_QUERY, .seq = dropped, .failed = true };
        query_done(&r);
    }
    return q.ticket;
}

bool git_query_take(uint64_t ticket, GitOutput *out, bool *failed) {
    for (int i = 0; i < L.done_n; i++) {
        if (L.done[i].ticket != ticket) continue;
        if (out) *out = L.done[i].out;
        else git_output_free(&L.done[i].out);
        if (failed) *failed = L.done[i].failed;
        L.done[i] = L.done[--L.done_n];
        return true;
    }
    return false;
}

void git_query_forget(uint64_t ticket) {
    if (!ticket) return;
    if (git_query_take(ticket, NULL, NULL)) return;
    plat_lock(&L.lock);
    for (int i = 0; i < L.q_n; i++)
        if (L.q[i].ticket == ticket) {   /* not started: remove it */
            memmove(L.q + i, L.q + i + 1, sizeof *L.q * (size_t)(L.q_n - i - 1));
            L.q_n--;
            plat_unlock(&L.lock);
            return;
        }
    plat_unlock(&L.lock);
    if (L.forgot_n == (int)(sizeof L.forgot / sizeof L.forgot[0])) L.forgot_n--;   /* the oldest result stays */
    L.forgot[L.forgot_n++] = ticket;
}

/* UI thread, from git_tick. */
static bool log_tick(void) {
    if (!L.started) return false;
    plat_lock(&L.lock);
    int n = L.res_n;
    LogResult *res = NULL;
    if (n) {
        res = malloc(sizeof *res * (size_t)n);
        if (res) memcpy(res, L.res, sizeof *res * (size_t)n);
        else for (int i = 0; i < n; i++) { gl_free(L.res[i].log); free(L.res[i].sizes); git_output_free(&L.res[i].out); }
        L.res_n = 0;
    }
    plat_unlock(&L.lock);
    bool changed = false, queried = false;   /* a query result wakes the UI but is not a new log revision */
    uint64_t now = plat_ticks_ms();
    for (int i = 0; res && i < n; i++) {
        LogResult *r = &res[i];
        if (r->kind == LOG_QUERY) {
            query_done(r);
            queried = true;
            continue;
        }
        if (r->kind == LOG_PASS1) {
            if (r->gen != L.want_gen) { gl_free(r->log); continue; }   /* an old generation */
            gl_free(L.log);
            free(L.sized_at);
            L.log = r->log;
            L.failed = r->failed;
            L.sized_at = L.log && L.log->n ? calloc((size_t)L.log->n, sizeof *L.sized_at) : NULL;
            wcscpy(L.root, r->root);
            L.size_busy = 0;   /* a block of the old log is dropped when it arrives */
            changed = true;
            continue;
        }
        bool mine = r->seq == L.size_busy;
        if (mine) L.size_busy = 0;
        if (mine && L.log && r->gen == L.log->gen && r->gen == L.want_gen) {
            for (int k = 0; k < r->n; k++) {
                int c = gl_find(L.log, r->sizes[k].oid);
                if (c < 0) continue;
                GitCommit *gc = &L.log->c[c];
                gc->files = r->sizes[k].files;
                gc->ins = r->sizes[k].ins;
                gc->del = r->sizes[k].del;
                gc->flags |= GL_SIZED;
                if (L.sized_at) L.sized_at[c] = now;
            }
            /* A commit that git did not give (or a failed block) gets size 0, so the UI does not ask for it again
             * and again. */
            for (int k = 0; k < L.req_n; k++) {
                int c = L.req[k];
                if (c < 0 || c >= L.log->n || (L.log->c[c].flags & GL_SIZED)) continue;
                GitCommit *gc = &L.log->c[c];
                gc->files = gc->ins = gc->del = 0;
                gc->flags |= GL_SIZED;
                if (L.sized_at) L.sized_at[c] = now;
            }
            L.req_n = 0;
            changed = true;
        }
        free(r->sizes);
    }
    free(res);
    if (changed) L.revision++;
    return changed || queried;
}
