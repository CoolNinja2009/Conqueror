/* dupes.c: files with the same content. See dupes.h. */
#include "dupes.h"
#include <stdlib.h>
#include <string.h>
#include "ops.h"
#include "util.h"
#include "plat/plat.h"

#define API_MAX 32768
#define HEAD (64 * 1024)
#define CHUNK (256 * 1024)

typedef struct Cand {
    wchar_t *path;
    uint64_t size, time;
    uint64_t head[2], full[2];
    bool gone;                /* could not be read, or a second name of a file already in the list */
} Cand;

typedef struct Run {
    DupResult *out;
    PlatAtomic *cancel;
    void (*progress)(int, uint64_t, uint64_t, void *);
    void *ctx;
    uint64_t last;
    wchar_t *api;
    uint8_t *a, *b;
} Run;

static bool stopped(Run *r) { return r->cancel && plat_atomic_get(r->cancel); }

static void report(Run *r, int stage, uint64_t done, uint64_t total, bool force) {
    if (!r->progress) return;
    uint64_t now = now_ms();
    if (!force && now - r->last < 100) return;
    r->last = now;
    r->progress(stage, done, total, r->ctx);
}

/* ---- the hash ------------------------------------------------------------------------------------------------ */

typedef struct Hash { uint64_t h[2], n; } Hash;

static void h_init(Hash *s) { s->h[0] = 0x243F6A8885A308D3ull; s->h[1] = 0x13198A2E03707344ull; s->n = 0; }

static void h_word(Hash *s, uint64_t w) {
    s->h[0] = (s->h[0] ^ w) * 0x9E3779B97F4A7C15ull;
    s->h[0] ^= s->h[0] >> 29;
    s->h[1] = (s->h[1] + w) * 0xC2B2AE3D27D4EB4Full;
    s->h[1] = (s->h[1] << 31) | (s->h[1] >> 33);
}

/* All calls but the last give a multiple of 8 bytes. */
static void h_update(Hash *s, const uint8_t *p, size_t n) {
    s->n += n;
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t w;
        memcpy(&w, p + i, 8);
        h_word(s, w);
    }
    if (i < n) {
        uint64_t w = 0;
        memcpy(&w, p + i, n - i);
        h_word(s, w ^ 0xFF00000000000000ull);
    }
}

static uint64_t fmix(uint64_t k) {
    k ^= k >> 33;
    k *= 0xFF51AFD7ED558CCDull;
    k ^= k >> 33;
    k *= 0xC4CEB9FE1A85EC53ull;
    k ^= k >> 33;
    return k;
}

static void h_final(Hash *s, uint64_t out[2]) {
    out[0] = fmix(s->h[0] ^ s->n);
    out[1] = fmix(s->h[1] + s->n * 0x9E3779B97F4A7C15ull);
}

void dup_hash(const void *data, size_t n, uint64_t out[2]) {
    Hash s;
    h_init(&s);
    h_update(&s, data, n);
    h_final(&s, out);
}

/* ---- the files ----------------------------------------------------------------------------------------------- */

static PlatFile *open_read(Run *r, const wchar_t *path) {
    path_for_api(r->api, API_MAX, path);
    return plat_file_open(r->api, PLAT_OPEN_READ | PLAT_SHARE_READ | PLAT_SHARE_WRITE | PLAT_OPEN_SEQUENTIAL);
}

/* The hash of the first `limit` bytes (all bytes: UINT64_MAX). False when the file can not be read or the size
 * changed. */
static bool hash_file(Run *r, Cand *c, uint64_t limit, uint64_t out[2], uint64_t *done) {
    PlatFile *f = open_read(r, c->path);
    if (!f) return false;
    Hash s;
    h_init(&s);
    uint64_t got_all = 0, want = limit < c->size ? limit : c->size;
    bool ok = true;
    while (got_all < want) {
        if (stopped(r)) { ok = false; break; }
        uint64_t left = want - got_all;
        uint32_t ask = left < CHUNK ? (uint32_t)left : CHUNK, got = 0;
        if (!plat_file_read(f, r->a, ask, &got) || !got) { ok = false; break; }
        h_update(&s, r->a, got);
        got_all += got;
        if (done) *done += got;
    }
    plat_file_close(f);
    if (ok) h_final(&s, out);
    return ok;
}

/* 1: the same bytes, 0: different, -1: a file could not be read. */
static int same_bytes(Run *r, const Cand *x, const Cand *y, uint64_t *done) {
    PlatFile *fa = open_read(r, x->path), *fb = open_read(r, y->path);
    int res = -1;
    if (fa && fb) {
        for (;;) {
            if (stopped(r)) break;
            uint32_t ga = 0, gb = 0;
            if (!plat_file_read(fa, r->a, CHUNK, &ga) || !plat_file_read(fb, r->b, CHUNK, &gb)) break;
            if (ga != gb || memcmp(r->a, r->b, ga)) { res = 0; break; }
            if (!ga) { res = 1; break; }
            *done += ga;
        }
    }
    if (fa) plat_file_close(fa);
    if (fb) plat_file_close(fb);
    return res;
}

/* ---- the list ------------------------------------------------------------------------------------------------ */

typedef struct Cands { Cand *v; int n, cap; } Cands;

static bool cand_add(Cands *c, const wchar_t *dir, const wchar_t *name, uint64_t size, uint64_t time) {
    if (c->n == c->cap) {
        int nc = c->cap ? c->cap * 2 : 1024;
        Cand *nv = realloc(c->v, (size_t)nc * sizeof *nv);
        if (!nv) return false;
        c->v = nv;
        c->cap = nc;
    }
    size_t a = wcslen(dir), b = wcslen(name);
    wchar_t *p = malloc((a + b + 2) * sizeof *p);
    if (!p) return false;
    wmemcpy(p, dir, a);
    size_t k = a;
    if (k && p[k - 1] != PLAT_SEP) p[k++] = PLAT_SEP;
    wmemcpy(p + k, name, b + 1);
    Cand *e = &c->v[c->n++];
    memset(e, 0, sizeof *e);
    e->path = p;
    e->size = size;
    e->time = time;
    return true;
}

bool dupes_is_bin(const wchar_t *dir, const wchar_t *name) {
    size_t n = wcslen(dir);
    while (n && dir[n - 1] == PLAT_SEP) n--;
    /* the trash of the home folder on Linux */
    if (!wcscmp(name, L"Trash")) return n >= 13 && !wcsncmp(dir + n - 13, L"/.local/share", 13);
    if (_wcsicmp(name, L"$Recycle.Bin") && _wcsicmp(name, L"System Volume Information") && wcscmp(name, L".Trash") &&
        wcsncmp(name, L".Trash-", 7))
        return false;
    wchar_t root[1024];
    if (!plat_volume_root(dir, root, 1024)) return false;
    size_t m = wcslen(root);
    while (m && root[m - 1] == PLAT_SEP) m--;
    return n == m;
}

static bool walk(Run *r, const wchar_t *root, uint64_t min_size, Cands *out, bool *root_ok) {
    wchar_t **stack = NULL;
    int sn = 0, scap = 0;
    wchar_t *first = w_dup(root);
    if (!first) return false;
    stack = malloc(16 * sizeof *stack);
    if (!stack) { free(first); return false; }
    scap = 16;
    stack[sn++] = first;
    bool ok = true, top = true;
    while (sn && ok) {
        wchar_t *dir = stack[--sn];
        if (stopped(r)) { free(dir); continue; }
        path_for_api(r->api, API_MAX, dir);
        PlatDir *d = plat_dir_open(r->api, PLAT_DIR_LARGE_FETCH);
        if (!d) {
            if (!top) r->out->skipped++;
            top = false;
            free(dir);
            continue;
        }
        if (top) *root_ok = true;
        top = false;
        PlatDirEntry e;
        while (ok && plat_dir_next(d, &e)) {
            if (!wcscmp(e.name, L".") || !wcscmp(e.name, L"..")) continue;
            if ((e.attrs & PLAT_ATTR_REPARSE_POINT) && plat_reparse_is_name_surrogate(e.reparse_tag)) continue;
            if (e.attrs & PLAT_ATTR_DIRECTORY) {
                if (dupes_is_bin(dir, e.name)) continue;   /* a deleted copy must not be the copy that stays */
                size_t a = wcslen(dir), b = wcslen(e.name);
                wchar_t *p = malloc((a + b + 2) * sizeof *p);
                if (!p) { ok = false; break; }
                wmemcpy(p, dir, a);
                size_t k = a;
                if (k && p[k - 1] != PLAT_SEP) p[k++] = PLAT_SEP;
                wmemcpy(p + k, e.name, b + 1);
                if (sn == scap) {
                    wchar_t **ns = realloc(stack, (size_t)scap * 2 * sizeof *ns);
                    if (!ns) { free(p); ok = false; break; }
                    stack = ns;
                    scap *= 2;
                }
                stack[sn++] = p;
                continue;
            }
            r->out->scanned++;
            if (e.attrs & (PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_DATA_ACCESS | PLAT_ATTR_RECALL_ON_OPEN)) continue;
            if (e.size < min_size) continue;
            ok = cand_add(out, dir, e.name, e.size, e.written);
            report(r, DUP_LIST, r->out->scanned, 0, false);
        }
        plat_dir_close(d);
        free(dir);
    }
    while (sn) free(stack[--sn]);
    free(stack);
    return ok;
}

/* ---- the stages ---------------------------------------------------------------------------------------------- */

static int by_size(const void *a, const void *b) {
    const Cand *x = a, *y = b;
    return x->size < y->size ? 1 : x->size > y->size ? -1 : 0;   /* the largest first */
}

static int by_head(const void *a, const void *b) {
    const Cand *x = a, *y = b;
    if (x->gone != y->gone) return x->gone ? 1 : -1;
    if (x->head[0] != y->head[0]) return x->head[0] < y->head[0] ? -1 : 1;
    if (x->head[1] != y->head[1]) return x->head[1] < y->head[1] ? -1 : 1;
    return 0;
}

static int by_full(const void *a, const void *b) {
    const Cand *x = a, *y = b;
    if (x->gone != y->gone) return x->gone ? 1 : -1;
    if (x->full[0] != y->full[0]) return x->full[0] < y->full[0] ? -1 : 1;
    if (x->full[1] != y->full[1]) return x->full[1] < y->full[1] ? -1 : 1;
    return 0;
}

static int by_time(const void *a, const void *b) {
    const DupFile *x = a, *y = b;
    if (x->time != y->time) return x->time < y->time ? -1 : 1;
    return plat_path_cmp(x->path, y->path);
}

typedef struct Found { int *idx; int n; } Found;   /* the members of a group, indexes into the candidates */
typedef struct Groups { Found *v; int n, cap; } Groups;

static bool group_add(Groups *g, const int *idx, int n) {
    if (g->n == g->cap) {
        int nc = g->cap ? g->cap * 2 : 64;
        Found *nv = realloc(g->v, (size_t)nc * sizeof *nv);
        if (!nv) return false;
        g->v = nv;
        g->cap = nc;
    }
    int *copy = malloc((size_t)n * sizeof *copy);
    if (!copy) return false;
    memcpy(copy, idx, (size_t)n * sizeof *copy);
    g->v[g->n].idx = copy;
    g->v[g->n].n = n;
    g->n++;
    return true;
}

/* The last stage for files v[0..n) with the same full hash: byte compares against a first file of each cluster. */
static bool check(Run *r, Cand *v, int base, int n, Groups *g, uint64_t *done) {
    int *rep = malloc((size_t)n * sizeof *rep), *member = malloc((size_t)n * sizeof *member);
    int *cl = malloc((size_t)n * sizeof *cl);
    if (!rep || !member || !cl) { free(rep); free(member); free(cl); return false; }
    /* two names of one file count once */
    OpsId *ids = calloc((size_t)n, sizeof *ids);
    if (ids) {
        for (int i = 0; i < n; i++) {
            if (!ops_identity(v[base + i].path, &ids[i])) continue;
            for (int k = 0; k < i; k++)
                if (!v[base + k].gone && ops_same(ids[i], ids[k])) { v[base + i].gone = true; break; }
        }
        free(ids);
    }
    int reps = 0;
    for (int i = 0; i < n && !stopped(r); i++) {
        if (v[base + i].gone) { cl[i] = -1; continue; }
        cl[i] = -1;
        for (int k = 0; k < reps; k++) {
            int s = same_bytes(r, &v[base + rep[k]], &v[base + i], done);
            report(r, DUP_CHECK, *done, 0, false);
            if (s == 1) { cl[i] = k; break; }
            if (s < 0) break;
        }
        if (cl[i] < 0) { rep[reps] = i; cl[i] = reps; reps++; }
    }
    bool ok = true;
    for (int k = 0; ok && k < reps && !stopped(r); k++) {
        int m = 0;
        for (int i = 0; i < n; i++)
            if (cl[i] == k && !v[base + i].gone) member[m++] = base + i;
        if (m >= 2) ok = group_add(g, member, m);
    }
    free(rep);
    free(member);
    free(cl);
    return ok;
}

static void free_groups(Groups *g) {
    for (int i = 0; i < g->n; i++) free(g->v[i].idx);
    free(g->v);
}

typedef struct Order { int g; uint64_t waste; } Order;
static int by_waste(const void *a, const void *b) {
    const Order *x = a, *y = b;
    return x->waste < y->waste ? 1 : x->waste > y->waste ? -1 : (x->g - y->g);
}

bool dup_run(const wchar_t *const *roots, int nroots, uint64_t min_size, PlatAtomic *cancel,
             void (*progress)(int, uint64_t, uint64_t, void *), void *ctx, DupResult *out) {
    memset(out, 0, sizeof *out);
    if (min_size < 1) min_size = 1;
    Run r = { out, cancel, progress, ctx, 0, NULL, NULL, NULL };
    r.api = malloc(API_MAX * sizeof *r.api);
    r.a = malloc(CHUNK);
    r.b = malloc(CHUNK);
    Cands c = { 0 };
    Groups g = { 0 };
    bool ok = r.api && r.a && r.b, any_root = false;
    report(&r, DUP_LIST, 0, 0, true);
    for (int i = 0; ok && i < nroots; i++) {
        bool root_ok = false;
        ok = walk(&r, roots[i], min_size, &c, &root_ok);
        any_root = any_root || root_ok;
    }
    if (ok && !any_root) ok = false;
    if (ok && c.n) qsort(c.v, (size_t)c.n, sizeof *c.v, by_size);

    /* stage 1: the start of each file of a size that more than one file has */
    uint64_t head_total = 0, head_done = 0;
    for (int i = 0; ok && i < c.n;) {
        int j = i + 1;
        while (j < c.n && c.v[j].size == c.v[i].size) j++;
        if (j - i >= 2) head_total += (uint64_t)(j - i);
        i = j;
    }
    for (int i = 0; ok && i < c.n && !stopped(&r);) {
        int j = i + 1;
        while (j < c.n && c.v[j].size == c.v[i].size) j++;
        if (j - i < 2) { i = j; continue; }
        for (int k = i; k < j && !stopped(&r); k++) {
            if (!hash_file(&r, &c.v[k], HEAD, c.v[k].head, NULL)) {
                if (!stopped(&r)) out->skipped++;
                c.v[k].gone = true;
            }
            head_done++;
            report(&r, DUP_HEAD, head_done, head_total, false);
        }
        qsort(c.v + i, (size_t)(j - i), sizeof *c.v, by_head);
        /* stage 2: all bytes of files with the same start (files up to 64 KiB: the start is all of the file) */
        for (int a = i; ok && a < j && !stopped(&r);) {
            int b = a + 1;
            while (b < j && !c.v[a].gone && !c.v[b].gone && !by_head(&c.v[a], &c.v[b])) b++;
            if (c.v[a].gone || b - a < 2) { a = b; continue; }
            if (c.v[a].size > HEAD) {
                uint64_t done = 0;
                for (int k = a; k < b && !stopped(&r); k++) {
                    if (!hash_file(&r, &c.v[k], UINT64_MAX, c.v[k].full, &done)) {
                        if (!stopped(&r)) out->skipped++;
                        c.v[k].gone = true;
                    }
                    report(&r, DUP_FULL, done, c.v[a].size * (uint64_t)(b - a), false);
                }
            } else {
                for (int k = a; k < b; k++) memcpy(c.v[k].full, c.v[k].head, sizeof c.v[k].full);
            }
            qsort(c.v + a, (size_t)(b - a), sizeof *c.v, by_full);
            /* stage 3: the bytes */
            for (int x = a; ok && x < b && !stopped(&r);) {
                int y = x + 1;
                while (y < b && !c.v[x].gone && !c.v[y].gone && !by_full(&c.v[x], &c.v[y])) y++;
                if (!c.v[x].gone && y - x >= 2) {
                    uint64_t done = 0;
                    ok = check(&r, c.v, x, y - x, &g, &done);
                }
                x = y;
            }
            a = b;
        }
        i = j;
    }
    if (stopped(&r)) out->cancelled = true;

    /* the result: the groups, the largest waste first; in a group, the oldest file first */
    Order *order = ok && g.n ? malloc((size_t)g.n * sizeof *order) : NULL;
    int total = 0;
    for (int i = 0; i < g.n; i++) total += g.v[i].n;
    if (ok && g.n && order) {
        for (int i = 0; i < g.n; i++) {
            order[i].g = i;
            order[i].waste = c.v[g.v[i].idx[0]].size * (uint64_t)(g.v[i].n - 1);
        }
        qsort(order, (size_t)g.n, sizeof *order, by_waste);
        out->files = malloc((size_t)total * sizeof *out->files);
        out->groups = malloc((size_t)g.n * sizeof *out->groups);
        if (out->files && out->groups) {
            for (int k = 0; k < g.n; k++) {
                Found *f = &g.v[order[k].g];
                DupGroup *dg = &out->groups[out->ngroups++];
                dg->first = out->nfiles;
                dg->count = f->n;
                dg->size = c.v[f->idx[0]].size;
                for (int m = 0; m < f->n; m++) {
                    Cand *src = &c.v[f->idx[m]];
                    DupFile *df = &out->files[out->nfiles++];
                    df->path = src->path;
                    df->size = src->size;
                    df->time = src->time;
                    src->path = NULL;   /* the result owns it now */
                }
                qsort(out->files + dg->first, (size_t)dg->count, sizeof *out->files, by_time);
                out->waste += order[k].waste;
            }
        } else {
            ok = false;
        }
    } else if (g.n && !order) {
        ok = false;
    }
    free(order);
    for (int i = 0; i < c.n; i++) free(c.v[i].path);
    free(c.v);
    free_groups(&g);
    free(r.api);
    free(r.a);
    free(r.b);
    if (!ok) {
        bool cancelled = out->cancelled;
        dup_free(out);
        out->cancelled = cancelled;
        return cancelled && any_root;
    }
    report(&r, DUP_CHECK, 1, 1, true);
    return true;
}

void dup_free(DupResult *r) {
    for (int i = 0; i < r->nfiles; i++) free(r->files[i].path);
    free(r->files);
    free(r->groups);
    memset(r, 0, sizeof *r);
}
