/* compare.c: the compare of two folder trees and the plan of a sync. See compare.h. */
#include "compare.h"
#include "dupes.h"
#include <stdlib.h>
#include <string.h>
#include "util.h"
#include "plat/plat.h"

#define API_MAX 32768
#define TIME_TOLERANCE 20000000ull   /* 2 s in file time units (FAT disks keep times in 2 s steps) */
#define CHUNK (256 * 1024)

typedef struct Ent {
    wchar_t *name;
    uint32_t attrs;
    uint64_t size, time;
    bool link;
} Ent;

typedef struct Walk {
    const wchar_t *left, *right;
    uint32_t flags;
    PlatAtomic *cancel;
    void (*progress)(uint64_t, void *);
    void *ctx;
    uint64_t seen, last_report;
    CmpResult *out;
    uint8_t *buf_a, *buf_b;
    wchar_t *api;
    bool root_failed;     /* a root could not be listed */
} Walk;

static bool stopped(Walk *w) { return w->cancel && plat_atomic_get(w->cancel); }

static void report(Walk *w) {
    w->seen++;
    if (!w->progress) return;
    uint64_t now = now_ms();
    if (now - w->last_report >= 100) {
        w->last_report = now;
        w->progress(w->seen, w->ctx);
    }
}

/* root\rel (rel may be ""), heap. */
static wchar_t *join(const wchar_t *root, const wchar_t *rel) {
    size_t a = wcslen(root), b = rel ? wcslen(rel) : 0;
    wchar_t *p = malloc((a + b + 2) * sizeof *p);
    if (!p) return NULL;
    wmemcpy(p, root, a);
    size_t n = a;
    if (b) {
        if (n && p[n - 1] != PLAT_SEP) p[n++] = PLAT_SEP;
        wmemcpy(p + n, rel, b);
        n += b;
    }
    p[n] = 0;
    return p;
}

static int ent_cmp(const void *a, const void *b) { return plat_path_cmp(((const Ent *)a)->name, ((const Ent *)b)->name); }

static bool is_link(uint32_t attrs) { return (attrs & PLAT_ATTR_REPARSE_POINT) != 0; }

static bool is_cloud(uint32_t attrs) {
    return (attrs & (PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_DATA_ACCESS | PLAT_ATTR_RECALL_ON_OPEN)) != 0;
}

/* The items of a folder, sorted; NULL with *n = -1 when it can not be read in full: a part of a list would give a
 * mirror the wrong items to delete. A link or a junction (a name surrogate) has the mark `link`. The walk leaves
 * its name out on both sides, also when the other side has a real item with this name. */
static Ent *list(Walk *w, const wchar_t *dir, int *n) {
    *n = -1;
    path_for_api(w->api, API_MAX, dir);
    PlatDir *d = plat_dir_open(w->api, PLAT_DIR_LARGE_FETCH);
    if (!d) {
        /* Windows: the root of an empty volume. A folder that is gone gives a different error. */
        if (PLAT_ROOT_LEN > 1 && plat_last_error() == PLAT_ERR_FILE_NOT_FOUND) *n = 0;
        return NULL;
    }
    Ent *e = NULL;
    int count = 0, cap = 0;
    PlatDirEntry de;
    bool all = false;
    for (;;) {
        if (!plat_dir_next(d, &de)) { all = plat_last_error() == PLAT_ERR_NO_MORE_FILES; break; }
        if (!wcscmp(de.name, L".") || !wcscmp(de.name, L"..")) continue;
        if ((de.attrs & PLAT_ATTR_DIRECTORY) && dupes_is_bin(dir, de.name)) continue;   /* a mirror must not act on it */
        if (count == cap) {
            int nc = cap ? cap * 2 : 32;
            Ent *ne = realloc(e, (size_t)nc * sizeof *ne);
            if (!ne) break;
            e = ne;
            cap = nc;
        }
        e[count].name = w_dup(de.name);
        if (!e[count].name) break;
        e[count].attrs = de.attrs;
        e[count].size = (de.attrs & PLAT_ATTR_DIRECTORY) ? 0 : de.size;
        e[count].time = de.written;
        e[count].link = is_link(de.attrs) && plat_reparse_is_name_surrogate(de.reparse_tag);
        count++;
    }
    plat_dir_close(d);
    if (!all) {
        for (int i = 0; i < count; i++) free(e[i].name);
        free(e);
        return NULL;
    }
    if (count) qsort(e, (size_t)count, sizeof *e, ent_cmp);
    *n = count;
    return e;
}

static void free_list(Ent *e, int n) {
    for (int i = 0; i < n; i++) free(e[i].name);
    free(e);
}

/* 1: the same bytes, 0: different, -1: could not read (or stopped). */
static int same_bytes(Walk *w, const wchar_t *a, const wchar_t *b) {
    path_for_api(w->api, API_MAX, a);
    PlatFile *fa = plat_file_open(w->api, PLAT_OPEN_READ | PLAT_SHARE_READ | PLAT_SHARE_WRITE | PLAT_OPEN_SEQUENTIAL);
    path_for_api(w->api, API_MAX, b);
    PlatFile *fb = plat_file_open(w->api, PLAT_OPEN_READ | PLAT_SHARE_READ | PLAT_SHARE_WRITE | PLAT_OPEN_SEQUENTIAL);
    int r = -1;
    if (fa && fb) {
        for (;;) {
            if (stopped(w)) { r = -1; break; }
            uint32_t ga = 0, gb = 0;
            if (!plat_file_read(fa, w->buf_a, CHUNK, &ga) || !plat_file_read(fb, w->buf_b, CHUNK, &gb)) { r = -1; break; }
            if (ga != gb || memcmp(w->buf_a, w->buf_b, ga)) { r = 0; break; }
            if (!ga) { r = 1; break; }
        }
    }
    if (fa) plat_file_close(fa);
    if (fb) plat_file_close(fb);
    return r;
}

static bool add(Walk *w, const wchar_t *rel, const Ent *l, const Ent *r, CmpState st) {
    CmpResult *o = w->out;
    if (o->count == o->cap) {
        int nc = o->cap ? o->cap * 2 : 256;
        CmpItem *ni = realloc(o->items, (size_t)nc * sizeof *ni);
        if (!ni) return false;
        o->items = ni;
        o->cap = nc;
    }
    CmpItem *it = &o->items[o->count];
    memset(it, 0, sizeof *it);
    it->rel = w_dup(rel);
    if (!it->rel) return false;
    it->state = (uint8_t)st;
    if (l) { it->ldir = (l->attrs & PLAT_ATTR_DIRECTORY) != 0; it->lsize = l->size; it->ltime = l->time; }
    if (r) { it->rdir = (r->attrs & PLAT_ATTR_DIRECTORY) != 0; it->rsize = r->size; it->rtime = r->time; }
    it->action = (uint8_t)cmp_default(it, CMP_UPDATE_RIGHT);
    o->counts[st]++;
    o->count++;
    return true;
}

static CmpState by_time(uint64_t lt, uint64_t rt) {
    if (lt > rt + TIME_TOLERANCE) return CMP_LEFT_NEWER;
    if (rt > lt + TIME_TOLERANCE) return CMP_RIGHT_NEWER;
    return CMP_DIFFERENT;
}

static CmpState files(Walk *w, const wchar_t *rel, const Ent *l, const Ent *r) {
    bool near = l->time + TIME_TOLERANCE >= r->time && r->time + TIME_TOLERANCE >= l->time;
    if (l->size != r->size) return by_time(l->time, r->time);
    bool read = (w->flags & CMP_CONTENT) && !is_cloud(l->attrs) && !is_cloud(r->attrs);
    if (!read) return near ? CMP_SAME : by_time(l->time, r->time);
    wchar_t *a = join(w->left, rel), *b = join(w->right, rel);
    int same = a && b ? same_bytes(w, a, b) : -1;
    free(a);
    free(b);
    if (same == 1) return CMP_SAME;
    if (same == 0) return by_time(l->time, r->time);
    return near ? CMP_SAME : by_time(l->time, r->time);   /* not readable: size and time only */
}

static wchar_t *child(const wchar_t *rel, const wchar_t *name) {
    if (!rel[0]) return w_dup(name);
    size_t a = wcslen(rel), b = wcslen(name);
    wchar_t *p = malloc((a + b + 2) * sizeof *p);
    if (!p) return NULL;
    wmemcpy(p, rel, a);
    p[a] = PLAT_SEP;
    wmemcpy(p + a + 1, name, b + 1);
    return p;
}

/* Compares the folder rel on both sides. False when out of memory. */
static bool walk(Walk *w, const wchar_t *rel) {
    if (stopped(w)) { w->out->cancelled = true; return true; }
    wchar_t *ld = join(w->left, rel), *rd = join(w->right, rel);
    if (!ld || !rd) { free(ld); free(rd); return false; }
    int nl, nr;
    Ent *le = list(w, ld, &nl), *re = list(w, rd, &nr);
    free(ld);
    free(rd);
    bool ok = true;
    if (nl < 0 || nr < 0) {
        if (!rel[0]) w->root_failed = true;
        w->out->skipped++;
        if (le) free_list(le, nl);
        if (re) free_list(re, nr);
        return true;
    }
    int i = 0, j = 0;
    while (ok && (i < nl || j < nr) && !stopped(w)) {
        int c = i >= nl ? 1 : j >= nr ? -1 : plat_path_cmp(le[i].name, re[j].name);
        const Ent *l = c <= 0 ? &le[i] : NULL, *r = c >= 0 ? &re[j] : NULL;
        wchar_t *crel = child(rel, (l ? l : r)->name);
        if (!crel) { ok = false; break; }
        report(w);
        if ((l && l->link) || (r && r->link)) {
            /* not followed, and nothing acts on it */
        } else if (l && r) {
            bool dl = (l->attrs & PLAT_ATTR_DIRECTORY) != 0, dr = (r->attrs & PLAT_ATTR_DIRECTORY) != 0;
            if (dl && dr) ok = walk(w, crel);
            else if (dl != dr) ok = add(w, crel, l, r, CMP_TYPE);
            else ok = add(w, crel, l, r, files(w, crel, l, r));
        } else {
            ok = add(w, crel, l, r, l ? CMP_LEFT_ONLY : CMP_RIGHT_ONLY);
        }
        free(crel);
        if (c <= 0) i++;
        if (c >= 0) j++;
    }
    if (stopped(w)) w->out->cancelled = true;
    free_list(le, nl);
    free_list(re, nr);
    return ok;
}

bool cmp_run(const wchar_t *left, const wchar_t *right, uint32_t flags, PlatAtomic *cancel,
             void (*progress)(uint64_t, void *), void *ctx, CmpResult *out) {
    memset(out, 0, sizeof *out);
    Walk w = { left, right, flags, cancel, progress, ctx, 0, 0, out, NULL, NULL, NULL, false };
    w.api = malloc(API_MAX * sizeof *w.api);
    w.buf_a = malloc(CHUNK);
    w.buf_b = malloc(CHUNK);
    bool ok = false;
    if (w.api && w.buf_a && w.buf_b) {
        uint32_t la, ra;
        path_for_api(w.api, API_MAX, left);
        la = plat_attrs(w.api);
        path_for_api(w.api, API_MAX, right);
        ra = plat_attrs(w.api);
        if (la != PLAT_ATTR_INVALID && ra != PLAT_ATTR_INVALID && (la & ra & PLAT_ATTR_DIRECTORY)) {
            ok = walk(&w, L"") && !w.root_failed;
        }
    }
    free(w.api);
    free(w.buf_a);
    free(w.buf_b);
    if (!ok) cmp_free(out);
    if (progress) progress(w.seen, ctx);
    return ok;
}

void cmp_free(CmpResult *r) {
    for (int i = 0; i < r->count; i++) free(r->items[i].rel);
    free(r->items);
    memset(r, 0, sizeof *r);
}

CmpAction cmp_default(const CmpItem *it, CmpMode mode) {
    CmpState s = (CmpState)it->state;
    bool to_right = mode == CMP_UPDATE_RIGHT || mode == CMP_MIRROR_RIGHT;
    bool mirror = mode == CMP_MIRROR_RIGHT || mode == CMP_MIRROR_LEFT;
    if (mode == CMP_TWO_WAYS) {
        switch (s) {
        case CMP_LEFT_ONLY: case CMP_LEFT_NEWER: return CMP_TO_RIGHT;
        case CMP_RIGHT_ONLY: case CMP_RIGHT_NEWER: return CMP_TO_LEFT;
        default: return CMP_NONE;
        }
    }
    CmpState mine_only = to_right ? CMP_LEFT_ONLY : CMP_RIGHT_ONLY;
    CmpState theirs_only = to_right ? CMP_RIGHT_ONLY : CMP_LEFT_ONLY;
    CmpState mine_newer = to_right ? CMP_LEFT_NEWER : CMP_RIGHT_NEWER;
    CmpAction copy = to_right ? CMP_TO_RIGHT : CMP_TO_LEFT;
    if (s == mine_only || s == mine_newer) return copy;
    if (!mirror) return CMP_NONE;
    if (s == theirs_only) return to_right ? CMP_DEL_RIGHT : CMP_DEL_LEFT;
    if (s == CMP_SAME) return CMP_NONE;
    return copy;   /* mirror: theirs newer, different, type */
}

void cmp_set_mode(CmpResult *r, CmpMode mode) {
    for (int i = 0; i < r->count; i++) r->items[i].action = (uint8_t)cmp_default(&r->items[i], mode);
}

bool cmp_allowed(const CmpItem *it, CmpAction a) {
    bool l = it->state != CMP_RIGHT_ONLY, r = it->state != CMP_LEFT_ONLY;
    switch (a) {
    case CMP_NONE: return true;
    case CMP_TO_RIGHT: case CMP_DEL_LEFT: return l;
    case CMP_TO_LEFT: case CMP_DEL_RIGHT: return r;
    default: return false;
    }
}

/* The folder part and the name part of a path (heap). */
static bool split(const wchar_t *path, wchar_t **dir, wchar_t **name) {
    const wchar_t *leaf = path_leaf(path);
    size_t dn = (size_t)(leaf - path);
    while (dn > 0 && path[dn - 1] == PLAT_SEP) dn--;
    *name = w_dup(leaf);
    *dir = malloc((dn + 2) * sizeof **dir);
    if (!*name || !*dir) { free(*name); free(*dir); *name = *dir = NULL; return false; }
    wmemcpy(*dir, path, dn);
    (*dir)[dn] = 0;
    if (!dn && path[0] == PLAT_SEP) { (*dir)[0] = PLAT_SEP; (*dir)[1] = 0; }     /* "/" of Linux */
    if (PLAT_ROOT_LEN > 1 && dn == 2 && (*dir)[1] == L':') { (*dir)[2] = PLAT_SEP; (*dir)[3] = 0; }   /* "C:" is the root "C:\\" */
    return true;
}

bool cmp_plan(const CmpResult *r, const wchar_t *left, const wchar_t *right, CmpPlan *p) {
    memset(p, 0, sizeof *p);
    int copies = 0, recycles = 0;
    for (int i = 0; i < r->count; i++) {
        const CmpItem *it = &r->items[i];
        CmpAction a = (CmpAction)it->action;
        if (a == CMP_NONE || !cmp_allowed(it, a)) continue;
        if (a == CMP_DEL_RIGHT || a == CMP_DEL_LEFT) { recycles++; continue; }
        copies++;
        recycles++;   /* at most: the item that the copy replaces */
    }
    p->recycle = calloc((size_t)(recycles ? recycles : 1), sizeof *p->recycle);
    p->src = calloc((size_t)(copies ? copies : 1), sizeof *p->src);
    p->dst_dir = calloc((size_t)(copies ? copies : 1), sizeof *p->dst_dir);
    p->dst_name = calloc((size_t)(copies ? copies : 1), sizeof *p->dst_name);
    bool ok = p->recycle && p->src && p->dst_dir && p->dst_name;
    for (int i = 0; ok && i < r->count; i++) {
        const CmpItem *it = &r->items[i];
        CmpAction a = (CmpAction)it->action;
        if (a == CMP_NONE || !cmp_allowed(it, a)) continue;
        bool right_side = a == CMP_TO_RIGHT || a == CMP_DEL_RIGHT;
        const wchar_t *from_root = right_side ? left : right, *to_root = right_side ? right : left;
        if (a == CMP_DEL_RIGHT || a == CMP_DEL_LEFT) {
            ok = (p->recycle[p->n_recycle] = join(to_root, it->rel)) != NULL;
            if (ok) p->n_recycle++;
            p->deletes++;
            continue;
        }
        bool there = a == CMP_TO_RIGHT ? it->state != CMP_LEFT_ONLY : it->state != CMP_RIGHT_ONLY;
        wchar_t *dst = join(to_root, it->rel), *src = join(from_root, it->rel), *dir = NULL, *name = NULL;
        ok = dst && src && split(dst, &dir, &name);
        if (ok) {
            p->src[p->n_copy] = src;
            p->dst_dir[p->n_copy] = dir;
            p->dst_name[p->n_copy] = name;
            p->n_copy++;
            src = NULL;
            bool dir_item = a == CMP_TO_RIGHT ? it->ldir : it->rdir;
            if (!dir_item) p->copy_bytes += a == CMP_TO_RIGHT ? it->lsize : it->rsize;
            if (there) { p->recycle[p->n_recycle++] = dst; dst = NULL; }
        }
        free(dst);
        free(src);
    }
    if (!ok) cmp_plan_free(p);
    return ok;
}

void cmp_plan_free(CmpPlan *p) {
    for (int i = 0; i < p->n_recycle; i++) free(p->recycle[i]);
    for (int i = 0; i < p->n_copy; i++) { free(p->src[i]); free(p->dst_dir[i]); free(p->dst_name[i]); }
    free(p->recycle);
    free(p->src);
    free(p->dst_dir);
    free(p->dst_name);
    memset(p, 0, sizeof *p);
}
