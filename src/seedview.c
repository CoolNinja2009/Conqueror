/* seedview.c: the worker between the window and the catalogue of the seeds. See seedview.h. */
#include "seedview.h"
#include "seedsrc.h"

#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#include "plat/plat_paths.h"
#include "plat/plat_proc.h"
#include "plat/plat_time.h"
#include "seedpack.h"
#include "seedserve.h"
#include "util.h"

#define EVENTS 300
#define SILENT_MS 8000                     /* a job without progress for so long: start the helper again */

typedef enum ReqKind { REQ_JOBS, REQ_CANCEL, REQ_OPTIONS, REQ_EXPORT } ReqKind;
typedef struct Req {
    struct Req *next;
    ReqKind kind;
    SeedJob *job;
    int n;
    int64_t group;
    SeedOptions opt;
    wchar_t *file, *dir;
    int64_t *seed;
} Req;

static struct {
    PlatThread *thread;
    PlatLock lock;
    PlatCond cond, news;
    Req *first, **last;
    bool ready, quit, shown;
    int waiting;                           /* a caller of seedview_wait */
    SeedView *now, *latest;                /* now belongs to the window */
    SeedExport exported;
    bool has_exported;
    int64_t group;
    wchar_t *state, *exe;
    void (*wake)(void);
} V;

/* ---- one state ------------------------------------------------------------------------------------------------------------------------- */

static wchar_t fold(wchar_t c) {
#ifdef _WIN32
    return (wchar_t)towlower(c);           /* the names of NTFS */
#else
    return c;
#endif
}
static uint32_t hash_path(const wchar_t *p, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) h = (h ^ (uint32_t)fold(p[i])) * 16777619u;
    return h ^ h >> 15;
}
static bool same_part(const wchar_t *a, const wchar_t *b, size_t n) {       /* b has exactly n characters */
    for (size_t i = 0; i < n; i++) if (fold(a[i]) != fold(b[i])) return false;
    return b[n] == 0;
}

static void view_free(SeedView *v) {
    if (!v) return;
    seeds_free(v->seed, v->n);
    seedjobs_free(v->job, v->njob);
    seedevents_free(v->event, v->nevent);
    for (int i = 0; i < v->nroot; i++) free(v->root[i]);
    free(v->root);
    free(v->slot);
    free(v);
}

static bool on_disk(const Seed *s) { return s->state == SEED_ON || s->state == SEED_SHRINKING; }

static SeedView *view_read(SeedsDb *d) {
    SeedView *v = calloc(1, sizeof *v);
    if (!v) return NULL;
    if (!seedsdb_all(d, &v->seed, &v->n) || !seedsdb_jobs(d, &v->job, &v->njob) || !seedsdb_events(d, EVENTS, &v->event, &v->nevent) ||
        !seedsdb_roots(d, &v->root, &v->nroot)) { view_free(v); return NULL; }
    v->opt = seedsdb_options(d);
    int cap = 16;
    while (cap < v->n * 2) cap *= 2;
    v->slot = calloc((size_t)cap, sizeof *v->slot);
    if (!v->slot) { view_free(v); return NULL; }
    v->mask = cap - 1;
    for (int pass = 0; pass < 2; pass++) {                 /* the seeds first: an old record can have the same path */
        for (int i = 0; i < v->n; i++) {
            const Seed *s = &v->seed[i];
            if (on_disk(s) == (pass != 0)) continue;
            if (on_disk(s)) { const SeedHealth h = seed_health(s); v->count[h]++; v->bytes[h] += s->id.size; }
            uint32_t at = hash_path(s->path, wcslen(s->path));
            while (v->slot[at & (uint32_t)v->mask]) at++;
            v->slot[at & (uint32_t)v->mask] = i + 1;
        }
    }
    return v;
}

const Seed *seedview_at(const SeedView *v, const wchar_t *path, bool any) {
    if (!v || !v->n || !path) return NULL;
    const size_t n = wcslen(path);
    for (uint32_t at = hash_path(path, n);; at++) {
        const int i = v->slot[at & (uint32_t)v->mask];
        if (!i) return NULL;
        const Seed *s = &v->seed[i - 1];
        if (same_part(path, s->path, n) && (on_disk(s) || (any && s->state == SEED_BACK))) return s;
    }
}

bool seedview_covers(const SeedView *v, const wchar_t *dir) {
    for (int i = 0; v && dir && i < v->nroot; i++) if (seeds_below(dir, v->root[i])) return true;
    return false;
}

bool seedview_group(const SeedView *v, int64_t group, SeedGroup *out) {
    memset(out, 0, sizeof *out);
    for (int i = 0; v && i < v->njob; i++) {
        const SeedJob *j = &v->job[i];
        if (j->group != group) continue;
        out->kind = j->kind;
        out->jobs++;
        out->done += j->done;
        out->total += j->total;
        out->gained += j->gained;
        if (j->state >= JOB_DONE) out->ended++;
        if (j->state == JOB_CANCELLED) out->cancelled++;
        if (j->state == JOB_FAILED) { out->failed++; if (!out->bad) out->bad = j; }
        if (j->kind == JOB_PLANT && j->state == JOB_DONE && j->fault != FAULT_NONE && !out->bad) out->bad = j;   /* some files were left out */
        if (j->state == JOB_WORKS && !out->works) out->works = j;
    }
    return out->jobs > 0;
}

/* ---- what needs an item ------------------------------------------------------------------------------------------------------------------ */

typedef struct Set { const wchar_t *const *path; int *slot; uint32_t mask; } Set;
static int set_has(const Set *s, const wchar_t *path, size_t n) {           /* the index + 1 */
    for (uint32_t at = hash_path(path, n); s->slot[at & s->mask]; at++) if (same_part(path, s->path[s->slot[at & s->mask] - 1], n)) return s->slot[at & s->mask];
    return 0;
}
/* path is one of the items, or it is below one: the index of the item + 1 */
static int set_covers(const Set *s, const wchar_t *path) {
    size_t n = wcslen(path);
    int i = set_has(s, path, n);
    while (!i && n > 0) {
        if (path[--n] != PLAT_SEPC) continue;
        i = set_has(s, path, n);
        if (!i) i = set_has(s, path, n + 1);               /* a drive has its separator */
    }
    return i;
}

bool seedview_touches(const SeedView *v, const wchar_t *path) {
    for (int i = 0; v && i < v->n; i++) {
        if (!on_disk(&v->seed[i])) continue;
        if (seeds_below(v->seed[i].path, path)) return true;
        for (int k = 0; k < v->seed[i].nsrc; k++) if (v->seed[i].src[k].kind != SEED_LINK && seeds_below(v->seed[i].src[k].place, path)) return true;
    }
    return false;
}

bool seedview_uses(const SeedView *v, const wchar_t *const *paths, int n, SeedUse *out, bool *used) {
    memset(out, 0, sizeof *out);
    if (used) memset(used, 0, (size_t)(n > 0 ? n : 0) * sizeof *used);
    if (!v || !(v->count[0] + v->count[1] + v->count[2]) || n < 1) return false;
    uint32_t cap = 16;
    while (cap < (uint32_t)n * 2) cap *= 2;
    Set set = { paths, calloc(cap, sizeof(int)), cap - 1 };
    if (!set.slot) return false;
    for (int i = 0; i < n; i++) {
        if (!paths[i]) continue;
        uint32_t at = hash_path(paths[i], wcslen(paths[i]));
        while (set.slot[at & set.mask]) at++;
        set.slot[at & set.mask] = i + 1;
    }
    /* The catalogue can be older than the last delete, so each other source gets a look now. Many seeds can have the same archive. When
     * a slow disk takes too long, the answer is the careful one: no other source. */
    const wchar_t *seen = NULL;
    bool there = false;
    const uint64_t end = plat_ticks_ms() + 1500;
    for (int i = 0; i < v->n; i++) {
        const Seed *s = &v->seed[i];
        if (!on_disk(s)) continue;
        const wchar_t *place = NULL;
        bool other = false;
        for (int k = 0; k < s->nsrc; k++) {
            const int in = s->src[k].kind != SEED_LINK ? set_covers(&set, s->src[k].place) : 0;
            if (in) { place = s->src[k].place; if (used) used[in - 1] = true; }
        }
        if (!place || set_covers(&set, s->path)) continue;
        for (int k = 0; k < s->nsrc && !other; k++) {
            const SeedSrc *c = &s->src[k];
            if (c->state != SRC_OK || (c->kind != SEED_LINK && set_covers(&set, c->place))) continue;
            if (c->kind == SEED_LINK) other = true;
            else if (seen && !wcscmp(seen, c->place)) other = there;
            else if (plat_ticks_ms() < end) { seen = c->place; other = there = seedsrc_there(c); }
        }
        out->seeds++;
        if (!other) out->bytes += s->id.size;
        if (!out->first || (!other && !out->lost)) { out->first = s; out->place = place; }
        if (!other) out->lost++;
    }
    free(set.slot);
    return out->seeds > 0;
}

/* ---- the worker ----------------------------------------------------------------------------------------------------------------------------- */

static void job_clear(SeedJob *j) {
    free(j->path);
    free(j->to);
    if (j->src) seedsrc_clear(j->src, j->nsrc);
    free(j->src);
}
static void req_free(Req *r) {
    for (int i = 0; i < r->n && r->job; i++) job_clear(&r->job[i]);
    free(r->job);
    free(r->file);
    free(r->dir);
    free(r->seed);
    free(r);
}

static void launch(void) {
    enum { CAP = 16384 };
    if (!V.exe) return;                                    /* a test does the work itself */
    wchar_t *cmd = malloc(CAP * sizeof *cmd);
    int n = 0;
    if (cmd && win_arg_append(cmd, CAP, &n, V.exe) && win_arg_append(cmd, CAP, &n, L"--state") && win_arg_append(cmd, CAP, &n, V.state)) {
        PlatProcSpec s = { .exe = V.exe, .cmdline = cmd, .flags = PLAT_PROC_NO_WINDOW };
        PlatProc *p = plat_proc_start(&s);                 /* it ends at once when a helper works already */
        if (p) plat_proc_free(p);
    }
    free(cmd);
}

static void export_packet(SeedsDb *d, const Req *r) {
    SeedExport x = { 0 };
    Seed *s = calloc((size_t)r->n + 1, sizeof *s);
    int n = 0;
    for (int i = 0; s && i < r->n; i++) {
        Seed *one = seedsdb_get(d, r->seed[i]);
        if (one) { s[n++] = *one; free(one); }             /* the strings belong to s now */
    }
    x.ok = s && seedpack_write(d, r->file, s, n, r->dir, &x.written, &x.skipped);
    x.error = x.ok ? 0 : plat_last_error();
    wcsncpy(x.file, r->file, SEEDS_PATH - 1);
    seeds_free(s, n);
    plat_lock(&V.lock);
    V.exported = x;
    V.has_exported = true;
    plat_unlock(&V.lock);
}

static unsigned worker(void *arg) {
    (void)arg;
    SeedsDb *d = NULL;
    bool dirty = true, restored = false, busy = false;
    int seen = 0;
    uint64_t moved = 0, launched = 0, progress = 0;
    for (;;) {
        plat_lock(&V.lock);
        Req *list = V.first;
        V.first = NULL;
        V.last = &V.first;
        const bool quit = V.quit;
        plat_unlock(&V.lock);
        bool work = false;
        if (!d && (list || seedsdb_exists(V.state))) {
            d = seedsdb_open(V.state, list != NULL, &restored);
            work = d && seedsdb_count(d, true) > 0;        /* the seeds need the helper to be of use */
        }
        while (list) {
            Req *r = list;
            list = r->next;
            if (d) switch (r->kind) {
            case REQ_JOBS:
                for (int i = 0; i < r->n; i++) work |= seedsdb_job_add(d, &r->job[i]);
                break;
            case REQ_CANCEL: seedsdb_job_cancel(d, r->group); work = true; break;
            case REQ_OPTIONS: seedsdb_set_options(d, &r->opt); work = seedsdb_count(d, true) > 0; break;
            case REQ_EXPORT: export_packet(d, r); break;
            }
            dirty = true;
            req_free(r);
        }
        if (work) { seeds_wake(V.state); launch(); launched = moved = plat_ticks_ms(); }
        if (quit) break;
        const int version = d ? seedsdb_version(d) : 0;
        if (d && (dirty || version != seen)) {
            SeedView *v = view_read(d);
            if (v) {
                uint64_t sum = 0;
                busy = false;
                for (int i = 0; i < v->njob; i++) {
                    busy |= v->job[i].state < JOB_DONE;
                    sum += v->job[i].done + (uint64_t)v->job[i].state;
                }
                if (sum != progress) { progress = sum; moved = plat_ticks_ms(); }
                v->restored = restored;
                plat_lock(&V.lock);
                SeedView *old = V.latest;
                V.latest = v;
                plat_cond_wake_all(&V.news);
                plat_unlock(&V.lock);
                view_free(old);
                dirty = false;
                seen = version;
                if (V.wake) V.wake();
            }
        }
        const uint64_t t = plat_ticks_ms();
        if (busy && t - moved > SILENT_MS && t - launched > SILENT_MS) { seeds_wake(V.state); launch(); launched = t; }
        plat_lock(&V.lock);
        if (!V.first && !V.quit) plat_cond_wait(&V.cond, &V.lock, V.waiting ? 15 : !d ? PLAT_FOREVER : busy ? 300 : V.shown ? 700 : 2500);
        plat_unlock(&V.lock);
    }
    if (d) seedsdb_close(d);
    return 0;
}

/* ---- for the window ------------------------------------------------------------------------------------------------------------------------- */

void seedview_start(const wchar_t *state_dir, const wchar_t *exe, void (*wake)(void)) {
    if (V.thread) return;
    if (!V.ready) { plat_lock_init(&V.lock); V.ready = true; }
    V.state = w_dup(state_dir);
    V.exe = exe ? w_dup(exe) : NULL;
    V.wake = wake;
    V.quit = false;
    V.last = &V.first;
    if (V.state) V.thread = plat_thread_start(worker, NULL);
}

void seedview_quit(void) {
    if (!V.thread) return;
    plat_lock(&V.lock);
    V.quit = true;
    plat_cond_wake_all(&V.cond);
    plat_unlock(&V.lock);
    plat_thread_join(V.thread, PLAT_FOREVER);              /* it writes what waits, then it ends */
    plat_thread_free(V.thread);
    view_free(V.now);
    view_free(V.latest);
    free(V.state);
    free(V.exe);
    V.thread = NULL;
    V.now = V.latest = NULL;
    V.state = V.exe = NULL;
    V.has_exported = V.shown = false;
}

const SeedView *seedview_now(void) {
    if (!V.thread) return NULL;
    plat_lock(&V.lock);
    SeedView *old = V.latest ? V.now : NULL;
    if (V.latest) { V.now = V.latest; V.latest = NULL; }
    plat_unlock(&V.lock);
    view_free(old);
    return V.now;
}

void seedview_shown(bool on) {
    if (!V.thread || V.shown == on) return;
    plat_lock(&V.lock);
    V.shown = on;
    plat_cond_wake_all(&V.cond);
    plat_unlock(&V.lock);
}

static bool send(Req *r) {
    if (!V.thread) { req_free(r); return false; }
    plat_lock(&V.lock);
    *V.last = r;
    V.last = &r->next;
    plat_cond_wake_all(&V.cond);
    plat_unlock(&V.lock);
    return true;
}

int64_t seedview_add(const SeedJob *jobs, int n) {
    Req *r = calloc(1, sizeof *r);
    if (!r || n < 1 || !(r->job = calloc((size_t)n, sizeof *r->job))) { free(r); return 0; }
    const int64_t t = (int64_t)plat_time_now();            /* a number that no older group has */
    V.group = t > V.group ? t : V.group + 1;
    r->kind = REQ_JOBS;
    bool ok = true;
    for (int i = 0; ok && i < n; i++) {
        SeedJob *j = &r->job[r->n++];
        *j = jobs[i];
        j->path = jobs[i].path ? w_dup(jobs[i].path) : NULL;
        j->to = jobs[i].to ? w_dup(jobs[i].to) : NULL;
        j->src = jobs[i].nsrc ? calloc((size_t)jobs[i].nsrc, sizeof *j->src) : NULL;
        j->nsrc = 0;
        j->group = V.group;
        ok = (!jobs[i].path || j->path) && (!jobs[i].to || j->to) && (!jobs[i].nsrc || j->src);
        for (int k = 0; ok && k < jobs[i].nsrc; k++) { ok = seedsrc_copy(&j->src[k], &jobs[i].src[k]); j->nsrc += ok; }
    }
    if (!ok) { req_free(r); return 0; }
    return send(r) ? V.group : 0;
}

void seedview_cancel(int64_t group) {
    Req *r = calloc(1, sizeof *r);
    if (!r) return;
    r->kind = REQ_CANCEL;
    r->group = group;
    send(r);
}

void seedview_options(SeedOptions o) {
    Req *r = calloc(1, sizeof *r);
    if (!r) return;
    r->kind = REQ_OPTIONS;
    r->opt = o;
    send(r);
}

bool seedview_wait(int64_t group, uint32_t ms) {
    if (!group || !V.thread) return false;
    const uint64_t end = plat_ticks_ms() + ms;
    bool ok = false;
    plat_lock(&V.lock);
    V.waiting++;
    plat_cond_wake_all(&V.cond);
    for (;;) {
        SeedGroup g;
        if (seedview_group(V.latest, group, &g) && g.ended == g.jobs) { ok = true; break; }
        const uint64_t t = plat_ticks_ms();
        if (t >= end) break;
        plat_cond_wait(&V.news, &V.lock, (uint32_t)(end - t));
    }
    V.waiting--;
    plat_unlock(&V.lock);
    return ok;
}

void seedview_export(const wchar_t *file, const wchar_t *dir, const int64_t *seeds, int n) {
    Req *r = calloc(1, sizeof *r);
    if (!r) return;
    r->kind = REQ_EXPORT;
    r->file = w_dup(file);
    r->dir = dir ? w_dup(dir) : NULL;
    r->seed = malloc((size_t)(n ? n : 1) * sizeof *r->seed);
    r->n = n;
    if (!r->file || !r->seed || (dir && !r->dir)) { req_free(r); return; }
    memcpy(r->seed, seeds, (size_t)n * sizeof *seeds);
    send(r);
}

bool seedview_exported(SeedExport *out) {
    if (!V.thread) return false;
    plat_lock(&V.lock);
    const bool has = V.has_exported;
    if (has) *out = V.exported;
    V.has_exported = false;
    plat_unlock(&V.lock);
    return has;
}
