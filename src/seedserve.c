/* seedserve.c: the work of the helper ConquerorSeeds. See seedserve.h.
 *
 * Threads: the caller (timers, guards, the end), two threads for jobs (large ones that read files completely, and all others), one
 * thread that does what the system part reports, and the threads of the system part that call give().
 *
 * The bytes of a file go in shrink() only, in this order: hash under a lock, complete read of each source, the record in the
 * catalogue, a last look at the sources, then plat_seeds_shrink. */
#include "seedserve.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "instant.h"
#include "plat/plat_instant.h"
#include "plat/plat_time.h"
#include "plat/plat_watch.h"
#include "seedpack.h"
#include "seedsrc.h"
#include "util.h"

#define GIVES 64
#define PIECE (1u << 20)
#define DAY (86400ull * PLAT_FILETIME_PER_SECOND)
#define LET_GO_MS 600000                   /* a source that the user changes stays free for this time */
#define SECOND_MS 1000

typedef struct Give { int64_t seed; const PlatSeedAsk *ask; PlatAtomic stop; PlatAtomic64 done; } Give;
typedef enum Did { DID_FINISH, DID_MOVE, DID_REMOVE } Did;
typedef struct Report { struct Report *next; Did did; PlatSeedId id; wchar_t *path; uint64_t at; int tries; } Report;
typedef struct Guard { wchar_t *path; PlatFile *f; bool used; } Guard;
typedef struct Free { wchar_t *path; uint64_t until; } Free;

typedef struct Serve {
    const wchar_t *state_dir;
    const SeedServeOptions *o;
    SeedsDb *db;
    PlatSeeds *sys;
    wchar_t stage[SEEDS_PATH];
    PlatAtomic end;                        /* all threads end */
    PlatAtomic dirty;                      /* the catalogue changed: a new backup copy and new guards */
    PlatAtomic busy;                       /* jobs that run now */
    PlatEvent *work[2], *did;
    PlatLock lock;                         /* give, reports, guards, freed, logged */
    PlatLock commit;                       /* between the last look at the sources and the removal of the bytes */
    Give give[GIVES];
    Report *first, **last;
    Guard *guard;
    int nguard;
    Free *freed;
    int nfreed;
    PlatLock guarding;                     /* the guards. Two lanes and the main thread change them */
    struct { int64_t seed; char program[96]; uint64_t at; } logged[16];
    int nlogged;
} Serve;

static bool ending(Serve *s) { return plat_atomic_get(&s->end) != 0; }
static void changed(Serve *s) { plat_atomic_set(&s->dirty, 1); }
static bool same_id(const PlatSeedId *a, const PlatSeedId *b) { return a->seed == b->seed && !memcmp(a->sha, b->sha, 32); }

bool seeds_below(const wchar_t *path, const wchar_t *dir) {
    size_t n = wcslen(dir);
    while (n && (dir[n - 1] == PLAT_SEP || dir[n - 1] == L'/')) n--;
    if (wcslen(path) < n) return false;
    wchar_t *head = malloc((n + 1) * sizeof *head), *d = malloc((n + 1) * sizeof *d);
    bool in = head && d;
    if (in) {
        wmemcpy(head, path, n);
        wmemcpy(d, dir, n);
        head[n] = d[n] = 0;
        in = seeds_same_path(head, d) && (!path[n] || path[n] == PLAT_SEP);
    }
    free(head);
    free(d);
    return in;
}

/* ---- paths --------------------------------------------------------------------------------------------------------------------------- */

static bool info_at(const wchar_t *path, bool no_follow, PlatFileInfo *out) {
    wchar_t p[SEEDS_PATH];
    path_for_api(p, countof(p), path);
    return plat_path_info(p, no_follow, out);
}

/* The seed is at path now: the folder must be served, and the catalogue must know the path. */
static bool root_ready(Serve *s, const wchar_t *path, PlatErr *e) {
    wchar_t dir[SEEDS_PATH], root[SEEDS_PATH];
    *e = PLAT_ERR_INVALID_PARAMETER;
    if (!path_parent(path, dir, countof(dir)) || !plat_seeds_root_for(s->sys, dir, root, countof(root))) return false;
    if (!root[0]) return true;
    if (!seedsdb_root(s->db, root, true)) { *e = PLAT_ERR_WRITE_FAULT; return false; }
    *e = plat_seeds_attach(s->sys, root);
    return *e == PLAT_ERR_SUCCESS || *e == PLAT_ERR_ALREADY_EXISTS;
}
static void place_set(Serve *s, const Seed *r, const wchar_t *path) {
    PlatFileInfo i;
    PlatErr e;
    seedsdb_set_file(s->db, (int64_t)r->id.seed, path, info_at(path, true, &i) ? &i : NULL);
    root_ready(s, path, &e);
    changed(s);
}

static void found(Serve *s, const Seed *r) { if (seed_lost(r)) { seedsdb_set_lost(s->db, (int64_t)r->id.seed, 0); changed(s); } }

/* Finds the seed: at its path, or by the identity of its file. free() the result. */
static wchar_t *locate(Serve *s, const Seed *r) {
    wchar_t root[1024], now[SEEDS_PATH];
    if (plat_seeds_is(s->sys, r->path, &r->id)) { found(s, r); return w_dup(r->path); }
    if (!plat_drive_root(r->path, root, countof(root)) || !plat_path_from_id(root, r->file.id, now, countof(now))) return NULL;
    const wchar_t *plain = seeds_plain(now);
    if (!plat_seeds_is(s->sys, plain, &r->id)) return NULL;
    place_set(s, r, plain);
    found(s, r);
    return w_dup(plain);
}

/* Linux finds no file by its identity, and no event tells that a program moved a seed. So this reads the folders near the last place:
 * its folder with all below it, then the folder above, and so on. It corrects the place of each seed that it finds. */
#ifndef _WIN32
#define NEAR_MS 4000
#define NEAR_UP 4
static void read_near(Serve *s, const wchar_t *dir, const wchar_t *skip, int depth, uint64_t end) {
    wchar_t *c = malloc(SEEDS_PATH * sizeof *c);
    PlatDir *d = c ? plat_dir_open(dir, 0) : NULL;
    PlatDirEntry e;
    PlatSeedId in;
    while (d && plat_dir_next(d, &e) && !ending(s) && plat_ticks_ms() < end) {
        if (!wcscmp(e.name, L".") || !wcscmp(e.name, L"..") || !path_join(c, SEEDS_PATH, dir, e.name)) continue;
        if (e.attrs & PLAT_ATTR_REPARSE_POINT) {
            Seed *r = plat_seed_read(c, &in) ? seedsdb_get(s->db, (int64_t)in.seed) : NULL;
            /* a copy of the link has the same identity: the first place stays when it is still there */
            if (r && wcscmp(r->path, c) && plat_seeds_is(s->sys, c, &r->id) && !plat_seeds_is(s->sys, r->path, &r->id)) {
                char *was = u8_dup_w(r->path);
                place_set(s, r, c);
                seedsdb_log(s->db, EVENT_MOVED, (int64_t)in.seed, c, was, 0);
                free(was);
            }
            seeds_free(r, r ? 1 : 0);
        } else if ((e.attrs & PLAT_ATTR_DIRECTORY) && depth < 12 && e.name[0] != L'.' && (!skip || wcscmp(c, skip))) read_near(s, c, NULL, depth + 1, end);
    }
    if (d) plat_dir_close(d);
    free(c);
}
#endif
static wchar_t *locate_far(Serve *s, const Seed *r) {
    wchar_t *at = locate(s, r);
#ifndef _WIN32
    wchar_t dir[SEEDS_PATH], up[SEEDS_PATH], skip[SEEDS_PATH] = L"";
    const uint64_t end = plat_ticks_ms() + NEAR_MS;
    if (at || !path_parent(r->path, dir, countof(dir))) return at;
    for (int i = 0; i < NEAR_UP && !at && !ending(s) && plat_ticks_ms() < end; i++) {
        read_near(s, dir, skip, 0, end);
        Seed *now = seedsdb_get(s->db, (int64_t)r->id.seed);
        if (now) at = locate(s, now);
        seeds_free(now, now ? 1 : 0);
        wcscpy(skip, dir);
        if (!path_parent(dir, up, countof(up)) || !wcscmp(up, dir)) break;
        wcscpy(dir, up);
    }
#endif
    return at;
}
/* For a look at all seeds. When many are away, the searches must not take the helper from its other work. used: starts with 0. */
static wchar_t *locate_some(Serve *s, const Seed *r, uint64_t *used) {
    const uint64_t t = plat_ticks_ms();
    wchar_t *at = *used < 20000 ? locate_far(s, r) : locate(s, r);
    if (!at) *used += plat_ticks_ms() - t;
    return at;
}

/* ---- sources --------------------------------------------------------------------------------------------------------------------------- */

static void src_state(Serve *s, const Seed *r, SeedSrc *src, SeedSrcState was) {
    seedsdb_set_src(s->db, src);
    if (was == SRC_OK && (src->state == SRC_GONE || src->state == SRC_BAD || src->state == SRC_CHANGED)) {
        char *place = u8_dup_w(src->place);
        seedsdb_log(s->db, EVENT_SOURCE_LOST, (int64_t)r->id.seed, r->path, place, 0);
        free(place);
    }
    changed(s);
}
static void look(Serve *s, const Seed *r, SeedSrc *src) {
    const SeedSrcState was = src->state;
    if (seedsrc_look(src)) src_state(s, r, src, was);
}

static bool is_freed(Serve *s, const wchar_t *path) {
    const uint64_t now = plat_ticks_ms();
    bool yes = false;
    plat_lock(&s->lock);
    for (int i = 0; i < s->nfreed; i++) if (now < s->freed[i].until && seeds_below(path, s->freed[i].path)) yes = true;
    plat_unlock(&s->lock);
    return yes;
}

/* No other program can change or delete a source that is open here (Windows only: other systems have no such lock). */
static void guards(Serve *s, bool on) {
#ifdef _WIN32
    Seed *all = NULL;
    int n = 0;
    plat_lock(&s->guarding);
    if (on && !seedsdb_all(s->db, &all, &n)) { plat_unlock(&s->guarding); return; }
    for (int i = 0; i < s->nguard; i++) s->guard[i].used = false;
    for (int i = 0; i < n; i++) {
        if (all[i].state != SEED_ON) continue;
        for (int k = 0; k < all[i].nsrc; k++) {
            const SeedSrc *c = &all[i].src[k];
            if (c->kind == SEED_LINK || c->state != SRC_OK || is_freed(s, c->place)) continue;
            int at = 0;
            while (at < s->nguard && !seeds_same_path(s->guard[at].path, c->place)) at++;
            if (at < s->nguard) { s->guard[at].used = true; continue; }
            wchar_t root[1024], p[SEEDS_PATH];
            if (!plat_drive_root(c->place, root, countof(root)) || plat_drive_type(root) != PLAT_DRIVE_FIXED) continue;    /* a stick must stay free for Eject */
            path_for_api(p, countof(p), c->place);
            PlatFile *f = plat_file_open(p, PLAT_OPEN_READ | PLAT_SHARE_READ);
            Guard *g = f ? realloc(s->guard, (size_t)(s->nguard + 1) * sizeof *g) : NULL;
            wchar_t *path = g ? w_dup(c->place) : NULL;
            if (g) s->guard = g;
            if (path) s->guard[s->nguard++] = (Guard){ path, f, true };
            else if (f) plat_file_close(f);
        }
    }
    for (int i = 0; i < s->nguard;) {
        if (s->guard[i].used) { i++; continue; }
        plat_file_close(s->guard[i].f);
        free(s->guard[i].path);
        s->guard[i] = s->guard[--s->nguard];
    }
    plat_unlock(&s->guarding);
    seeds_free(all, n);
#else
    (void)s;
    (void)on;
#endif
}

/* The bytes of the source are on its disk. A guard holds a file that another seed uses already, so it is. */
static bool settled(Serve *s, const SeedSrc *c) {
    if (c->kind == SEED_LINK) return true;
    bool held = false;
    plat_lock(&s->guarding);
    for (int i = 0; i < s->nguard && !held; i++) held = seeds_same_path(s->guard[i].path, c->place);
    plat_unlock(&s->guarding);
    return held || plat_seed_source_sync(c->place);
}

/* ---- the bytes for a program ------------------------------------------------------------------------------------------------------------- */

static int64_t give_next(void *to) {
    Give *g = to;
    return plat_atomic_get(&g->stop) ? -1 : g->ask->next(g->ask->to);
}
static bool give_put(void *to, uint32_t block, const void *bytes, uint32_t n) {
    Give *g = to;
    if (plat_atomic_get(&g->stop) || !g->ask->put(g->ask->to, block, bytes, n)) return false;
    plat_atomic_add64(&g->done, n);
    return true;
}

static bool room_for(Serve *s, const wchar_t *path, uint64_t bytes, uint64_t keep) {
    wchar_t dir[SEEDS_PATH];
    uint64_t avail = 0, total = 0;
    if (!path_parent(path, dir, countof(dir)) || !plat_disk_space(dir, &avail, &total, NULL)) return true;
    if (!s->o->keep_free && total) keep = SEEDS_MIN(keep, total / 50);       /* a small drive has less than SEEDS_FREE in all */
    return avail >= bytes + keep;
}
static uint64_t keep_free(const Serve *s) { return s->o->keep_free ? s->o->keep_free : SEEDS_FREE; }

/* A program can ask for each block alone (Linux): one line in the log is enough. */
static void log_open(Serve *s, const Seed *r, const wchar_t *program) {
    char name[96];
    if (!program[0] || u8_from_w(name, sizeof name, program, -1) <= 0) return;
    const uint64_t now = plat_ticks_ms();
    bool old = false;
    plat_lock(&s->lock);
    int at = -1;
    for (int i = 0; i < countof(s->logged); i++) if (s->logged[i].seed == (int64_t)r->id.seed && !strcmp(s->logged[i].program, name)) at = i;
    if (at >= 0) old = now - s->logged[at].at < 60000;
    else at = s->nlogged++ % countof(s->logged);
    s->logged[at].seed = (int64_t)r->id.seed;
    s->logged[at].at = now;
    strcpy(s->logged[at].program, name);
    plat_unlock(&s->lock);
    if (old) return;
    seedsdb_asked(s->db, (int64_t)r->id.seed, name);
    seedsdb_log(s->db, EVENT_OPENED, (int64_t)r->id.seed, r->path, name, 0);
}

static PlatErr on_give(void *user, const PlatSeedId *id, const PlatSeedAsk *ask) {
    Serve *s = user;
    uint32_t count = 0;
    Seed *r = seedsdb_get(s->db, (int64_t)id->seed);
    uint8_t *blocks = r ? seedsdb_blocks(s->db, (int64_t)id->seed, &count) : NULL;
    PlatErr e = PLAT_ERR_NOT_FOUND;
    if (!blocks || !same_id(id, &r->id) || id->size != r->id.size || count != (id->size + PLAT_SEED_BLOCK - 1) / PLAT_SEED_BLOCK) goto done;
    log_open(s, r, ask->program);
    if (r->state == SEED_GONE || seed_lost(r)) { seedsdb_set_state(s->db, (int64_t)id->seed, SEED_ON); changed(s); }      /* it was only away */
    /* a program gets the last bytes of the disk only when the user frees space */
    if (!room_for(s, r->path, r->id.size, keep_free(s) / 4)) {
        seedsdb_log(s->db, EVENT_FAILED, (int64_t)id->seed, r->path, "space", r->id.size);
        e = PLAT_ERR_DISK_FULL;
        goto done;
    }
    Give *g = NULL;
    for (int k = 0; k < 600 && !g && !ending(s); k++) {
        plat_lock(&s->lock);
        for (int i = 0; i < GIVES && !g; i++) if (!s->give[i].seed) g = &s->give[i];
        if (g) { memset(g, 0, sizeof *g); g->seed = (int64_t)id->seed; g->ask = ask; }
        plat_unlock(&s->lock);
        if (!g) plat_sleep(50);
    }
    e = PLAT_ERR_BUSY;
    if (!g) goto done;
    PlatSeedAsk mine = { .to = g, .next = give_next, .put = give_put };
    e = PLAT_ERR_GEN_FAILURE;
    /* each block has a hash, so a source that is changed or was bad can be used for its correct blocks */
    static const SeedSrcState order[] = { SRC_OK, SRC_AWAY, SRC_CHANGED, SRC_GONE, SRC_BAD };
    bool all = false;
    for (int i = 0; i < r->nsrc; i++) look(s, r, &r->src[i]);
    for (int o = 0; o < countof(order) && !all; o++) {
        for (int i = 0; i < r->nsrc && !all && !plat_atomic_get(&g->stop); i++) {
            SeedSrc *c = &r->src[i];
            if (c->state != order[o] || c->kind == 0) continue;
            const SeedSrcState was = c->state;
            SeedRead rd = { .stage = s->stage, .cancel = &g->stop };
            all = seedsrc_give(c, id->size, blocks, count, &mine, &rd);
            if (!all && rd.error != PLAT_ERR_CANCELLED && rd.state != SRC_OK && rd.state != was) { c->state = rd.state; src_state(s, r, c, was); }
            else if (all && was == SRC_AWAY) { c->state = SRC_OK; src_state(s, r, c, was); }
            c->kind = 0;                                  /* tried */
        }
    }
    if (all) e = plat_atomic_get(&g->stop) ? PLAT_ERR_CANCELLED : PLAT_ERR_SUCCESS;
    else seedsdb_log(s->db, EVENT_FAILED, (int64_t)id->seed, r->path, "sources", 0);
    plat_lock(&s->lock);
    g->seed = 0;
    plat_unlock(&s->lock);
done:
    free(blocks);
    seeds_free(r, r ? 1 : 0);
    return e;
}

/* The bytes that came for a seed. stop: also end the work. */
static uint64_t given(Serve *s, int64_t seed, bool stop) {
    uint64_t n = 0;
    plat_lock(&s->lock);
    for (int i = 0; i < GIVES; i++) {
        if (s->give[i].seed != seed) continue;
        n = SEEDS_MAX(n, (uint64_t)plat_atomic_get64(&s->give[i].done));
        if (stop) plat_atomic_set(&s->give[i].stop, 1);
    }
    plat_unlock(&s->lock);
    return n;
}

/* ---- what the system part reports ----------------------------------------------------------------------------------------------------------- */

static void report(Serve *s, Did did, const PlatSeedId *id, const wchar_t *path, uint64_t wait, int tries) {
    Report *r = calloc(1, sizeof *r);
    if (!r) return;
    r->did = did;
    r->id = *id;
    r->path = path && path[0] ? w_dup(path) : NULL;
    r->at = plat_ticks_ms() + wait;
    r->tries = tries;
    plat_lock(&s->lock);
    *s->last = r;
    s->last = &r->next;
    plat_unlock(&s->lock);
    plat_event_set(s->did);
}
static void on_finish(void *user, const PlatSeedId *id, const PlatChar *path) { report(user, DID_FINISH, id, path, 0, 0); }
static void on_moved(void *user, const PlatSeedId *id, const PlatChar *to) { report(user, DID_MOVE, id, to, 0, 0); }
static void on_removed(void *user, const PlatSeedId *id) { report(user, DID_REMOVE, id, NULL, 0, 0); }

static bool on_in_use(void *user, const PlatChar *dir) {
    Serve *s = user;
    uint64_t ids[256];
    bool used = false;
    const int n = instant_jobs(s->state_dir, ids, countof(ids));
    for (int i = 0; i < n && !used; i++) {
        InstantStatus st;
        InstantItems it = { 0 };
        if (instant_status(s->state_dir, ids[i], &st) && instant_ended(st.state)) continue;
        if (!instant_items(s->state_dir, ids[i], &it)) continue;
        used = seeds_below(it.dest, dir) || seeds_below(dir, it.dest);
        instant_items_free(&it);
    }
    return used;
}
static bool on_where(void *user, const PlatSeedId *id, PlatChar *out, int cap) {
    Serve *s = user;
    Seed *r = seedsdb_get(s->db, (int64_t)id->seed);
    /* a second link to a file that came back: a change through it has no place to go */
    const bool ok = r && same_id(id, &r->id) && (r->state == SEED_ON || r->state == SEED_SHRINKING) && (int)wcslen(r->path) < cap;
    if (ok) wcscpy(out, r->path);
    seeds_free(r, r ? 1 : 0);
    return ok;
}

static void came_back(Serve *s, const Seed *r) {
    if (!seedsdb_came_back(s->db, (int64_t)r->id.seed)) return;
    seedsdb_log(s->db, EVENT_CAME_BACK, (int64_t)r->id.seed, r->path, r->program, r->id.size);
    changed(s);
}

/* An ordinary file is at the place of the seed. Is it the file that the seed was, or a different one? */
static bool is_back(const Seed *r) {
    PlatFileInfo i;
    return info_at(r->path, true, &i) && !(i.attrs & (PLAT_ATTR_DIRECTORY | PLAT_ATTR_REPARSE_POINT)) &&
           ((i.size == r->id.size && i.written == r->id.written) || plat_same_file(&i, &r->file));
}

static void do_report(Serve *s, Report *p) {
    Seed *r = seedsdb_get(s->db, (int64_t)p->id.seed);
    if (!r || !same_id(&r->id, &p->id)) { seeds_free(r, r ? 1 : 0); return; }
    if (p->did == DID_REMOVE) {
        /* the same event comes for the old file when a program replaces it */
        wchar_t *still = locate(s, r);
        if (!still && (r->state == SEED_ON || r->state == SEED_SHRINKING)) {
            seedsdb_set_state(s->db, (int64_t)r->id.seed, SEED_GONE);
            seedsdb_log(s->db, EVENT_DELETED, (int64_t)r->id.seed, r->path, NULL, 0);
            changed(s);
        }
        free(still);
    } else if (p->did == DID_MOVE && p->path) {
        PlatSeedId is;
        if (plat_seed_read(p->path, &is) && same_id(&is, &r->id) && wcscmp(p->path, r->path)) {
            char *was = u8_dup_w(r->path);
            place_set(s, r, p->path);
            seedsdb_log(s->db, EVENT_MOVED, (int64_t)r->id.seed, p->path, was, 0);
            free(was);
        }
    } else if (p->did == DID_FINISH && (r->state == SEED_ON || r->state == SEED_SHRINKING)) {
        PlatErr e = PLAT_ERR_NOT_FOUND;
#ifdef _WIN32
        if (p->path) e = plat_seeds_finish(s->sys, p->path, &p->id);
#else
        PlatSeedId is;                                      /* with a path, the system part put the file there already */
        if (p->path) e = plat_seed_read(p->path, &is) ? plat_seeds_finish(s->sys, p->path, &p->id) : PLAT_ERR_SUCCESS;
#endif
        if (e == PLAT_ERR_NOT_FOUND) {
            wchar_t *at = locate_far(s, r);
            if (at) e = plat_seeds_finish(s->sys, at, &p->id);
            else if (is_back(r)) e = PLAT_ERR_SUCCESS;
            free(at);
        }
        /* the user moved the seed, and a different file is at the path of this report now */
        wchar_t *away = e == PLAT_ERR_SUCCESS && p->path ? locate(s, r) : NULL;
        if (away) {
            e = plat_seeds_finish(s->sys, away, &p->id);
            free(p->path);
            p->path = away;
        }
        if (e == PLAT_ERR_SUCCESS) {
            if (p->path && wcscmp(p->path, r->path)) seedsdb_set_file(s->db, (int64_t)r->id.seed, p->path, NULL);
            came_back(s, r);
        } else if (e == PLAT_ERR_BUSY && p->tries < 20) report(s, DID_FINISH, &p->id, p->path, 250u << SEEDS_MIN(p->tries, 6), p->tries + 1);
    }
    seeds_free(r, 1);
}

static unsigned report_thread(void *arg) {
    Serve *s = arg;
    for (;;) {
        Report *ready = NULL, **end = &ready;
        const uint64_t now = plat_ticks_ms();
        uint64_t next = now + 60000;
        plat_lock(&s->lock);
        for (Report **at = &s->first; *at;) {
            Report *r = *at;
            if (r->at <= now) { *at = r->next; r->next = NULL; *end = r; end = &r->next; continue; }
            next = SEEDS_MIN(next, r->at);
            at = &r->next;
        }
        s->last = &s->first;
        while (*s->last) s->last = &(*s->last)->next;
        plat_unlock(&s->lock);
        const bool some = ready != NULL;
        while (ready) { Report *r = ready; ready = r->next; do_report(s, r); free(r->path); free(r); }
        if (some) continue;
        if (ending(s)) break;
        plat_wait(s->did, (uint32_t)(next - now));
    }
    return 0;
}

/* ---- jobs -------------------------------------------------------------------------------------------------------------------------------------- */

/* Stops the jobs that make seeds at path and below it (NULL: all), only the ones before the job before (0: all). Gives the number of them
 * that were open, -1 when the catalogue cannot be read or written. After a 0, none of them can make a seed any more. So call it until it
 * gives 0, and then read the seeds. */
#define STOP_TRIES 50                      /* failures in a row, with 100 ms between them */
static int stop_makers(SeedsDb *d, const wchar_t *path, int64_t before) {
    SeedJob *jobs;
    int n, open = 0, nstop = 0;
    if (!seedsdb_jobs(d, &jobs, &n)) { seedjobs_free(jobs, n); return -1; }
    int64_t *stop = malloc((size_t)(n + 1) * sizeof *stop);
    for (int i = 0; stop && i < n; i++) {
        const SeedJob *j = &jobs[i];
        if (j->state >= JOB_DONE || (before && j->id >= before)) continue;
        if (j->kind != JOB_SHRINK && j->kind != JOB_AGAIN && j->kind != JOB_MAKE && j->kind != JOB_PLANT) continue;
        bool ends = true;
        if (path) {
            const wchar_t *to = j->kind == JOB_PLANT ? j->to : j->path;
            Seed *r = !to && j->seed ? seedsdb_get(d, j->seed) : NULL;
            if (r) to = r->path;
            ends = to && seeds_below(to, path);
            /* a packet for a folder above also has files for other folders: it continues to its end */
            const bool above = !ends && j->kind == JOB_PLANT && to && seeds_below(path, to);
            seeds_free(r, r ? 1 : 0);
            if (!ends && !above) continue;
        }
        open++;
        if (ends) stop[nstop++] = j->id;
    }
    if (!stop || (nstop && !seedsdb_jobs_stop(d, stop, nstop))) open = -1;
    free(stop);
    seedjobs_free(jobs, n);
    return open;
}

typedef struct Watch { Serve *s; SeedJob *j; uint64_t saved; PlatAtomic stop; bool asked; } Watch;

/* Saves the progress a few times in a second, and looks whether the user stopped the job. */
static bool go_on(Watch *w, uint64_t done) {
    const uint64_t now = plat_ticks_ms();
    if (now - w->saved >= 400) {
        w->saved = now;
        w->j->done = done;
        seedsdb_job_set(w->s->db, w->j);
        if (seedsdb_job_cancelled(w->s->db, w->j->id)) { w->asked = true; plat_atomic_set(&w->stop, 1); }
    }
    if (ending(w->s)) plat_atomic_set(&w->stop, 1);
    return !plat_atomic_get(&w->stop);
}
static bool fail(SeedJob *j, SeedFault f, uint32_t e) { j->fault = f; j->error = e; return false; }

/* Compares a source on another thread, so that this one can show the progress and stop it. */
typedef struct Compare { SeedSrc *src; uint64_t size; const uint8_t *blocks; uint32_t count; SeedRead r; PlatAtomic64 done; bool ok; } Compare;
static unsigned compare_thread(void *arg) { Compare *c = arg; c->ok = seedsrc_compare(c->src, c->size, c->blocks, c->count, &c->done, &c->r); return 0; }
static bool compare(Watch *w, SeedSrc *src, uint64_t size, const uint8_t *blocks, uint32_t count, uint64_t before) {
    Compare c = { .src = src, .size = size, .blocks = blocks, .count = count, .r = { .stage = w->s->stage, .cancel = &w->stop } };
    PlatThread *t = plat_thread_start(compare_thread, &c);
    if (!t) return false;
    while (!plat_thread_join(t, 100)) go_on(w, before + (uint64_t)plat_atomic_get64(&c.done));
    plat_thread_free(t);
    if (c.r.error == PLAT_ERR_CANCELLED) return false;
    src->state = c.ok ? SRC_OK : c.r.state == SRC_OK ? SRC_AWAY : c.r.state;
    if (c.ok) src->checked = plat_time_now();
    return c.ok;
}

/* A file that other seeds need. */
static bool is_source(Serve *s, const wchar_t *path) {
    Seed *all;
    int n;
    bool yes = false;
    if (!seedsdb_all(s->db, &all, &n)) return true;
    PlatFileInfo me, i;
    const bool have = info_at(path, false, &me);
    for (int k = 0; k < n && !yes; k++) {
        if (all[k].state != SEED_ON && all[k].state != SEED_SHRINKING) continue;
        for (int m = 0; m < all[k].nsrc && !yes; m++) {
            const SeedSrc *c = &all[k].src[m];
            if (c->kind == SEED_LINK) continue;
            yes = seeds_same_path(c->place, path) || (have && plat_same_file(&c->file, &me)) || (have && c->file.size == me.size && info_at(c->place, false, &i) && plat_same_file(&i, &me));
        }
    }
    seeds_free(all, n);
    return yes;
}

/* path becomes a seed with these sources. The record of an earlier seed at path goes. */
static bool shrink_once(Serve *s, SeedJob *j, Watch *w, const wchar_t *path, SeedSrc *src, int nsrc) {
    PlatFileInfo a, b, m;
    const PlatSeedNo no = plat_seed_can(path);
    if (no) return fail(j, no == PLAT_SEED_NO_FILE ? FAULT_MISSING : FAULT_PLACE, no);
    if (!info_at(path, true, &m)) return fail(j, FAULT_MISSING, plat_last_error());
    if (m.size < SEEDS_MIN_SIZE) return fail(j, FAULT_SMALL, 0);
    if (m.size > PLAT_SEED_MOST) return fail(j, FAULT_SYSTEM, PLAT_ERR_NOT_SUPPORTED);
    if (nsrc < 1) return fail(j, FAULT_NO_SOURCE, 0);
    if (is_source(s, path)) return fail(j, FAULT_IS_SOURCE, 0);
    PlatSeedLock *l = plat_seed_lock(path);
    if (!l) { const PlatErr e = plat_last_error(); return fail(j, e == PLAT_ERR_SHARING_VIOLATION || e == PLAT_ERR_ACCESS_DENIED ? FAULT_IN_USE : FAULT_SYSTEM, e); }
    Seed r = { .state = SEED_SHRINKING, .path = (wchar_t *)(uintptr_t)path, .made = plat_time_now(), .src = src };
    SeedHash *h = NULL;
    uint8_t *buf = malloc(PIECE);
    const uint8_t *blocks = NULL;
    uint32_t count = 0;
    bool ok = false, wrong = false;
    if (!buf || !plat_seed_lock_info(l, &a) || !(h = seedhash_new(a.size))) { fail(j, FAULT_SYSTEM, plat_last_error()); goto done; }
    j->total = a.size * (uint64_t)(1 + nsrc);
    for (uint64_t at = 0; at < a.size;) {
        const uint32_t n = (uint32_t)SEEDS_MIN(a.size - at, (uint64_t)PIECE);
        if (!go_on(w, at)) goto done;
        if (!plat_seed_lock_read(l, at, buf, n)) { fail(j, FAULT_IN_USE, plat_last_error()); goto done; }
        if (!seedhash_add(h, buf, n)) { fail(j, FAULT_SYSTEM, PLAT_ERR_NOT_ENOUGH_MEMORY); goto done; }
        at += n;
    }
    if (!seedhash_end(h, r.id.sha, &blocks, &count)) { fail(j, FAULT_SYSTEM, PLAT_ERR_INVALID_DATA); goto done; }
    r.id.size = a.size;
    r.id.written = a.written;
    r.id.mode = plat_seed_mode(path);
    /* each source is read completely. One that is not good now is not a source */
    for (int i = 0; i < nsrc; i++) {
        SeedSrc c = src[i];
        const bool use = (c.kind == SEED_LINK || seedsrc_lasts(c.place, path)) && seedsrc_identify(&c) && (c.kind == SEED_LINK || !plat_same_file(&c.file, &a)) &&
                         compare(w, &c, a.size, blocks, count, a.size * (uint64_t)(1 + i)) && settled(s, &c);
        src[i] = c;
        if (plat_atomic_get(&w->stop)) goto done;
        if (use) { SeedSrc t = src[r.nsrc]; src[r.nsrc++] = src[i]; src[i] = t; }
        else wrong |= src[i].state == SRC_BAD || src[i].state == SRC_CHANGED;
    }
    if (!r.nsrc) { fail(j, wrong ? FAULT_NOT_SAME : FAULT_NO_SOURCE, 0); goto done; }

    plat_lock(&s->commit);
    PlatErr e = PLAT_ERR_SUCCESS;
    bool still = true, one = false;
    for (int i = 0; i < r.nsrc; i++) {
        if (src[i].kind == SEED_LINK) { one = true; continue; }
        PlatFileInfo now;
        PlatSeedId other;                                 /* the other lane can have made a seed of it since the read */
        const bool there = !is_freed(s, src[i].place) && info_at(src[i].place, false, &now) && plat_same_file(&now, &src[i].file) &&
                           now.size == src[i].file.size && now.written == src[i].file.written && !plat_seed_read(src[i].place, &other);
        one |= there;
        still &= there;
    }
    if (!one || !still) fail(j, FAULT_NO_SOURCE, 0);
    else if (is_source(s, path)) fail(j, FAULT_IS_SOURCE, 0);
    else if (!plat_seed_lock_info(l, &b)) fail(j, FAULT_IN_USE, plat_last_error());      /* a program opened the file, and the lock is gone */
    else if (b.size != a.size || b.written != a.written) fail(j, FAULT_CHANGED, 0);
    else if (!root_ready(s, path, &e)) fail(j, FAULT_SYSTEM, e);
    else {
        r.file = a;
        if (!seedsdb_add(s->db, &r, blocks, count)) fail(j, FAULT_SYSTEM, PLAT_ERR_WRITE_FAULT);
        else {
            j->seed = (int64_t)r.id.seed;
            e = plat_seeds_shrink(s->sys, l, &r.id);
            if (e == PLAT_ERR_SUCCESS) {
                seedsdb_set_state(s->db, j->seed, SEED_ON);
                if (info_at(path, true, &m)) seedsdb_set_file(s->db, j->seed, path, &m);
                seedsdb_log(s->db, EVENT_SHRUNK, j->seed, path, NULL, a.size);
                j->gained = a.size;
                ok = true;
            } else {
                /* the record of the file that came back is replaced already: the new one takes its place */
                if (j->kind == JOB_AGAIN) seedsdb_came_back(s->db, j->seed);
                else {
                    seedsdb_set_state(s->db, j->seed, SEED_FULL);
                    seedsdb_forget(s->db, j->seed);
                    j->seed = 0;
                }
                fail(j, e == PLAT_ERR_SHARING_VIOLATION ? FAULT_IN_USE : FAULT_SYSTEM, e);
            }
        }
        changed(s);
    }
    plat_unlock(&s->commit);
done:
    if (l) plat_seed_unlock(l);
    seedhash_free(h);
    free(buf);
    return ok;
}

/* A virus scanner or the search of the system opens a new file for a moment. So a file in use gets some more tries. */
static bool shrink(Serve *s, SeedJob *j, Watch *w, const wchar_t *path, SeedSrc *src, int nsrc) {
    const uint64_t end = plat_ticks_ms() + 4000;
    for (uint32_t pause = 100;; pause *= 2) {
        if (shrink_once(s, j, w, path, src, nsrc)) return true;
        if (j->fault != FAULT_IN_USE || plat_ticks_ms() + pause > end || plat_atomic_get(&w->stop) || ending(s)) return false;
        j->fault = FAULT_NONE;
        plat_sleep(pause);
    }
}

/* Fills the seed on another thread, for the progress and the stop. */
typedef struct Fill { Serve *s; const wchar_t *path; const PlatSeedId *id; PlatErr e; } Fill;
static unsigned fill_thread(void *arg) { Fill *f = arg; f->e = plat_seeds_fill(f->s->sys, f->path, f->id); return 0; }

static bool bring_back(Serve *s, SeedJob *j, Watch *w, Seed *r, uint64_t before) {
    if (r->state != SEED_ON && r->state != SEED_SHRINKING) return true;
    wchar_t *at = locate_far(s, r);
    if (!at) {
        /* perhaps it is an ordinary file, and the end of that work is not in the catalogue */
        if (is_back(r)) { came_back(s, r); return true; }
        return fail(j, FAULT_MISSING, 0);
    }
    bool ok = false;
    if (!room_for(s, at, r->id.size, keep_free(s))) fail(j, FAULT_NO_SPACE, PLAT_ERR_DISK_FULL);
    else {
        Fill f = { s, at, &r->id, PLAT_ERR_GEN_FAILURE };
        PlatThread *t = plat_thread_start(fill_thread, &f);
        while (t && !plat_thread_join(t, 100)) if (!go_on(w, before + given(s, (int64_t)r->id.seed, false))) given(s, (int64_t)r->id.seed, true);
        plat_thread_free(t);
        ok = f.e == PLAT_ERR_SUCCESS;
        if (ok) came_back(s, r);
        else if (!plat_atomic_get(&w->stop) && !ending(s)) fail(j, f.e == PLAT_ERR_DISK_FULL ? FAULT_NO_SPACE : FAULT_SYSTEM, f.e);
    }
    free(at);
    return ok;
}

/* No new seed gets path as its source, and no guard holds it: until the end of this job (job), or for LET_GO_MS. */
static bool let_go(Serve *s, const wchar_t *path, bool job) {
    const uint64_t now = plat_ticks_ms();
    int at = -1;
    plat_lock(&s->lock);
    for (int i = 0; i < s->nfreed;) {
        if (s->freed[i].until <= now) { free(s->freed[i].path); s->freed[i] = s->freed[--s->nfreed]; continue; }
        if (seeds_same_path(s->freed[i].path, path)) at = i;
        i++;
    }
    if (at < 0) {
        Free *g = realloc(s->freed, (size_t)(s->nfreed + 1) * sizeof *g);
        if (g) s->freed = g;
        wchar_t *p = g ? w_dup(path) : NULL;
        if (p) { at = s->nfreed++; s->freed[at].path = p; }
    }
    if (at >= 0) s->freed[at].until = job ? UINT64_MAX : now + LET_GO_MS;
    plat_unlock(&s->lock);
    return at >= 0;
}

/* The user wants to change path: no seed needs it after this. */
static bool free_path(Serve *s, SeedJob *j, Watch *w) {
    Seed *all;
    int n;
    bool ok = true;
    uint64_t before = 0;
    if (!let_go(s, j->path, true)) return fail(j, FAULT_SYSTEM, PLAT_ERR_NOT_ENOUGH_MEMORY);
    plat_lock(&s->commit);                                /* a removal that works now ends first, so its seed is in the list */
    const bool read = seedsdb_all(s->db, &all, &n);
    plat_unlock(&s->commit);
    if (!read) { let_go(s, j->path, false); return fail(j, FAULT_SYSTEM, PLAT_ERR_INVALID_DATA); }
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < n && ok; i++) {
            bool uses = false, other = false;
            for (int k = 0; k < all[i].nsrc; k++) {
                SeedSrc *c = &all[i].src[k];
                if (c->kind != SEED_LINK && seeds_below(c->place, j->path)) { uses = true; continue; }
                if (pass == 0) look(s, &all[i], c);
                other |= c->state == SRC_OK;
            }
            if (!uses || (all[i].state != SEED_ON && all[i].state != SEED_SHRINKING)) continue;
            if (pass == 0) { if (!other) j->total += all[i].id.size; continue; }
            if (!other) { ok = bring_back(s, j, w, &all[i], before); before += all[i].id.size; continue; }
            for (int k = 0; k < all[i].nsrc; k++) if (all[i].src[k].kind != SEED_LINK && seeds_below(all[i].src[k].place, j->path)) seedsdb_drop_src(s->db, all[i].src[k].id);
        }
    }
    seeds_free(all, n);
    let_go(s, j->path, false);
    return ok;
}

static bool check_sources(Serve *s, SeedJob *j, Watch *w) {
    Seed *all;
    int n;
    uint64_t before = 0;
    if (j->seed) { all = seedsdb_get(s->db, j->seed); n = all ? 1 : 0; }
    else if (!seedsdb_all(s->db, &all, &n)) return fail(j, FAULT_SYSTEM, PLAT_ERR_INVALID_DATA);
    j->total = 0;
    for (int i = 0; i < n; i++) if (all[i].state == SEED_ON) j->total += all[i].id.size * (uint64_t)all[i].nsrc;
    bool good = true;
    for (int i = 0; i < n && !plat_atomic_get(&w->stop); i++) {
        if (all[i].state != SEED_ON) continue;
        uint32_t count = 0;
        uint8_t *blocks = seedsdb_blocks(s->db, (int64_t)all[i].id.seed, &count);
        for (int k = 0; blocks && k < all[i].nsrc && !plat_atomic_get(&w->stop); k++) {
            SeedSrc *c = &all[i].src[k];
            const SeedSrcState was = c->state;
            seedsrc_look(c);
            SeedSrc now = *c;
            /* a changed date alone does not matter: the bytes decide */
            const bool ok = compare(w, &now, all[i].id.size, blocks, count, before);
            if (plat_atomic_get(&w->stop)) { *c = now; break; }
            if (ok) seedsrc_identify(&now);
            *c = now;
            src_state(s, &all[i], c, was);
            good &= ok;
            before += all[i].id.size;
        }
        free(blocks);
    }
    seeds_free(all, n);
    if (good && plat_atomic_get(&w->stop)) return false;     /* it did not read all of them */
    return good || fail(j, FAULT_NOT_SAME, 0);
}

static bool make_again(Serve *s, SeedJob *j) {
    Seed *r = seedsdb_get(s->db, j->seed);
    bool ok = false;
    PlatErr e;
    PlatFileInfo i;
    if (!r) return fail(j, FAULT_MISSING, 0);
    const wchar_t *path = j->path ? j->path : r->path;
    wchar_t *there = r->state == SEED_ON ? locate(s, r) : NULL;      /* nothing tells the delete of a seed on Linux */
    bool some = false;
    plat_lock(&s->commit);
    for (int k = 0; k < r->nsrc; k++) some |= r->src[k].kind == SEED_LINK || !is_freed(s, r->src[k].place);
    if (there) fail(j, FAULT_EXISTS, 0);
    else if (!some) fail(j, FAULT_NO_SOURCE, 0);                      /* the user deletes the last one now */
    else if (info_at(path, true, &i)) fail(j, FAULT_EXISTS, 0);
    else {
        wchar_t dir[SEEDS_PATH];
        if (path_parent(path, dir, countof(dir))) plat_make_dirs(dir);      /* the delete can have removed the folder too */
        if (!root_ready(s, path, &e)) fail(j, FAULT_SYSTEM, e);
        else {
            seedsdb_set_state(s->db, j->seed, SEED_SHRINKING);
            e = plat_seeds_make(s->sys, path, &r->id);
            ok = e == PLAT_ERR_SUCCESS;
            if (ok) seedsdb_set_file(s->db, j->seed, path, info_at(path, true, &i) ? &i : NULL);
            else fail(j, FAULT_SYSTEM, e);
            seedsdb_set_state(s->db, j->seed, ok ? SEED_ON : SEED_GONE);
            changed(s);
        }
    }
    plat_unlock(&s->commit);
    free(there);
    seeds_free(r, 1);
    return ok;
}

static bool plant(Serve *s, SeedJob *j, Watch *w) {
    SeedPack pack;
    if (!j->path || !j->to || !seedpack_read(j->path, &pack)) return fail(j, FAULT_PACKET, plat_last_error());
    bool ok = true;
    j->total = (uint64_t)pack.n;
    plat_make_dirs(j->to);
    if (plat_seed_can_be_in(j->to)) ok = fail(j, FAULT_PLACE, plat_seed_can_be_in(j->to));
    for (int i = 0; ok && i < pack.n; i++) {
        if (!go_on(w, (uint64_t)i)) { ok = false; j->fault = FAULT_NONE; break; }     /* stopped, or the next helper continues */
        SeedPackItem *it = &pack.item[i];
        wchar_t path[SEEDS_PATH], dir[SEEDS_PATH];
        PlatFileInfo have;
        PlatErr e = PLAT_ERR_SUCCESS;
        if (!path_join(path, countof(path), j->to, it->name) || !path_parent(path, dir, countof(dir))) { fail(j, FAULT_PACKET, 0); continue; }
        plat_make_dirs(dir);
        if (info_at(path, true, &have)) {                 /* a file of the user stays */
            PlatSeedId is;                                /* the helper before this one can have made it */
            if (!j->gained || !plat_seed_read(path, &is) || memcmp(is.sha, it->id.sha, sizeof is.sha)) fail(j, FAULT_EXISTS, 0);
            continue;
        }
        if (!root_ready(s, path, &e)) { ok = fail(j, FAULT_SYSTEM, e); break; }
        Seed r = { .id = it->id, .state = SEED_SHRINKING, .path = path, .made = plat_time_now(), .src = it->src, .nsrc = it->nsrc };
        if (!seedsdb_add(s->db, &r, it->blocks, it->count)) { ok = fail(j, FAULT_SYSTEM, PLAT_ERR_WRITE_FAULT); break; }
        e = plat_seeds_make(s->sys, path, &r.id);
        if (e == PLAT_ERR_SUCCESS) {
            plat_seed_mark_web(path);                     /* the bytes come from the internet */
            seedsdb_set_file(s->db, (int64_t)r.id.seed, path, info_at(path, true, &have) ? &have : NULL);
            seedsdb_set_state(s->db, (int64_t)r.id.seed, SEED_ON);
            j->gained += r.id.size;
        } else {
            seedsdb_set_state(s->db, (int64_t)r.id.seed, SEED_FULL);
            seedsdb_forget(s->db, (int64_t)r.id.seed);
            fail(j, FAULT_SYSTEM, e);
        }
        changed(s);
    }
    if (j->gained) seedsdb_log(s->db, EVENT_PLANTED, 0, j->to, NULL, j->gained);
    seedpack_free(&pack);
    return ok && j->gained;
}

/* The paths of the seeds again, for one seed or for a folder that has a new name. */
static void on_again(Serve *s, const Seed *r) {
    if (r->state == SEED_GONE || seed_lost(r)) { seedsdb_set_state(s->db, (int64_t)r->id.seed, SEED_ON); changed(s); }
}
/* A system that cannot find a file by its identity: read the folder. */
static void seen_below(Serve *s, const wchar_t *path) {
    wchar_t c[SEEDS_PATH], p[SEEDS_PATH];
    path_for_api(p, countof(p), path);
    PlatDir *d = plat_dir_open(p, 0);
    PlatDirEntry e;
    while (d && plat_dir_next(d, &e) && !ending(s)) {
        if (!wcscmp(e.name, L".") || !wcscmp(e.name, L"..") || !path_join(c, countof(c), path, e.name)) continue;
        PlatSeedId in;
        if (plat_seed_read(c, &in)) {
            Seed *r = seedsdb_get(s->db, (int64_t)in.seed);
            if (r && plat_seeds_is(s->sys, c, &r->id)) { if (wcscmp(r->path, c)) place_set(s, r, c); on_again(s, r); }
            seeds_free(r, r ? 1 : 0);
        } else if ((e.attrs & PLAT_ATTR_DIRECTORY) && !(e.attrs & PLAT_ATTR_REPARSE_POINT)) seen_below(s, c);
    }
    if (d) plat_dir_close(d);
}
static void seen(Serve *s, const wchar_t *path) {
    PlatSeedId id;
    if (path && plat_seed_read(path, &id)) {
        Seed *r = seedsdb_get(s->db, (int64_t)id.seed);
        if (r && plat_seeds_is(s->sys, path, &r->id)) {
            if (wcscmp(r->path, path)) place_set(s, r, path);
            on_again(s, r);
        }
        seeds_free(r, r ? 1 : 0);
        return;
    }
    Seed *all;
    int n;
    if (!seedsdb_all(s->db, &all, &n)) return;
    for (int i = 0; i < n && !ending(s); i++) if (all[i].state == SEED_ON) free(locate(s, &all[i]));
    seeds_free(all, n);
    if (path) seen_below(s, path);
}

/* Conqueror moved the item from was to now. A system that cannot find a file by its identity needs this for the sources. */
static void sources_moved(Serve *s, const wchar_t *was, const wchar_t *now) {
    Seed *all;
    int n;
    if (!seedsdb_all(s->db, &all, &n)) return;
    for (int i = 0; i < n; i++) {
        for (int k = 0; k < all[i].nsrc; k++) {
            SeedSrc *c = &all[i].src[k], to;
            wchar_t p[SEEDS_PATH];
            if (c->kind == SEED_LINK || !seeds_below(c->place, was)) continue;
            const wchar_t *rest = c->place + wcslen(was);
            if (wcslen(now) + wcslen(rest) >= countof(p) || !seedsrc_copy(&to, c)) continue;
            wcscpy(p, now);
            wcscat(p, rest);
            free(to.place);
            to.place = w_dup(p);
            const PlatFileInfo old = c->file;
            /* a move to another disk gives the file a new identity. Its size and its date stay */
            if (to.place && seedsrc_identify(&to) && to.file.size == old.size && to.file.written == old.written) {
                to.state = c->state == SRC_BAD ? SRC_BAD : SRC_OK;
                seedsdb_set_src(s->db, &to);
                changed(s);
            }
            seedsrc_clear(&to, 1);
        }
    }
    seeds_free(all, n);
}

/* The disk of the seed is there. A disk that is not mounted leaves an empty folder of another disk, and another stick can have the same letter. */
static bool disk_there(const Seed *r) {
    wchar_t dir[SEEDS_PATH], up[SEEDS_PATH];
    PlatFileInfo i;
    if (!path_parent(r->path, dir, countof(dir))) return false;
    while (!info_at(dir, false, &i)) {
        if (!path_parent(dir, up, countof(up)) || !wcscmp(up, dir)) return false;
        wcscpy(dir, up);
    }
    return i.volume == r->file.volume;
}

/* The seed is not at its place. sure: it is deleted. Without a proof its sources stay protected (seed_lost): the seed can be in a folder
 * that this did not read. */
static void not_found(Serve *s, const Seed *r, bool sure) {
    if (!sure && !disk_there(r)) return;
#ifndef _WIN32
    const uint64_t now = plat_time_now();
    if (!sure && !seed_lost(r)) { seedsdb_set_state(s->db, (int64_t)r->id.seed, SEED_ON); seedsdb_set_lost(s->db, (int64_t)r->id.seed, now); changed(s); return; }
    if (!sure && now < r->back + SEEDS_LOST_DAYS * DAY) return;
#endif
    seedsdb_set_state(s->db, (int64_t)r->id.seed, SEED_GONE);
    seedsdb_log(s->db, EVENT_DELETED, (int64_t)r->id.seed, r->path, NULL, 0);
    changed(s);
}

/* path: NULL, or only the seeds and the sources at it and below it. deleted: the user deleted path for good. */
static void look_at_all(Serve *s, const wchar_t *path, bool deleted) {
    Seed *all;
    int n;
    uint64_t used = 0;
    if (!seedsdb_all(s->db, &all, &n)) return;
    for (int i = 0; i < n && !ending(s); i++) {
        if (all[i].state != SEED_ON && all[i].state != SEED_BACK) continue;
        for (int k = 0; k < all[i].nsrc; k++)
            if (!path || (all[i].src[k].kind != SEED_LINK && seeds_below(all[i].src[k].place, path))) look(s, &all[i], &all[i].src[k]);
#ifndef _WIN32
        if (all[i].state != SEED_ON || (path && !seeds_below(all[i].path, path))) continue;
        wchar_t *at = deleted ? locate(s, &all[i]) : locate_some(s, &all[i], &used);      /* no event tells a move or a delete */
        if (!at && is_back(&all[i])) came_back(s, &all[i]);
        else if (!at) not_found(s, &all[i], deleted);
        free(at);
#else
        (void)deleted;                                       /* Windows tells it */
        (void)used;
#endif
    }
    seeds_free(all, n);
}

static void work_on(Serve *s, SeedJob *j) {
    Watch w = { .s = s, .j = j, .saved = plat_ticks_ms() };
    bool ok = false;
    j->state = JOB_WORKS;
    seedsdb_job_set(s->db, j);
    if (seedsdb_job_cancelled(s->db, j->id)) { j->state = JOB_CANCELLED; seedsdb_job_set(s->db, j); return; }
    switch (j->kind) {
    case JOB_SHRINK: ok = j->path && shrink(s, j, &w, j->path, j->src, j->nsrc); break;
    case JOB_AGAIN: {
        Seed *r = seedsdb_get(s->db, j->seed);
        if (r && r->state == SEED_BACK) {
            for (int k = 0; k < r->nsrc; k++) seedsrc_look(&r->src[k]);
            ok = shrink(s, j, &w, r->path, r->src, r->nsrc);
        } else fail(j, FAULT_MISSING, 0);
        seeds_free(r, r ? 1 : 0);
        break;
    }
    case JOB_BACK: case JOB_BACK_ALL: {
        Seed *all = NULL;
        int n = 0;
        uint64_t before = 0;
        int i = 0, bad = 0;
        /* the user wants no seeds now, so a shrink from before must not make one after this look at the list */
        for (int open; j->kind == JOB_BACK_ALL && (open = stop_makers(s->db, NULL, j->id)) != 0 && go_on(&w, 0); plat_sleep(100)) {
            bad = open < 0 ? bad + 1 : 0;
            if (bad == STOP_TRIES) break;
        }
        if (j->kind == JOB_BACK) { all = seedsdb_get(s->db, j->seed); n = all ? 1 : 0; }
        else seedsdb_all(s->db, &all, &n);
        j->total = 0;
        for (int k = 0; k < n; k++) if (all[k].state == SEED_ON || all[k].state == SEED_SHRINKING) j->total += all[k].id.size;
        ok = j->kind == JOB_BACK_ALL ? bad < STOP_TRIES || fail(j, FAULT_SYSTEM, PLAT_ERR_WRITE_FAULT) : n || fail(j, FAULT_MISSING, 0);
        for (; i < n && !plat_atomic_get(&w.stop); i++) {
            if (all[i].state != SEED_ON && all[i].state != SEED_SHRINKING) continue;
            if (!bring_back(s, j, &w, &all[i], before)) ok = false;       /* the others can still come */
            before += all[i].id.size;
        }
        if (i < n) ok = false;                            /* it stopped before the last one */
        seeds_free(all, n);
        break;
    }
    case JOB_CHECK: ok = check_sources(s, j, &w); break;
    case JOB_MAKE: ok = make_again(s, j); break;
    case JOB_PLANT: ok = plant(s, j, &w); break;
    case JOB_FREE: ok = j->path && free_path(s, j, &w); guards(s, seedsdb_options(s->db).guard); break;
    case JOB_LET_GO: ok = !j->path || let_go(s, j->path, false); guards(s, seedsdb_options(s->db).guard); break;
    case JOB_SEEN: if (j->to && j->path) sources_moved(s, j->to, j->path); seen(s, j->path); ok = true; guards(s, seedsdb_options(s->db).guard); break;
    case JOB_FORGET: {
        Seed *r = seedsdb_get(s->db, j->seed);
        wchar_t *at = r && seed_lost(r) ? locate_far(s, r) : NULL;
        if (r && seed_lost(r) && !at) seedsdb_set_state(s->db, j->seed, SEED_GONE);       /* the user knows that it is deleted */
        ok = seedsdb_forget(s->db, j->seed);
        changed(s);
        free(at);
        seeds_free(r, r ? 1 : 0);
        break;
    }
    case JOB_LOOK: look_at_all(s, j->path, j->to != NULL); ok = true; break;
    }
    if (ending(s) && !ok && !w.asked && !j->fault) { j->state = JOB_WAITS; j->done = 0; }       /* the next helper does it */
    else j->state = ok ? JOB_DONE : w.asked && !j->fault ? JOB_CANCELLED : JOB_FAILED;
    if (ok) { j->done = j->total; if (j->kind != JOB_PLANT) j->fault = FAULT_NONE; }
    if (j->state == JOB_FAILED && (j->kind == JOB_BACK || j->kind == JOB_AGAIN)) seedsdb_log(s->db, EVENT_FAILED, j->seed, j->path, "job", 0);
    seedsdb_job_set(s->db, j);
}

typedef struct Lane { Serve *s; int which; } Lane;
static unsigned job_thread(void *arg) {
    Lane *l = arg;
    Serve *s = l->s;
    if (l->which) plat_thread_priority(NULL, PLAT_PRIORITY_BACKGROUND_BEGIN);
    plat_thread_os_begin(PLAT_APARTMENT_MULTI);
    while (!ending(s)) {
        plat_atomic_inc(&s->busy);
        SeedJob *j = seedsdb_job_next(s->db, l->which != 0);
        if (j) work_on(s, j);
        plat_atomic_dec(&s->busy);
        if (!j) plat_wait(s->work[l->which], 60000);
        seedjobs_free(j, j ? 1 : 0);
    }
    plat_thread_os_end();
    return 0;
}

/* ---- the start and the timers --------------------------------------------------------------------------------------------------------------------- */

/* What happened while no helper worked. */
static void repair(Serve *s) {
    Seed *all;
    int n;
    uint64_t used = 0;
    if (!seedsdb_all(s->db, &all, &n)) return;
    for (int i = 0; i < n && !ending(s); i++) {
        Seed *r = &all[i];
        if (r->state != SEED_ON && r->state != SEED_SHRINKING) continue;
        if (r->state == SEED_SHRINKING) plat_seeds_tidy(s->sys, r->path, &r->id);
        wchar_t *at = locate_some(s, r, &used);
        if (at) {
            PlatErr e;
            root_ready(s, at, &e);
            if (r->state == SEED_SHRINKING) { seedsdb_set_state(s->db, (int64_t)r->id.seed, SEED_ON); changed(s); }
            const PlatErr f = plat_seeds_finish(s->sys, at, &r->id);         /* all its bytes can be there already */
            if (f == PLAT_ERR_SUCCESS) came_back(s, r);
            else if (f == PLAT_ERR_BUSY) report(s, DID_FINISH, &r->id, at, 2000, 0);
            free(at);
            continue;
        }
        if (is_back(r)) {
            if (r->state == SEED_ON) { came_back(s, r); continue; }
            seedsdb_set_state(s->db, (int64_t)r->id.seed, SEED_FULL);         /* the bytes did not go */
            seedsdb_forget(s->db, (int64_t)r->id.seed);
            changed(s);
        } else not_found(s, r, false);
    }
    seeds_free(all, n);
}

static void roots(Serve *s, bool on) {
    wchar_t **r;
    int n;
    if (!seedsdb_roots(s->db, &r, &n)) return;
    for (int i = 0; i < n; i++) { if (on) plat_seeds_attach(s->sys, r[i]); else plat_seeds_detach(s->sys, r[i]); free(r[i]); }
    free(r);
}
/* A folder without seeds is an ordinary folder again. */
static void roots_release(Serve *s) {
    wchar_t **r;
    int n, k;
    Seed *all;
    if (!seedsdb_roots(s->db, &r, &n)) return;
    plat_lock(&s->commit);                                /* no new seed between the list and the release */
    if (!seedsdb_all(s->db, &all, &k)) { all = NULL; k = -1; }
    for (int i = 0; i < n; i++) {
        bool used = k < 0;
        for (int m = 0; m < k && !used; m++) used = (all[m].state == SEED_ON || all[m].state == SEED_SHRINKING) && seeds_below(all[m].path, r[i]);
        if (!used && plat_seeds_release(s->sys, r[i])) seedsdb_root(s->db, r[i], false);
        free(r[i]);
    }
    plat_unlock(&s->commit);
    free(r);
    seeds_free(all, SEEDS_MAX(k, 0));
}

static void shrink_again(Serve *s) {
    const SeedOptions o = seedsdb_options(s->db);
    if (o.again_days <= 0) return;
    const uint64_t wait = s->o->again_ms ? s->o->again_ms * (PLAT_FILETIME_PER_SECOND / 1000) : (uint64_t)o.again_days * DAY, now = plat_time_now();
    Seed *all;
    SeedJob *jobs;
    int n, nj;
    if (!seedsdb_all(s->db, &all, &n)) return;
    if (!seedsdb_jobs(s->db, &jobs, &nj)) { seeds_free(all, n); return; }
    for (int i = 0; i < n; i++) {
        PlatFileInfo f;
        if (all[i].state != SEED_BACK || !all[i].nsrc || !info_at(all[i].path, true, &f)) continue;
        const uint64_t used = SEEDS_MAX(SEEDS_MAX(all[i].back, all[i].asked), f.accessed < now ? f.accessed : 0);
        bool tried = false;
        for (int k = 0; k < nj; k++) tried |= jobs[k].kind == JOB_AGAIN && jobs[k].seed == (int64_t)all[i].id.seed;
        if (tried || now < used + wait || f.size != all[i].id.size || f.written != all[i].id.written) continue;
        SeedJob j = { .kind = JOB_AGAIN, .seed = (int64_t)all[i].id.seed, .path = all[i].path, .group = seedsdb_group(s->db) };
        seedsdb_job_add(s->db, &j);
    }
    seeds_free(all, n);
    seedjobs_free(jobs, nj);
}

static bool wants_end(const wchar_t *path) {
    PlatStat st;
    if (!plat_stat(path, &st)) return false;
    const uint64_t now = plat_time_now();
    if (now < st.written || now - st.written < 60ull * PLAT_FILETIME_PER_SECOND) return true;
    plat_delete_file(path);                               /* from a setup program that did not end well */
    return false;
}

static bool sign_in(const Serve *s, bool on) {
    static wchar_t args[SEEDS_PATH + 64];
    if (!s->o->exe || wcschr(s->state_dir, L'"')) return false;
    size_t n = wcslen(s->state_dir);
    /* a separator before the quote would hide the quote */
    while (n > 1 && s->state_dir[n - 1] == PLAT_SEP) n--;
    if (n >= SEEDS_PATH) return false;
    swprintf(args, countof(args), L"--state \"%.*ls\"", (int)n, s->state_dir);
    return plat_instant_at_sign_in(L"Conqueror Seeds", s->o->exe, args, on);
}

static void serve(Serve *s, const wchar_t *wake_dir, const wchar_t *end_path) {
    const PlatSeedHost host = { s, on_give, on_finish, on_moved, on_removed, on_in_use, on_where };
    PlatThread *t[3] = { 0 };
    Lane lane[2] = { { s, 0 }, { s, 1 } };
    s->sys = plat_seeds_open(s->state_dir, &host);
    if (!s->sys) return;
    s->last = &s->first;
    seedsdb_jobs_restart(s->db);
    seedsdb_jobs_clear(s->db);
    PlatWatch *watch = plat_watch_start(wake_dir, false, PLAT_WATCH_FILE_NAME | PLAT_WATCH_WRITE | PLAT_WATCH_SIZE);
    roots(s, true);
    repair(s);
    changed(s);
    t[0] = plat_thread_start(report_thread, s);
    for (int i = 0; i < 2; i++) t[i + 1] = plat_thread_start(job_thread, &lane[i]);
    uint64_t looked = plat_ticks_ms() - 86400000ull + 20000, again = plat_ticks_ms(), idle = again, saved = 0, released = 0;
    int signed_in = -1;
    bool guarded = false;
    while (!(s->o->quit && plat_atomic_get(s->o->quit)) && !wants_end(end_path)) {
        const uint64_t now = plat_ticks_ms();
        const bool busy = plat_atomic_get(&s->busy) > 0;
        const int seeds = seedsdb_count(s->db, true);
        if (seeds != 0 && signed_in != 1) signed_in = sign_in(s, true) ? 1 : -1;
        if (seeds == 0 && signed_in != 0) signed_in = sign_in(s, false) ? 0 : -1;
        if (plat_atomic_get(&s->dirty) && now - saved > (busy ? 10 * SECOND_MS : SECOND_MS)) {      /* a long list of jobs must not wait for its copy */
            plat_atomic_set(&s->dirty, 0);
            saved = now;
            seedsdb_backup(s->db);
            guarded = false;
        }
        if (!guarded || now - released > 60000) {
            released = now;
            guarded = true;
            guards(s, seedsdb_options(s->db).guard);
            if (!busy) roots_release(s);
        }
        if (now - looked > 86400000ull) { looked = now; look_at_all(s, NULL, false); }
        if (now - again > (s->o->again_ms ? 200u : 3600000u)) { again = now; shrink_again(s); plat_event_set(s->work[1]); }
        if (seeds || busy) idle = now;
        else if (now - idle > (s->o->idle_ms ? s->o->idle_ms : 5000)) {
            wchar_t **r;
            int n = 0;
            if (seedsdb_roots(s->db, &r, &n)) { for (int i = 0; i < n; i++) free(r[i]); free(r); }
            if (!n || now - idle > 120000) break;
            released = 0;
        }
        /* a job of Conqueror wakes this thread. Without the watch it looks again in a second */
        const uint32_t wait = !watch ? 1000 : s->o->again_ms || busy || plat_atomic_get(&s->dirty) || !seeds ? 250 : 15000;
        if (watch && plat_wait(watch, wait)) { if (!plat_watch_next(watch)) { plat_watch_close(watch); watch = NULL; } }
        else if (!watch) plat_sleep(wait);
        for (int i = 0; i < 2; i++) plat_event_set(s->work[i]);
    }
    plat_atomic_set(&s->end, 1);
    for (int i = 0; i < 2; i++) plat_event_set(s->work[i]);
    plat_event_set(s->did);
    plat_lock(&s->lock);
    for (int i = 0; i < GIVES; i++) if (s->give[i].seed) plat_atomic_set(&s->give[i].stop, 1);
    plat_unlock(&s->lock);
    for (int i = 0; i < 3; i++) if (t[i]) { plat_thread_join(t[i], 60000); plat_thread_free(t[i]); }
    guards(s, false);
    if (watch) plat_watch_close(watch);
    plat_seeds_close(s->sys);
    seedsdb_backup(s->db);
    if (!seedsdb_count(s->db, true)) sign_in(s, false);
    for (Report *r = s->first, *next; r; r = next) { next = r->next; free(r->path); free(r); }
    for (int i = 0; i < s->nguard; i++) free(s->guard[i].path);
    free(s->guard);
    for (int i = 0; i < s->nfreed; i++) free(s->freed[i].path);
    free(s->freed);
}

static bool paths_of(const wchar_t *state_dir, wchar_t *wake, wchar_t *lock, wchar_t *end) {
    return seeds_dir(wake, SEEDS_PATH, state_dir, L"wake") && seeds_dir(lock, SEEDS_PATH, state_dir, L"lock") && path_join(end, SEEDS_PATH, wake, L"end");
}

int seeds_serve(const wchar_t *state_dir, const SeedServeOptions *o) {
    static const SeedServeOptions plain = { 0 };
    wchar_t wake[SEEDS_PATH], lock_path[SEEDS_PATH], end[SEEDS_PATH];
    if (!paths_of(state_dir, wake, lock_path, end)) return 1;
    plat_make_dirs(wake);
    void *lock = plat_instant_lock(lock_path);
    if (!lock) return 0;
    Serve *s = calloc(1, sizeof *s);
    int code = 1;
    bool restored = false;
    if (s) {
        s->state_dir = state_dir;
        s->o = o ? o : &plain;
        s->db = seedsdb_open(state_dir, true, &restored);
        for (int i = 0; i < 2; i++) s->work[i] = plat_event_new(false, false);
        s->did = plat_event_new(false, false);
        if (restored) seedsdb_log(s->db, EVENT_FAILED, 0, NULL, "catalogue", 0);        /* the backup copy is in use */
        if (s->db && s->work[0] && s->work[1] && s->did && seeds_dir(s->stage, countof(s->stage), state_dir, L"stage")) {
            plat_delete_tree_quiet(s->stage);             /* from a helper that did not end well */
            serve(s, wake, end);
            code = 0;
        }
        for (int i = 0; i < 2; i++) if (s->work[i]) plat_event_free(s->work[i]);
        if (s->did) plat_event_free(s->did);
        seedsdb_close(s->db);
        free(s);
    }
    plat_instant_unlock(lock);
    return code;
}

/* ---- the setup program and the command line ------------------------------------------------------------------------------------------------------------ */

int seeds_on_disk(const wchar_t *state_dir) {
    if (!seedsdb_exists(state_dir)) return 0;
    SeedsDb *d = seedsdb_open(state_dir, false, NULL);
    const int n = d ? seedsdb_count(d, true) : -1;
    seedsdb_close(d);
    return n;
}

bool seeds_end_helper(const wchar_t *state_dir, uint32_t wait_ms) {
    wchar_t wake[SEEDS_PATH], lock_path[SEEDS_PATH], end[SEEDS_PATH], dir[SEEDS_PATH];
    if (!paths_of(state_dir, wake, lock_path, end) || !seeds_dir(dir, countof(dir), state_dir, NULL)) return false;
    if (plat_attrs(dir) == PLAT_ATTR_INVALID) return true;
    const uint64_t stop = plat_ticks_ms() + wait_ms;
    bool asked = false, ended = false;
    for (;; plat_sleep(50)) {
        void *lock = plat_instant_lock(lock_path);
        if (lock) { plat_instant_unlock(lock); ended = true; }
        if (ended || plat_ticks_ms() >= stop) break;
        if (asked) continue;
        PlatFile *f = plat_file_open(end, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS | PLAT_SHARE_ALL);
        if (f) plat_file_close(f);
        asked = f != NULL;
    }
    plat_delete_file(end);
    return ended;
}

typedef struct Alone { const wchar_t *state_dir; SeedServeOptions o; PlatAtomic quit; } Alone;
static unsigned alone_thread(void *arg) { Alone *a = arg; while (!plat_atomic_get(&a->quit)) { seeds_serve(a->state_dir, &a->o); plat_sleep(100); } return 0; }

/* The seeds at path and below it. all, n: also gives the list. -1: the catalogue cannot be read. */
static int seeds_at(SeedsDb *d, const wchar_t *path, Seed **all, int *n) {
    int k = 0;
    if (!seedsdb_all(d, all, n)) return -1;
    for (int i = 0; i < *n; i++) {
        Seed *r = &(*all)[i];
        if ((r->state != SEED_ON && r->state != SEED_SHRINKING) || (path && !seeds_below(r->path, path))) continue;
        const Seed t = (*all)[k];
        (*all)[k++] = *r;
        *r = t;
    }
    return k;                                             /* they are the first ones of the list */
}

static bool group_open(SeedsDb *d, int64_t group) {
    SeedJob *jobs;
    int n;
    bool open = !seedsdb_jobs(d, &jobs, &n);
    for (int i = 0; i < n; i++) open |= jobs[i].group == group && jobs[i].state < JOB_DONE;
    seedjobs_free(jobs, n);
    return open;
}

int seeds_bring_back(const wchar_t *state_dir, const wchar_t *path, const SeedServeOptions *o) {
    if (!seedsdb_exists(state_dir)) return 0;
    SeedsDb *d = seedsdb_open(state_dir, false, NULL);
    if (!d) return -1;
    Alone a = { .state_dir = state_dir };
    if (o) a.o = *o;
    a.o.quit = &a.quit;
    PlatThread *t = NULL;
    int64_t *tried = NULL;                                /* each seed gets one job. A seed that comes later is a new one */
    int ntried = 0, left = -1;
    bool quit = false;
    for (bool more = true; more;) {
        int64_t group = 0;
        Seed *all = NULL;
        int n = 0, bad = 0;
        more = false;
        /* first no job can make a seed, then the list has all seeds */
        for (int open; !quit && (open = stop_makers(d, path, 0)) != 0;) {
            bad = open < 0 ? bad + 1 : 0;
            if (!t) t = plat_thread_start(alone_thread, &a);      /* it does nothing while the helper works */
            quit = !t || bad == STOP_TRIES || (o && o->quit && plat_atomic_get(o->quit));
            seeds_wake(state_dir);
            plat_sleep(100);
        }
        left = seeds_at(d, path, &all, &n);
        int64_t *g = left > 0 && !quit ? realloc(tried, (size_t)(ntried + left) * sizeof *g) : NULL;
        if (g) tried = g;
        for (int i = 0, had = ntried; g && i < left; i++) {
            bool was = false;
            for (int k = 0; k < had && !was; k++) was = tried[k] == (int64_t)all[i].id.seed;
            if (was) continue;
            if (!group) group = seedsdb_group(d);
            SeedJob j = { .kind = JOB_BACK, .seed = (int64_t)all[i].id.seed, .path = all[i].path, .total = all[i].id.size, .group = group };
            tried[ntried++] = j.seed;
            more |= seedsdb_job_add(d, &j);
        }
        seeds_free(all, n);
        if (!more) break;
        if (!t && !(t = plat_thread_start(alone_thread, &a))) break;
        seeds_wake(state_dir);
        do plat_sleep(100); while (group_open(d, group) && !(quit = o && o->quit && plat_atomic_get(o->quit)));
        more = !quit;
    }
    if (t) {
        plat_atomic_set(&a.quit, 1);
        seeds_wake(state_dir);
        plat_thread_join(t, 120000);
        plat_thread_free(t);
    }
    free(tried);
    seedsdb_close(d);
    return quit && !left ? 1 : left;                      /* it did not wait for the jobs, so one can still make a seed */
}
