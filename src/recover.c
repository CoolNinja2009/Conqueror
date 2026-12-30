/* recover.c: the Recycle Bin list, previous versions and the cloud state of an item (recover.h). */
#include "recover.h"
#include "util.h"
#include "plat/plat.h"
#include "plat/plat_paths.h"
#include "plat/plat_safety.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RB_INFO_MAX (28 + 32768 * 2)   /* the largest version 2 record */

static void free_strings(wchar_t **list, int n) {
    for (int i = 0; i < n; i++) free(list[i]);
    free(list);
}

static uint64_t get64(const uint8_t *p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = v << 8 | p[i];
    return v;
}

static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static void put64(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; i++) { p[i] = (uint8_t)v; v >>= 8; }
}

/* ---- the Recycle Bin ------------------------------------------------------------------------------------------- */

bool rb_parse_info(const void *data, size_t n, wchar_t *original, int cap, uint64_t *size, uint64_t *deleted) {
    const uint8_t *b = data;
    if (!b || n < 24 || cap < 2) return false;
    uint64_t version = get64(b);
    size_t chars, at;
    if (version == 1) {
        if (n < 24 + 520) return false;
        chars = 260;
        at = 24;
    } else if (version == 2) {
        if (n < 28) return false;
        chars = get32(b + 24);
        at = 28;
        if (!chars || chars > 32768 || n < at + chars * 2) return false;
    } else {
        return false;
    }
    size_t k = 0;
    while (k < chars) {
        wchar_t c = (wchar_t)(b[at + 2 * k] | b[at + 2 * k + 1] << 8);
        if (!c) break;
        if (k + 1 >= (size_t)cap) return false;   /* the path is longer than the buffer */
        original[k++] = c;
    }
    original[k] = 0;
    if (!k) return false;
    if (size) *size = get64(b + 8);
    if (deleted) *deleted = get64(b + 16);
    return true;
}

size_t rb_make_info(void *out, size_t cap, const wchar_t *original, uint64_t size, uint64_t deleted) {
    size_t chars = wcslen(original) + 1, n = 28 + chars * 2;
    if (n > cap) return 0;
    uint8_t *b = out;
    put64(b, 2);
    put64(b + 8, size);
    put64(b + 16, deleted);
    b[24] = (uint8_t)chars;
    b[25] = (uint8_t)(chars >> 8);
    b[26] = (uint8_t)(chars >> 16);
    b[27] = (uint8_t)(chars >> 24);
    for (size_t i = 0; i < chars; i++) {
        b[28 + 2 * i] = (uint8_t)original[i];
        b[28 + 2 * i + 1] = (uint8_t)(original[i] >> 8);
    }
    return n;
}

bool rb_under(const wchar_t *path, const wchar_t *folder) {
    size_t n = wcslen(folder);
    while (n > PLAT_ROOT_LEN && plat_is_sep(folder[n - 1])) n--;
    if (!n || plat_path_ncmp(path, folder, n)) return false;
    return !path[n] || path[n] == PLAT_SEP || folder[n - 1] == PLAT_SEP;
}

static bool rb_add(RbList *l, int *cap, const RbItem *it) {
    if (l->count == *cap) {
        int nc = *cap ? *cap * 2 : 64;
        RbItem *p = realloc(l->items, (size_t)nc * sizeof *p);
        if (!p) return false;
        l->items = p;
        *cap = nc;
    }
    l->items[l->count++] = *it;
    return true;
}

static int by_deleted(const void *a, const void *b) {
    const RbItem *x = a, *y = b;
    if (x->deleted != y->deleted) return x->deleted < y->deleted ? 1 : -1;
    return plat_path_cmp(x->original, y->original);
}

/* Reads a whole small file. NULL when it cannot, or when it is larger than max. */
static uint8_t *read_small(const wchar_t *path, size_t max, size_t *n) {
    PlatFile *f = plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    if (!f) return NULL;
    uint64_t sz = 0;
    uint8_t *buf = NULL;
    if (plat_file_size(f, &sz) && sz <= max && (buf = malloc(sz ? (size_t)sz : 1)) != NULL) {
        if (!plat_file_read_all(f, buf, (size_t)sz)) { free(buf); buf = NULL; }
        else *n = (size_t)sz;
    }
    plat_file_close(f);
    return buf;
}

typedef struct RbTake { RbList *out; int *cap; const wchar_t *under; bool failed; } RbTake;

/* One item of a trash that the system reads (plat_recycle_list). */
static bool rb_take(void *user, const PlatRecycled *r) {
    RbTake *t = user;
    if (t->under && !rb_under(r->original, t->under)) return true;
    RbItem it = { w_dup(r->recycled), w_dup(r->original), r->size, r->deleted, r->dir };
    if (it.recycled && it.original && rb_add(t->out, t->cap, &it)) return true;
    free(it.recycled);
    free(it.original);
    t->failed = true;
    return false;
}

int rb_list_bins(const wchar_t *const *bins, int nbins, const wchar_t *under, RbList *out) {
    memset(out, 0, sizeof *out);
    int cap = 0;
    wchar_t *orig = malloc(32769 * sizeof *orig);
    if (!orig) return -1;
    for (int b = 0; b < nbins; b++) {
        RbTake take = { out, &cap, under, false };
        int read = plat_recycle_list(bins[b], rb_take, &take);
        if (take.failed) { rb_free(out); free(orig); return -1; }
        if (read >= 0) continue;
        PlatDir *d = plat_dir_open(bins[b], 0);
        if (!d) continue;
        PlatDirEntry e;
        while (plat_dir_next(d, &e)) {
            if (wcsncmp(e.name, L"$I", 2) || !e.name[2] || (e.attrs & PLAT_ATTR_DIRECTORY)) continue;
            wchar_t info[PLAT_PATH_MAX], rec[PLAT_PATH_MAX], name[PLAT_PATH_MAX];
            if (!path_join(info, PLAT_PATH_MAX, bins[b], e.name)) continue;
            wcscpy(name, e.name);
            name[1] = L'R';
            if (!path_join(rec, PLAT_PATH_MAX, bins[b], name)) continue;
            PlatStat st;
            if (!plat_stat(rec, &st)) continue;   /* a record with no item (it was deleted for good) */
            size_t n = 0;
            uint8_t *data = read_small(info, RB_INFO_MAX, &n);
            if (!data) continue;
            RbItem it = { 0 };
            bool ok = rb_parse_info(data, n, orig, 32769, &it.size, &it.deleted);
            free(data);
            if (!ok || (under && !rb_under(orig, under))) continue;
            it.dir = (st.attrs & PLAT_ATTR_DIRECTORY) != 0;
            it.recycled = w_dup(rec);
            it.original = w_dup(orig);
            if (!it.recycled || !it.original || !rb_add(out, &cap, &it)) {
                free(it.recycled);
                free(it.original);
                plat_dir_close(d);
                rb_free(out);
                free(orig);
                return -1;
            }
        }
        plat_dir_close(d);
    }
    free(orig);
    if (out->count > 1) qsort(out->items, (size_t)out->count, sizeof *out->items, by_deleted);
    return out->count;
}

int rb_list(const wchar_t *under, RbList *out) {
    PlatChar **bins = NULL;
    int n = plat_recycle_bins(&bins);
    int r = rb_list_bins((const wchar_t *const *)bins, n, under, out);
    free_strings(bins, n);
    return r;
}

void rb_free(RbList *l) {
    for (int i = 0; l->items && i < l->count; i++) {
        free(l->items[i].recycled);
        free(l->items[i].original);
    }
    free(l->items);
    memset(l, 0, sizeof *l);
}

/* ---- previous versions --------------------------------------------------------------------------------------- */

/* Days from 1601-01-01 to the date (the proleptic Gregorian calendar). */
static int64_t days_since_1601(int y, int m, int d) {
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 584694;   /* 719468 to 1970-01-01, less the 134774 days from 1601 to 1970 */
}

static bool digits(const wchar_t *s, int n, int *v) {
    *v = 0;
    for (int i = 0; i < n; i++) {
        if (s[i] < L'0' || s[i] > L'9') return false;
        *v = *v * 10 + (s[i] - L'0');
    }
    return true;
}

bool ver_fh_name(const wchar_t *name, wchar_t *item, int cap, uint64_t *when) {
    /* " (2026_12_18 10_00_00 UTC)": 26 characters */
    static const int L = 26;
    const wchar_t *dot = wcsrchr(name, L'.');
    size_t len = wcslen(name);
    const wchar_t *end = name + len;
    const wchar_t *ext = end;
    for (const wchar_t *p = name; p + L <= end; p++) {
        if (p[0] != L' ' || p[1] != L'(' || wcsncmp(p + 21, L" UTC)", 5)) continue;
        if (p + L != end && p + L != dot) continue;
        ext = p + L;
        int y, mo, d, h, mi, s;
        const wchar_t *t = p + 2;
        if (!digits(t, 4, &y) || t[4] != L'_' || !digits(t + 5, 2, &mo) || t[7] != L'_' || !digits(t + 8, 2, &d) ||
            t[10] != L' ' || !digits(t + 11, 2, &h) || t[13] != L'_' || !digits(t + 14, 2, &mi) || t[16] != L'_' ||
            !digits(t + 17, 2, &s))
            continue;
        if (mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59 || s > 60 || y < 1601) continue;
        size_t base = (size_t)(p - name), rest = (size_t)(end - ext);
        if (!base || base + rest + 1 > (size_t)cap) return false;
        memcpy(item, name, base * sizeof *item);
        memcpy(item + base, ext, rest * sizeof *item);
        item[base + rest] = 0;
        if (when)
            *when = (uint64_t)((days_since_1601(y, mo, d) * 86400 + h * 3600 + mi * 60 + s)) * 10000000ull;
        return true;
    }
    return false;
}

static bool ver_add(VerList *l, int *cap, const VerItem *it) {
    if (l->count == *cap) {
        int nc = *cap ? *cap * 2 : 16;
        VerItem *p = realloc(l->items, (size_t)nc * sizeof *p);
        if (!p) return false;
        l->items = p;
        *cap = nc;
    }
    l->items[l->count++] = *it;
    return true;
}

static int by_time(const void *a, const void *b) {
    const VerItem *x = a, *y = b;
    if (x->time != y->time) return x->time < y->time ? 1 : -1;
    if (x->taken != y->taken) return x->taken < y->taken ? 1 : -1;
    return (int)x->source - (int)y->source;
}

/* The part of path below the volume root, or NULL when path is not on that volume. */
static const wchar_t *below_volume(const wchar_t *path, const wchar_t *volume) {
    if (!wcsncmp(path, L"\\\\?\\", 4) && path[4] && path[5] == L':') path += 4;
    size_t n = wcslen(volume);
    if (!n || plat_path_ncmp(path, volume, n)) return NULL;
    const wchar_t *rel = path + n;
    while (*rel == PLAT_SEP) rel++;
    return rel;
}

int ver_list_roots(const wchar_t *path, const wchar_t *volume, const wchar_t *const *roots, int nroots,
                   const wchar_t *fh_data, VerList *out) {
    memset(out, 0, sizeof *out);
    int cap = 0;
    const wchar_t *rel = below_volume(path, volume);
    if (!rel || !*rel) return 0;   /* not on the volume, or the volume root itself */
    PlatStat now;
    bool have_now = plat_stat(path, &now);
    for (int r = 0; r < nroots; r++) {
        wchar_t p[1024];                                                    /* a root is about 50 characters longer than "C:\" */
        PlatStat st;
        if (!path_join(p, countof(p), roots[r], rel) || !plat_stat(p, &st)) continue;
        VerItem it = { .time = st.written, .size = st.size, .dir = (st.attrs & PLAT_ATTR_DIRECTORY) != 0,
                       .source = VER_SNAPSHOT };
        if (it.dir) it.size = 0;
        if (!(it.path = w_dup(p)) || !ver_add(out, &cap, &it)) { free(it.path); ver_free(out); return -1; }
    }
    /* File History: "<data>\C\a\report (2026_12_18 10_00_00 UTC).docx" for C:\a\report.docx (files only) */
    if (fh_data && fh_data[0] && volume[0] && volume[1] == L':' && !(have_now && (now.attrs & PLAT_ATTR_DIRECTORY))) {
        wchar_t dir[PLAT_PATH_MAX], drive[2] = { volume[0], 0 }, parent_rel[PLAT_PATH_MAX];
        const wchar_t *leaf = path_leaf(path);
        /* the folder of the item, below the volume root */
        size_t rl = wcslen(rel), ll = wcslen(leaf);
        size_t keep = rl > ll ? rl - ll : 0;
        while (keep && rel[keep - 1] == PLAT_SEP) keep--;
        if (keep < PLAT_PATH_MAX) {
            memcpy(parent_rel, rel, keep * sizeof *parent_rel);
            parent_rel[keep] = 0;
            if (path_join(dir, PLAT_PATH_MAX, fh_data, drive) && (!keep || path_join(dir, PLAT_PATH_MAX, dir, parent_rel))) {
                PlatDir *d = plat_dir_open(dir, 0);
                PlatDirEntry e;
                while (d && plat_dir_next(d, &e)) {
                    wchar_t item[PLAT_PATH_MAX], p[PLAT_PATH_MAX];
                    uint64_t when = 0;
                    if ((e.attrs & PLAT_ATTR_DIRECTORY) || !ver_fh_name(e.name, item, PLAT_PATH_MAX, &when)) continue;
                    if (plat_path_cmp(item, leaf) || !path_join(p, PLAT_PATH_MAX, dir, e.name)) continue;
                    VerItem it = { .time = e.written, .size = e.size, .taken = when, .source = VER_FILE_HISTORY };
                    if (!(it.path = w_dup(p)) || !ver_add(out, &cap, &it)) {
                        free(it.path);
                        plat_dir_close(d);
                        ver_free(out);
                        return -1;
                    }
                }
                if (d) plat_dir_close(d);
            }
        }
    }
    if (out->count > 1) qsort(out->items, (size_t)out->count, sizeof *out->items, by_time);
    /* one row for each change of a file: leave out a copy that is the same (time and size) as the file now or as a
     * newer copy. A folder keeps one row for each restore point, because the time of a folder does not change when
     * a file in it changes. */
    int k = 0;
    for (int i = 0; i < out->count; i++) {
        VerItem *it = &out->items[i];
        bool same = !it->dir && have_now && it->time == now.written && it->size == now.size;
        for (int j = 0; !same && !it->dir && j < k; j++)
            same = !out->items[j].dir && out->items[j].time == it->time && out->items[j].size == it->size;
        if (same) { free(it->path); continue; }
        out->items[k++] = *it;
    }
    out->count = k;
    return k;
}

bool ver_fh_data(const char *xml, const wchar_t *user, const wchar_t *pc, wchar_t *out, int cap) {
    const char *a = xml ? strstr(xml, "<TargetUrl>") : NULL;
    if (!a) return false;
    a += strlen("<TargetUrl>");
    const char *b = strstr(a, "</TargetUrl>");
    if (!b || b == a || b - a > 4000) return false;
    char url8[4096];
    memcpy(url8, a, (size_t)(b - a));
    url8[b - a] = 0;
    wchar_t url[PLAT_PATH_MAX];
    if (!w_from_u8(url, PLAT_PATH_MAX, url8, -1)) return false;
    size_t n = wcslen(url);
    while (n > PLAT_ROOT_LEN && url[n - 1] == PLAT_SEP) url[--n] = 0;
    wchar_t c[PLAT_PATH_MAX];
    /* first "<target>\<user>\<pc>\Data", then "<target>\Data" */
    if (user && pc && user[0] && pc[0]) {
        if (path_join(c, PLAT_PATH_MAX, url, user) && path_join(c, PLAT_PATH_MAX, c, pc) &&
            path_join(c, PLAT_PATH_MAX, c, L"Data")) {
            uint32_t at = plat_attrs(c);
            if (at != PLAT_ATTR_INVALID && (at & PLAT_ATTR_DIRECTORY) && (int)wcslen(c) < cap) { wcscpy(out, c); return true; }
        }
    }
    if (path_join(c, PLAT_PATH_MAX, url, L"Data")) {
        uint32_t at = plat_attrs(c);
        if (at != PLAT_ATTR_INVALID && (at & PLAT_ATTR_DIRECTORY) && (int)wcslen(c) < cap) { wcscpy(out, c); return true; }
    }
    return false;
}

/* The File History data folder of this user, or false. */
static bool fh_data_of_user(wchar_t *out, int cap) {
    PlatChar *local = plat_known_folder(PLAT_FOLDER_LOCAL_APPDATA, 0);
    if (!local) return false;
    wchar_t cfg[PLAT_PATH_MAX];
    bool ok = path_join(cfg, PLAT_PATH_MAX, local, L"Microsoft" PLAT_SEPW L"Windows" PLAT_SEPW L"FileHistory" PLAT_SEPW L"Configuration" PLAT_SEPW L"Config1.xml");
    free(local);
    size_t n = 0;
    uint8_t *data = ok ? read_small(cfg, 1 << 20, &n) : NULL;
    if (!data) return false;
    /* the file is UTF-16 (with a byte order mark) or UTF-8 */
    char *text = NULL;
    if (n >= 2 && data[0] == 0xFF && data[1] == 0xFE) {
        size_t wn = (n - 2) / 2;
        wchar_t *w = malloc((wn + 1) * sizeof *w);
        if (w) {
            for (size_t i = 0; i < wn; i++) w[i] = (wchar_t)(data[2 + 2 * i] | data[3 + 2 * i] << 8);
            w[wn] = 0;
            text = u8_dup_w(w);
            free(w);
        }
    } else if ((text = malloc(n + 1)) != NULL) {
        memcpy(text, data, n);
        text[n] = 0;
    }
    free(data);
    wchar_t user[256] = L"", pc[256] = L"";
    plat_env_get(L"USERNAME", user, 256);
    plat_env_get(L"COMPUTERNAME", pc, 256);
    ok = text && ver_fh_data(text, user, pc, out, cap);
    free(text);
    return ok;
}

int ver_list(const wchar_t *path, VerList *out) {
    wchar_t volume[PLAT_PATH_MAX];
    PlatChar **roots = NULL;
    int n = plat_snapshot_roots(path, volume, PLAT_PATH_MAX, &roots);
    if (!volume[0]) { memset(out, 0, sizeof *out); free_strings(roots, n); return 0; }
#ifdef CONQUEROR_DEV_TOOLS
    /* the test snapshots: each subfolder is one more copy of every volume. A production build has no such folder, or
     * a variable of the user could show false versions of a file. */
    wchar_t test[PLAT_PATH_MAX];
    if (plat_env_get(L"CONQUEROR_TEST_SNAPSHOTS", test, PLAT_PATH_MAX) > 0) {
        PlatDir *d = plat_dir_open(test, 0);
        PlatDirEntry e;
        while (d && plat_dir_next(d, &e)) {
            if (!(e.attrs & PLAT_ATTR_DIRECTORY) || e.name[0] == L'.') continue;
            wchar_t r[PLAT_PATH_MAX];
            if (!path_join(r, PLAT_PATH_MAX - 1, test, e.name)) continue;
            wcscat(r, PLAT_SEPW);
            PlatChar **more = realloc(roots, (size_t)(n + 1) * sizeof *more);
            if (!more) break;
            roots = more;
            if ((roots[n] = w_dup(r)) != NULL) n++;
        }
        if (d) plat_dir_close(d);
    }
#endif
    wchar_t fh[PLAT_PATH_MAX];
    bool have_fh = fh_data_of_user(fh, PLAT_PATH_MAX);
    int r = ver_list_roots(path, volume, (const wchar_t *const *)roots, n, have_fh ? fh : NULL, out);
    free_strings(roots, n);
    return r;
}

void ver_free(VerList *l) {
    for (int i = 0; l->items && i < l->count; i++) free(l->items[i].path);
    free(l->items);
    memset(l, 0, sizeof *l);
}

/* ---- cloud files --------------------------------------------------------------------------------------------- */

CloudState cloud_state(uint32_t attrs, bool in_root) {
    const uint32_t recall = PLAT_ATTR_RECALL_ON_DATA_ACCESS | PLAT_ATTR_RECALL_ON_OPEN | PLAT_ATTR_OFFLINE;
    if (attrs == PLAT_ATTR_INVALID) return CLOUD_NONE;
    if (attrs & PLAT_ATTR_PINNED) return CLOUD_PINNED;
    if (attrs & recall) return CLOUD_ONLINE;
    if (attrs & PLAT_ATTR_UNPINNED) return CLOUD_FREEING;
    if (!in_root) return CLOUD_NONE;
    return (attrs & PLAT_ATTR_REPARSE_POINT) ? CLOUD_LOCAL : CLOUD_WAITING;
}

const char *cloud_state_name(CloudState s) {
    switch (s) {
    case CLOUD_ONLINE: return "Online-only";
    case CLOUD_LOCAL: return "On this PC";
    case CLOUD_PINNED: return "Always keep on this device";
    case CLOUD_FREEING: return "Free up space: waiting for the provider";
    case CLOUD_WAITING: return "Waiting to sync";
    default: return "";
    }
}
