/* seedsrc.c: the sources of the seeds. See seedsrc.h. */
#include "seedsrc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arc.h"
#include "arctools.h"
#include "miniz.h"
#include "plat/plat_hash.h"
#include "plat/plat_http.h"
#include "plat/plat_proc.h"
#include "plat/plat_time.h"
#include "seedserve.h"
#include "util.h"

#define PIECE (1u << 20)
#define AGENT "Conqueror"
#define TRIES 4                            /* a link that breaks continues from its last byte */
#define NO_BYTES (PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_OPEN | PLAT_ATTR_RECALL_ON_DATA_ACCESS)

const wchar_t *seeds_plain(const wchar_t *path) { return wcsncmp(path, L"\\\\?\\", 4) ? path : path + 4; }

static bool stopped(const SeedRead *r) { return r->cancel && plat_atomic_get(r->cancel); }
static bool bad(SeedRead *r, SeedSrcState st, PlatErr e) { r->state = st; r->error = e; return false; }

/* The drive of path is not there: the source can come back. */
static bool away(const wchar_t *path) {
    wchar_t root[1024];
    if (path_is_unc(path)) return true;
    if (!plat_drive_root(path, root, countof(root))) return false;
    return plat_attrs(root) == PLAT_ATTR_INVALID;
}
static SeedSrcState missing(const wchar_t *path) { return away(path) ? SRC_AWAY : SRC_GONE; }

/* ---- hashes ------------------------------------------------------------------------------------------------------------------------- */

struct SeedHash { PlatHash *all, *block; uint64_t size, got; uint32_t in_block, n, cap; uint8_t *sum; bool failed; };

SeedHash *seedhash_new(uint64_t size) {
    SeedHash *h = calloc(1, sizeof *h);
    if (!h) return NULL;
    h->size = size;
    h->cap = (uint32_t)((size + PLAT_SEED_BLOCK - 1) / PLAT_SEED_BLOCK);
    h->all = plat_hash_new(PLAT_HASH_SHA256);
    h->sum = malloc((size_t)h->cap * 32 + 1);
    if (h->all && h->sum) return h;
    seedhash_free(h);
    return NULL;
}
static bool block_end(SeedHash *h) {
    if (h->n >= h->cap || plat_hash_finish(h->block, h->sum + (size_t)h->n * 32, 32) != 32) return false;
    plat_hash_free(h->block);
    h->block = NULL;
    h->in_block = 0;
    h->n++;
    return true;
}
bool seedhash_add(SeedHash *h, const void *bytes, size_t n) {
    const uint8_t *p = bytes;
    if (h->failed || h->got + n > h->size || !plat_hash_add(h->all, p, n)) { h->failed = true; return false; }
    h->got += n;
    while (n) {
        const uint32_t k = (uint32_t)SEEDS_MIN((uint64_t)n, (uint64_t)(PLAT_SEED_BLOCK - h->in_block));
        if (!h->block) h->block = plat_hash_new(PLAT_HASH_SHA256);
        if (!h->block || !plat_hash_add(h->block, p, k)) { h->failed = true; return false; }
        h->in_block += k;
        p += k;
        n -= k;
        if (h->in_block == PLAT_SEED_BLOCK && !block_end(h)) { h->failed = true; return false; }
    }
    return true;
}
bool seedhash_end(SeedHash *h, uint8_t sha[32], const uint8_t **blocks, uint32_t *count) {
    if (h->failed || h->got != h->size || (h->in_block && !block_end(h)) || h->n != h->cap || plat_hash_finish(h->all, sha, 32) != 32) return false;
    *blocks = h->sum;
    *count = h->n;
    return true;
}
void seedhash_free(SeedHash *h) {
    if (!h) return;
    plat_hash_free(h->all);
    plat_hash_free(h->block);
    free(h->sum);
    free(h);
}

/* ---- a file --------------------------------------------------------------------------------------------------------------------------- */

static bool stream_file(const wchar_t *path, uint64_t size, uint64_t from, SeedTake take, void *user, SeedRead *r) {
    wchar_t p[SEEDS_PATH];
    path_for_api(p, countof(p), path);
    PlatFile *f = plat_file_open(p, PLAT_OPEN_READ | PLAT_SHARE_READ | PLAT_SHARE_WRITE | PLAT_SHARE_DELETE | PLAT_OPEN_SEQUENTIAL);
    if (!f) {
        const PlatErr e = plat_last_error();
        return bad(r, e == PLAT_ERR_ACCESS_DENIED || e == PLAT_ERR_SHARING_VIOLATION ? SRC_AWAY : missing(path), e);
    }
    PlatFileInfo i = { 0 };
    PlatSeedId other;
    uint8_t *b = malloc(PIECE);
    bool ok = b && plat_file_info(f, &i), enough = false;
    if (!ok) bad(r, SRC_AWAY, plat_last_error());
    else if ((i.attrs & (NO_BYTES | PLAT_ATTR_DIRECTORY)) != 0 || plat_seed_read(path, &other)) ok = bad(r, SRC_GONE, PLAT_ERR_NOT_SUPPORTED);       /* a seed is never a source */
    else if (i.size != size) ok = bad(r, SRC_CHANGED, PLAT_ERR_INVALID_DATA);
    for (uint64_t at = from; ok && !enough && at < size;) {
        uint32_t got = 0;
        if (stopped(r)) ok = bad(r, SRC_OK, PLAT_ERR_CANCELLED);
        else if (!plat_file_read_at(f, at, b, (uint32_t)SEEDS_MIN(size - at, (uint64_t)PIECE), &got) || !got) {
            const PlatErr e = plat_last_error();
            ok = bad(r, plat_attrs(p) == PLAT_ATTR_INVALID ? missing(path) : SRC_AWAY, e ? e : PLAT_ERR_HANDLE_EOF);
        } else enough = !take(user, b, got);
        at += got;
    }
    free(b);
    plat_file_close(f);
    return ok;
}

/* ---- ZIP ------------------------------------------------------------------------------------------------------------------------------- */

struct SeedZip { mz_zip_archive z; PlatFile *f; wchar_t name[4096]; };

static size_t zip_read(void *user, mz_uint64 at, void *buf, size_t n) {
    PlatFile *f = user;
    size_t have = 0;
    while (have < n) {
        uint32_t got = 0;
        if (!plat_file_read_at(f, at + have, (char *)buf + have, (uint32_t)SEEDS_MIN(n - have, (size_t)PIECE), &got) || !got) break;
        have += got;
    }
    return have;
}
/* A name that is not UTF-8 (an old ZIP) gives each byte as one character. The search for the item makes the name in the same way. */
static bool zip_name(const char *raw, wchar_t *out, int cap) {
    if (w_from_u8(out, cap, raw, -1) > 0 && !wcschr(out, 0xFFFD)) return true;
    int n = 0;
    for (; raw[n] && n < cap - 1; n++) out[n] = (wchar_t)(unsigned char)raw[n];
    out[n] = 0;
    return n > 0;
}
SeedZip *seedzip_open(const wchar_t *path) {
    SeedZip *z = calloc(1, sizeof *z);
    wchar_t p[SEEDS_PATH];
    uint64_t size = 0;
    path_for_api(p, countof(p), path);
    if (z) z->f = plat_file_open(p, PLAT_OPEN_READ | PLAT_SHARE_READ | PLAT_SHARE_WRITE | PLAT_SHARE_DELETE);
    if (z && z->f && plat_file_size(z->f, &size)) {
        z->z.m_pRead = zip_read;
        z->z.m_pIO_opaque = z->f;
        if (mz_zip_reader_init(&z->z, size, MZ_ZIP_FLAG_DO_NOT_SORT_CENTRAL_DIRECTORY)) return z;
    }
    if (z && z->f) plat_file_close(z->f);
    free(z);
    return NULL;
}
int seedzip_count(const SeedZip *z) { return (int)mz_zip_reader_get_num_files((mz_zip_archive *)(uintptr_t)&z->z); }
bool seedzip_item(SeedZip *z, int i, SeedZipItem *out) {
    mz_zip_archive_file_stat st;
    if (!mz_zip_reader_file_stat(&z->z, (mz_uint)i, &st) || st.m_is_directory || !zip_name(st.m_filename, z->name, countof(z->name))) return false;
    *out = (SeedZipItem){ z->name, st.m_uncomp_size, (uint32_t)st.m_crc32, !st.m_is_encrypted && st.m_is_supported };
    return true;
}
void seedzip_close(SeedZip *z) { if (z) { mz_zip_reader_end(&z->z); plat_file_close(z->f); free(z); } }

/* 1: done. 0: failed, r says why. -1: another program must read this item. */
static int stream_zip(const wchar_t *path, const wchar_t *item, uint64_t size, uint64_t from, SeedTake take, void *user, SeedRead *r) {
    SeedZip *z = seedzip_open(path);
    if (!z) return -1;
    int at = -1, result = 0;
    SeedZipItem it = { 0 };
    for (int i = 0, n = seedzip_count(z); i < n && at < 0; i++) if (seedzip_item(z, i, &it) && it.size == size && !wcscmp(it.name, item)) at = i;
    if (at < 0) { seedzip_close(z); bad(r, SRC_CHANGED, PLAT_ERR_NOT_FOUND); return 0; }
    if (!it.good) { seedzip_close(z); return -1; }
    mz_zip_reader_extract_iter_state *x = mz_zip_reader_extract_iter_new(&z->z, (mz_uint)at, 0);
    uint8_t *b = malloc(PIECE);
    uint64_t got = 0;
    bool enough = false, ok = x && b;
    if (!ok) bad(r, SRC_BAD, PLAT_ERR_INVALID_DATA);
    while (ok && !enough && got < size) {
        if (stopped(r)) { ok = bad(r, SRC_OK, PLAT_ERR_CANCELLED); break; }
        const size_t n = mz_zip_reader_extract_iter_read(x, b, PIECE);
        if (!n) { ok = bad(r, plat_attrs(path) == PLAT_ATTR_INVALID ? missing(path) : SRC_BAD, PLAT_ERR_INVALID_DATA); break; }
        const uint64_t skip = got < from ? SEEDS_MIN(from - got, (uint64_t)n) : 0;
        got += n;
        if (n > skip) enough = !take(user, b + skip, (uint32_t)(n - skip));
    }
    result = ok;
    if (x) mz_zip_reader_extract_iter_free(x);
    free(b);
    seedzip_close(z);
    return result;
}

/* ---- the other archives ------------------------------------------------------------------------------------------------------------------ */

static ArcStatus arc_wait(ArcJob *j, SeedRead *r) {
    ArcResult res = { 0 };
    ArcQuestion q;
    while (!arc_finished(j, &res)) {
        if (arc_question(j, &q)) { if (q.kind == ARC_ASK_PASSWORD) arc_answer_password(j, NULL); else arc_answer_conflict(j, ARC_RULE_REPLACE, true); }
        if (stopped(r)) arc_cancel(j);
        plat_sleep(15);
    }
    return res.status;
}

static bool stream_archive(const wchar_t *path, const wchar_t *item, uint64_t size, uint64_t from, SeedTake take, void *user, SeedRead *r) {
    if (!r->stage) return bad(r, SRC_AWAY, PLAT_ERR_NOT_SUPPORTED);
    if (plat_attrs(path) == PLAT_ATTR_INVALID) return bad(r, missing(path), PLAT_ERR_FILE_NOT_FOUND);
    ArcJob *j = arc_start(&(ArcRequest){ .op = ARC_OP_LIST, .archive = path }, NULL, NULL);
    ArcStatus st = arc_wait(j, r);
    int n = 0;
    uint32_t index = UINT32_MAX;
    const ArcEntry *e = arc_items(j, &n);
    for (int i = 0; i < n && index == UINT32_MAX; i++) if (!e[i].is_dir && e[i].size == size && !wcscmp(e[i].path, item)) index = e[i].index;
    arc_free(j);
    if (stopped(r)) return bad(r, SRC_OK, PLAT_ERR_CANCELLED);
    if (index == UINT32_MAX) return bad(r, st == ARC_OK || st == ARC_PARTIAL ? SRC_CHANGED : st == ARC_BROKEN || st == ARC_NOT_ARCHIVE ? SRC_BAD : SRC_AWAY, PLAT_ERR_NOT_FOUND);
    wchar_t dir[SEEDS_PATH], name[64], base[SEEDS_PATH], file[SEEDS_PATH] = L"";
    static PlatAtomic number;
    swprintf(name, countof(name), L"take-%u-%ld", plat_process_id(), plat_atomic_inc(&number));
    if (!path_join(dir, countof(dir), r->stage, name) || wcslen(item) >= countof(base)) return bad(r, SRC_AWAY, PLAT_ERR_FILENAME_EXCED_RANGE);
    plat_make_dirs(dir);
    wcscpy(base, item);
    wchar_t *leaf = NULL;
    for (wchar_t *c = base; *c; c++) if (*c == PLAT_SEP || *c == L'/') leaf = c;
    if (leaf) *leaf = 0;
    j = arc_start(&(ArcRequest){ .op = ARC_OP_EXTRACT, .archive = path, .dest = dir, .base = leaf ? base : NULL, .indices = &index, .index_count = 1,
                                 .rule = ARC_RULE_REPLACE, .byte_limit = size }, NULL, NULL);
    st = arc_wait(j, r);
    arc_free(j);
    bool ok = false;
    PlatDir *d = plat_dir_open(dir, 0);
    PlatDirEntry de;
    while (d && plat_dir_next(d, &de)) if (!(de.attrs & PLAT_ATTR_DIRECTORY) && de.size == size) path_join(file, countof(file), dir, de.name);
    if (d) plat_dir_close(d);
    if (stopped(r)) bad(r, SRC_OK, PLAT_ERR_CANCELLED);
    else if (st == ARC_DISK_FULL) bad(r, SRC_AWAY, PLAT_ERR_DISK_FULL);
    else if (st != ARC_OK || !file[0]) bad(r, st == ARC_BROKEN || st == ARC_PARTIAL ? SRC_BAD : SRC_AWAY, PLAT_ERR_INVALID_DATA);
    else ok = stream_file(file, size, from, take, user, r);
    plat_delete_tree_quiet(dir);
    return ok;
}

/* ---- links ---------------------------------------------------------------------------------------------------------------------------------- */

bool seedsrc_link_ok(const char *url) {
    for (const char *c = url; *c; c++) if ((unsigned char)*c <= 32 || (unsigned char)*c == 127) return false;
    if (u8_starts_with_ci(url, "https://")) return url[8] && url[8] != '/' && !strchr(url + 8, '@');
    static const char *const here[] = { "http://127.0.0.1:", "http://localhost:", "http://127.0.0.1/", "http://localhost/" };
    for (int i = 0; i < countof(here); i++) if (u8_starts_with_ci(url, here[i])) return !strchr(url + 7, '@');
    return false;
}

static bool signed_link(const char *url) {
    static const char *const part[] = { "signature=", "&sig=", "?sig=", "token=", "x-amz-", "expires=", "&se=", "?se=", "key-pair-id=", "access_key" };
    const char *q = strchr(url, '?');
    for (int i = 0; q && i < countof(part); i++) if (u8_contains_ci(q, (int)strlen(q), part[i], (int)strlen(part[i]))) return true;
    return false;
}
/* The parts of the path of a page after host, up to max. */
static int parts_of(const char *page, const char *host, char part[][256], int max) {
    char start[64];
    snprintf(start, sizeof start, "https://%s/", host);
    if (!u8_starts_with_ci(page, start)) return 0;
    int n = 0;
    for (const char *c = page + strlen(start); *c && *c != '?' && *c != '#' && n < max;) {
        const size_t k = strcspn(c, "/?#");
        if (k >= 256) return 0;
        memcpy(part[n], c, k);
        part[n++][k] = 0;
        c += k;
        if (*c == '/') c++;
    }
    return n;
}
static void escape(char *out, size_t cap, const char *s) {
    size_t n = 0;
    for (; *s && n + 4 < cap; s++) {
        const unsigned char c = (unsigned char)*s;
        const bool plain = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || strchr("-._~+", c);
        n += (size_t)snprintf(out + n, cap - n, plain ? "%c" : "%%%02X", c);
    }
    out[n] = 0;
}
bool seedsrc_link_from(const char *url, const char *page, const char *leaf, char *out, int cap) {
    char p[8][256], name[1024];
    out[0] = 0;
    if (!signed_link(url)) {
        if (!seedsrc_link_ok(url) || (int)strlen(url) >= cap) return false;
        strcpy(out, url);
        return true;
    }
    escape(name, sizeof name, leaf);
    int n = parts_of(page, "github.com", p, 8), k = 0;
    if (n >= 5 && !strcmp(p[2], "releases") && (!strcmp(p[3], "tag") || !strcmp(p[3], "download")))
        k = snprintf(out, (size_t)cap, "https://github.com/%s/%s/releases/download/%s/%s", p[0], p[1], p[4], name);
    else if ((n = parts_of(page, "huggingface.co", p, 8)) >= 2) {
        const bool data = !strcmp(p[0], "datasets") || !strcmp(p[0], "spaces");
        const int at = data ? 3 : 2;
        if (n < at) return false;
        const char *branch = n > at + 1 && (!strcmp(p[at], "tree") || !strcmp(p[at], "blob") || !strcmp(p[at], "resolve")) ? p[at + 1] : "main";
        char sub[1024] = "";
        const int last = n > at && !strcmp(p[at], "tree") ? n : n - 1;         /* the last part of a "blob" page is the file */
        for (int i = at + 2; i < last; i++) { strncat(sub, p[i], sizeof sub - strlen(sub) - 2); strcat(sub, "/"); }
        k = data ? snprintf(out, (size_t)cap, "https://huggingface.co/%s/%s/%s/resolve/%s/%s%s", p[0], p[1], p[2], branch, sub, name)
                 : snprintf(out, (size_t)cap, "https://huggingface.co/%s/%s/resolve/%s/%s%s", p[0], p[1], branch, sub, name);
    }
    if (k > 0 && k < cap) return true;
    out[0] = 0;
    return false;
}

/* The answers of a server for one read. When the connection ends, the next answer continues at from, or it starts again at 0. */
typedef struct Net { SeedTake take; void *user; uint64_t at, from, size; bool begun, enough, wrong; PlatHttpHead head; } Net;
static bool net_take(void *user, const void *bytes, uint32_t n) {
    Net *t = user;
    if (!t->begun) {
        t->begun = true;
        t->at = t->head.from;
        if (t->head.length && t->head.length != t->size) t->wrong = true;
    }
    if (t->wrong || t->at + n > t->size) { t->wrong = true; return false; }
    const uint64_t skip = t->at < t->from ? SEEDS_MIN(t->from - t->at, (uint64_t)n) : 0;
    t->at += n;
    if (n <= skip) return true;
    t->from = t->at;                                      /* the bytes before this place are given */
    t->enough = !t->take(t->user, (const char *)bytes + skip, (uint32_t)(n - skip));
    return !t->enough;
}

static bool stream_link(SeedSrc *src, uint64_t size, uint64_t from, SeedTake take, void *user, SeedRead *r) {
    char *url = u8_dup_w(src->place);
    if (!url || !seedsrc_link_ok(url)) { free(url); return bad(r, SRC_GONE, PLAT_ERR_INVALID_PARAMETER); }
    Net t = { .take = take, .user = user, .from = from, .size = size };
    bool ok = false, again = true;
    for (int i = 0; i < TRIES && again && !ok; i++) {
        for (int k = 0; k < i * 10 && !stopped(r); k++) plat_sleep(100);
        t.begun = false;
        again = false;
        const bool done = !stopped(r) && plat_http_stream(url, AGENT, 30000, t.from, src->etag, net_take, &t, r->cancel, &t.head);
        const PlatErr e = done ? PLAT_ERR_NETNAME_DELETED : plat_last_error();
        const int st = t.head.status;
        if (t.enough || (done && (st == 200 || st == 206) && !t.wrong && t.at == size)) ok = true;
        else if (stopped(r)) bad(r, SRC_OK, PLAT_ERR_CANCELLED);
        else if (t.wrong || st == 416) bad(r, SRC_CHANGED, PLAT_ERR_INVALID_DATA);
        else if (st == 404 || st == 410) bad(r, SRC_GONE, PLAT_ERR_FILE_NOT_FOUND);
        else if (st >= 300 && st < 500 && st != 429) bad(r, SRC_AWAY, PLAT_ERR_ACCESS_DENIED);
        else { bad(r, SRC_AWAY, e); again = t.begun || st || e == PLAT_ERR_WAIT_TIMEOUT; }      /* no answer at all: the PC has no connection */
    }
    if (ok && t.head.etag[0] && (!src->etag || strcmp(src->etag, t.head.etag))) {
        char *tag = malloc(strlen(t.head.etag) + 1);
        if (tag) { strcpy(tag, t.head.etag); free(src->etag); src->etag = tag; }
    }
    free(url);
    if (ok) { r->state = SRC_OK; r->error = PLAT_ERR_SUCCESS; }
    return ok;
}

/* ---- all kinds -------------------------------------------------------------------------------------------------------------------------------- */

bool seedsrc_stream(SeedSrc *s, uint64_t size, uint64_t from, SeedTake take, void *user, SeedRead *r) {
    r->state = SRC_OK;
    r->error = PLAT_ERR_SUCCESS;
    if (s->kind == SEED_COPY) return stream_file(s->place, size, from, take, user, r);
    if (s->kind == SEED_LINK) return stream_link(s, size, from, take, user, r);
    if (s->kind != SEED_ARCHIVE || !s->item) return bad(r, SRC_GONE, PLAT_ERR_INVALID_PARAMETER);
    const uint32_t a = plat_attrs(s->place);
    if (a == PLAT_ATTR_INVALID) return bad(r, missing(s->place), PLAT_ERR_FILE_NOT_FOUND);
    PlatSeedId other;
    if ((a & NO_BYTES) || plat_seed_read(s->place, &other)) return bad(r, SRC_GONE, PLAT_ERR_NOT_SUPPORTED);
    const int zip = arc_is_zip_ext(s->place) ? stream_zip(s->place, s->item, size, from, take, user, r) : -1;
    return zip < 0 ? stream_archive(s->place, s->item, size, from, take, user, r) : zip > 0;
}

/* Collects blocks and compares each one. */
typedef struct Check {
    const uint8_t *blocks;
    uint32_t count, block, have;
    uint64_t size;
    uint8_t *buf;
    bool wrong, stopped, ended;
    bool jumps;                            /* the source can start at any place at once */
    const PlatSeedAsk *ask;                /* NULL: compare only */
    PlatAtomic64 *done;
} Check;

static bool check_take(void *user, const void *bytes, uint32_t n) {
    Check *c = user;
    const uint8_t *p = bytes;
    while (n) {
        if (c->block >= c->count) { c->wrong = true; return false; }
        const uint32_t want = (uint32_t)SEEDS_MIN(c->size - (uint64_t)c->block * PLAT_SEED_BLOCK, (uint64_t)PLAT_SEED_BLOCK), k = SEEDS_MIN(want - c->have, n);
        memcpy(c->buf + c->have, p, k);
        c->have += k;
        p += k;
        n -= k;
        if (c->have < want) continue;
        uint8_t sha[32];
        PlatHash *h = plat_hash_new(PLAT_HASH_SHA256);
        const bool same = h && plat_hash_add(h, c->buf, want) && plat_hash_finish(h, sha, 32) == 32 && !memcmp(sha, c->blocks + (size_t)c->block * 32, 32);
        plat_hash_free(h);
        if (!same) { c->wrong = true; return false; }
        if (c->done) plat_atomic_set64(c->done, (int64_t)c->block * PLAT_SEED_BLOCK + want);
        if (c->ask) {
            if (!c->ask->put(c->ask->to, c->block, c->buf, want)) { c->stopped = true; return false; }
            const int64_t next = c->ask->next(c->ask->to);
            if (next < 0) { c->ended = true; return false; }
            c->block++;
            c->have = 0;
            /* the program reads at a different place. An archive goes on to a later place, because it cannot jump */
            if (next < (int64_t)c->block || (c->jumps && next > (int64_t)c->block)) { c->stopped = true; return false; }
        } else {
            c->block++;
            c->have = 0;
        }
    }
    return true;
}

bool seedsrc_compare(SeedSrc *s, uint64_t size, const uint8_t *blocks, uint32_t count, PlatAtomic64 *done, SeedRead *r) {
    Check c = { .blocks = blocks, .count = count, .size = size, .buf = malloc(PLAT_SEED_BLOCK), .done = done };
    if (!c.buf) return bad(r, SRC_OK, PLAT_ERR_NOT_ENOUGH_MEMORY);
    bool ok = seedsrc_stream(s, size, 0, check_take, &c, r);
    if (c.wrong) ok = bad(r, SRC_BAD, PLAT_ERR_INVALID_DATA);
    else if (ok && c.block != count) ok = bad(r, SRC_BAD, PLAT_ERR_INVALID_DATA);
    free(c.buf);
    return ok;
}

bool seedsrc_give(SeedSrc *s, uint64_t size, const uint8_t *blocks, uint32_t count, const PlatSeedAsk *ask, SeedRead *r) {
    Check c = { .blocks = blocks, .count = count, .size = size, .buf = malloc(PLAT_SEED_BLOCK), .ask = ask, .jumps = s->kind != SEED_ARCHIVE };
    if (!c.buf) return bad(r, SRC_OK, PLAT_ERR_NOT_ENOUGH_MEMORY);
    bool all = false;
    r->state = SRC_OK;
    r->error = PLAT_ERR_SUCCESS;
    for (;;) {
        const int64_t next = ask->next(ask->to);
        if (next < 0 || next >= count) { all = next < 0; break; }
        const uint32_t before = (uint32_t)next;
        c.block = before;
        c.have = 0;
        c.stopped = c.ended = false;
        const bool ok = seedsrc_stream(s, size, (uint64_t)next * PLAT_SEED_BLOCK, check_take, &c, r);
        if (c.wrong) { bad(r, SRC_BAD, PLAT_ERR_INVALID_DATA); break; }
        if (!ok) break;
        if (c.ended) { all = true; break; }
        if (!c.stopped && ask->next(ask->to) == next) { bad(r, SRC_BAD, PLAT_ERR_INVALID_DATA); break; }     /* the source is too short */
        if (c.stopped && ask->next(ask->to) == next) break;                                                 /* put refused it */
    }
    free(c.buf);
    return all;
}

/* ---- the state of a source --------------------------------------------------------------------------------------------------------------------- */

bool seedsrc_identify(SeedSrc *s) {
    PlatFileInfo i;
    PlatSeedId other;
    wchar_t p[SEEDS_PATH];
    if (s->kind == SEED_LINK) return true;
    path_for_api(p, countof(p), s->place);
    if (!plat_path_info(p, false, &i) || (i.attrs & (NO_BYTES | PLAT_ATTR_DIRECTORY)) || plat_seed_read(s->place, &other)) return false;
    s->file = i;
    return true;
}

static bool in_memory(const wchar_t *path) {
    wchar_t root[1024];
    return plat_drive_root(path, root, countof(root)) && plat_drive_type(root) == PLAT_DRIVE_RAMDISK;
}
static bool is_temporary(const wchar_t *path) {
    wchar_t temp[SEEDS_PATH];
    if (plat_temp_dir(temp, countof(temp)) > 0 && temp[0] && seeds_below(path, temp)) return true;
#ifndef _WIN32
    if (seeds_below(path, L"/tmp") || seeds_below(path, L"/var/tmp")) return true;
#endif
    return false;
}
bool seedsrc_lasts(const wchar_t *source, const wchar_t *seed) {
    return (!is_temporary(source) || is_temporary(seed)) && (!in_memory(source) || in_memory(seed));
}

bool seedsrc_there(const SeedSrc *s) {
    PlatFileInfo i;
    wchar_t p[SEEDS_PATH];
    if (s->kind == SEED_LINK) return true;
    path_for_api(p, countof(p), s->place);
    return plat_path_info(p, false, &i) && !(i.attrs & (PLAT_ATTR_DIRECTORY | NO_BYTES)) && i.size == s->file.size && i.written == s->file.written;
}

bool seedsrc_look(SeedSrc *s) {
    PlatFileInfo i;
    wchar_t p[SEEDS_PATH], now[SEEDS_PATH];
    if (s->kind == SEED_LINK) return false;
    const SeedSrcState was = s->state;
    path_for_api(p, countof(p), s->place);
    const bool there = plat_path_info(p, false, &i) && !(i.attrs & PLAT_ATTR_DIRECTORY);
    static const uint8_t none[16] = { 0 };
    const bool same = there && !memcmp(i.id, s->file.id, 16) && i.volume == s->file.volume;
    if (!same && memcmp(s->file.id, none, 16) && !away(s->place)) {
        /* a different file is at the path, or none: perhaps the source has a new name */
        wchar_t dir[SEEDS_PATH];
        PlatFileInfo m;
        if (plat_drive_root(s->place, dir, countof(dir)) && plat_path_from_id(dir, s->file.id, now, countof(now)) && plat_path_info(now, false, &m) &&
            m.size == s->file.size && m.written == s->file.written && !memcmp(m.id, s->file.id, 16)) {
            const wchar_t *plain = seeds_plain(now);
            wchar_t *place = w_dup(plain);
            if (place && !wcsstr(place, L"$RECYCLE.BIN") && !wcsstr(place, L"$Recycle.Bin")) { free(s->place); s->place = place; s->state = was == SRC_BAD ? SRC_BAD : SRC_OK; return true; }
            free(place);
        }
    }
    if (!there) s->state = missing(s->place);
    else if (i.attrs & NO_BYTES) s->state = SRC_GONE;
    else if (i.size != s->file.size || i.written != s->file.written) s->state = was == SRC_BAD ? SRC_BAD : SRC_CHANGED;
    else if (was != SRC_BAD) s->state = SRC_OK;
    return s->state != was;
}
