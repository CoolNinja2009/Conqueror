/* git.c: the git state of folders (see git.h). */
#include "git.h"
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
    if (x == 'R' || x == 'C') return GIT_RENAMED;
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
    for (int i = 0; i < s->count; i++) {
        GitState st = (GitState)s->items[i].state;
        if (st < GIT_UNTRACKED) continue;   /* clean and ignored items do not mark their folders */
        if (st == GIT_DELETED) st = GIT_MODIFIED;
        const char *p = s->items[i].path;
        for (const char *slash = strchr(p, '/'); slash; slash = strchr(slash + 1, '/'))
            if (!add_item(&d, p, (int)(slash - p), st, true)) {
                for (int k = 0; k < d.n; k++) free(d.v[k].path);
                free(d.v);
                return false;
            }
    }
    if (d.n) qsort(d.v, (size_t)d.n, sizeof *d.v, cmp_item);
    int out = 0;
    for (int i = 0; i < d.n; i++) {   /* one entry for each folder, with the strongest state */
        if (out && !strcmp(d.v[out - 1].path, d.v[i].path)) {
            if (d.v[i].state > d.v[out - 1].state) d.v[out - 1].state = d.v[i].state;
            free(d.v[i].path);
        } else {
            d.v[out++] = d.v[i];
        }
    }
    s->dirs = d.v;
    s->dir_count = out;
    return true;
}

GitStatus *git_parse(const char *out, int len) {
    GitStatus *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    Items a = { 0 };
    bool ok = true;
    const char *p = out, *end = out + (len > 0 ? len : 0);
    while (ok && p < end) {
        const char *r = p, *e = memchr(p, 0, (size_t)(end - p));
        if (!e) e = end;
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
        if (path && path < e && st != GIT_CLEAN) ok = add_item(&a, path, (int)(e - path), st, false);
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
        if (!len) {   /* the root: the strongest state of all */
            GitState best = GIT_CLEAN;
            for (int i = 0; i < s->count; i++) {
                GitState st = (GitState)s->items[i].state == GIT_DELETED ? GIT_MODIFIED : (GitState)s->items[i].state;
                if (st >= GIT_UNTRACKED && st > best) best = st;
            }
            return best;
        }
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
    static const wchar_t *const args[] = { L"--no-optional-locks", L"-c", L"core.quotepath=false", L"status",
                                           L"--porcelain=v2", L"-z", L"--branch", L"--untracked-files=normal",
                                           L"--ignored=matching" };
    bool ok = win_arg_append(out, cap, &n, exe);
    /* "-C" and the root first: a root such as "C:\" ends in a backslash, which the quoting keeps */
    ok = ok && win_arg_append(out, cap, &n, L"-C") && win_arg_append(out, cap, &n, root);
    for (int i = 0; ok && i < countof(args); i++) ok = win_arg_append(out, cap, &n, args[i]);
    return ok;
}

GitStatus *git_run(const wchar_t *exe, const wchar_t *root, char *err, int cap) {
    if (err && cap) err[0] = 0;
    wchar_t *cl = malloc(sizeof(wchar_t) * 32768);
    if (!cl || !git_cmdline(exe, root, cl, 32768)) { free(cl); if (err) snprintf(err, (size_t)cap, "no memory"); return NULL; }
    PlatFile *out_r = NULL, *out_w = NULL, *nul = NULL, *nul_err = NULL;
    PlatProc *proc = NULL;
    bool ok = plat_pipe(&out_r, &out_w, 1 << 16, false, true);
    /* stdin and stderr get two handles: the list of handles for the child can not name one handle two times */
    if (ok) ok = (nul = plat_file_open(PL("NUL"), PLAT_OPEN_READ | PLAT_SHARE_READ | PLAT_SHARE_WRITE |
                                                   PLAT_OPEN_INHERIT)) != NULL &&
                 (nul_err = plat_file_open(PL("NUL"), PLAT_OPEN_WRITE | PLAT_SHARE_READ | PLAT_SHARE_WRITE |
                                                       PLAT_OPEN_INHERIT)) != NULL;
    if (ok) {
        PlatProcSpec spec = { .exe = exe, .cmdline = cl, .cwd = root,
                              .flags = PLAT_PROC_NO_WINDOW | PLAT_PROC_KILL_ON_CLOSE | PLAT_PROC_INHERIT | PLAT_PROC_LOW_PRIORITY,
                              .std_in = nul, .std_out = out_w, .std_err = nul_err };
        bool create_failed = false;
        proc = plat_launch_helper(&spec, &create_failed);
        ok = proc != NULL;
        if (!ok && err) snprintf(err, (size_t)cap, "git did not start (error %lu)", (unsigned long)plat_last_error());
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
            uint32_t avail = 0;
            bool more = plat_pipe_available(out_r, &avail);
            if (more && avail) {
                if (len + avail + 1 > bcap) {
                    size_t nc = bcap ? bcap * 2 : 1 << 16;
                    while (nc < len + avail + 1) nc *= 2;
                    char *b = realloc(buf, nc);
                    if (!b) { ok = false; break; }
                    buf = b;
                    bcap = nc;
                }
                uint32_t got = 0;
                if (!plat_file_read(out_r, buf + len, avail, &got)) break;
                len += got;
                continue;
            }
            if (!more) break;   /* the pipe broke: git ended and all of its output is read */
            uint32_t code;
            if (plat_proc_exit_code(proc, &code)) {   /* git ended, but a program that it started keeps the pipe */
                if (!ended_at) ended_at = plat_ticks_ms();
                else if (plat_ticks_ms() - ended_at > 500) break;
            }
            if (plat_ticks_ms() - start > RUN_TIMEOUT_MS) {
                plat_proc_kill(proc, 1);
                ok = false;
                if (err) snprintf(err, (size_t)cap, "git took more than %d seconds", RUN_TIMEOUT_MS / 1000);
                break;
            }
            plat_wait(proc, 15);
        }
    }
    GitStatus *s = NULL;
    if (ok) {
        plat_wait(proc, 5000);
        uint32_t code = 1;
        plat_proc_exit_code(proc, &code);
        if (code != 0) {
            if (err) snprintf(err, (size_t)cap, "git status ended with code %lu", (unsigned long)code);
        } else {
            s = git_parse(buf ? buf : "", (int)len);
            if (!s && err) snprintf(err, (size_t)cap, "no memory");
        }
    }
    free(buf);
    if (proc) plat_proc_free(proc);
    plat_file_close(out_r);
    return s;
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
    struct { wchar_t *folder; wchar_t *root; } cache[128];   /* root "" : not in a repository */
    int cache_next;
} G;

bool git_available(void) { return G.on; }
uint64_t git_revision(void) { return G.revision; }

/* Worker thread: a watch for each wanted root. */
typedef struct Watched {
    wchar_t root[ROOT_MAX];
    PlatWatch *w;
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
                if (w[i].w) plat_watch_close(w[i].w);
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
        void *objs[1 + MAX_REPOS];
        int map[1 + MAX_REPOS], n = 0;
        objs[n] = G.ev;
        map[n++] = -1;
        for (int i = 0; i < wn && n < 64; i++)
            if (w[i].w) { objs[n] = w[i].w; map[n++] = i; }
        int r = plat_wait_any(objs, n, timeout);
        if (r > 0 && r < n) {
            Watched *x = &w[map[r]];
            if (!plat_watch_next(x->w)) { plat_watch_close(x->w); x->w = NULL; }
            x->dirty = true;
            x->dirty_at = plat_ticks_ms();   /* the quiet time starts again with each change */
        }
    }
    for (int i = 0; i < wn; i++) if (w[i].w) plat_watch_close(w[i].w);
    return 0;
}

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
    for (int i = 0; i < countof(G.cache); i++)
        if (G.cache[i].folder && !wcscmp(G.cache[i].folder, folder)) {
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
    int k = G.cache_next;
    G.cache_next = (G.cache_next + 1) % countof(G.cache);
    free(G.cache[k].folder);
    free(G.cache[k].root);
    G.cache[k].folder = w_dup(folder);
    G.cache[k].root = w_dup(root);
    return root[0] != 0;
}

static void relative(const wchar_t *folder, const wchar_t *root, char *rel, int cap) {
    size_t n = wcslen(root);
    const wchar_t *r = folder + n;
    while (*r == L'\\') r++;
    u8_from_w(rel, cap, r, -1);
    for (char *c = rel; *c; c++) if (*c == '\\') *c = '/';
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
