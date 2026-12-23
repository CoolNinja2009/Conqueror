/* repos.c: the Git repositories that were used last (see repos.h). */
#include "repos.h"
#include "db.h"
#include "util.h"
#include "plat/plat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KEPT 100                /* the saved rows */
#define MAX_REPOS 512           /* the repositories in memory */
#define MAX_ASKS 1024
#define SAVE_GAP_MS 60000       /* a visit is saved when the saved one is older than this */
#define SCAN_PARENTS 4
#define SCAN_FOLDERS 400
#define SCAN_GAP_MS 600000
#define STATUS_SHARE 20         /* git status runs again after this many times the length of its last run */
#define STATUS_TIMEOUT_MS 20000
#define FAR_QUIT_MS 300
#define FT_1970 116444736000000000ull

enum { NEAR, FAR };             /* the workers */

/* What the .git of a folder tells. */
typedef struct Info {
    char branch[256];
    int64_t git_at;             /* ms since 1970 */
    bool main_repo;             /* .git is a folder: not a worktree and not a submodule */
    bool cloud;                 /* the files are online only: nothing reads them */
} Info;

typedef struct Repo {
    wchar_t *root;
    int64_t used_at, removed_at, saved_at;
    int place;                  /* NEAR, FAR, or -1 before the first look */
    bool there;                 /* the last check found it */
    Info info;
    int changes;
    GitState state;
    uint32_t round;             /* the last check round that ran git status */
    uint64_t status_end, status_ms;
} Repo;

typedef struct Ask { wchar_t *folder; int64_t at, removed_at; bool saved; uint32_t gen; } Ask;

typedef struct Worker {
    PlatThread *th;
    PlatEvent *ev;
    Ask *q;
    int n, cap;
    bool check, busy;
} Worker;

static PlatLock lock = PLAT_LOCK_INIT;   /* the fields of S, to "UI thread only" */
static struct {
    bool on;
    volatile long quit;
    void (*wake)(void);
    Worker w[2];
    Repo *r;
    int n, cap;
    uint32_t gen;               /* goes up with repos_clear: an older answer is then not used */
    uint32_t round;
    uint64_t rev;
    int want;                   /* rows that get git status */
    bool git, loaded;
    uint64_t scan_at;

    /* UI thread only */
    uint64_t look_at;
    uint64_t rows_rev;
    int rows_n;
    RepoRow rows[REPOS_SHOWN];
} S;
static uint32_t opened_gap = 3000, shown_gap = 30000, status_gap = STATUS_SHARE;

void repos_set_intervals(uint32_t opened_ms, uint32_t shown_ms, uint32_t status_share) {
    opened_gap = opened_ms;
    shown_gap = shown_ms;
    status_gap = status_share;
}

/* ---- the files of git ---------------------------------------------------------------------------------------------- */

bool repos_parse_head(const char *text, char *branch, int cap) {
    branch[0] = 0;
    char line[512];
    size_t n = strcspn(text, "\r\n");
    if (!n || n >= sizeof line) return false;
    memcpy(line, text, n);
    line[n] = 0;
    if (!strncmp(line, "ref:", 4)) {
        const char *p = line + 4;
        while (*p == ' ' || *p == '\t') p++;
        if (!strncmp(p, "refs/heads/", 11)) p += 11;
        if (!*p) return false;
        if (strcmp(p, ".invalid")) snprintf(branch, (size_t)cap, "%s", p);   /* reftable: only git knows the branch */
        return true;
    }
    if ((n != 40 && n != 64) || strspn(line, "0123456789abcdef") != n) return false;
    snprintf(branch, (size_t)cap, "detached at %.7s", line);
    return true;
}

bool repos_parse_gitfile(const char *text, const wchar_t *root, wchar_t *out, int cap) {
    if (strncmp(text, "gitdir:", 7)) return false;
    text += 7;
    while (*text == ' ') text++;
    size_t n = strcspn(text, "\r\n");
    if (!n || n > REPOS_PATH) return false;
    wchar_t w[REPOS_PATH + 1], joined[REPOS_PATH * 2];
    int k = w_from_u8(w, countof(w), text, (int)n);
    if (k <= 0) return false;
    for (wchar_t *c = w; *c; c++) if (*c == L'/') *c = PLAT_SEP;
    if (!plat_has_root(w)) {
        if (!path_join(joined, countof(joined), root, w)) return false;
        return path_normalize(out, cap, joined);
    }
    return path_normalize(out, cap, w);
}

bool repos_is_commit_copy(const wchar_t *root) {
    const wchar_t *p = path_leaf(root);
    if (wcsncmp(p, L"Conqueror-", 10)) return false;
    p += 10;
    if (wcsspn(p, L"0123456789abcdef") != 10 || p[10] != L'-') return false;
    p += 11;
    return *p && wcsspn(p, L"0123456789") == wcslen(p);
}

static bool stat_of(const wchar_t *dir, const wchar_t *name, wchar_t *path, PlatStat *st) {
    wchar_t api[REPOS_PATH * 2 + 8];
    if (!path_join(path, REPOS_PATH * 2, dir, name)) return false;
    path_for_api(api, countof(api), path);
    return plat_stat(api, st);
}

static bool online_only(uint32_t attrs) {
    return (attrs & (PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_OPEN | PLAT_ATTR_RECALL_ON_DATA_ACCESS)) != 0;
}

/* The start of a small text file. */
static bool read_text(const wchar_t *path, char *out, int cap) {
    wchar_t api[REPOS_PATH * 2 + 8];
    path_for_api(api, countof(api), path);
    PlatFile *f = plat_file_open(api, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    if (!f) return false;
    uint32_t got = 0;
    bool ok = plat_file_read(f, out, (uint32_t)cap - 1, &got);
    plat_file_close(f);
    out[ok ? got : 0] = 0;
    return ok && got > 0;
}

static int64_t ms_of(uint64_t filetime) { return filetime > FT_1970 ? (int64_t)((filetime - FT_1970) / 10000) : 0; }

/* Reads the repository at root. False when root has no .git, or one that is not complete. */
static bool read_repo(const wchar_t *root, Info *out) {
    wchar_t p[REPOS_PATH * 2], dir[REPOS_PATH * 2], head[REPOS_PATH * 2];
    char text[2048];
    PlatStat st;
    memset(out, 0, sizeof *out);
    if (!stat_of(root, L".git", p, &st)) return false;
    out->main_repo = (st.attrs & PLAT_ATTR_DIRECTORY) != 0;
    if (out->main_repo) wcscpy(dir, p);
    else {
        if (online_only(st.attrs)) { out->cloud = true; out->git_at = ms_of(st.written); return true; }
        if (!read_text(p, text, (int)sizeof text) || !repos_parse_gitfile(text, root, dir, countof(dir))) return false;
    }
    if (!stat_of(dir, L"HEAD", head, &st)) return false;
    out->git_at = ms_of(st.written);
    if (online_only(st.attrs)) out->cloud = true;
    else if (!read_text(head, text, (int)sizeof text) || !repos_parse_head(text, out->branch, (int)sizeof out->branch))
        return false;
    /* each commit, checkout, pull and clone adds a line to this log */
    if (stat_of(dir, L"logs", p, &st) && stat_of(p, L"HEAD", head, &st)) out->git_at = ms_of(st.written);
    return true;
}

/* The repository that holds folder. */
static bool find_root(const wchar_t *folder, wchar_t *root, Info *info) {
    wchar_t up[REPOS_PATH];
    if (wcslen(folder) >= REPOS_PATH) return false;
    wcscpy(root, folder);
    for (int depth = 0; depth < 64 && !S.quit; depth++) {
        if (read_repo(root, info)) return !repos_is_commit_copy(root);
        if (!path_parent(root, up, REPOS_PATH)) break;
        wcscpy(root, up);
    }
    return false;
}

static int place_of(const wchar_t *path) {
    wchar_t root[REPOS_PATH];
    if (path_is_unc(path)) return FAR;
    return plat_drive_root(path, root, countof(root)) && plat_drive_type(root) == PLAT_DRIVE_REMOTE ? FAR : NEAR;
}

/* ---- the saved rows ------------------------------------------------------------------------------------------------- */

static char *norm_of(const wchar_t *root) {
    wchar_t *w = w_dup(root);
    if (!w) return NULL;
    plat_path_fold(w, (int)wcslen(w));
    char *u = u8_dup_w(w);
    free(w);
    return u;
}

typedef struct Save { char *root, *norm; int64_t used_at, removed_at; bool mark; } Save;

static bool save_job(sqlite3 *db, void *ctx) {
    const Save *s = ctx;
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, s->mark
            ? "INSERT INTO repositories (norm, root, used_at, removed_at) VALUES (?1, ?2, ?3, ?4) "
              "ON CONFLICT (norm) DO UPDATE SET removed_at = excluded.removed_at"
            : "INSERT INTO repositories (norm, root, used_at, removed_at) VALUES (?1, ?2, ?3, ?4) "
              "ON CONFLICT (norm) DO UPDATE SET root = excluded.root, used_at = max(used_at, excluded.used_at)",
            -1, &st, NULL) != SQLITE_OK) return false;
    sqlite3_bind_text(st, 1, s->norm, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 2, s->root, -1, SQLITE_STATIC);
    sqlite3_bind_int64(st, 3, s->used_at);
    sqlite3_bind_int64(st, 4, s->removed_at);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    if (!ok || sqlite3_prepare_v2(db, "DELETE FROM repositories WHERE norm NOT IN (SELECT norm FROM repositories "
                                      "ORDER BY max(used_at, removed_at) DESC LIMIT ?)", -1, &st, NULL) != SQLITE_OK)
        return false;
    sqlite3_bind_int(st, 1, KEPT);
    ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

static void save_done(void *ctx) {
    Save *s = ctx;
    free(s->root);
    free(s->norm);
    free(s);
}

/* mark: writes removed_at, else the visit. */
static void save(const wchar_t *root, int64_t used_at, int64_t removed_at, bool mark) {
    Save *s = calloc(1, sizeof *s);
    if (!s) return;
    s->root = u8_dup_w(root);
    s->norm = norm_of(root);
    s->used_at = used_at;
    s->removed_at = removed_at;
    s->mark = mark;
    if (s->root && s->norm) db_post(save_job, s, save_done);
    else save_done(s);
}

static bool clear_job(sqlite3 *db, void *ctx) {
    (void)ctx;
    return sqlite3_exec(db, "DELETE FROM repositories", NULL, NULL, NULL) == SQLITE_OK;
}

/* The caller holds the lock. */
static void ask(int place, const wchar_t *folder, int64_t at, int64_t removed_at, bool saved) {
    Worker *w = &S.w[place];
    if (w->n >= MAX_ASKS) return;
    if (w->n == w->cap) {
        int cap = w->cap ? w->cap * 2 : 64;
        Ask *q = realloc(w->q, sizeof *q * (size_t)cap);
        if (!q) return;
        w->q = q;
        w->cap = cap;
    }
    wchar_t *copy = w_dup(folder);
    if (copy) w->q[w->n++] = (Ask){ copy, at, removed_at, saved, S.gen };
}

/* The thread of the database: the saved rows, then the folders of the history. */
static bool load_job(sqlite3 *db, void *ctx) {
    (void)ctx;
    static const char *const sql[2] = {
        "SELECT root, used_at, removed_at FROM repositories ORDER BY used_at DESC",
        "SELECT value, used_at, 0 FROM history WHERE kind = 'location' ORDER BY used_at DESC" };
    for (int i = 0; i < 2; i++) {
        sqlite3_stmt *st;
        if (sqlite3_prepare_v2(db, sql[i], -1, &st, NULL) != SQLITE_OK) continue;
        while (sqlite3_step(st) == SQLITE_ROW) {
            wchar_t *path = w_dup_u8((const char *)sqlite3_column_text(st, 0));
            if (!path) continue;
            plat_lock(&lock);
            if (S.on) ask(NEAR, path, sqlite3_column_int64(st, 1), sqlite3_column_int64(st, 2), i == 0);
            plat_unlock(&lock);
            free(path);
        }
        sqlite3_finalize(st);
    }
    return true;
}

static void load_done(void *ctx) {
    (void)ctx;
    plat_lock(&lock);
    S.loaded = true;
    if (S.on) plat_event_set(S.w[NEAR].ev);
    plat_unlock(&lock);
}

/* ---- the rows (the caller holds the lock) ---------------------------------------------------------------------------- */

static int find(const wchar_t *root) {
    for (int i = 0; i < S.n; i++) if (!plat_path_cmp(S.r[i].root, root)) return i;
    return -1;
}

static Repo *add(const wchar_t *root) {
    int i = find(root);
    if (i >= 0) return &S.r[i];
    if (S.n >= MAX_REPOS) return NULL;
    if (S.n == S.cap) {
        int cap = S.cap ? S.cap * 2 : 32;
        Repo *r = realloc(S.r, sizeof *r * (size_t)cap);
        if (!r) return NULL;
        S.r = r;
        S.cap = cap;
    }
    Repo *r = &S.r[S.n];
    memset(r, 0, sizeof *r);
    r->root = w_dup(root);
    if (!r->root) return NULL;
    r->place = -1;
    r->changes = -1;
    S.n++;
    return r;
}

static bool hidden(const Repo *r) { return !r->there || (r->removed_at && r->used_at <= r->removed_at); }
static int64_t time_of(const Repo *r) { return r->used_at > r->info.git_at ? r->used_at : r->info.git_at; }

static int newest_first(const void *a, const void *b) {
    const Repo *x = &S.r[*(const int *)a], *y = &S.r[*(const int *)b];
    int64_t p = time_of(x), q = time_of(y);
    return p < q ? 1 : p > q ? -1 : plat_path_cmp(x->root, y->root);
}

/* The rows that show, in their order. idx: MAX_REPOS places. removed: also the ones that the user removed. */
static int in_order(int *idx, bool removed) {
    int n = 0;
    for (int i = 0; i < S.n; i++) if (removed ? S.r[i].there : !hidden(&S.r[i])) idx[n++] = i;
    qsort(idx, (size_t)n, sizeof *idx, newest_first);
    return n;
}

static bool same_info(const Info *a, const Info *b) {
    return a->git_at == b->git_at && a->main_repo == b->main_repo && a->cloud == b->cloud && !strcmp(a->branch, b->branch);
}

static void set_info(Repo *r, bool there, const Info *info) {
    bool changed = r->there != there || (there && !same_info(&r->info, info));
    r->there = there;
    if (there) {
        /* the branch that git status gave stays when HEAD does not name one */
        char branch[sizeof r->info.branch];
        snprintf(branch, sizeof branch, "%s", r->info.branch);
        r->info = *info;
        if (!r->info.branch[0] && !info->cloud) snprintf(r->info.branch, sizeof r->info.branch, "%s", branch);
    }
    if (changed) S.rev++;
}

/* ---- the workers ----------------------------------------------------------------------------------------------------- */

static unsigned worker(void *arg);

/* The caller holds the lock. */
static void start(int place) {
    Worker *w = &S.w[place];
    if (!w->ev) w->ev = plat_event_new(false, false);
    if (w->ev && !w->th) w->th = plat_thread_start(worker, (void *)(intptr_t)place);
}

static void changed_since(uint64_t rev) {
    plat_lock(&lock);
    bool changed = S.rev != rev && !S.quit;
    void (*wake)(void) = S.wake;
    plat_unlock(&lock);
    if (changed && wake) wake();
}

static void answer(int place, Ask *a) {
    if (place == NEAR && place_of(a->folder) == FAR) {
        plat_lock(&lock);
        if (a->gen == S.gen && !S.quit) {
            start(FAR);
            ask(FAR, a->folder, a->at, a->removed_at, a->saved);
            if (S.w[FAR].ev) plat_event_set(S.w[FAR].ev);
        }
        plat_unlock(&lock);
        return;
    }
    wchar_t root[REPOS_PATH];
    Info info;
    bool found = false;
    if (a->saved) {   /* the row stays without its drive: it shows when the drive comes back */
        if (wcslen(a->folder) >= REPOS_PATH) return;
        wcscpy(root, a->folder);
        found = read_repo(root, &info);
    } else if (!find_root(a->folder, root, &info)) {
        return;
    } else {
        found = true;
    }
    if (S.quit) return;
    bool write = false;
    plat_lock(&lock);
    Repo *r = a->gen == S.gen ? add(root) : NULL;
    if (r) {
        r->place = place;
        if (a->saved) r->saved_at = a->at;
        if (a->removed_at > r->removed_at) r->removed_at = a->removed_at;
        if (a->at > r->used_at) { r->used_at = a->at; S.rev++; }
        write = r->used_at > r->saved_at + SAVE_GAP_MS || (r->used_at > r->saved_at && r->saved_at <= r->removed_at);
        if (write) r->saved_at = r->used_at;
        set_info(r, found, &info);
    }
    int64_t used_at = r ? r->used_at : 0;
    plat_unlock(&lock);
    if (write) save(root, used_at, 0, false);
}

/* Reads each repository of this worker again. */
static void check_all(int place) {
    for (int i = 0; !S.quit; i++) {
        wchar_t root[REPOS_PATH];
        plat_lock(&lock);
        bool more = i < S.n;
        int now = more ? S.r[i].place : 0;
        if (more) wcscpy(root, S.r[i].root);
        plat_unlock(&lock);
        if (!more) break;
        if (now != place) continue;
        if (place == NEAR && place_of(root) == FAR) {   /* the letter is a network drive now */
            plat_lock(&lock);
            int k = find(root);
            if (k >= 0) { S.r[k].place = FAR; set_info(&S.r[k], false, NULL); }
            start(FAR);
            S.w[FAR].check = true;
            if (S.w[FAR].ev) plat_event_set(S.w[FAR].ev);
            plat_unlock(&lock);
            continue;
        }
        Info info;
        bool there = read_repo(root, &info);
        if (S.quit) break;
        plat_lock(&lock);
        int k = find(root);
        if (k >= 0) set_info(&S.r[k], there, &info);
        plat_unlock(&lock);
    }
}

static bool is_dots(const wchar_t *n) { return n[0] == L'.' && (!n[1] || (n[1] == L'.' && !n[2])); }

/* The repositories next to the known ones: one level deep in the parent folders of the newest ones. */
static void scan(void) {
    static wchar_t parent[SCAN_PARENTS][REPOS_PATH];
    int np = 0;
    plat_lock(&lock);
    uint64_t now = plat_ticks_ms();
    if (S.n && (!S.scan_at || now - S.scan_at >= SCAN_GAP_MS)) {
        static int idx[MAX_REPOS];
        int n = in_order(idx, true);   /* a removed repository still tells where projects are */
        for (int i = 0; i < n && np < SCAN_PARENTS; i++) {
            const Repo *r = &S.r[idx[i]];
            if (r->place != NEAR || !r->info.main_repo || !path_parent(r->root, parent[np], REPOS_PATH)) continue;
            int k = 0;
            while (k < np && plat_path_cmp(parent[k], parent[np])) k++;
            if (k == np) np++;
        }
        if (np) S.scan_at = now;
    }
    uint32_t gen = S.gen;
    plat_unlock(&lock);
    wchar_t temp[REPOS_PATH];
    int nt = np ? plat_temp_dir(temp, countof(temp)) : 0;
    if (nt > 1 && nt < countof(temp) && plat_is_sep(temp[nt - 1])) temp[nt - 1] = 0;
    for (int i = 0; i < np; i++) {
        wchar_t root[REPOS_PATH], api[REPOS_PATH + 8];
        /* other programs keep copies and test repositories in the temp folder: they are not projects of the user */
        if (nt > 1 && nt < countof(temp) && !plat_path_cmp(parent[i], temp)) continue;
        if (!plat_drive_root(parent[i], root, countof(root)) || plat_drive_type(root) != PLAT_DRIVE_FIXED) continue;
        path_for_api(api, countof(api), parent[i]);
        PlatDir *d = plat_dir_open(api, 0);
        PlatDirEntry e;
        for (int seen = 0; d && seen < SCAN_FOLDERS && !S.quit && plat_dir_next(d, &e);) {
            if (!(e.attrs & PLAT_ATTR_DIRECTORY) || (e.attrs & (PLAT_ATTR_REPARSE_POINT | PLAT_ATTR_SYSTEM)) || is_dots(e.name))
                continue;
            seen++;
            Info info;
            if (!path_join(root, countof(root), parent[i], e.name) || !read_repo(root, &info) || !info.main_repo ||
                repos_is_commit_copy(root)) continue;
            plat_lock(&lock);
            Repo *r = gen == S.gen && find(root) < 0 ? add(root) : NULL;
            if (r) { r->place = NEAR; set_info(r, true, &info); }
            plat_unlock(&lock);
        }
        if (d) plat_dir_close(d);
    }
}

/* git status for the next row that shows and has no answer of this round. False when there is none. */
static bool status_one(void) {
    static int idx[MAX_REPOS];
    wchar_t root[REPOS_PATH];
    root[0] = 0;
    plat_lock(&lock);
    if (S.git && S.round) {
        int n = in_order(idx, false);
        if (n > S.want) n = S.want;
        uint64_t now = plat_ticks_ms();
        for (int i = 0; i < n && !root[0]; i++) {
            Repo *r = &S.r[idx[i]];
            if (r->place != NEAR || r->info.cloud || r->round == S.round) continue;
            r->round = S.round;
            if (r->status_end && now - r->status_end < r->status_ms * status_gap) continue;
            wcscpy(root, r->root);
        }
    }
    plat_unlock(&lock);
    if (!root[0]) return false;
    static const wchar_t *const args[] = { L"status", L"--porcelain=v2", L"-z", L"--branch", L"--untracked-files=normal" };
    GitOutput out = { 0 };
    uint64_t from = plat_ticks_ms();
    GitStatus *st = NULL;
    if (git_exec(root, args, countof(args), STATUS_TIMEOUT_MS, 64u << 20, &S.quit, &out, NULL, 0) && !out.code)
        st = git_parse(out.data, (int)out.len);
    git_output_free(&out);
    plat_lock(&lock);
    int i = S.quit ? -1 : find(root);
    if (i >= 0) {
        Repo *r = &S.r[i];
        r->status_end = plat_ticks_ms();
        r->status_ms = r->status_end - from;
        int changes = st ? st->tracked_changes + st->untracked : -1;
        GitState state = st ? st->root_state : GIT_CLEAN;
        if (changes != r->changes || state != r->state) S.rev++;
        r->changes = changes;
        r->state = state;
        if (st && st->branch[0] && strcmp(st->branch, r->info.branch)) {
            snprintf(r->info.branch, sizeof r->info.branch, "%s", st->branch);
            S.rev++;
        }
    }
    plat_unlock(&lock);
    git_status_free(st);
    return true;
}

static unsigned worker(void *arg) {
    int place = (int)(intptr_t)arg;
    Worker *w = &S.w[place];
    plat_thread_priority(NULL, PLAT_PRIORITY_BELOW_NORMAL);
    for (;;) {
        Ask a = { 0 };
        bool check = false, more = false;
        plat_lock(&lock);
        if (S.quit) { plat_unlock(&lock); break; }
        uint64_t rev = S.rev;
        if (w->n) {
            a = w->q[0];
            memmove(w->q, w->q + 1, sizeof *w->q * (size_t)--w->n);
            more = w->n > 0;
        } else if (S.loaded) {   /* before that, the scan would have no repository to start from */
            check = w->check;
            w->check = false;
        }
        w->busy = a.folder || check;
        plat_unlock(&lock);
        if (a.folder) {
            answer(place, &a);
            free(a.folder);
            if (!more) changed_since(0);   /* one wake for all the answers */
        } else if (check) {
            check_all(place);
            if (place == NEAR) scan();
            changed_since(rev);
        } else if (place == NEAR && status_one()) {
            changed_since(rev);
        } else {
            plat_wait(w->ev, PLAT_FOREVER);
        }
    }
    return 0;
}

/* ---- the UI thread ---------------------------------------------------------------------------------------------------- */

void repos_init(void (*wake)(void)) {
    if (S.on) return;
    plat_lock(&lock);
    S.wake = wake;
    S.quit = 0;
    S.gen++;
    S.rev++;
    start(NEAR);
    S.on = S.w[NEAR].th != NULL;
    plat_unlock(&lock);
    if (S.on) db_post(load_job, NULL, load_done);
}

void repos_quit(void) {
    if (!S.on) return;
    plat_lock(&lock);
    S.quit = 1;
    S.on = false;
    for (int i = 0; i < 2; i++) if (S.w[i].ev) plat_event_set(S.w[i].ev);
    plat_unlock(&lock);
    bool ended = plat_thread_join(S.w[NEAR].th, 30000);
    if (S.w[FAR].th && !plat_thread_join(S.w[FAR].th, FAR_QUIT_MS)) ended = false;
    if (!ended) return;   /* a worker waits for a server: it keeps its data, and it ends with the process */
    db_flush();           /* a load that waits uses S */
    for (int i = 0; i < 2; i++) {
        Worker *w = &S.w[i];
        for (int k = 0; k < w->n; k++) free(w->q[k].folder);
        free(w->q);
        if (w->th) plat_thread_free(w->th);
        if (w->ev) plat_event_free(w->ev);
    }
    for (int i = 0; i < S.n; i++) free(S.r[i].root);
    free(S.r);
    memset(&S, 0, sizeof S);
}

static void post(const wchar_t *folder, int64_t at) {
    if (!S.on || !folder || !folder[0] || wcslen(folder) >= REPOS_PATH) return;
    plat_lock(&lock);
    ask(NEAR, folder, at, 0, false);
    plat_event_set(S.w[NEAR].ev);
    plat_unlock(&lock);
}

void repos_visit(const wchar_t *folder) { post(folder, db_now()); }

void repos_look(bool opened, int rows, bool git, const wchar_t *const *pins, int npins) {
    if (!S.on) return;
    uint64_t now = plat_ticks_ms();
    if (rows > REPOS_SHOWN) rows = REPOS_SHOWN;
    bool due = !S.look_at || now - S.look_at >= (opened ? opened_gap : shown_gap);
    if (due) {
        S.look_at = now;
        for (int i = 0; i < npins; i++) post(pins[i], 0);
    }
    plat_lock(&lock);
    bool more = rows > S.want || git != S.git;   /* Show all: the new rows get their status now */
    S.want = rows;
    S.git = git;
    if (due) {
        S.round++;
        for (int i = 0; i < 2; i++) S.w[i].check = S.w[i].th != NULL;
    }
    if (due || more)
        for (int i = 0; i < 2; i++) if (S.w[i].ev) plat_event_set(S.w[i].ev);
    plat_unlock(&lock);
}

uint64_t repos_revision(void) {
    plat_lock(&lock);
    uint64_t rev = S.rev;
    plat_unlock(&lock);
    return rev;
}

const RepoRow *repos_rows(int *n) {
    static int idx[MAX_REPOS];
    plat_lock(&lock);
    if (S.rows_rev != S.rev) {
        S.rows_rev = S.rev;
        int k = in_order(idx, false);
        S.rows_n = k < REPOS_SHOWN ? k : REPOS_SHOWN;
        for (int i = 0; i < S.rows_n; i++) {
            const Repo *r = &S.r[idx[i]];
            RepoRow *o = &S.rows[i];
            wcscpy(o->root, r->root);
            u8_for_view(o->name, (int)sizeof o->name, path_leaf(r->root));
            snprintf(o->branch, sizeof o->branch, "%s", r->info.branch);
            o->at = time_of(r);
            o->changes = r->changes;
            o->state = r->state;
        }
    }
    plat_unlock(&lock);
    if (n) *n = S.rows_n;
    return S.rows;
}

const RepoRow *repos_find(const char *name) {
    int n, len = (int)strlen(name);
    const RepoRow *r = repos_rows(&n);
    if (!len) return NULL;
    for (int pass = 0; pass < 3; pass++)
        for (int i = 0; i < n; i++) {
            bool starts = u8_starts_with_ci(r[i].name, name);
            if (pass == 0 ? starts && (int)strlen(r[i].name) == len
                : pass == 1 ? starts : u8_contains_ci(r[i].name, (int)strlen(r[i].name), name, len)) return &r[i];
        }
    return NULL;
}

bool repos_settled(void) {
    if (!S.on) return true;
    plat_lock(&lock);
    bool ok = S.loaded;
    for (int i = 0; i < 2; i++) ok = ok && !S.w[i].n && !S.w[i].busy && !S.w[i].check;
    plat_unlock(&lock);
    return ok;
}

bool repos_remove(const wchar_t *folder, wchar_t *root, int cap) {
    wchar_t cur[REPOS_PATH], up[REPOS_PATH];
    if (!folder || wcslen(folder) >= REPOS_PATH) return false;
    wcscpy(cur, folder);
    int64_t used_at = 0, removed_at = db_now();
    bool ok = false;
    plat_lock(&lock);
    for (;;) {   /* the nearest folder above that is a row */
        int i = find(cur);
        if (i >= 0 && !hidden(&S.r[i])) {
            Repo *r = &S.r[i];
            used_at = r->used_at;
            if (removed_at < used_at) removed_at = used_at;
            r->removed_at = removed_at;
            S.rev++;
            ok = true;
            break;
        }
        if (!path_parent(cur, up, REPOS_PATH)) break;
        wcscpy(cur, up);
    }
    plat_unlock(&lock);
    if (!ok) return false;
    save(cur, used_at, removed_at, true);
    if (root && cap > 0) { wcsncpy(root, cur, (size_t)cap - 1); root[cap - 1] = 0; }
    return true;
}

void repos_restore(const wchar_t *root) {
    int64_t used_at = 0;
    plat_lock(&lock);
    int i = find(root);
    if (i >= 0) { S.r[i].removed_at = 0; used_at = S.r[i].used_at; S.rev++; }
    plat_unlock(&lock);
    if (i >= 0) save(root, used_at, 0, true);
}

void repos_clear(void) {
    plat_lock(&lock);
    S.gen++;
    for (int i = 0; i < S.n; i++) free(S.r[i].root);
    S.n = 0;
    S.scan_at = 0;
    S.rev++;
    plat_unlock(&lock);
    S.look_at = 0;
    db_post(clear_job, NULL, NULL);
}
