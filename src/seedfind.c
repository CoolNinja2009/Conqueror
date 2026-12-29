/* seedfind.c: finds sources for files that can become seeds. See seedfind.h. */
#include "seedfind.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#include "arc.h"
#include "arctools.h"
#include "plat/plat_paths.h"
#include "plat/plat_time.h"
#include "seedsrc.h"
#include "util.h"

#define NO_BYTES (PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_OPEN | PLAT_ATTR_RECALL_ON_DATA_ACCESS)
#define NEAR_FILES 20000                   /* a folder near the file with more items than this is only looked at in part */
#define SLOW_NEAR 60                       /* archives that are no ZIP: each one needs a process */
#define SLOW_DEEP 300
#define SAMPLE 4096

#define STREAM (16ull << 20)               /* a compressed stream above this size comes last */
#define LATER 256

typedef struct Priv {
    int *slot, mask;                       /* the wants by size: index + 1 */
    int slow;                              /* so many more archives of the slow kind */
    uint64_t smallest;
    wchar_t **seen;                        /* the folders that the fast part looked at */
    int nseen;
    wchar_t *later[LATER];                 /* the large streams */
    int nlater;
    bool no_streams;                       /* leave the large streams of this folder to the deep part */
} Priv;

static bool stopped(const SeedFind *f) { return f->cancel && plat_atomic_get(f->cancel); }
static bool usable(const SeedWant *w) { return !w->no && !w->small; }

/* ---- the list of files --------------------------------------------------------------------------------------------------------------- */

static bool want_add(SeedWant **want, int *n, const wchar_t *path) {
    if (!(*n & (*n - 1))) {
        SeedWant *g = realloc(*want, (size_t)(*n ? *n * 2 : 1) * sizeof *g);
        if (!g) return false;
        *want = g;
    }
    SeedWant *w = &(*want)[*n];
    memset(w, 0, sizeof *w);
    w->needed_by = -1;
    wchar_t p[SEEDS_PATH];
    path_for_api(p, countof(p), path);
    w->path = w_dup(path);
    if (!w->path) return false;
    ++*n;
    if (!plat_path_info(p, true, &w->info)) { w->no = PLAT_SEED_NO_FILE; return true; }
    w->size = w->info.size;
    w->small = w->size < SEEDS_MIN_SIZE;
    if (!w->small) w->no = plat_seed_can(path);
    return true;
}

bool seedfind_list(SeedWant **want, int *n, const wchar_t *path, PlatAtomic *cancel) {
    wchar_t p[SEEDS_PATH];
    path_for_api(p, countof(p), path);
    const uint32_t a = plat_attrs(p);
    if (a == PLAT_ATTR_INVALID || !(a & PLAT_ATTR_DIRECTORY)) return want_add(want, n, path);
    PlatDir *d = plat_dir_open(p, PLAT_DIR_LARGE_FETCH);
    PlatDirEntry e;
    bool ok = true;
    while (ok && d && plat_dir_next(d, &e)) {
        wchar_t c[SEEDS_PATH];
        if (cancel && plat_atomic_get(cancel)) ok = false;
        if (!wcscmp(e.name, L".") || !wcscmp(e.name, L"..") || !path_join(c, countof(c), path, e.name)) continue;
        if (e.attrs & PLAT_ATTR_REPARSE_POINT && plat_reparse_is_name_surrogate(e.reparse_tag)) continue;
        if (e.attrs & PLAT_ATTR_DIRECTORY) { if (wcscmp(e.name, L".git")) ok = ok && seedfind_list(want, n, c, cancel); }
        else if (e.size >= SEEDS_MIN_SIZE && !(e.attrs & NO_BYTES)) ok = ok && want_add(want, n, c);
    }
    if (d) plat_dir_close(d);
    return ok;
}

void seedwants_free(SeedWant *w, int n) {
    for (int i = 0; w && i < n; i++) { free(w[i].path); seedsrc_clear(w[i].src, w[i].nsrc); }
    free(w);
}

uint64_t seedwants_gain(const SeedWant *w, int n, int *files) {
    uint64_t sum = 0;
    int k = 0;
    for (int i = 0; i < n; i++) if (usable(&w[i]) && w[i].nsrc && w[i].needed_by < 0) { sum += w[i].size; k++; }
    if (files) *files = k;
    return sum;
}

/* ---- candidates -------------------------------------------------------------------------------------------------------------------------- */

/* A lower number is better. A different drive keeps the file when the first drive breaks. */
static int rank_of(const SeedWant *w, const SeedSrc *s) {
    if (s->kind == SEED_LINK) return 8;
    wchar_t root[1024];
    const bool fixed = plat_drive_root(s->place, root, countof(root)) && plat_drive_type(root) == PLAT_DRIVE_FIXED;
    return (s->kind == SEED_ARCHIVE) + (fixed ? s->file.volume != w->info.volume ? 0 : 2 : 5);
}

static bool add_source(SeedWant *w, SeedSrc *s) {        /* takes the strings of s */
    if (s->kind != SEED_LINK && !seedsrc_lasts(s->place, w->path)) { seedsrc_clear(s, 1); return false; }
    for (int i = 0; i < w->nsrc; i++)
        if (w->src[i].kind == s->kind && seeds_same_path(w->src[i].place, s->place)) { seedsrc_clear(s, 1); return false; }
    int at = 0;
    const int r = rank_of(w, s);
    while (at < w->nsrc && rank_of(w, &w->src[at]) <= r) at++;
    if (at == SEEDS_SOURCES) { seedsrc_clear(s, 1); return false; }
    if (w->nsrc == SEEDS_SOURCES) seedsrc_clear(&w->src[--w->nsrc], 1);
    memmove(&w->src[at + 1], &w->src[at], (size_t)(w->nsrc - at) * sizeof *s);
    w->src[at] = *s;
    w->nsrc++;
    return true;
}

bool seedfind_link(SeedWant *w, const char *url) {
    if (!seedsrc_link_ok(url)) return false;
    SeedSrc s = { .kind = SEED_LINK, .place = w_dup_u8(url), .file.size = w->size };
    return s.place && add_source(w, &s);
}

/* The bytes at the start, in the middle and at the end are the same. */
static bool samples_match(const wchar_t *a, const wchar_t *b, uint64_t size) {
    wchar_t p[SEEDS_PATH], q[SEEDS_PATH];
    path_for_api(p, countof(p), a);
    path_for_api(q, countof(q), b);
    PlatFile *f = plat_file_open(p, PLAT_OPEN_READ | PLAT_SHARE_READ | PLAT_SHARE_WRITE | PLAT_SHARE_DELETE);
    PlatFile *g = f ? plat_file_open(q, PLAT_OPEN_READ | PLAT_SHARE_READ | PLAT_SHARE_WRITE | PLAT_SHARE_DELETE) : NULL;
    bool same = g != NULL;
    for (int i = 0; same && i < 3; i++) {
        uint8_t x[SAMPLE], y[SAMPLE];
        uint32_t m = 0, n = 0;
        const uint64_t at = i == 0 ? 0 : i == 1 ? size / 2 : size > SAMPLE ? size - SAMPLE : 0;
        same = plat_file_read_at(f, at, x, SAMPLE, &m) && plat_file_read_at(g, at, y, SAMPLE, &n) && m == n && m && !memcmp(x, y, m);
    }
    if (f) plat_file_close(f);
    if (g) plat_file_close(g);
    return same;
}

static void look_at_file(SeedFind *f, const wchar_t *path, uint64_t size) {
    const Priv *p = f->priv;
    for (int h = (int)((size * 0x9E3779B97F4A7C15ull) >> 40) & p->mask; p->slot[h]; h = (h + 1) & p->mask) {
        SeedWant *w = &f->want[p->slot[h] - 1];
        if (w->size != size || seeds_same_path(w->path, path)) continue;
        SeedSrc s = { .kind = SEED_COPY, .place = w_dup(path) };
        if (s.place && seedsrc_identify(&s) && !plat_same_file(&s.file, &w->info) && samples_match(w->path, path, size)) add_source(w, &s);
        else seedsrc_clear(&s, 1);
    }
}

/* The last part of a path in an archive. */
static const wchar_t *leaf_of(const wchar_t *item) {
    const wchar_t *l = item;
    for (const wchar_t *c = item; *c; c++) if (*c == PLAT_SEP || *c == L'/') l = c + 1;
    return l;
}

static void look_at_item(SeedFind *f, const wchar_t *archive, const PlatFileInfo *info, const wchar_t *item, uint64_t size) {
    const Priv *p = f->priv;
    for (int h = (int)((size * 0x9E3779B97F4A7C15ull) >> 40) & p->mask; p->slot[h]; h = (h + 1) & p->mask) {
        SeedWant *w = &f->want[p->slot[h] - 1];
        /* the name decides, because the size alone can be the same by chance (pictures of a camera, parts of a disk image) */
        if (w->size != size || !seeds_same_path(leaf_of(item), path_leaf(w->path)) || seeds_same_path(w->path, archive)) continue;
        SeedSrc s = { .kind = SEED_ARCHIVE, .place = w_dup(archive), .item = w_dup(item), .file = *info };
        if (s.place && s.item) add_source(w, &s);
        else seedsrc_clear(&s, 1);
    }
}

/* A compressed stream has no list of its items: the list needs all its bytes. */
static bool is_stream(const wchar_t *path) {
    static const wchar_t *const ext[] = { L".xz", L".gz", L".bz2", L".zst", L".lzma", L".tgz", L".txz", L".tbz2", L".tzst" };
    const size_t n = wcslen(path);
    for (int i = 0; i < countof(ext); i++) { const size_t k = wcslen(ext[i]); if (n > k && !_wcsicmp(path + n - k, ext[i])) return true; }
    return false;
}

static void look_in_archive(SeedFind *f, const wchar_t *path) {
    Priv *p = f->priv;
    SeedSrc a = { .kind = SEED_ARCHIVE, .place = (wchar_t *)(uintptr_t)path };
    if (!seedsrc_identify(&a)) return;
    SeedZip *z = arc_is_zip_ext(path) ? seedzip_open(path) : NULL;
    if (z) {
        SeedZipItem it;
        for (int i = 0, n = seedzip_count(z); i < n && !stopped(f); i++)
            if (seedzip_item(z, i, &it) && !it.encrypted && it.size >= p->smallest) look_at_item(f, path, &a.file, it.name, it.size);
        seedzip_close(z);
        return;
    }
    if (p->slow-- <= 0) return;
    ArcJob *j = arc_start(&(ArcRequest){ .op = ARC_OP_LIST, .archive = path }, NULL, NULL);
    ArcResult r;
    ArcQuestion q;
    while (!arc_finished(j, &r)) {
        if (arc_question(j, &q)) arc_answer_password(j, NULL);
        if (stopped(f)) arc_cancel(j);
        plat_sleep(5);
    }
    int n = 0;
    const ArcEntry *e = arc_items(j, &n);
    for (int i = 0; i < n; i++) if (!e[i].is_dir && !e[i].encrypted && e[i].size >= p->smallest) look_at_item(f, path, &a.file, e[i].path, e[i].size);
    arc_free(j);
}

/* ---- folders ------------------------------------------------------------------------------------------------------------------------------- */

static bool skipped(const SeedFind *f, const wchar_t *path, const wchar_t *name) {
    static const wchar_t *const no[] = { L"$Recycle.Bin", L"System Volume Information", L".Trash", L".git", L"node_modules", L"WinSxS", L"Windows",
                                         L"proc", L"sys", L"dev", L"run", L"WindowsApps" };
    for (int i = 0; i < countof(no); i++) if (seeds_same_path(name, no[i])) return true;
    return (f->skip && seeds_same_path(path, f->skip)) || !wcsncmp(name, L".Trash-", 7) || !wcsncmp(name, L".conqueror-seeds", 16);
}

/* Looks at the items of dir, and below it when deep. */
static void look_in(SeedFind *f, const wchar_t *dir, int deep, bool archives) {
    Priv *p = f->priv;
    wchar_t api[SEEDS_PATH], c[SEEDS_PATH];
    path_for_api(api, countof(api), dir);
    PlatDir *d = plat_dir_open(api, PLAT_DIR_LARGE_FETCH);
    PlatDirEntry e;
    wchar_t **sub = NULL;
    int nsub = 0, seen = 0;
    while (d && !stopped(f) && plat_dir_next(d, &e)) {
        if (!wcscmp(e.name, L".") || !wcscmp(e.name, L"..")) continue;
        if (!deep && ++seen > NEAR_FILES) break;
        if ((e.attrs & PLAT_ATTR_REPARSE_POINT) && plat_reparse_is_name_surrogate(e.reparse_tag)) continue;
        if (e.attrs & PLAT_ATTR_DIRECTORY) {
            if (!deep || !path_join(c, countof(c), dir, e.name) || skipped(f, c, e.name)) continue;
            if (!(nsub & (nsub - 1))) { wchar_t **g = realloc(sub, (size_t)(nsub ? nsub * 2 : 1) * sizeof *g); if (!g) break; sub = g; }
            if ((sub[nsub] = w_dup(c)) != NULL) nsub++;
            continue;
        }
        plat_atomic_inc(&f->looked);
        if (e.attrs & NO_BYTES) continue;
        const bool arc = archives && e.size > 1024 && arc_is_archive_ext(e.name);
        if ((!arc && e.size < p->smallest) || !path_join(c, countof(c), dir, e.name)) continue;
        if (e.size >= p->smallest) look_at_file(f, c, e.size);
        if (arc && !(e.size > STREAM && is_stream(c))) look_in_archive(f, c);
        else if (arc && !p->no_streams && p->nlater < LATER && (p->later[p->nlater] = w_dup(c)) != NULL) p->nlater++;
    }
    if (d) plat_dir_close(d);
    for (int i = 0; i < nsub; i++) { if (!stopped(f)) look_in(f, sub[i], deep, archives); free(sub[i]); }
    free(sub);
}

static bool begin(SeedFind *f, int slow) {
    Priv *p = calloc(1, sizeof *p);
    if (!p) return false;
    int cap = 64;
    while (cap < f->n * 2 + 2) cap *= 2;
    p->mask = cap - 1;
    p->slot = calloc((size_t)cap, sizeof *p->slot);
    p->slow = slow;
    p->smallest = UINT64_MAX;
    f->priv = p;
    if (!p->slot) { free(p); f->priv = NULL; return false; }
    for (int i = 0; i < f->n; i++) {
        const SeedWant *w = &f->want[i];
        if (!usable(w)) continue;
        if (w->size < p->smallest) p->smallest = w->size;
        int h = (int)((w->size * 0x9E3779B97F4A7C15ull) >> 40) & p->mask;
        while (p->slot[h]) h = (h + 1) & p->mask;
        p->slot[h] = i + 1;
    }
    return p->smallest != UINT64_MAX;
}

/* The file of the list that a source is, -1 when the list does not have it. */
static int in_list(const SeedFind *f, int me, const SeedSrc *s) {
    for (int m = 0; s->kind != SEED_LINK && m < f->n; m++) if (m != me && f->want[m].size == s->file.size && seeds_same_path(f->want[m].path, s->place)) return m;
    return -1;
}
static void drop(SeedWant *w, int k) {
    seedsrc_clear(&w->src[k], 1);
    memmove(&w->src[k], &w->src[k + 1], (size_t)(w->nsrc - k - 1) * sizeof *w->src);
    w->nsrc--;
}

/* A file that is the source of another file of the list keeps its bytes. */
static void end(SeedFind *f) {
    Priv *p = f->priv;
    f->priv = NULL;
    if (p) { for (int i = 0; i < p->nseen; i++) free(p->seen[i]); free(p->seen); free(p->slot); free(p); }
    for (int i = 0; i < f->n; i++) f->want[i].needed_by = -1;
    /* the sources outside the list first: these files can go without a question */
    for (int i = 0; i < f->n; i++) {
        SeedWant *w = &f->want[i];
        bool outside = false;
        for (int k = 0; k < w->nsrc; k++) outside |= in_list(f, i, &w->src[k]) < 0;
        for (int k = 0; outside && k < w->nsrc;) if (in_list(f, i, &w->src[k]) >= 0) drop(w, k); else k++;
    }
    for (int i = 0; i < f->n; i++) {
        SeedWant *w = &f->want[i];
        const int j = usable(w) && w->nsrc ? in_list(f, i, &w->src[0]) : -1;
        if (j < 0 || w->needed_by >= 0) continue;
        const SeedWant *o = &f->want[j];
        const int m = o->nsrc ? in_list(f, j, &o->src[0]) : -1;
        if (o->needed_by < 0 && usable(o) && o->nsrc && (m < 0 || f->want[m].needed_by >= 0)) {
            /* the other file becomes a seed itself, and it has the same bytes: its sources are good for this one too */
            while (w->nsrc) drop(w, 0);
            for (int k = 0; k < o->nsrc; k++) {
                const int s = in_list(f, j, &o->src[k]);
                SeedSrc c;
                if ((s < 0 || f->want[s].needed_by >= 0) && seedsrc_copy(&c, &o->src[k])) add_source(w, &c);   /* not a file that can lose its bytes */
            }
        } else {
            /* only files of the list have these bytes: one of them stays */
            for (int k = w->nsrc - 1; k > 0; k--) drop(w, k);
            f->want[j].needed_by = i;
        }
    }
}

/* The large streams, only while a file has no source. */
static void look_later(SeedFind *f) {
    Priv *p = f->priv;
    for (int k = 0; k < p->nlater; k++) {
        bool open = false;
        for (int i = 0; i < f->n && !open; i++) open = usable(&f->want[i]) && !f->want[i].nsrc;
        if (open && !stopped(f)) look_in_archive(f, p->later[k]);
        free(p->later[k]);
    }
    p->nlater = 0;
}

static void near_dir(SeedFind *f, const wchar_t *dir) {
    Priv *p = f->priv;
    for (int i = 0; i < p->nseen; i++) if (seeds_same_path(p->seen[i], dir)) return;
    if (!(p->nseen & (p->nseen - 1))) { wchar_t **g = realloc(p->seen, (size_t)(p->nseen ? p->nseen * 2 : 1) * sizeof *g); if (!g) return; p->seen = g; }
    if ((p->seen[p->nseen] = w_dup(dir)) != NULL) p->nseen++;
    look_in(f, dir, 0, true);
}

void seedfind_near(SeedFind *f) {
    if (begin(f, SLOW_NEAR)) {
        wchar_t dir[SEEDS_PATH];
        for (int up = 0; up < 3; up++)                              /* the folder of each file, then the two folders above it */
            for (int i = 0; i < f->n && !stopped(f); i++) {
                if (!usable(&f->want[i])) continue;
                wcsncpy(dir, f->want[i].path, countof(dir) - 1);
                dir[countof(dir) - 1] = 0;
                bool ok = true;
                for (int k = 0; ok && k <= up; k++) { wchar_t to[SEEDS_PATH]; ok = path_parent(dir, to, countof(to)); if (ok) wcscpy(dir, to); }
                if (ok) near_dir(f, dir);
            }
        wchar_t *down = plat_known_folder(PLAT_FOLDER_DOWNLOADS, PLAT_KNOWN_DONT_VERIFY);
        ((Priv *)f->priv)->no_streams = true;                       /* the user waits, and a list of such a file takes many seconds */
        if (down && !stopped(f)) near_dir(f, down);
        ((Priv *)f->priv)->no_streams = false;
        free(down);
        for (int i = 0; i < f->nplaces && !stopped(f); i++) look_in(f, f->places[i], 1, true);
        for (int i = 0; i < f->n && !stopped(f); i++) {
            char url[4096], page[4096], link[4096], leaf[1024];
            SeedWant *w = &f->want[i];
            if (!usable(w) || !plat_seed_origin(w->path, url, page, sizeof url)) continue;
            u8_from_w(leaf, sizeof leaf, path_leaf(w->path), -1);
            if (seedsrc_link_from(url, page, leaf, link, sizeof link)) seedfind_link(w, link);
        }
        look_later(f);
    }
    end(f);
}

void seedfind_deep(SeedFind *f) {
    if (begin(f, SLOW_DEEP)) {
        enum { MAX = 32 };
        wchar_t *roots = malloc(MAX * 1024 * sizeof *roots);
        const int n = roots ? plat_drive_roots(roots, 1024, MAX) : 0;
        for (int i = 0; i < n && !stopped(f); i++) {
            const PlatDriveType t = plat_drive_type(roots + (size_t)i * 1024);
            if (t == PLAT_DRIVE_FIXED || t == PLAT_DRIVE_REMOVABLE) look_in(f, roots + (size_t)i * 1024, 1, true);
        }
        free(roots);
        for (int i = 0; i < f->nplaces && !stopped(f); i++) look_in(f, f->places[i], 1, true);
        look_later(f);
    }
    end(f);
}
