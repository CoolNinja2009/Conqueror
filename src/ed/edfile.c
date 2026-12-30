/* edfile.c: classification, the loader thread, the safe save and the indentation detection (edfile.h). */
#include "edfile.h"
#include "eddiff.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint64_t ed_hash(uint64_t h, const void *data, size_t n) {
    const uint8_t *p = data;
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 0x100000001b3ull;
    }
    return h;
}

bool ed_online_only(uint32_t attrs) {
    return attrs != PLAT_ATTR_INVALID &&
           (attrs & (PLAT_ATTR_RECALL_ON_DATA_ACCESS | PLAT_ATTR_RECALL_ON_OPEN | PLAT_ATTR_OFFLINE)) != 0;
}

void ed_eolmap_free(EdEolMap *m) {
    if (!m) return;
    free(m->eol);
    free(m->hash);
    free(m);
}

/* ---- classification -------------------------------------------------------------------------------------------- */

/* The length of the valid UTF-8 sequence at s (n bytes left), or 0 when it is not valid. */
static int utf8_seq(const uint8_t *s, size_t n) {
    uint8_t c = s[0];
    if (c < 0x80) return 1;
    int len;
    uint32_t cp;
    if (c >= 0xC2 && c <= 0xDF) { len = 2; cp = c & 0x1F; }
    else if (c >= 0xE0 && c <= 0xEF) { len = 3; cp = c & 0x0F; }
    else if (c >= 0xF0 && c <= 0xF4) { len = 4; cp = c & 0x07; }
    else return 0;
    if ((size_t)len > n) return 0;
    for (int i = 1; i < len; i++) {
        if ((s[i] & 0xC0) != 0x80) return 0;
        cp = (cp << 6) | (s[i] & 0x3F);
    }
    if (len == 3 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) return 0;
    if (len == 4 && (cp < 0x10000 || cp > 0x10FFFF)) return 0;
    return len;
}

static bool is_style(EdEol e) { return e == ED_EOL_LF || e == ED_EOL_CRLF || e == ED_EOL_CR; }

static EdEol eol_of(size_t lf, size_t crlf, size_t cr) {
    int kinds = (lf > 0) + (crlf > 0) + (cr > 0);
    if (kinds == 0) return ED_EOL_NONE;
    if (kinds > 1) return ED_EOL_MIXED;
    return lf ? ED_EOL_LF : crlf ? ED_EOL_CRLF : ED_EOL_CR;
}

/* The ending for new lines: the most frequent style (CRLF, then LF, then CR when two counts are equal); CRLF when
 * the text has no line ending. */
static EdEol most_frequent(size_t lf, size_t crlf, size_t cr) {
    if (crlf >= lf && crlf >= cr) return ED_EOL_CRLF;
    return lf >= cr ? ED_EOL_LF : ED_EOL_CR;
}

#define SNIFF_MAX (64u * 1024u)

/* The encoding of bytes without a BOM (docs/plans/m10-safe-saving.md, section 2.2). Valid UTF-8 without a zero byte
 * is UTF-8. Then UTF-16 without a BOM: in the first 64 KB, at least 40 % of the bytes at one parity are 0 and at
 * most 5 % at the other parity. Then valid UTF-8 (with a zero byte: the hex view), then the ANSI code page. */
static EdEncoding detect(const uint8_t *b, size_t n, uint32_t cp) {
    bool valid = true;
    for (size_t i = 0; i < n;) {
        if (b[i] < 0x80) { i++; continue; }
        int k = utf8_seq(b + i, n - i);
        if (!k) { valid = false; break; }
        i += (size_t)k;
    }
    bool nul = n && memchr(b, 0, n) != NULL;
    if (valid && !nul) return ED_ENC_UTF8;
    if (n >= 4 && n % 2 == 0) {
        size_t m = (n < SNIFF_MAX ? n : SNIFF_MAX) & ~(size_t)1, pairs = m / 2, z_even = 0, z_odd = 0;
        for (size_t i = 0; i < m; i += 2) {
            z_even += b[i] == 0;
            z_odd += b[i + 1] == 0;
        }
        if (z_odd * 100 >= pairs * 40 && z_even * 100 <= pairs * 5) return ED_ENC_UTF16LE;
        if (z_even * 100 >= pairs * 40 && z_odd * 100 <= pairs * 5) return ED_ENC_UTF16BE;
    }
    if (valid) return ED_ENC_UTF8;
    if (cp && cp != 65001) return ED_ENC_ANSI;
    return ED_ENC_UNKNOWN;
}

/* What the loader keeps from the scan: the UTF-8 lines joined by "\n", and the ending after each line. */
typedef struct ScanOut {
    char *text;
    size_t len, cap;
    uint8_t *eol;
    size_t lines, lcap;
    bool failed;                       /* no memory */
} ScanOut;

static bool so_text(ScanOut *o, const char *s, size_t n) {
    if (o->len + n + 1 > o->cap) {
        size_t ncap = o->cap ? o->cap * 2 : 4096;
        while (ncap < o->len + n + 1) ncap *= 2;
        char *p = realloc(o->text, ncap);
        if (!p) return false;
        o->text = p;
        o->cap = ncap;
    }
    if (n) memcpy(o->text + o->len, s, n);
    o->len += n;
    o->text[o->len] = 0;
    return true;
}

static bool so_eol(ScanOut *o, EdEol e) {
    if (o->lines == o->lcap) {
        size_t ncap = o->lcap ? o->lcap * 2 : 1024;
        uint8_t *p = realloc(o->eol, ncap);
        if (!p) return false;
        o->eol = p;
        o->lcap = ncap;
    }
    o->eol[o->lines++] = (uint8_t)e;
    return true;
}

static void so_drop(ScanOut *o) {
    free(o->text);
    free(o->eol);
    o->text = NULL;
    o->eol = NULL;
    o->len = o->cap = o->lines = o->lcap = 0;
}

/* Classifies the bytes. With o, it also keeps the decoded text (only for ED_KIND_TEXT). */
static void classify(const uint8_t *b, size_t n, uint32_t cp, EdEncoding force, EdFileInfo *info, ScanOut *o) {
    PlatFileInfo disk = info->disk;
    memset(info, 0, sizeof *info);
    info->disk = disk;
    info->encoding = ED_ENC_UTF8;
    info->new_eol = ED_EOL_CRLF;
    info->hash = ED_HASH_START;
    if (disk.attrs != PLAT_ATTR_INVALID && (disk.attrs & PLAT_ATTR_READONLY)) info->read_only |= ED_RO_ATTR;
    if (disk.links > 1) info->read_only |= ED_RO_LINKS;
    if (ed_online_only(disk.attrs)) { info->kind = ED_KIND_ONLINE_ONLY; return; }
    if (disk.size > ED_TEXT_MAX || n > ED_TEXT_MAX) { info->kind = ED_KIND_TOO_LARGE; return; }
    if (!b) n = 0;
    info->hash = ed_hash(ED_HASH_START, b, n);
    info->kind = ED_KIND_TEXT;

    /* The encoding and the BOM. */
    size_t skip = 0;
    EdEncoding enc;
    uint8_t bom[3];
    if (force != ED_ENC_UNKNOWN) {
        enc = force;
        int bl = ed_bom(enc, bom);
        if (bl && n >= (size_t)bl && !memcmp(b, bom, (size_t)bl)) { info->bom = true; skip = (size_t)bl; }
    } else if (n >= 3 && b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF) {
        enc = ED_ENC_UTF8; info->bom = true; skip = 3;
    } else if (n >= 2 && b[0] == 0xFF && b[1] == 0xFE) {
        enc = ED_ENC_UTF16LE; info->bom = true; skip = 2;
    } else if (n >= 2 && b[0] == 0xFE && b[1] == 0xFF) {
        enc = ED_ENC_UTF16BE; info->bom = true; skip = 2;
    } else {
        enc = detect(b, n, cp);
    }
    info->encoding = enc;
    if (enc == ED_ENC_ANSI) info->code_page = cp;
    if (enc == ED_ENC_UNKNOWN) info->read_only |= ED_RO_ENCODING;
    const uint8_t *t = b + skip;
    size_t tn = n - skip;
    bool wide = enc == ED_ENC_UTF16LE || enc == ED_ENC_UTF16BE;
    if (!wide && tn && memchr(t, 0, tn)) { info->kind = ED_KIND_HEX; return; }   /* U+0000 */

    /* Each line: decode it, prove that it comes back the same, and count. */
    EdCodec c;
    ed_codec_init(&c, enc, cp);
    EdSplit sp;
    ed_split_init(&sp, t, tn, enc);
    size_t cnt[4] = { 0 }, longest = 0, lines = 0, st, ln;
    bool exact_all = true, nul = false, last_empty = true, keep = o != NULL;
    EdEol e;
    if (keep) {
        o->text = malloc(tn + 16);
        if (o->text) { o->cap = tn + 16; o->text[0] = 0; }
    }
    while (ed_split_next(&sp, &st, &ln, &e)) {
        bool exact;
        int k = ed_decode_line(&c, t + st, (int)ln, &exact);
        if (k < 0) {
            info->read_only |= ED_RO_ENCODING;
            if (o) o->failed = true;
            break;
        }
        if (!exact) exact_all = false;
        if (k && memchr(c.text, 0, (size_t)k)) { nul = true; break; }
        if ((size_t)k > longest) longest = (size_t)k;
        cnt[e]++;
        lines++;
        last_empty = k == 0;
        /* The editor widget removes a leading U+FEFF from the text. One after the BOM would be lost on save: keep the
         * file. */
        if (lines == 1 && k >= 3 && !memcmp(c.text, "\xEF\xBB\xBF", 3)) info->read_only |= ED_RO_ENCODING;
        if (keep && longest > ED_LINE_MAX) keep = false;   /* ED_KIND_LARGE_LINE: no text */
        if (keep && ((lines > 1 && !so_text(o, "\n", 1)) || !so_text(o, c.text, (size_t)k) || !so_eol(o, e))) {
            o->failed = true;
            keep = false;
        }
    }
    ed_codec_free(&c);
    if (nul) { info->kind = ED_KIND_HEX; return; }
    if (!exact_all) info->read_only |= ED_RO_ENCODING;
    info->longest_line = longest > (size_t)0x7FFFFFFF ? 0x7FFFFFFF : (int)longest;
    info->eol = eol_of(cnt[ED_EOL_LF], cnt[ED_EOL_CRLF], cnt[ED_EOL_CR]);
    info->new_eol = most_frequent(cnt[ED_EOL_LF], cnt[ED_EOL_CRLF], cnt[ED_EOL_CR]);
    info->final_newline = lines > 1 && last_empty;
    if (longest > ED_LINE_MAX) info->kind = ED_KIND_LARGE_LINE;
}

void edfile_classify(const uint8_t *bytes, size_t n, uint32_t code_page, EdFileInfo *info) {
    classify(bytes, n, code_page, ED_ENC_UNKNOWN, info, NULL);
}

void edfile_classify_as(const uint8_t *bytes, size_t n, uint32_t code_page, EdEncoding enc, EdFileInfo *info) {
    classify(bytes, n, code_page, enc, info, NULL);
}

void edfile_sniff(const uint8_t *b, size_t n, uint64_t file_size, uint32_t code_page, EdFileInfo *info) {
    PlatFileInfo disk = info->disk;
    info->disk.size = n;
    classify(b, n, code_page, ED_ENC_UNKNOWN, info, NULL);
    if ((info->encoding == ED_ENC_ANSI || info->encoding == ED_ENC_UNKNOWN) && b && n < file_size) {
        /* The sample can end in the middle of a UTF-8 character: try it without that character. */
        size_t q = n;
        while (q > 0 && n - q < 4 && (b[q - 1] & 0xC0) == 0x80) q--;
        if (q > 0 && b[q - 1] >= 0xC0) {
            EdFileInfo t;
            memset(&t, 0, sizeof t);
            t.disk = disk;
            t.disk.size = q - 1;
            classify(b, q - 1, code_page, ED_ENC_UNKNOWN, &t, NULL);
            if (t.encoding == ED_ENC_UTF8) *info = t;
        }
    }
    if (info->kind == ED_KIND_LARGE_LINE) info->kind = ED_KIND_TEXT;   /* the sample cannot show the line length */
    info->disk.size = file_size;
}

/* ---- reading --------------------------------------------------------------------------------------------------- */

#define READ_PART (1u << 20)

struct EdLoader;
static void loader_set_file(struct EdLoader *l, PlatFile *f);

static PlatChar *pdup(const PlatChar *s) {
    size_t n = wcslen(s) + 1;
    PlatChar *d = malloc(n * sizeof *d);
    if (d) memcpy(d, s, n * sizeof *d);
    return d;
}

/* The map of a file with mixed line endings: the endings from the scan, the hashes of the lines of text. */
static EdEolMap *make_map(const char *text, size_t len, uint8_t *eol, size_t lines) {
    EdEolMap *m = calloc(1, sizeof *m);
    if (!m) return NULL;
    m->hash = malloc(sizeof *m->hash * (lines ? lines : 1));
    if (!m->hash || lines > 0x7FFFFFFF) { free(m->hash); free(m); return NULL; }
    size_t i = 0, line = 0;
    for (;;) {
        const char *nl = memchr(text + i, '\n', len - i);
        size_t e = nl ? (size_t)(nl - text) : len;
        if (line < lines) m->hash[line] = ed_hash(ED_HASH_START, text + i, e - i);
        line++;
        if (!nl) break;
        i = e + 1;
    }
    if (line != lines) { free(m->hash); free(m); return NULL; }
    m->count = (int)lines;
    m->eol = eol;
    return m;
}

static EdLoad *load_file(const PlatChar *path, uint32_t flags, EdEncoding enc, PlatAtomic *cancel,
                         struct EdLoader *l) {
    EdLoad *r = calloc(1, sizeof *r);
    if (!r) return NULL;
    r->path = pdup(path);
    r->info.kind = ED_KIND_ERROR;
    if (!r->path) { r->err = PLAT_ERR_NOT_ENOUGH_MEMORY; return r; }

    /* An online-only file: do not open it, because an open can download it. */
    PlatStat st;
    if (plat_stat(path, &st) && ed_online_only(st.attrs)) {
        r->info.disk.attrs = st.attrs;
        r->info.disk.size = st.size;
        r->info.disk.written = st.written;
        edfile_classify(NULL, 0, 0, &r->info);
        goto done;
    }
    PlatFile *f = plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_ALL | PLAT_OPEN_SEQUENTIAL);
    if (!f) { r->err = plat_last_error(); return r; }
    if (!plat_file_info(f, &r->info.disk)) { r->err = plat_last_error(); plat_file_close(f); return r; }
    if (flags & ED_LOAD_SNIFF) {
        /* The first ED_SNIFF_BYTES only, also of a file larger than ED_TEXT_MAX. No text. */
        if (ed_online_only(r->info.disk.attrs)) {
            plat_file_close(f);
            edfile_classify(NULL, 0, 0, &r->info);
            goto done;
        }
        if (l) loader_set_file(l, f);
        uint8_t *sb = malloc(ED_SNIFF_BYTES);
        size_t sn = 0;
        PlatErr serr = sb ? PLAT_ERR_SUCCESS : PLAT_ERR_NOT_ENOUGH_MEMORY;
        while (sb && sn < ED_SNIFF_BYTES) {
            if (cancel && plat_atomic_get(cancel)) { serr = PLAT_ERR_CANCELLED; break; }
            uint32_t got = 0;
            if (!plat_file_read(f, sb + sn, (uint32_t)(ED_SNIFF_BYTES - sn), &got)) { serr = plat_last_error(); break; }
            if (got == 0) break;
            sn += got;
        }
        if (l) loader_set_file(l, NULL);
        plat_file_close(f);
        if (cancel && plat_atomic_get(cancel)) serr = PLAT_ERR_CANCELLED;
        if (serr != PLAT_ERR_SUCCESS) { free(sb); r->err = serr; return r; }
        edfile_sniff(sb, sn, r->info.disk.size, plat_ansi_code_page(), &r->info);
        free(sb);
        goto done;
    }
    if (ed_online_only(r->info.disk.attrs) || r->info.disk.size > ED_TEXT_MAX) {
        plat_file_close(f);
        edfile_classify(NULL, 0, 0, &r->info);
        goto done;
    }
    if (l) loader_set_file(l, f);
    size_t cap = (size_t)r->info.disk.size + 1, n = 0;
    uint8_t *buf = malloc(cap);
    bool ok = buf != NULL;
    PlatErr err = ok ? PLAT_ERR_SUCCESS : PLAT_ERR_NOT_ENOUGH_MEMORY;
    while (ok) {
        if (cancel && plat_atomic_get(cancel)) { ok = false; err = PLAT_ERR_CANCELLED; break; }
        if (n == cap) {   /* the file grew after the size was read */
            if (cap > ED_TEXT_MAX) break;
            size_t ncap = cap * 2 > (size_t)ED_TEXT_MAX + 1 ? (size_t)ED_TEXT_MAX + 1 : cap * 2;
            uint8_t *nb = realloc(buf, ncap);
            if (!nb) { ok = false; err = PLAT_ERR_NOT_ENOUGH_MEMORY; break; }
            buf = nb;
            cap = ncap;
        }
        size_t want = cap - n < READ_PART ? cap - n : READ_PART;
        uint32_t got = 0;
        if (!plat_file_read(f, buf + n, (uint32_t)want, &got)) { ok = false; err = plat_last_error(); break; }
        if (got == 0) break;
        n += got;
    }
    if (l) loader_set_file(l, NULL);
    plat_file_close(f);
    if (cancel && plat_atomic_get(cancel)) { ok = false; err = PLAT_ERR_CANCELLED; }
    if (!ok) { free(buf); r->err = err; return r; }
    r->info.disk.size = n;

    /* Decode to UTF-8 lines joined by "\n", with the same line code that the save uses. */
    ScanOut o = { 0 };
    classify(buf, n, plat_ansi_code_page(), enc, &r->info, &o);
    free(buf);
    if (!o.failed && r->info.kind == ED_KIND_TEXT) {
        if (!o.text && !so_text(&o, "", 0)) o.failed = true;
        if (!o.failed && r->info.eol == ED_EOL_MIXED) {
            r->map = make_map(o.text, o.len, o.eol, o.lines);
            if (r->map) o.eol = NULL;   /* the map owns it now */
            else o.failed = true;
        }
        if (!o.failed) {
            r->text = o.text;
            r->len = o.len;
            o.text = NULL;
        }
    }
    if (o.failed) {
        ed_eolmap_free(r->map);
        r->map = NULL;
        r->info.kind = ED_KIND_ERROR;
        r->err = PLAT_ERR_NOT_ENOUGH_MEMORY;
    }
    so_drop(&o);
done:
    if (flags & ED_LOAD_COPY) r->info.read_only |= ED_RO_COPY;
    return r;
}

EdLoad *edload_read(const PlatChar *path, uint32_t flags, PlatAtomic *cancel) {
    return load_file(path, flags, ED_ENC_UNKNOWN, cancel, NULL);
}

EdLoad *edload_read_as(const PlatChar *path, uint32_t flags, EdEncoding enc, PlatAtomic *cancel) {
    return load_file(path, flags, enc, cancel, NULL);
}

void edload_free(EdLoad *r) {
    if (!r) return;
    free(r->path);
    free(r->text);
    ed_eolmap_free(r->map);
    free(r);
}

/* ---- loader thread --------------------------------------------------------------------------------------------- */

typedef struct LoadReq {
    uint64_t ticket;
    PlatChar *path;
    uint32_t flags;
    EdEncoding enc;                    /* ED_ENC_UNKNOWN: find it */
    struct LoadReq *next;
} LoadReq;

struct EdLoader {
    PlatLock lock;
    PlatCond cond;
    PlatThread *thread;
    void (*wake)(void *user);
    void *user;
    LoadReq *head, *tail;              /* the queue */
    uint64_t next_ticket;
    uint64_t current;                  /* the ticket in work, 0 when none */
    PlatAtomic cancel_current;
    PlatFile *current_file;            /* the file in work (for plat_file_cancel_io) */
    EdLoad **done;                     /* results that the UI did not take yet */
    int done_count, done_cap;
    bool stop;
};

static void loader_set_file(struct EdLoader *l, PlatFile *f) {
    plat_lock(&l->lock);
    l->current_file = f;
    plat_unlock(&l->lock);
}

static unsigned loader_main(void *arg) {
    EdLoader *l = arg;
    for (;;) {
        plat_lock(&l->lock);
        while (!l->stop && !l->head) plat_cond_wait(&l->cond, &l->lock, PLAT_FOREVER);
        if (l->stop) { plat_unlock(&l->lock); break; }
        LoadReq *q = l->head;
        l->head = q->next;
        if (!l->head) l->tail = NULL;
        l->current = q->ticket;
        plat_atomic_set(&l->cancel_current, 0);
        plat_unlock(&l->lock);

        EdLoad *r = load_file(q->path, q->flags, q->enc, &l->cancel_current, l);
        bool keep = false;
        plat_lock(&l->lock);
        l->current = 0;
        if (r && !plat_atomic_get(&l->cancel_current)) {
            if (l->done_count == l->done_cap) {
                int ncap = l->done_cap ? l->done_cap * 2 : 8;
                EdLoad **nd = realloc(l->done, (size_t)ncap * sizeof *nd);
                if (nd) { l->done = nd; l->done_cap = ncap; }
            }
            if (l->done_count < l->done_cap) {
                r->ticket = q->ticket;
                l->done[l->done_count++] = r;
                keep = true;
            }
        }
        plat_cond_wake_all(&l->cond);
        plat_unlock(&l->lock);
        if (!keep) edload_free(r);
        free(q->path);
        free(q);
        if (keep && l->wake) l->wake(l->user);
    }
    return 0;
}

EdLoader *edload_start(void (*wake)(void *user), void *user) {
    EdLoader *l = calloc(1, sizeof *l);
    if (!l) return NULL;
    plat_lock_init(&l->lock);
    plat_cond_init(&l->cond);
    l->wake = wake;
    l->user = user;
    l->thread = plat_thread_start(loader_main, l);
    if (!l->thread) { free(l); return NULL; }
    return l;
}

void edload_stop(EdLoader *l) {
    if (!l) return;
    plat_lock(&l->lock);
    l->stop = true;
    plat_atomic_set(&l->cancel_current, 1);
    if (l->current_file) plat_file_cancel_io(l->current_file);
    plat_cond_wake_all(&l->cond);
    plat_unlock(&l->lock);
    plat_thread_join(l->thread, PLAT_FOREVER);
    plat_thread_free(l->thread);
    for (LoadReq *q = l->head; q;) {
        LoadReq *next = q->next;
        free(q->path);
        free(q);
        q = next;
    }
    for (int i = 0; i < l->done_count; i++) edload_free(l->done[i]);
    free(l->done);
    free(l);
}

uint64_t edload_request(EdLoader *l, const PlatChar *path, uint32_t flags) {
    return edload_request_as(l, path, flags, ED_ENC_UNKNOWN);
}

uint64_t edload_request_as(EdLoader *l, const PlatChar *path, uint32_t flags, EdEncoding enc) {
    LoadReq *q = calloc(1, sizeof *q);
    if (!q) return 0;
    q->path = pdup(path);
    if (!q->path) { free(q); return 0; }
    q->flags = flags;
    q->enc = enc;
    plat_lock(&l->lock);
    q->ticket = ++l->next_ticket;
    if (flags & ED_LOAD_FIRST) {   /* the head of the queue */
        q->next = l->head;
        l->head = q;
        if (!l->tail) l->tail = q;
    } else {
        if (l->tail) l->tail->next = q;
        else l->head = q;
        l->tail = q;
    }
    plat_cond_wake_all(&l->cond);
    plat_unlock(&l->lock);
    return q->ticket;
}

void edload_cancel(EdLoader *l, uint64_t ticket) {
    if (!l || !ticket) return;
    LoadReq *drop = NULL;
    EdLoad *drop_result = NULL;
    plat_lock(&l->lock);
    for (LoadReq **pp = &l->head; *pp; pp = &(*pp)->next) {
        if ((*pp)->ticket == ticket) {
            drop = *pp;
            *pp = drop->next;
            if (l->tail == drop) {
                l->tail = NULL;
                for (LoadReq *q = l->head; q; q = q->next) l->tail = q;
            }
            break;
        }
    }
    if (!drop && l->current == ticket) {
        plat_atomic_set(&l->cancel_current, 1);
        if (l->current_file) plat_file_cancel_io(l->current_file);
    }
    for (int i = 0; !drop && i < l->done_count; i++) {
        if (l->done[i]->ticket == ticket) {
            drop_result = l->done[i];
            l->done[i] = l->done[--l->done_count];
            break;
        }
    }
    plat_cond_wake_all(&l->cond);
    plat_unlock(&l->lock);
    if (drop) { free(drop->path); free(drop); }
    edload_free(drop_result);
}

EdLoad *edload_take(EdLoader *l, uint64_t ticket) {
    if (!l || !ticket) return NULL;
    EdLoad *r = NULL;
    plat_lock(&l->lock);
    for (int i = 0; i < l->done_count; i++) {
        if (l->done[i]->ticket == ticket) {
            r = l->done[i];
            l->done[i] = l->done[--l->done_count];
            break;
        }
    }
    plat_unlock(&l->lock);
    return r;
}

static bool pending(EdLoader *l, uint64_t ticket) {
    if (l->current == ticket) return true;
    for (LoadReq *q = l->head; q; q = q->next) if (q->ticket == ticket) return true;
    return false;
}

bool edload_wait(EdLoader *l, uint64_t ticket, uint32_t ms) {
    uint64_t end = plat_ticks_ms() + ms;
    plat_lock(&l->lock);
    bool busy;
    while ((busy = pending(l, ticket))) {
        uint64_t now = plat_ticks_ms();
        if (now >= end) break;
        plat_cond_wait(&l->cond, &l->lock, (uint32_t)(end - now));
    }
    plat_unlock(&l->lock);
    return !busy;
}

/* ---- save ------------------------------------------------------------------------------------------------------ */

#define WRITE_PART (1u << 20)

/* The fault point of the next save (tests only). */
typedef struct Fault { EdFault kind; uint64_t after; } Fault;
static Fault g_fault;

void edfile_test_fault(EdFault kind, uint64_t after_bytes) {
    g_fault.kind = kind;
    g_fault.after = after_bytes;
}

static Fault take_fault(void) {
    Fault f = g_fault;
    g_fault.kind = ED_FAULT_NONE;
    g_fault.after = 0;
    return f;
}

static bool is_missing(PlatErr e) { return e == PLAT_ERR_FILE_NOT_FOUND || e == PLAT_ERR_PATH_NOT_FOUND; }

static bool known_identity(const PlatFileInfo *f) {
    if (f->volume) return true;
    for (size_t i = 0; i < sizeof f->id; i++) if (f->id[i]) return true;
    return false;
}

/* The units that a character adds to a name: UTF-16 units on Windows, UTF-8 bytes on Linux. A name has at most 255. */
static int name_units(wchar_t c) {
#ifdef _WIN32
    (void)c;
    return 1;
#else
    return c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
#endif
}

/* "<final><suffix>". A long file name is cut, so that the name of the temporary file is not too long. tmp has
 * PLAT_LONG_PATH_MAX + 64 characters. */
static void temp_name(wchar_t *tmp, const wchar_t *final, const wchar_t *suffix) {
    const wchar_t *leaf = wcsrchr(final, PLAT_SEP);
    leaf = leaf ? leaf + 1 : final;
    int units = (int)wcslen(suffix), keep = 0;   /* the suffix is ASCII */
    while (leaf[keep] && units + name_units(leaf[keep]) <= 255) units += name_units(leaf[keep++]);
    if (leaf[keep] && keep && leaf[keep - 1] >= 0xD800 && leaf[keep - 1] < 0xDC00) keep--;   /* not half a pair */
    _snwprintf(tmp, PLAT_LONG_PATH_MAX + 64, L"%.*ls%ls", (int)(leaf - final) + keep, final, suffix);
    tmp[PLAT_LONG_PATH_MAX + 63] = 0;
}

/* Writes bytes to the temporary file in parts, as the fault point allows. */
static bool write_parts(PlatFile *f, const uint8_t *bytes, size_t n, const Fault *fault, PlatErr *err) {
    size_t done = 0;
    while (done < n) {
        size_t k = n - done < WRITE_PART ? n - done : WRITE_PART;
        if (fault->kind == ED_FAULT_WRITE && done + k > fault->after) {
            size_t part = fault->after > done ? (size_t)(fault->after - done) : 0;
            if (part) plat_file_write_all(f, bytes + done, part);
            *err = PLAT_ERR_DISK_FULL;
            return false;
        }
        if (!plat_file_write_all(f, bytes + done, k)) { *err = plat_last_error(); return false; }
        done += k;
    }
    return true;
}

static EdSave save_with(const PlatChar *path, EdFileInfo *info, const uint8_t *bytes, size_t n, bool force,
                        PlatErr *err_out, const Fault *fault) {
    PlatErr dummy;
    PlatErr *err = err_out ? err_out : &dummy;
    *err = PLAT_ERR_SUCCESS;
    if (info->read_only) return ED_SAVE_READ_ONLY;
    if (n > ED_TEXT_MAX) return ED_SAVE_TOO_LARGE;

    PlatChar *final = malloc(sizeof(PlatChar) * PLAT_LONG_PATH_MAX);
    PlatChar *tmp = malloc(sizeof(PlatChar) * (PLAT_LONG_PATH_MAX + 64));
    if (!final || !tmp) { free(final); free(tmp); *err = PLAT_ERR_NOT_ENOUGH_MEMORY; return ED_SAVE_FAILED; }
    EdSave result = ED_SAVE_FAILED;

    /* 1. The final path: a symbolic link stays a link, and its target gets the text. */
    bool exists = true;
    PlatFileInfo now;
    memset(&now, 0, sizeof now);
    PlatFile *t = plat_file_open(path, PLAT_OPEN_ATTRS | PLAT_SHARE_ALL);
    if (t) {
        bool ok = plat_file_final_path(t, final, PLAT_LONG_PATH_MAX) && plat_file_info(t, &now);
        if (!ok) *err = plat_last_error();
        plat_file_close(t);
        if (!ok) goto out;
    } else {
        PlatErr e = plat_last_error();
        if (!is_missing(e)) { *err = e; goto out; }
        exists = false;
        wchar_t *full = malloc(sizeof(wchar_t) * PLAT_LONG_PATH_MAX);
        if (!full) { *err = PLAT_ERR_NOT_ENOUGH_MEMORY; goto out; }
        if (!plat_full_path(path, full, PLAT_LONG_PATH_MAX)) { *err = plat_last_error(); free(full); goto out; }
        path_for_api(final, PLAT_LONG_PATH_MAX, full);
        free(full);
    }

    /* 2. The read-only attribute and hard links. */
    if (exists) {
        uint32_t ro = 0;
        if (now.attrs & PLAT_ATTR_READONLY) ro |= ED_RO_ATTR;
        if (now.links > 1) ro |= ED_RO_LINKS;
        if (ro) { info->read_only |= ro; result = ED_SAVE_READ_ONLY; goto out; }
    }

    /* 3. A change on the disk after the read: another file at the path (a new identity), another size or written
     * time, or no file. */
    if (!force) {
        bool had_file = info->disk.size || info->disk.written || known_identity(&info->disk);
        if (!exists) {
            if (had_file) { *err = PLAT_ERR_FILE_NOT_FOUND; result = ED_SAVE_GONE; goto out; }
        } else if ((known_identity(&info->disk) && !plat_same_file(&now, &info->disk)) ||
                   now.size != info->disk.size || now.written != info->disk.written) {
            result = ED_SAVE_CHANGED;
            goto out;
        }
    }

    /* 4. The temporary file, in the same folder. */
    static PlatAtomic counter;
    PlatFile *f = NULL;
    for (int tries = 0; tries < 50 && !f; tries++) {
        wchar_t suffix[64];
        _snwprintf(suffix, 64, L".~conq-%lu-%ld.tmp", (unsigned long)plat_process_id(), plat_atomic_inc(&counter));
        suffix[63] = 0;
        temp_name(tmp, final, suffix);
        f = plat_file_open(tmp, PLAT_OPEN_WRITE | PLAT_CREATE_NEW);
        if (!f) {
            PlatErr e = plat_last_error();
            if (e != PLAT_ERR_FILE_EXISTS && e != PLAT_ERR_ALREADY_EXISTS) { *err = e; goto out; }
        }
    }
    if (!f) { *err = PLAT_ERR_FILE_EXISTS; goto out; }

    /* 5. Write, flush, close, check the size. */
    PlatErr werr = PLAT_ERR_SUCCESS;
    bool ok = write_parts(f, bytes, n, fault, &werr);
    if (ok && fault->kind == ED_FAULT_FLUSH) { ok = false; werr = PLAT_ERR_WRITE_FAULT; }
    if (ok && !plat_file_flush(f)) { ok = false; werr = plat_last_error(); }
    uint64_t size = 0;
    if (ok && (!plat_file_size(f, &size) || size != n)) {
        ok = false;
        werr = plat_last_error();
        if (!werr) werr = PLAT_ERR_WRITE_FAULT;
    }
    plat_file_close(f);
    if (ok && fault->kind == ED_FAULT_STOP) {   /* as a crash: the temporary file stays */
        *err = PLAT_ERR_CANCELLED;
        goto out;
    }

    /* 6. Replace the target. */
    bool keep = false;
    if (ok) {
        PlatErr e;
        if (exists) {
            if (fault->kind == ED_FAULT_REPLACE) e = PLAT_ERR_ACCESS_DENIED;
            else if (fault->kind == ED_FAULT_REPLACE_GONE) {
                plat_delete_file(final);
                e = PLAT_ERR_UNABLE_TO_MOVE_REPLACEMENT;
            } else {
                e = plat_replace_file(final, tmp);
            }
            if (e == PLAT_ERR_INVALID_FUNCTION || e == PLAT_ERR_NOT_SUPPORTED)
                e = plat_move(tmp, final, PLAT_MOVE_REPLACE | PLAT_MOVE_WRITE_THROUGH) ? PLAT_ERR_SUCCESS
                                                                                     : plat_last_error();
            /* A failed replace can remove the target. Then the temporary file is the only copy of the text: give
             * it the target's name, or keep it. */
            PlatFileInfo gone;
            if (e != PLAT_ERR_SUCCESS && !plat_path_info(final, false, &gone)) {
                if (plat_move(tmp, final, PLAT_MOVE_WRITE_THROUGH)) e = PLAT_ERR_SUCCESS;
                else keep = true;
            }
        } else {
            e = plat_move(tmp, final, PLAT_MOVE_WRITE_THROUGH) ? PLAT_ERR_SUCCESS : plat_last_error();
        }
        if (e != PLAT_ERR_SUCCESS) { ok = false; werr = e; }
    }

    /* 7. A failure: the temporary file goes, the original stays. When the original is gone, the temporary file
     * stays (ED_SAVE_KEPT). */
    if (!ok) {
        if (!keep) plat_delete_file(tmp);
        *err = werr;
        result = keep ? ED_SAVE_KEPT : ED_SAVE_FAILED;
        goto out;
    }

    /* 8. The new state of the disk. */
    PlatFileInfo after;
    if (plat_path_info(final, false, &after)) info->disk = after;
    else { info->disk.size = n; }
    info->hash = ed_hash(ED_HASH_START, bytes, n);
    result = ED_SAVE_OK;
out:
    free(final);
    free(tmp);
    return result;
}

/* The bytes of the new file, in memory. */
typedef struct Out {
    uint8_t *p;
    size_t len, cap;
    bool too_large, failed;
} Out;

static bool out_put(Out *o, const void *d, size_t n) {
    if (o->failed || o->too_large) return false;
    if (o->len + n > ED_TEXT_MAX) { o->too_large = true; return false; }
    if (o->len + n > o->cap) {
        size_t ncap = o->cap ? o->cap * 2 : 64u * 1024u;
        while (ncap < o->len + n) ncap *= 2;
        uint8_t *p = realloc(o->p, ncap);
        if (!p) { o->failed = true; return false; }
        o->p = p;
        o->cap = ncap;
    }
    if (n) memcpy(o->p + o->len, d, n);
    o->len += n;
    return true;
}

/* The ending after each line of a mixed document (section 2.3 of the plan): a line that the diff matches keeps its
 * old ending; in a changed block, the k-th new line gets the ending of the k-th old line; other lines get fresh. */
static bool map_endings(const EdEolMap *old, const uint64_t *hashes, int n, EdEol fresh, uint8_t *ends) {
    EdDiffOp *ops = NULL;
    int k = eddiff_lines(old->hash, old->count, hashes, n, &ops);
    if (k < 0) return false;
    for (int i = 0; i < k; i++) {
        const EdDiffOp *op = &ops[i];
        for (int j = 0; j < op->bn; j++) {
            EdEol e = fresh;
            if (op->kind == ED_DIFF_SAME || j < op->an) {
                EdEol was = (EdEol)old->eol[op->a + j];
                if (is_style(was)) e = was;
            }
            ends[op->b + j] = (uint8_t)e;
        }
    }
    free(ops);
    return true;
}

EdSave edfile_save_text(const PlatChar *path, EdFileInfo *info, EdSaveArgs *a) {
    Fault fault = take_fault();
    a->err = PLAT_ERR_SUCCESS;
    a->bad_line = a->bad_col = -1;
    if (info->read_only) return ED_SAVE_READ_ONLY;
    const EdText *t = a->text;
    int n = t->count(t->user);
    if (n < 0) n = 0;
    EdEncoding enc = info->encoding == ED_ENC_UNKNOWN ? ED_ENC_UTF8 : info->encoding;
    EdEol fresh = is_style(info->new_eol) ? info->new_eol : ED_EOL_CRLF;
    EdEol style = is_style(info->eol) ? info->eol : fresh;
    EdEolMap *old = a->map && *a->map && info->eol == ED_EOL_MIXED ? *a->map : NULL;

    EdSave result = ED_SAVE_FAILED;
    uint8_t *ends = malloc((size_t)(n ? n : 1));
    uint64_t *hashes = NULL;
    EdEolMap *next = NULL;
    Out out = { 0 };
    EdCodec c;
    ed_codec_init(&c, enc, info->code_page);
    int longest = 0, last_len = 0;
    if (!ends) goto no_memory;

    /* 1. The line endings. */
    if (old) {
        hashes = malloc(sizeof *hashes * (size_t)(n ? n : 1));
        next = calloc(1, sizeof *next);
        if (!hashes || !next) goto no_memory;
        for (int i = 0; i < n; i++) {
            int len = 0;
            const char *s = t->line(t->user, i, &len);
            hashes[i] = ed_hash(ED_HASH_START, s, len > 0 ? (size_t)len : 0);
        }
        if (!map_endings(old, hashes, n, fresh, ends)) goto no_memory;
    } else {
        memset(ends, (int)style, (size_t)n);
    }
    if (n) ends[n - 1] = ED_EOL_NONE;

    /* 2. The bytes: the BOM, then each line and its ending, through the codec of the load. */
    uint8_t bom[3];
    int bl = info->bom ? ed_bom(enc, bom) : 0;
    if (bl) out_put(&out, bom, (size_t)bl);
    for (int i = 0; i < n && !out.failed && !out.too_large; i++) {
        int len = 0;
        const char *s = t->line(t->user, i, &len);
        if (len < 0) len = 0;
        int col = -1;
        int k = ed_encode_line(&c, s, len, &col);
        if (k == -2) { a->bad_line = i; a->bad_col = col; result = ED_SAVE_ENCODING; goto done; }
        if (k < 0) goto no_memory;
        out_put(&out, c.bytes, (size_t)k);
        uint8_t eb[4];
        int el = ed_encode_eol(enc, (EdEol)ends[i], eb);
        if (el) out_put(&out, eb, (size_t)el);
        if (len > longest) longest = len;
        last_len = len;
    }
    if (out.too_large) { result = ED_SAVE_TOO_LARGE; goto done; }
    if (out.failed) goto no_memory;

    /* 3. The safe save. */
    result = save_with(path, info, out.p, out.len, a->force, &a->err, &fault);
    if (result != ED_SAVE_OK) goto done;

    /* 4. What the file has now. */
    size_t cnt[4] = { 0 };
    for (int i = 0; i + 1 < n; i++) cnt[ends[i]]++;
    EdEol now = eol_of(cnt[ED_EOL_LF], cnt[ED_EOL_CRLF], cnt[ED_EOL_CR]);
    if (now == ED_EOL_MIXED && next) {
        next->count = n;
        next->eol = ends;
        next->hash = hashes;
        ends = NULL;
        hashes = NULL;
        ed_eolmap_free(*a->map);
        *a->map = next;
        next = NULL;
        info->eol = ED_EOL_MIXED;
    } else {
        if (a->map && *a->map) { ed_eolmap_free(*a->map); *a->map = NULL; }
        if (now != ED_EOL_NONE) info->eol = now;
        else if (info->eol == ED_EOL_MIXED) info->eol = fresh;
    }
    if (now != ED_EOL_NONE) info->new_eol = most_frequent(cnt[ED_EOL_LF], cnt[ED_EOL_CRLF], cnt[ED_EOL_CR]);
    info->longest_line = longest;
    info->final_newline = n > 1 && last_len == 0;
    goto done;
no_memory:
    a->err = PLAT_ERR_NOT_ENOUGH_MEMORY;
    result = ED_SAVE_FAILED;
done:
    ed_codec_free(&c);
    free(out.p);
    free(ends);
    free(hashes);
    free(next);
    return result;
}

EdSave edfile_save_bytes(const PlatChar *path, EdFileInfo *info, const void *bytes, size_t n, bool force,
                         PlatErr *err) {
    Fault fault = take_fault();
    return save_with(path, info, bytes, n, force, err, &fault);
}

/* ---- indentation ----------------------------------------------------------------------------------------------- */

EdIndent ed_detect_indent(const EdText *t) {
    EdIndent r = { false, 4 };
    int n = t->count(t->user);
    if (n > 2000) n = 2000;
    int tab_lines = 0, space_lines = 0, prev = -1;
    int hist[9] = { 0 };
    for (int i = 0; i < n; i++) {
        int len = 0;
        const char *s = t->line(t->user, i, &len);
        int k = 0;
        while (k < len && (s[k] == ' ' || s[k] == '\t')) k++;
        if (k == len) continue;                   /* an empty line, or only white space */
        if (s[0] == '\t') { tab_lines++; prev = -1; continue; }
        if (s[k] == '*') continue;                /* the next line of a C block comment */
        if (k > 0) space_lines++;
        if (prev >= 0) {
            int d = k > prev ? k - prev : prev - k;
            if (d == 2 || d == 3 || d == 4 || d == 8) hist[d]++;
        }
        prev = k;
    }
    if (tab_lines > space_lines) { r.tabs = true; return r; }
    static const int order[] = { 4, 2, 8, 3 };
    int best = 0;
    for (int i = 0; i < 4; i++) if (hist[order[i]] > hist[best]) best = order[i];
    if (best) r.width = best;
    return r;
}
