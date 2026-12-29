/* seedpack.c: the seed packet. See seedpack.h. */
#include "seedpack.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arcpath.h"
#include "json.h"
#include "seedserve.h"
#include "seedsrc.h"
#include "util.h"

#define MAX_BYTES (256u << 20)
#define MAX_FILES 200000

typedef struct Text { char *s; size_t n, cap; bool bad; } Text;

static void add(Text *t, const char *s, size_t n) {
    if (t->bad) return;
    if (t->n + n + 1 > t->cap) {
        size_t cap = t->cap ? t->cap * 2 : 4096;
        while (cap < t->n + n + 1) cap *= 2;
        char *g = realloc(t->s, cap);
        if (!g) { t->bad = true; return; }
        t->s = g;
        t->cap = cap;
    }
    memcpy(t->s + t->n, s, n);
    t->n += n;
    t->s[t->n] = 0;
}
static void put(Text *t, const char *f, ...) {
    char b[256];
    va_list v;
    va_start(v, f);
    const int n = vsnprintf(b, sizeof b, f, v);
    va_end(v);
    if (n < 0 || n >= (int)sizeof b) t->bad = true; else add(t, b, (size_t)n);
}
static void quote(Text *t, const char *s) {
    add(t, "\"", 1);
    for (; *s; s++) {
        if (*s == '"' || *s == 0x5C) { const char e[2] = { 0x5C, *s }; add(t, e, 2); }
        else if ((unsigned char)*s < 32) put(t, "%cu%04x", 0x5C, *s);
        else add(t, s, 1);
    }
    add(t, "\"", 1);
}
static void hex(Text *t, const uint8_t *p, size_t n) {
    add(t, "\"", 1);
    for (size_t i = 0; i < n; i++) put(t, "%02x", p[i]);
    add(t, "\"", 1);
}

/* Adds rel to the sorted names of the packet, with " (2)" and so on when the name is there: Plant refuses two files with one name. NULL:
 * no memory. */
static const wchar_t *unique_name(wchar_t **used, int *n, const wchar_t *rel) {
    const wchar_t *leaf = path_leaf(rel), *dot = wcsrchr(leaf, L'.');
    const int stem = (int)((dot && dot != leaf ? dot : rel + wcslen(rel)) - rel);
    wchar_t name[2048];
    if (swprintf(name, countof(name), L"%ls", rel) < 0) return NULL;
    for (int k = 2;; k++) {
        int lo = 0, hi = *n;
        while (lo < hi) {
            const int mid = (lo + hi) / 2;
            if (plat_path_cmp(used[mid], name) < 0) lo = mid + 1; else hi = mid;
        }
        if (lo == *n || plat_path_cmp(used[lo], name)) {
            wchar_t *c = w_dup(name);
            if (!c) return NULL;
            memmove(&used[lo + 1], &used[lo], (size_t)(*n - lo) * sizeof *used);
            used[lo] = c;
            ++*n;
            return c;
        }
        if (swprintf(name, countof(name), L"%.*ls (%d)%ls", stem, rel, k, rel + stem) < 0) return NULL;
    }
}

bool seedpack_write(SeedsDb *d, const wchar_t *file, const Seed *seeds, int n, const wchar_t *dir, int *written, int *skipped) {
    Text t = { 0 };
    *written = *skipped = 0;
    wchar_t **used = malloc((size_t)(n > 0 ? n : 1) * sizeof *used);
    int nused = 0;
    if (!used) t.bad = true;
    put(&t, "{\"conqueror_seeds\":1,\"files\":[");
    for (int i = 0; i < n && !t.bad; i++) {
        const Seed *s = &seeds[i];
        int links = 0;
        for (int k = 0; k < s->nsrc; k++) links += s->src[k].kind == SEED_LINK && s->src[k].state != SRC_BAD && s->src[k].state != SRC_GONE;
        if (!links) { ++*skipped; continue; }
        const wchar_t *rel = path_leaf(s->path);
        if (dir && seeds_below(s->path, dir)) {
            size_t k = wcslen(dir);
            while (s->path[k] == PLAT_SEP) k++;
            if (s->path[k]) rel = s->path + k;
        }
        rel = unique_name(used, &nused, rel);
        char *name = rel ? u8_dup_w(rel) : NULL;
        uint32_t count = 0;
        uint8_t *blocks = seedsdb_blocks(d, (int64_t)s->id.seed, &count);
        if (!name || !blocks) t.bad = true;
        for (char *c = name; c && *c; c++) if (*c == (char)PLAT_SEP) *c = '/';
        if (name && blocks) {
            put(&t, "%s\n{\"name\":", *written ? "," : "");
            quote(&t, name);
            put(&t, ",\"size\":\"%llu\",\"written\":\"%llu\",\"sha256\":", (unsigned long long)s->id.size, (unsigned long long)s->id.written);
            hex(&t, s->id.sha, 32);
            put(&t, ",\"blocks\":");
            hex(&t, blocks, (size_t)count * 32);
            put(&t, ",\"links\":[");
            for (int k = 0, m = 0; k < s->nsrc; k++) {
                if (s->src[k].kind != SEED_LINK || s->src[k].state == SRC_BAD || s->src[k].state == SRC_GONE) continue;
                char *url = u8_dup_w(s->src[k].place);
                if (m++) put(&t, ",");
                if (url) quote(&t, url); else t.bad = true;
                free(url);
            }
            put(&t, "]}");
            ++*written;
        }
        free(name);
        free(blocks);
    }
    put(&t, "\n]}\n");
    for (int i = 0; i < nused; i++) free(used[i]);
    free(used);
    bool ok = !t.bad && *written;
    if (!ok) plat_set_last_error(t.bad ? PLAT_ERR_NOT_ENOUGH_MEMORY : PLAT_ERR_NOT_FOUND);
    if (ok) {
        wchar_t p[SEEDS_PATH];
        path_for_api(p, countof(p), file);
        PlatFile *f = plat_file_open(p, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
        ok = f && plat_file_write_all(f, t.s, t.n) && plat_file_flush(f);
        const PlatErr e = plat_last_error();
        if (f) plat_file_close(f);
        if (f && !ok) { plat_delete_file(p); plat_set_last_error(e); }
    }
    free(t.s);
    return ok;
}

static bool from_hex(const char *s, uint8_t *out, size_t n) {
    if (!s || strlen(s) != n * 2) return false;
    for (size_t i = 0; i < n * 2; i++) {
        const char c = s[i];
        const int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (v < 0) return false;
        out[i / 2] = (uint8_t)(i & 1 ? out[i / 2] | v : v << 4);
    }
    return true;
}
static bool number(const char *s, uint64_t *out) {
    uint64_t v = 0;
    if (!s || !*s) return false;
    for (; *s; s++) {
        if (*s < '0' || *s > '9' || v > (UINT64_MAX - 9) / 10) return false;
        v = v * 10 + (uint64_t)(*s - '0');
    }
    *out = v;
    return v <= INT64_MAX;
}

static bool read_item(const JsonNode *n, SeedPackItem *it) {
    wchar_t name[2048], safe[2048];
    const char *given = json_get_str(n, "name"), *blocks = json_get_str(n, "blocks");
    const JsonNode *links = json_get(n, "links");
    if (!given || !blocks || !links || links->type != JSON_ARRAY || links->count < 1 || links->count > SEEDS_SOURCES) return false;
    if (strlen(given) >= countof(name) || w_from_u8(name, countof(name), given, -1) <= 0) return false;
    if (arc_path_check(name, safe, countof(safe), NULL) != ARC_PATH_OK) return false;
    if (!number(json_get_str(n, "size"), &it->id.size) || !number(json_get_str(n, "written"), &it->id.written)) return false;
    if (it->id.size < SEEDS_MIN_SIZE || it->id.size > PLAT_SEED_MOST || !from_hex(json_get_str(n, "sha256"), it->id.sha, 32)) return false;
    it->id.mode = 0644;
    it->count = (uint32_t)((it->id.size + PLAT_SEED_BLOCK - 1) / PLAT_SEED_BLOCK);
    if (strlen(blocks) != (size_t)it->count * 64) return false;      /* before the size of a hostile packet becomes an allocation */
    it->name = w_dup(safe);
    it->blocks = malloc((size_t)it->count * 32);
    it->src = calloc((size_t)links->count, sizeof *it->src);
    if (!it->name || !it->blocks || !it->src || !from_hex(blocks, it->blocks, (size_t)it->count * 32)) return false;
    for (const JsonNode *l = links->child; l; l = l->next) {
        const char *url = json_str(l);
        if (!url || !u8_starts_with_ci(url, "https://") || !seedsrc_link_ok(url)) return false;
        SeedSrc *s = &it->src[it->nsrc];
        s->kind = SEED_LINK;
        s->file.size = it->id.size;
        if (!(s->place = w_dup_u8(url))) return false;
        it->nsrc++;
    }
    return true;
}

static int by_name(const void *a, const void *b) {
    return plat_path_cmp((*(const SeedPackItem *const *)a)->name, (*(const SeedPackItem *const *)b)->name);
}

bool seedpack_read(const wchar_t *file, SeedPack *out) {
    wchar_t p[SEEDS_PATH];
    uint64_t size = 0;
    memset(out, 0, sizeof *out);
    path_for_api(p, countof(p), file);
    PlatFile *f = plat_file_open(p, PLAT_OPEN_READ | PLAT_SHARE_READ);
    if (!f) return false;
    char *s = plat_file_size(f, &size) && size && size <= MAX_BYTES ? malloc((size_t)size + 1) : NULL;
    bool ok = s && plat_file_read_all(f, s, (size_t)size);
    plat_file_close(f);
    JsonNode *root = ok ? json_parse(s, (size_t)size) : NULL;
    const JsonNode *files = json_get(root, "files");
    ok = root && json_get_num(root, "conqueror_seeds", 0) == 1 && files && files->type == JSON_ARRAY && files->count > 0 && files->count <= MAX_FILES;
    if (ok) ok = (out->item = calloc((size_t)files->count, sizeof *out->item)) != NULL;
    for (const JsonNode *n = ok ? files->child : NULL; n && ok; n = n->next) {
        ok = read_item(n, &out->item[out->n]);
        out->bytes += out->item[out->n++].id.size;
    }
    /* two files with one name: the second one would never come */
    const SeedPackItem **sorted = ok ? malloc((size_t)out->n * sizeof *sorted) : NULL;
    if (ok && !sorted) ok = false;
    for (int i = 0; ok && i < out->n; i++) sorted[i] = &out->item[i];
    if (ok) qsort(sorted, (size_t)out->n, sizeof *sorted, by_name);
    for (int i = 1; ok && i < out->n; i++) ok = plat_path_cmp(sorted[i - 1]->name, sorted[i]->name) != 0;
    free(sorted);
    json_free(root);
    free(s);
    if (!ok) { seedpack_free(out); plat_set_last_error(PLAT_ERR_INVALID_DATA); }
    return ok;
}

void seedpack_free(SeedPack *p) {
    for (int i = 0; i < p->n; i++) { free(p->item[i].name); free(p->item[i].blocks); seedsrc_clear(p->item[i].src, p->item[i].nsrc); free(p->item[i].src); }
    free(p->item);
    memset(p, 0, sizeof *p);
}
