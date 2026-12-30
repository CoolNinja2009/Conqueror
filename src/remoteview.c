/* remoteview.c: remote locations as folders in tabs (remoteview.h).
 *
 * The UI thread owns every view and folder. A worker thread (one for each request) calls the remote client and
 * fills its Job only; remoteview_update takes the finished jobs on the UI thread. So views need no lock, and the
 * job list has one. */
#include "remoteview.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "plat.h"
#include "addr.h"
#include "query.h"
#include "rpath.h"
#include "util.h"

#define MAX_VIEWS 32
#define MAX_FOLDERS 64            /* listings kept for each view; the least recently used goes first */

typedef enum FState { F_WANTED = 0, F_LISTING, F_READY, F_FAILED } FState;

typedef struct Folder {
    char path[ADDR_MAX];          /* in the location: "/" or "/a/b" */
    FState state;
    FsItem *items;
    wchar_t *names;               /* storage of the items' names */
    int count;
    uint32_t error;               /* F_FAILED: remoteview_error */
    bool offline;                 /* from the process's cache */
    bool again;                   /* it changed while it was listed: list it once more */
    uint64_t gen, used_at;
} Folder;

typedef struct View {
    RemoteView pub;
    Folder folders[MAX_FOLDERS];
    int folder_count;
    bool busy;                    /* a connect job runs */
    bool dead;                    /* offline after a restart of the process: loc is not valid until a connect */
} View;

typedef enum JobKind { J_OPEN, J_LIST, J_SIGN_IN, J_TRUST } JobKind;

typedef struct Job {
    struct Job *next;
    JobKind kind;
    View *view;
    char url[1024];
    uint32_t loc;
    char path[ADDR_MAX];
    char user[256], secret[512], fingerprint[128];
    bool save;
    PlatThread *thread;
    bool done;                    /* under jobs_lock */
    /* results */
    int rc;
    RemoteOpened opened;
    RemoteError err;
    FsItem *items;
    wchar_t *names;
    int count;
    bool offline;
    uint64_t epoch;
} Job;

static View *views[MAX_VIEWS];
static int view_count;
static Job *jobs;
static PlatLock jobs_lock;
static void (*wake_fn)(void);
static uint64_t gen_counter;

static uint64_t next_gen(void) { return ++gen_counter; }

uint32_t remoteview_error(int code) {
    switch (code) {
    case REMOTE_E_NOT_FOUND: return PLAT_ERR_PATH_NOT_FOUND;
    case REMOTE_E_DENIED: case REMOTE_E_AUTH: case REMOTE_E_HOST_KEY: case REMOTE_E_NEEDS_AUTH:
    case REMOTE_E_NEEDS_TRUST: return PLAT_ERR_ACCESS_DENIED;
    case REMOTE_E_OFFLINE: case REMOTE_E_GONE: case REMOTE_E_NO_LOCATION: return PLAT_ERR_NETWORK_UNREACHABLE;
    case REMOTE_E_BAD_URL: return PLAT_ERR_BAD_PATHNAME;
    default: return PLAT_ERR_INVALID_FUNCTION;
    }
}

/* ---- workers ------------------------------------------------------------------------------------------------- */

/* Entries to FsItems: names to UTF-16, times to FILETIME. */
static bool to_items(const RemoteListing *l, Job *j) {
    size_t chars = 0;
    for (int i = 0; i < l->count; i++) chars += strlen(l->items[i].name) + 1;
    j->items = calloc((size_t)l->count + 1, sizeof *j->items);
    j->names = malloc((chars + 1) * sizeof(wchar_t));
    if (!j->items || !j->names) return false;
    size_t at = 0;
    for (int i = 0; i < l->count; i++) {
        const RemoteEntry *e = &l->items[i];
        int n = w_from_u8(j->names + at, (int)(chars + 1 - at), e->name, -1);
        if (n <= 0) continue;
        FsItem *it = &j->items[j->count++];
        it->name = j->names + at;
        it->len = n;
        it->attrs = (e->kind == REMOTE_DIR ? FS_ATTR_DIR : 0) | (e->flags & REMOTE_F_HIDDEN ? FS_ATTR_HIDDEN : 0) |
                    (e->flags & REMOTE_F_READONLY ? FS_ATTR_READONLY : 0);
        it->size = e->kind == REMOTE_DIR ? 0 : e->size;
        it->mtime = e->mtime_ms > 0 ? (uint64_t)e->mtime_ms * 10000u + 116444736000000000ull : 0;
        at += (size_t)n + 1;
    }
    return true;
}

static unsigned job_main(void *arg) {
    Job *j = arg;
    switch (j->kind) {
    case J_SIGN_IN:
        j->rc = remote_set_credential(j->url, j->user, j->secret, j->save, &j->err);
        plat_secure_zero(j->secret, sizeof j->secret);
        if (j->rc != REMOTE_OK) break;
        j->rc = remote_open(j->url, &j->opened, &j->err);
        /* Not saved: the password was in Credential Manager only for this connection. */
        if (!j->save) remote_forget_credential(j->url, NULL);
        break;
    case J_TRUST:
        j->rc = remote_trust_host_key(j->url, j->fingerprint, &j->err);
        if (j->rc == REMOTE_OK) j->rc = remote_open(j->url, &j->opened, &j->err);
        break;
    case J_OPEN:
        j->rc = remote_open(j->url, &j->opened, &j->err);
        break;
    case J_LIST: {
        RemoteListing l;
        j->rc = remote_list(j->loc, j->path, &l, &j->err);
        if (j->rc == REMOTE_OK) {
            j->offline = l.offline;
            if (!to_items(&l, j)) j->rc = REMOTE_E_NO_MEMORY;
            remote_listing_free(&l);
        }
        break;
    }
    }
    j->epoch = remote_epoch();
    plat_lock(&jobs_lock);
    j->done = true;
    plat_unlock(&jobs_lock);
    if (wake_fn) wake_fn();
    return 0;
}

static void start_job(Job *j) {
    plat_lock(&jobs_lock);
    j->next = jobs;
    jobs = j;
    plat_unlock(&jobs_lock);
    j->thread = plat_thread_start(job_main, j);
    if (!j->thread) {   /* no thread: the job fails at once */
        j->rc = REMOTE_E_NO_MEMORY;
        plat_lock(&jobs_lock);
        j->done = true;
        plat_unlock(&jobs_lock);
    }
}

static Job *new_job(JobKind kind, View *v) {
    Job *j = calloc(1, sizeof *j);
    if (!j) return NULL;
    j->kind = kind;
    j->view = v;
    snprintf(j->url, sizeof j->url, "%s", v->pub.url);
    return j;
}

/* ---- views and folders --------------------------------------------------------------------------------------- */

static void connect(View *v) {
    if (v->busy) return;
    Job *j = new_job(J_OPEN, v);
    if (!j) return;
    v->busy = true;
    if (v->pub.state != RV_READY) v->pub.state = RV_CONNECTING;
    v->pub.gen = next_gen();
    start_job(j);
}

static void list(View *v, Folder *f) {
    if (v->pub.state != RV_READY || f->state == F_LISTING) return;
    if (v->dead) {   /* no location id: a list call would only start a connect again */
        if (!f->items) { f->state = F_FAILED; f->error = remoteview_error(v->pub.err.code); }
        return;
    }
    Job *j = new_job(J_LIST, v);
    if (!j) return;
    j->loc = v->pub.loc;
    snprintf(j->path, sizeof j->path, "%s", f->path);
    f->state = F_LISTING;
    start_job(j);
}

static View *find_view(const char *url) {
    for (int i = 0; i < view_count; i++)
        if (strcmp(views[i]->pub.url, url) == 0) return views[i];
    return NULL;
}

static Folder *find_folder(View *v, const char *path, bool add) {
    for (int i = 0; i < v->folder_count; i++)
        if (strcmp(v->folders[i].path, path) == 0) { v->folders[i].used_at = now_ms(); return &v->folders[i]; }
    if (!add) return NULL;
    Folder *f;
    if (v->folder_count < MAX_FOLDERS) f = &v->folders[v->folder_count++];
    else {   /* the least recently used that is not being listed */
        f = NULL;
        for (int i = 0; i < v->folder_count; i++)
            if (v->folders[i].state != F_LISTING && (!f || v->folders[i].used_at < f->used_at)) f = &v->folders[i];
        if (!f) return NULL;
        free(f->items);
        free(f->names);
    }
    memset(f, 0, sizeof *f);
    snprintf(f->path, sizeof f->path, "%s", path);
    f->state = F_WANTED;
    f->used_at = now_ms();
    f->gen = next_gen();
    return f;
}

RemoteView *remoteview_of(const wchar_t *path, bool open) {
    char url[1024], inner[ADDR_MAX];
    if (!rpath_split(path, url, sizeof url, inner, sizeof inner)) return NULL;
    View *v = find_view(url);
    if (v || !open || view_count >= MAX_VIEWS) return v ? &v->pub : NULL;
    v = calloc(1, sizeof *v);
    if (!v) return NULL;
    snprintf(v->pub.url, sizeof v->pub.url, "%s", url);
    views[view_count++] = v;
    connect(v);
    return &v->pub;
}

/* The view and folder of a path (made when missing), or false. */
static bool resolve(const wchar_t *path, View **pv, Folder **pf) {
    char url[1024], inner[ADDR_MAX];
    if (!rpath_split(path, url, sizeof url, inner, sizeof inner)) return false;
    if (!remoteview_of(path, true)) return false;
    View *v = find_view(url);
    Folder *f = v ? find_folder(v, inner, true) : NULL;
    if (!f) return false;
    *pv = v;
    *pf = f;
    return true;
}

FsListing *remoteview_listing(const wchar_t *path, const FsOptions *o) {
    View *v;
    Folder *f;
    if (!resolve(path, &v, &f)) return fs_items(path, NULL, 0, PLAT_ERR_BAD_PATHNAME, o);
    if (f->state == F_WANTED) list(v, f);
    if (f->state == F_READY || (f->state == F_LISTING && f->items))   /* a refresh shows the old listing meanwhile */
        return fs_items(path, f->items, f->count, 0, o);
    if (f->state == F_FAILED) return fs_items(path, NULL, 0, f->error, o);
    switch (v->pub.state) {
    case RV_FAILED: return fs_items(path, NULL, 0, remoteview_error(v->pub.err.code), o);
    case RV_ASK_AUTH:
    case RV_ASK_TRUST:
        if (v->pub.cancelled) return fs_items(path, NULL, 0, PLAT_ERR_ACCESS_DENIED, o);
        return fs_items(path, NULL, -1, 0, o);
    default: return fs_items(path, NULL, -1, 0, o);   /* loading */
    }
}

uint64_t remoteview_touch(const wchar_t *path) {
    char url[1024], inner[ADDR_MAX];
    if (!rpath_split(path, url, sizeof url, inner, sizeof inner)) return 0;
    View *v = find_view(url);
    if (!v) return 0;
    Folder *f = find_folder(v, inner, false);
    return v->pub.gen * 31 + (f ? f->gen : 0);
}

void remoteview_refresh(const wchar_t *path) {
    View *v;
    Folder *f;
    if (!resolve(path, &v, &f)) return;
    if (v->pub.state == RV_FAILED || v->pub.offline) { connect(v); return; }
    if (f->state != F_LISTING) {
        f->state = f->items ? F_READY : F_WANTED;
        list(v, f);
    } else f->again = true;
}

void remoteview_changed(const wchar_t *path) {
    char url[1024], inner[ADDR_MAX * 3];
    if (!rpath_is_remote(path) || !rpath_split(path, url, sizeof url, inner, sizeof inner)) return;
    View *v = find_view(url);
    Folder *f = v && v->pub.state == RV_READY && !v->pub.offline ? find_folder(v, inner, false) : NULL;
    if (f && f->state != F_LISTING) {
        f->state = f->items ? F_READY : F_WANTED;
        list(v, f);
    } else if (f) f->again = true;
}

bool remoteview_home(const wchar_t *path, wchar_t *out, int cap) {
    char url[1024], inner[ADDR_MAX];
    if (!rpath_split(path, url, sizeof url, inner, sizeof inner) || strcmp(inner, "/") != 0) return false;
    View *v = find_view(url);
    if (!v || v->pub.state != RV_READY || !v->pub.home[0] || strcmp(v->pub.home, "/") == 0) return false;
    return rpath_join(url, v->pub.home, out, cap);
}

RemoteView *remoteview_asking(void) {
    for (int i = 0; i < view_count; i++) {
        RemoteView *p = &views[i]->pub;
        if ((p->state == RV_ASK_AUTH || p->state == RV_ASK_TRUST) && !p->cancelled && !views[i]->busy) return p;
    }
    return NULL;
}

static View *of_pub(RemoteView *p) {
    for (int i = 0; i < view_count; i++)
        if (&views[i]->pub == p) return views[i];
    return NULL;
}

void remoteview_sign_in(RemoteView *p, const char *user, const char *secret, bool save) {
    View *v = of_pub(p);
    if (!v || v->busy) return;
    if (!user) {   /* cancelled: the folders show "access denied" */
        p->cancelled = true;
        p->gen = next_gen();
        return;
    }
    Job *j = new_job(J_SIGN_IN, v);
    if (!j) return;
    snprintf(j->user, sizeof j->user, "%s", user);
    snprintf(j->secret, sizeof j->secret, "%s", secret ? secret : "");
    j->save = save;
    v->busy = true;
    p->gen = next_gen();
    start_job(j);
}

void remoteview_trust(RemoteView *p, bool trust) {
    View *v = of_pub(p);
    if (!v || v->busy) return;
    if (!trust) {
        p->cancelled = true;
        p->gen = next_gen();
        return;
    }
    Job *j = new_job(J_TRUST, v);
    if (!j) return;
    snprintf(j->fingerprint, sizeof j->fingerprint, "%s", p->fingerprint);
    v->busy = true;
    p->gen = next_gen();
    start_job(j);
}

void remoteview_retry(RemoteView *p) {
    View *v = of_pub(p);
    if (!v) return;
    p->cancelled = false;
    p->wrong = false;
    for (int i = 0; i < v->folder_count; i++)
        if (v->folders[i].state == F_FAILED) v->folders[i].state = F_WANTED;
    connect(v);
}

bool remoteview_target(const wchar_t *path, uint32_t *loc, uint32_t *caps, char *inner, int inner_cap) {
    char url[1024];
    if (!rpath_split(path, url, sizeof url, inner, inner_cap)) return false;
    View *v = find_view(url);
    if (!v || v->pub.state != RV_READY || v->pub.offline || v->pub.epoch != remote_epoch()) return false;
    *loc = v->pub.loc;
    *caps = v->pub.caps;
    return true;
}

/* ---- results ------------------------------------------------------------------------------------------------- */

static void opened(View *v, Job *j) {
    RemoteView *p = &v->pub;
    p->wrong = false;
    switch (j->rc) {
    case REMOTE_OK:
        p->state = RV_READY;
        v->dead = false;
        p->loc = j->opened.loc;
        p->caps = j->opened.caps;
        p->epoch = j->epoch;
        p->offline = (j->opened.caps & REMOTE_CAP_OFFLINE) != 0;
        p->cancelled = false;
        snprintf(p->home, sizeof p->home, "%s", j->opened.home);
        snprintf(p->display, sizeof p->display, "%s", j->opened.display);
        /* every folder is listed again with the new location id */
        for (int i = 0; i < v->folder_count; i++)
            if (v->folders[i].state != F_LISTING) v->folders[i].state = v->folders[i].items ? F_READY : F_WANTED;
        for (int i = 0; i < v->folder_count; i++) list(v, &v->folders[i]);
        break;
    case REMOTE_E_NEEDS_AUTH:
        p->wrong = j->kind == J_SIGN_IN;
        p->state = RV_ASK_AUTH;
        snprintf(p->user, sizeof p->user, "%s", j->opened.user);
        snprintf(p->display, sizeof p->display, "%s", j->opened.display);
        break;
    case REMOTE_E_NEEDS_TRUST:
        p->state = RV_ASK_TRUST;
        snprintf(p->fingerprint, sizeof p->fingerprint, "%s", j->opened.fingerprint);
        p->changed = j->opened.changed;
        break;
    default:
        /* A location that was ready keeps its listings, offline, when the process restarted or the network went. */
        if (p->state == RV_READY && (j->rc == REMOTE_E_GONE || j->rc == REMOTE_E_OFFLINE)) p->offline = true;
        else p->state = RV_FAILED;
        p->err = j->err;
        if (!p->err.code) p->err.code = j->rc;
        if (p->state == RV_READY && p->epoch != j->epoch) {
            /* The old id is of the old process. One attempt for each new process, not one for each frame. */
            p->epoch = j->epoch;
            v->dead = true;
            for (int i = 0; i < v->folder_count; i++)
                if (v->folders[i].state == F_WANTED) list(v, &v->folders[i]);
        }
        break;
    }
    p->gen = next_gen();
}

static void listed(View *v, Job *j) {
    Folder *f = find_folder(v, j->path, false);
    if (!f) { free(j->items); free(j->names); return; }
    if (j->rc == REMOTE_OK) {
        free(f->items);
        free(f->names);
        f->items = j->items;
        f->names = j->names;
        f->count = j->count;
        f->offline = j->offline;
        f->state = F_READY;
        if (j->offline != v->pub.offline) { v->pub.offline = j->offline; v->pub.gen = next_gen(); }
        if (f->again) { f->again = false; list(v, f); }
    } else if (j->rc == REMOTE_E_GONE || j->rc == REMOTE_E_NO_LOCATION) {
        /* the process restarted: connect again, and list this folder after */
        f->state = f->items ? F_READY : F_WANTED;
        v->pub.offline = true;
        connect(v);
    } else if (f->items && j->rc == REMOTE_E_OFFLINE) {
        f->state = F_READY;   /* keep what it showed */
        v->pub.offline = true;
        v->pub.gen = next_gen();
    } else {
        free(f->items);
        free(f->names);
        f->items = NULL;
        f->names = NULL;
        f->count = 0;
        f->state = F_FAILED;
        f->error = remoteview_error(j->rc);
    }
    f->gen = next_gen();
}

void remoteview_update(void) {
    for (;;) {
        Job *done = NULL;
        plat_lock(&jobs_lock);
        for (Job **p = &jobs; *p; p = &(*p)->next)
            if ((*p)->done) { done = *p; *p = done->next; break; }
        plat_unlock(&jobs_lock);
        if (!done) break;
        if (done->thread) { plat_thread_join(done->thread, PLAT_FOREVER); plat_thread_free(done->thread); }
        View *v = done->view;
        if (done->kind == J_LIST) listed(v, done);
        else { v->busy = false; opened(v, done); }
        plat_secure_zero(done->secret, sizeof done->secret);
        free(done);
    }
    /* The process restarted: the location ids are not valid now. Connect again; the listings stay on the screen. */
    uint64_t epoch = remote_epoch();
    for (int i = 0; i < view_count; i++) {
        View *v = views[i];
        if (v->pub.state == RV_READY && v->pub.epoch != epoch && !v->busy) {
            v->pub.offline = true;
            connect(v);
        }
    }
}

void remoteview_init(void (*wake)(void)) {
    wake_fn = wake;
    plat_lock_init(&jobs_lock);
}

void remoteview_quit(void) {
    remote_quit();   /* waiting workers fail at once */
    for (;;) {
        plat_lock(&jobs_lock);
        Job *j = jobs;
        if (j) jobs = j->next;
        plat_unlock(&jobs_lock);
        if (!j) break;
        if (j->thread) { plat_thread_join(j->thread, PLAT_FOREVER); plat_thread_free(j->thread); }
        free(j->items);
        free(j->names);
        plat_secure_zero(j->secret, sizeof j->secret);
        free(j);
    }
    for (int i = 0; i < view_count; i++) {
        for (int k = 0; k < views[i]->folder_count; k++) {
            free(views[i]->folders[k].items);
            free(views[i]->folders[k].names);
        }
        free(views[i]);
    }
    view_count = 0;
}

/* ---- search -------------------------------------------------------------------------------------------------- */

#define SEARCH_MAX_FOLDERS 20000   /* a walk of a large server ends here: each folder is one request */

typedef struct SearchCtx {
    uint32_t loc;
    uint64_t epoch;
    char root[ADDR_MAX * 3];       /* the folder in the location, "/" or "/a/b" */
} SearchCtx;

/* One folder to walk: its path in the location (UTF-8) and below the search root (UTF-16, "a\\b"). */
typedef struct SearchDir {
    char *inner;
    wchar_t *rel;
} SearchDir;

static uint32_t search_walk(FsListing *l, void *arg) {
    SearchCtx *c = arg;
    SearchDir *q = malloc(sizeof *q * 64);
    int head = 0, tail = 0, cap = 64, walked = 0;
    uint32_t err = 0;
    if (!q) return PLAT_ERR_NOT_ENOUGH_MEMORY;
    q[tail++] = (SearchDir){ _strdup(c->root), _wcsdup(L"") };
    while (head < tail && !fs_walk_stopped(l)) {
        SearchDir d = q[head++];
        RemoteListing rl = { 0 };
        int rc = d.inner && d.rel && remote_epoch() == c->epoch ? remote_list(c->loc, d.inner, &rl, NULL) : REMOTE_E_GONE;
        if (rc != REMOTE_OK) {
            if (walked == 0) err = remoteview_error(rc);   /* the root itself */
            else fs_walk_skipped(l);
        } else {
            bool go = fs_walk_folder(l, d.rel);
            for (int i = 0; go && i < rl.count; i++) {
                const RemoteEntry *e = &rl.items[i];
                wchar_t name[1024];
                if (w_from_u8(name, countof(name), e->name, -1) <= 0) continue;
                uint32_t attrs = (e->kind == REMOTE_DIR ? FS_ATTR_DIR : 0) |
                                 (e->flags & REMOTE_F_HIDDEN ? FS_ATTR_HIDDEN : 0) |
                                 (e->flags & REMOTE_F_READONLY ? FS_ATTR_READONLY : 0);
                uint64_t mtime = e->mtime_ms > 0 ? (uint64_t)e->mtime_ms * 10000u + 116444736000000000ull : 0;
                go = fs_walk_item(l, name, attrs, e->kind == REMOTE_DIR ? 0 : e->size, mtime);
                if (!go || e->kind != REMOTE_DIR || walked + (tail - head) >= SEARCH_MAX_FOLDERS) continue;
                if (e->flags & REMOTE_F_HIDDEN) continue;   /* as on this PC: no walk into hidden folders */
                if (tail == cap) {
                    if (head > 0) {   /* move the queue to the front before it grows */
                        memmove(q, q + head, sizeof *q * (size_t)(tail - head));
                        tail -= head;
                        head = 0;
                    }
                    if (tail == cap) {
                        SearchDir *bigger = realloc(q, sizeof *q * (size_t)cap * 2);
                        if (!bigger) continue;
                        q = bigger;
                        cap *= 2;
                    }
                }
                size_t il = strlen(d.inner) + strlen(e->name) + 2, wl = wcslen(d.rel) + wcslen(name) + 2;
                SearchDir n = { malloc(il), malloc(sizeof(wchar_t) * wl) };
                if (!n.inner || !n.rel) { free(n.inner); free(n.rel); continue; }
                snprintf(n.inner, il, "%s%s%s", d.inner, strcmp(d.inner, "/") ? "/" : "", e->name);
                _snwprintf(n.rel, wl, L"%ls%ls%ls", d.rel, d.rel[0] ? PLAT_SEPW : L"", name);
                n.rel[wl - 1] = 0;
                q[tail++] = n;
            }
            remote_listing_free(&rl);
        }
        walked++;
        free(d.inner);
        free(d.rel);
    }
    while (head < tail) { free(q[head].inner); free(q[head].rel); head++; }
    free(q);
    return err;
}

FsListing *remoteview_search(const wchar_t *path, struct Query *q, const FsOptions *o) {
    SearchCtx *c = calloc(1, sizeof *c);
    uint32_t caps;
    if (!c || !remoteview_target(path, &c->loc, &caps, c->root, sizeof c->root)) {
        free(c);
        query_free(q);
        return NULL;
    }
    c->epoch = remote_epoch();
    return fs_search_walk(path, q, o, search_walk, c, free);
}
