/* edbig.c: the reader of the large-file view (edbig.h).
 *
 * Threads: the UI calls the public functions; one worker thread does all reads. The lock keeps the published data
 * (info, the wanted lines, the line cache, the find and copy requests and results). The worker keeps the index,
 * the block cache, the line steps and the codec for itself: no lock is necessary for them.
 *
 * Line positions: the start of line 0 is after the BOM. The split is the split of the editor (edtext.c): LF, CRLF
 * and a lone CR, in the code units of the encoding. A text has one line more than line endings, so a file that ends
 * with a line ending has an empty last line. */
#include "edbig.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NONE       UINT64_MAX
#define LINE_CACHE 256              /* lines that the UI can get without a wait */
#define STEPS      4                /* steps of the index with the start and the end of each line */
#define WAKE_MS    40               /* the progress of the index wakes the UI at most this often */
#define QUERY_MAX  1024             /* bytes of a find query (UTF-8), with the 0 */
#define PAT_MAX    (QUERY_MAX * 4)  /* bytes of the query in the encoding of the file */

typedef struct Block {
    uint64_t index;                 /* block number; NONE: empty */
    uint32_t len;                   /* bytes in the block (fewer at the end of the file) */
    uint64_t used;
    uint8_t *data;
} Block;

/* The lines of one step of the index: lines [k * ED_BIG_STEP, k * ED_BIG_STEP + ED_BIG_STEP). */
typedef struct Step {
    uint64_t k;                     /* NONE: empty */
    int n;                          /* lines with a known start and end */
    bool last;                      /* line n - 1 is the last line of the file */
    uint64_t used;
    uint64_t start[ED_BIG_STEP + 1];
    uint64_t end[ED_BIG_STEP];      /* the position of the line ending (or the end of the file) */
} Step;

typedef struct Line {
    uint64_t line;                  /* NONE: empty */
    uint64_t used;
    uint64_t full;                  /* the UTF-8 length of the whole line */
    int len;                        /* the length of text, or ED_BIG_FAILED */
    char *text;                     /* ED_BIG_TEXT + 1 bytes */
} Line;

struct EdBig {
    PlatChar *path;
    void (*wake)(void *user);
    void *user;
    PlatThread *thread;
    PlatEvent *signal;              /* automatic: new work, or close */
    PlatAtomic cancel;
    PlatAtomic want_seq;            /* changes with each new range of wanted lines */

    /* ---- under the lock ---- */
    PlatLock lock;
    EdBigInfo info;
    uint64_t want_first;
    int want_count;
    Line cache[LINE_CACHE];
    uint64_t clock;
    uint32_t find_req;              /* the number of the newest find */
    char find_query[QUERY_MAX];
    bool find_case, find_stop;
    uint64_t find_from;
    uint32_t copy_req;              /* the number of the newest copy */
    uint64_t copy_line;
    char *copy_text;                /* the result (owned until edbig_take_copy) */
    size_t copy_len;
    uint64_t copy_of;
    bool copy_ready, copy_cut, copy_failed;
    PlatFile *file;                 /* the file of a read now (for plat_file_cancel_io) */

    /* ---- the worker only ---- */
    uint64_t size;
    uint32_t bom;                   /* bytes of the BOM: the start of line 0 */
    int unit;                       /* 1, or 2 for UTF-16 */
    bool le;
    EdEncoding enc;
    EdCodec codec;
    Block blocks[ED_BIG_BLOCKS];
    uint64_t bclock;
    Step *steps;                    /* STEPS of them */
    uint64_t sclock;
    uint64_t *idx;                  /* the start of each ED_BIG_STEP-th line */
    size_t nidx, idx_cap;
    uint8_t *part;                  /* ED_BIG_PART + PAT_MAX + 4 bytes */
    uint8_t *raw;                   /* the bytes of a line for display */
    uint64_t scan_pos, lines, n_lf, n_crlf, n_cr;
    bool cr_pending, scan_done;
    uint64_t last_wake;
    /* the find in work */
    uint32_t find_run;              /* the number of the find in work (0: none) */
    bool find_started;
    bool find_fold;
    uint8_t pat[PAT_MAX];
    int plen;
    uint64_t find_line0, fpos, fline;
    uint32_t copy_run;
};

/* ---- small helpers ------------------------------------------------------------------------------------------------ */

static PlatChar *pdup(const PlatChar *s) {
    size_t n = wcslen(s) + 1;
    PlatChar *d = malloc(n * sizeof *d);
    if (d) memcpy(d, s, n * sizeof *d);
    return d;
}

static void wake_ui(EdBig *b) {
    b->last_wake = plat_ticks_ms();
    if (b->wake) b->wake(b->user);
}

static bool cancelled(EdBig *b) { return plat_atomic_get(&b->cancel) != 0; }

static void set_file(EdBig *b, PlatFile *f) {
    plat_lock(&b->lock);
    b->file = f;
    plat_unlock(&b->lock);
}

static EdEol eol_of(uint64_t lf, uint64_t crlf, uint64_t cr) {
    int kinds = (lf > 0) + (crlf > 0) + (cr > 0);
    if (kinds == 0) return ED_EOL_NONE;
    if (kinds > 1) return ED_EOL_MIXED;
    return lf ? ED_EOL_LF : crlf ? ED_EOL_CRLF : ED_EOL_CR;
}

static EdEol most_frequent(uint64_t lf, uint64_t crlf, uint64_t cr) {
    if (crlf >= lf && crlf >= cr) return ED_EOL_CRLF;
    return lf >= cr ? ED_EOL_LF : ED_EOL_CR;
}

/* ---- reads -------------------------------------------------------------------------------------------------------- */

/* Reads up to n bytes at off. It opens the file and closes it again. *got: the bytes read (fewer at the end). */
static bool read_at(EdBig *b, uint64_t off, uint8_t *buf, uint32_t n, uint32_t *got) {
    *got = 0;
    if (cancelled(b)) { plat_set_last_error(PLAT_ERR_CANCELLED); return false; }
    PlatFile *f = plat_file_open(b->path, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    if (!f) return false;
    set_file(b, f);
    bool ok = plat_file_seek(f, (int64_t)off, PLAT_SEEK_SET, NULL);
    uint32_t total = 0;
    while (ok && total < n) {
        uint32_t g = 0;
        ok = plat_file_read(f, buf + total, n - total, &g);
        if (!ok || g == 0) break;
        total += g;
    }
    PlatErr err = ok ? PLAT_ERR_SUCCESS : plat_last_error();
    set_file(b, NULL);
    plat_file_close(f);
    if (cancelled(b)) { plat_set_last_error(PLAT_ERR_CANCELLED); return false; }
    *got = total;
    if (!ok) plat_set_last_error(err);
    return ok;
}

/* The block with this number, read when it is not in the cache. NULL when the read failed. */
static Block *block(EdBig *b, uint64_t index) {
    Block *slot = NULL;
    for (int i = 0; i < ED_BIG_BLOCKS; i++) {
        Block *k = &b->blocks[i];
        if (k->index == index) { k->used = ++b->bclock; return k; }
    }
    for (int i = 0; i < ED_BIG_BLOCKS; i++) {   /* an empty block, else the block with the oldest use */
        Block *k = &b->blocks[i];
        if (k->index == NONE) { slot = k; break; }
        if (!slot || k->used < slot->used) slot = k;
    }
    if (!slot->data && !(slot->data = malloc(ED_BIG_BLOCK))) { plat_set_last_error(PLAT_ERR_NOT_ENOUGH_MEMORY); return NULL; }
    slot->index = NONE;
    uint32_t got = 0;
    if (!read_at(b, index * ED_BIG_BLOCK, slot->data, ED_BIG_BLOCK, &got)) return NULL;
    uint64_t at = index * ED_BIG_BLOCK;
    if (at + got > b->size) got = at < b->size ? (uint32_t)(b->size - at) : 0;   /* the size of the view stays */
    slot->index = index;
    slot->len = got;
    slot->used = ++b->bclock;
    return slot;
}

/* Copies n bytes from off (fewer at the end of the file). Returns the bytes copied, -1 when a read failed. */
static int64_t read_range(EdBig *b, uint64_t off, uint8_t *out, uint64_t n) {
    uint64_t done = 0;
    while (done < n && off < b->size) {
        Block *k = block(b, off / ED_BIG_BLOCK);
        if (!k) return -1;
        uint32_t at = (uint32_t)(off % ED_BIG_BLOCK);
        if (at >= k->len) break;   /* the file became shorter */
        uint64_t c = k->len - at;
        if (c > n - done) c = n - done;
        memcpy(out + done, k->data + at, (size_t)c);
        done += c;
        off += c;
    }
    return (int64_t)done;
}

static unsigned unit_of(const EdBig *b, const uint8_t *p) {
    if (b->unit == 1) return p[0];
    return b->le ? (unsigned)(p[0] | p[1] << 8) : (unsigned)(p[0] << 8 | p[1]);
}

/* The code unit at pos, or -1 at the end of the file. *ok is false when the read failed. */
static long unit_at(EdBig *b, uint64_t pos, bool *ok) {
    if (pos + (uint64_t)b->unit > b->size) return -1;
    Block *k = block(b, pos / ED_BIG_BLOCK);
    if (!k) { *ok = false; return -1; }
    uint32_t at = (uint32_t)(pos % ED_BIG_BLOCK);
    if (at + (uint32_t)b->unit > k->len) return -1;
    return (long)unit_of(b, k->data + at);
}

/* The end of the line that starts at s (the position of its line ending, or the end of the file), and the start of
 * the next line (NONE after the last line). False when a read failed or the view closes. */
static bool scan_line(EdBig *b, uint64_t s, uint64_t *end, uint64_t *next) {
    uint64_t pos = s;
    uint32_t u = (uint32_t)b->unit;
    for (;;) {
        if (cancelled(b)) return false;
        if (pos + u > b->size) { *end = b->size; *next = NONE; return true; }
        Block *k = block(b, pos / ED_BIG_BLOCK);
        if (!k) return false;
        uint32_t at = (uint32_t)(pos % ED_BIG_BLOCK), lim = k->len;
        if (at + u > lim) { *end = b->size; *next = NONE; return true; }   /* the file became shorter */
        uint32_t i = at;
        if (u == 1) {
            const uint8_t *d = k->data;
            while (i < lim && (d[i] > '\r' || (d[i] != '\n' && d[i] != '\r'))) i++;
        } else {
            while (i + u <= lim) {
                unsigned c = unit_of(b, k->data + i);
                if (c == '\n' || c == '\r') break;
                i += u;
            }
        }
        uint64_t x = k->index * ED_BIG_BLOCK + i;
        if (i + u > lim) {   /* no line ending in this block */
            if (lim < ED_BIG_BLOCK) { *end = b->size; *next = NONE; return true; }
            pos = x;
            continue;
        }
        *end = x;
        if (unit_of(b, k->data + i) == '\n') { *next = x + u; return true; }
        bool ok = true;
        long c = unit_at(b, x + u, &ok);
        if (!ok) return false;
        *next = c == '\n' ? x + 2 * u : x + u;
        return true;
    }
}

/* ---- the steps of the index ----------------------------------------------------------------------------------------- */

static Step *step_get(EdBig *b, uint64_t k) {
    Step *slot = NULL;
    for (int i = 0; i < STEPS; i++) {
        Step *s = &b->steps[i];
        if (s->k == k) { s->used = ++b->sclock; return s; }
    }
    for (int i = 0; i < STEPS; i++) {
        Step *s = &b->steps[i];
        if (s->k == NONE) { slot = s; break; }
        if (!slot || s->used < slot->used) slot = s;
    }
    slot->k = k;
    slot->n = 0;
    slot->last = false;
    slot->start[0] = b->idx[k];
    slot->used = ++b->sclock;
    return slot;
}

/* The start and the end of a line. 1: found; 0: the index does not reach the line, or it is after the end of the
 * file; -1: a read failed. */
static int line_span(EdBig *b, uint64_t line, uint64_t *s, uint64_t *e) {
    uint64_t k = line / ED_BIG_STEP;
    int j = (int)(line % ED_BIG_STEP);
    if (k >= b->nidx) return 0;
    Step *v = step_get(b, k);
    while (v->n <= j) {
        if (v->last) return 0;
        uint64_t end, next;
        if (!scan_line(b, v->start[v->n], &end, &next)) return -1;
        v->end[v->n] = end;
        v->n++;
        if (next == NONE) v->last = true;
        else v->start[v->n] = next;
    }
    *s = v->start[j];
    *e = v->end[j];
    return 1;
}

/* ---- the text of a line ------------------------------------------------------------------------------------------- */

/* The UTF-8 length of the bytes [s, e) of the file. UTF-8: the bytes of the file. */
static bool utf8_length(EdBig *b, uint64_t s, uint64_t e, uint64_t *out) {
    if (b->enc == ED_ENC_UTF8 || b->enc == ED_ENC_UNKNOWN) { *out = e - s; return true; }
    uint64_t total = 0, pos = s;
    bool high = false;   /* UTF-16: the unit before was a high surrogate */
    while (pos < e) {
        if (cancelled(b)) return false;
        uint64_t n = e - pos < ED_BIG_BLOCK ? e - pos : ED_BIG_BLOCK;
        int64_t got = read_range(b, pos, b->part, n);
        if (got < 0) return false;
        if (got == 0) break;   /* the file became shorter */
        if (b->unit == 2) {
            for (int64_t i = 0; i + 1 < got; i += 2) {
                unsigned c = unit_of(b, b->part + i);
                if (c >= 0xDC00 && c <= 0xDFFF && high) { high = false; continue; }   /* counted with its pair */
                high = c >= 0xD800 && c <= 0xDBFF;
                total += c < 0x80 ? 1 : c < 0x800 ? 2 : high ? 4 : 3;
            }
            pos += (uint64_t)got & ~(uint64_t)1;
            if (got < 2) break;
        } else {   /* ANSI: decode in parts that end after a byte below 0x40, which is never the second byte of a pair */
            int64_t cut = got;
            if (pos + (uint64_t)got < e) {
                int64_t i = got;
                while (i > got - 16 && i > 1 && b->part[i - 1] >= 0x40) i--;
                if (i > got - 16 && i > 1) cut = i;
            }
            bool exact;
            int k = ed_decode_line(&b->codec, b->part, (int)cut, &exact);
            if (k < 0) { plat_set_last_error(PLAT_ERR_NOT_ENOUGH_MEMORY); return false; }
            total += (uint64_t)k;
            pos += (uint64_t)cut;
        }
    }
    *out = total;
    return true;
}

/* The decoded text of the line [s, e), at most cap UTF-8 bytes (never a part of a character). The text is in
 * b->codec.text; NUL characters become spaces. *full: the UTF-8 length of the whole line. Returns the length, -1 on a
 * failure. raw must have room for cap * 2 bytes. */
static int line_text(EdBig *b, uint64_t s, uint64_t e, uint8_t *raw, int cap, uint64_t *full) {
    uint64_t want = (uint64_t)cap * (uint64_t)b->unit, len = e - s;
    uint64_t n = len < want ? len : want;
    int64_t got = read_range(b, s, raw, n);
    if (got < 0) return -1;
    n = (uint64_t)got;
    bool whole = n == len;
    if (!whole) {   /* never a part of a character at the cut */
        if (b->unit == 2) {
            n &= ~(uint64_t)1;
            if (n >= 2) {
                unsigned c = unit_of(b, raw + n - 2);
                if (c >= 0xD800 && c <= 0xDBFF) n -= 2;
            }
        } else if (b->enc == ED_ENC_UTF8 || b->enc == ED_ENC_UNKNOWN) {
            uint64_t q = n;
            while (q > 0 && n - q < 4 && (raw[q - 1] & 0xC0) == 0x80) q--;
            if (q > 0) {
                uint8_t lead = raw[q - 1];
                uint64_t need = lead < 0xC0 ? 1 : lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : 2;
                if (q - 1 + need > n) n = q - 1;
            }
        }
    }
    bool exact;
    int k = ed_decode_line(&b->codec, raw, (int)n, &exact);
    if (k < 0) { plat_set_last_error(PLAT_ERR_NOT_ENOUGH_MEMORY); return -1; }
    char *t = b->codec.text;
    for (int i = 0; i < k; i++) if (!t[i]) t[i] = ' ';
    if (whole) *full = (uint64_t)k;
    else if (!utf8_length(b, s, e, full)) return -1;
    if (k > cap) {
        int m = cap;
        while (m > 0 && ((uint8_t)t[m] & 0xC0) == 0x80) m--;
        k = m;
        t[k] = 0;
    }
    if (*full < (uint64_t)k) *full = (uint64_t)k;
    return k;
}

/* ---- the lines that the UI wants -------------------------------------------------------------------------------- */

static Line *cache_find(EdBig *b, uint64_t line) {
    for (int i = 0; i < LINE_CACHE; i++) if (b->cache[i].line == line) return &b->cache[i];
    return NULL;
}

/* A place for a new line: an empty one, else the one with the oldest use outside the wanted lines. Lock held. */
static Line *cache_slot(EdBig *b) {
    Line *slot = NULL;
    for (int i = 0; i < LINE_CACHE; i++) {
        Line *c = &b->cache[i];
        if (c->line == NONE) return c;
        bool wanted = c->line >= b->want_first && c->line - b->want_first < (uint64_t)b->want_count;
        if (wanted) continue;
        if (!slot || c->used < slot->used) slot = c;
    }
    return slot ? slot : &b->cache[0];
}

/* Reads the wanted lines that the cache does not have. True when it did work. */
static bool serve_lines(EdBig *b) {
    plat_lock(&b->lock);
    uint64_t first = b->want_first;
    int count = b->want_count;
    plat_unlock(&b->lock);
    long seq = plat_atomic_get(&b->want_seq);
    bool did = false;
    for (int i = 0; i < count; i++) {
        uint64_t line = first + (uint64_t)i;
        if (line >= b->lines || cancelled(b)) break;
        plat_lock(&b->lock);
        bool have = cache_find(b, line) != NULL;
        plat_unlock(&b->lock);
        if (have) continue;
        uint64_t s, e, full = 0;
        int r = line_span(b, line, &s, &e);
        if (r == 0) continue;
        int len = r < 0 ? ED_BIG_FAILED : line_text(b, s, e, b->raw, ED_BIG_TEXT, &full);
        if (len < 0) len = ED_BIG_FAILED;
        if (cancelled(b)) break;
        plat_lock(&b->lock);
        Line *c = cache_slot(b);
        if (!c->text) c->text = malloc(ED_BIG_TEXT + 1);
        if (c->text) {
            c->line = line;
            c->used = ++b->clock;
            c->len = len;
            c->full = full;
            if (len >= 0) {
                memcpy(c->text, b->codec.text, (size_t)len);
                c->text[len] = 0;
            }
        }
        plat_unlock(&b->lock);
        did = true;
        if (plat_atomic_get(&b->want_seq) != seq) break;   /* the UI shows other lines now */
    }
    if (did) wake_ui(b);
    return did;
}

/* ---- copy --------------------------------------------------------------------------------------------------------- */

static bool serve_copy(EdBig *b) {
    plat_lock(&b->lock);
    uint32_t seq = b->copy_req;
    uint64_t line = b->copy_line;
    plat_unlock(&b->lock);
    if (seq == b->copy_run) return false;
    uint64_t s, e, full = 0;
    int r = line_span(b, line, &s, &e);
    if (r == 0 && !b->scan_done) return false;   /* the index does not reach the line yet */
    b->copy_run = seq;
    char *text = NULL;
    int len = -1;
    uint8_t *raw = r > 0 ? malloc((size_t)ED_BIG_COPY_MAX * 2) : NULL;
    if (raw) len = line_text(b, s, e, raw, (int)ED_BIG_COPY_MAX, &full);
    free(raw);
    if (len >= 0 && (text = malloc((size_t)len + 1)) != NULL) {
        memcpy(text, b->codec.text, (size_t)len);
        text[len] = 0;
    }
    plat_lock(&b->lock);
    if (b->copy_req == seq) {
        free(b->copy_text);
        b->copy_text = text;
        b->copy_len = text ? (size_t)len : 0;
        b->copy_of = line;
        b->copy_cut = text && full > (uint64_t)len;
        b->copy_failed = !text;
        b->copy_ready = true;
        text = NULL;
    }
    plat_unlock(&b->lock);
    free(text);
    wake_ui(b);
    return true;
}

/* ---- find --------------------------------------------------------------------------------------------------------- */

static unsigned fold(unsigned c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

/* Line endings in buf[a, z): LF, and CR without LF after it. got: the bytes in buf; eof: buf ends at the end of the
 * file (a CR at the end is then a line ending). */
static uint64_t count_endings(const EdBig *b, const uint8_t *buf, uint32_t a, uint32_t z, uint32_t got, bool eof) {
    uint64_t n = 0;
    uint32_t u = (uint32_t)b->unit;
    for (uint32_t x = a; x + u <= z; x += u) {
        unsigned c = b->unit == 1 ? buf[x] : unit_of(b, buf + x);
        if (c > '\r') continue;
        if (c == '\n') n++;
        else if (c == '\r') {
            if (x + 2 * u <= got) n += (b->unit == 1 ? buf[x + 1] : unit_of(b, buf + x + u)) != '\n';
            else n += eof;
        }
    }
    return n;
}

/* The first match that starts in buf[0, span) and ends in buf[0, got). Returns its position, or UINT32_MAX. */
static uint32_t search(const EdBig *b, const uint8_t *buf, uint32_t span, uint32_t got) {
    uint32_t m = (uint32_t)b->plen, u = (uint32_t)b->unit;
    if (m == 0 || got < m) return UINT32_MAX;
    uint32_t last = got - m;
    if (last >= span) last = span - 1;
    if (u == 1) {
        /* memchr finds the candidates for the first byte; a letter without match case has two forms */
        uint8_t p0 = b->pat[0], p1 = b->find_fold && p0 >= 'a' && p0 <= 'z' ? (uint8_t)(p0 - 32) : p0;
        const uint8_t *n0 = NULL, *n1 = NULL;
        bool end0 = false, end1 = p1 == p0;   /* no more of that byte */
        uint32_t j = 0;
        while (j <= last) {
            size_t left = (size_t)(last - j + 1);
            if (!end0 && (!n0 || n0 < buf + j)) end0 = !(n0 = memchr(buf + j, p0, left));
            if (!end1 && (!n1 || n1 < buf + j)) end1 = !(n1 = memchr(buf + j, p1, left));
            if (end0) n0 = NULL;
            if (end1) n1 = NULL;
            const uint8_t *q = p1 == p0 ? n0 : !n0 ? n1 : !n1 ? n0 : n0 < n1 ? n0 : n1;
            if (!q) return UINT32_MAX;
            j = (uint32_t)(q - buf);
            uint32_t i = 1;
            if (b->find_fold) while (i < m && fold(buf[j + i]) == b->pat[i]) i++;
            else while (i < m && buf[j + i] == b->pat[i]) i++;
            if (i == m) return j;
            j++;
        }
        return UINT32_MAX;
    }
    for (uint32_t j = 0; j <= last; j += 2) {
        uint32_t i = 0;
        for (; i < m; i += 2) {
            unsigned c = unit_of(b, buf + j + i), p = unit_of(b, b->pat + i);
            if (b->find_fold ? fold(c) != p : c != p) break;
        }
        if (i >= m) return j;
    }
    return UINT32_MAX;
}

static void find_publish(EdBig *b, EdBigFind state, uint64_t line, PlatErr err) {
    plat_lock(&b->lock);
    if (b->find_req == b->find_run) {
        b->info.find = state;
        b->info.find_pos = b->fpos;
        if (state == ED_BIG_FIND_FOUND) b->info.find_line = line;
        if (state == ED_BIG_FIND_FAILED) b->info.err = err;
    }
    plat_unlock(&b->lock);
    if (state != ED_BIG_FIND_RUNNING) b->find_run = 0;
    wake_ui(b);
}

/* One part of the find in work. True when it did work. */
static bool serve_find(EdBig *b) {
    plat_lock(&b->lock);
    uint32_t seq = b->find_req;
    bool stop = b->find_stop;
    char q[QUERY_MAX];
    bool match_case = b->find_case;
    uint64_t from = b->find_from;
    bool fresh = seq && seq != b->find_run && b->info.find == ED_BIG_FIND_RUNNING && b->info.find_seq == seq;
    if (fresh) memcpy(q, b->find_query, sizeof q);
    plat_unlock(&b->lock);
    if (fresh) {   /* a new find: the query in the encoding of the file */
        b->find_run = seq;
        b->find_started = false;
        b->find_fold = !match_case;
        b->fpos = 0;
        int n = (int)strlen(q);
        if (b->find_fold) for (int i = 0; i < n; i++) q[i] = (char)fold((uint8_t)q[i]);
        int k = ed_encode_line(&b->codec, q, n, NULL);
        if (k == -1 || k > PAT_MAX) { find_publish(b, ED_BIG_FIND_FAILED, 0, PLAT_ERR_NOT_ENOUGH_MEMORY); return true; }
        if (k <= 0) { find_publish(b, ED_BIG_FIND_NOT_FOUND, 0, PLAT_ERR_SUCCESS); return true; }   /* the file cannot have it */
        memcpy(b->pat, b->codec.bytes, (size_t)k);
        b->plen = k;
        b->find_line0 = from;
    }
    if (!b->find_run || b->find_run != seq) return false;
    if (stop) { find_publish(b, ED_BIG_FIND_STOPPED, 0, PLAT_ERR_SUCCESS); return true; }
    if (!b->find_started) {
        uint64_t s, e;
        int r = line_span(b, b->find_line0, &s, &e);
        if (r == 0) {
            if (!b->scan_done) return false;   /* wait for the index */
            find_publish(b, ED_BIG_FIND_NOT_FOUND, 0, PLAT_ERR_SUCCESS);
            return true;
        }
        if (r < 0) { find_publish(b, ED_BIG_FIND_FAILED, 0, plat_last_error()); return true; }
        b->fpos = s;
        b->fline = b->find_line0;
        b->find_started = true;
        plat_lock(&b->lock);
        if (b->find_req == seq) b->info.find_start = s;
        plat_unlock(&b->lock);
    }
    uint32_t want = ED_BIG_PART + (uint32_t)b->plen + 4, got = 0;
    if (b->fpos >= b->size) { find_publish(b, ED_BIG_FIND_NOT_FOUND, 0, PLAT_ERR_SUCCESS); return true; }
    if (!read_at(b, b->fpos, b->part, want, &got)) {
        if (!cancelled(b)) find_publish(b, ED_BIG_FIND_FAILED, 0, plat_last_error());
        return true;
    }
    if (b->fpos + got > b->size) got = (uint32_t)(b->size - b->fpos);
    bool eof = got <= ED_BIG_PART;
    uint32_t span = eof ? got : ED_BIG_PART;
    uint32_t j = search(b, b->part, span, got);
    if (j != UINT32_MAX) {
        uint64_t line = b->fline + count_endings(b, b->part, 0, j, got, eof);
        b->fpos += j;
        find_publish(b, ED_BIG_FIND_FOUND, line, PLAT_ERR_SUCCESS);
        return true;
    }
    b->fline += count_endings(b, b->part, 0, span, got, eof);
    b->fpos += span;
    if (eof || span == 0) { find_publish(b, ED_BIG_FIND_NOT_FOUND, 0, PLAT_ERR_SUCCESS); return true; }
    plat_lock(&b->lock);
    if (b->find_req == seq) b->info.find_pos = b->fpos;
    plat_unlock(&b->lock);
    if (plat_ticks_ms() - b->last_wake >= WAKE_MS) wake_ui(b);
    return true;
}

/* ---- the index ---------------------------------------------------------------------------------------------------- */

static bool idx_push(EdBig *b, uint64_t start) {
    if (b->nidx == b->idx_cap) {
        size_t cap = b->idx_cap ? b->idx_cap * 2 : 1024;
        uint64_t *p = realloc(b->idx, cap * sizeof *p);
        if (!p) return false;
        b->idx = p;
        b->idx_cap = cap;
    }
    b->idx[b->nidx++] = start;
    return true;
}

/* A new line starts at pos. */
#define RECORD(pos) do { \
        if (!(b->lines % ED_BIG_STEP) && !idx_push(b, (pos))) { oom = true; goto out; } \
        b->lines++; \
    } while (0)

static void publish_scan(EdBig *b, bool failed, PlatErr err) {
    plat_lock(&b->lock);
    b->info.lines = b->lines;
    b->info.scanned = b->scan_pos;
    b->info.eol = eol_of(b->n_lf, b->n_crlf, b->n_cr);
    b->info.new_eol = most_frequent(b->n_lf, b->n_crlf, b->n_cr);
    b->info.done = b->scan_done;
    if (failed) { b->info.failed = true; b->info.err = err; }
    plat_unlock(&b->lock);
}

/* Reads one part of the file and finds the line starts in it. */
static void scan_part(EdBig *b) {
    uint64_t pos = b->scan_pos;
    bool oom = false, end = pos >= b->size;
    uint32_t got = 0;
    if (!end) {
        uint64_t left = b->size - pos;
        uint32_t want = left < ED_BIG_PART ? (uint32_t)left : ED_BIG_PART;
        if (!read_at(b, pos, b->part, want, &got)) {
            if (cancelled(b)) return;
            b->scan_done = true;
            publish_scan(b, true, plat_last_error());
            wake_ui(b);
            return;
        }
        end = got < want || pos + got >= b->size;
    }
    uint32_t u = (uint32_t)b->unit, n = got - got % u, i = 0;
    const uint8_t *p = b->part;
    if (b->cr_pending && n) {
        b->cr_pending = false;
        if (unit_of(b, p) == '\n') { b->n_crlf++; RECORD(pos + u); i = u; }
        else { b->n_cr++; RECORD(pos); }
    }
    if (u == 1) {
        for (; i < n; i++) {
            uint8_t c = p[i];
            if (c > '\r') continue;
            if (c == '\n') { b->n_lf++; RECORD(pos + i + 1); }
            else if (c == '\r') {
                if (i + 1 < n) {
                    if (p[i + 1] == '\n') { b->n_crlf++; RECORD(pos + i + 2); i++; }
                    else { b->n_cr++; RECORD(pos + i + 1); }
                } else b->cr_pending = true;
            }
        }
    } else {
        for (; i < n; i += 2) {
            unsigned c = unit_of(b, p + i);
            if (c > '\r') continue;
            if (c == '\n') { b->n_lf++; RECORD(pos + i + 2); }
            else if (c == '\r') {
                if (i + 2 < n) {
                    if (unit_of(b, p + i + 2) == '\n') { b->n_crlf++; RECORD(pos + i + 4); i += 2; }
                    else { b->n_cr++; RECORD(pos + i + 2); }
                } else b->cr_pending = true;
            }
        }
    }
    b->scan_pos = pos + got;
    if (end) {
        if (b->cr_pending) { b->cr_pending = false; b->n_cr++; RECORD(pos + n); }
        b->scan_done = true;
    }
out:
    if (oom) {
        b->scan_done = true;
        publish_scan(b, true, PLAT_ERR_NOT_ENOUGH_MEMORY);
        wake_ui(b);
        return;
    }
    publish_scan(b, false, PLAT_ERR_SUCCESS);
    if (b->scan_done || plat_ticks_ms() - b->last_wake >= WAKE_MS) wake_ui(b);
}

/* ---- the worker --------------------------------------------------------------------------------------------------- */

/* The size, the sample and the encoding. False when the file cannot be read. */
static bool begin(EdBig *b) {
    PlatFileInfo fi;
    if (!plat_path_info(b->path, false, &fi)) return false;
    b->size = fi.size;
    Block *k = block(b, 0);
    if (!k) return false;
    EdFileInfo info;
    memset(&info, 0, sizeof info);
    info.disk.links = 1;
    info.disk.size = k->len;
    uint32_t cp = plat_ansi_code_page();
    edfile_classify(k->data, k->len, cp, &info);
    if ((info.encoding == ED_ENC_ANSI || info.encoding == ED_ENC_UNKNOWN) && k->len == ED_BIG_BLOCK) {
        /* The sample can end in the middle of a UTF-8 character: try it without that character. */
        uint32_t n = k->len, q = n;
        while (q > 0 && n - q < 4 && (k->data[q - 1] & 0xC0) == 0x80) q--;
        if (q > 0 && k->data[q - 1] >= 0xC0) {
            EdFileInfo t;
            memset(&t, 0, sizeof t);
            t.disk.links = 1;
            t.disk.size = q - 1;
            edfile_classify(k->data, q - 1, cp, &t);
            if (t.encoding == ED_ENC_UTF8) info = t;
        }
    }
    b->enc = info.encoding;
    b->unit = b->enc == ED_ENC_UTF16LE || b->enc == ED_ENC_UTF16BE ? 2 : 1;
    b->le = b->enc == ED_ENC_UTF16LE;
    uint8_t bom[3];
    b->bom = info.bom ? (uint32_t)ed_bom(b->enc, bom) : 0;
    ed_codec_init(&b->codec, b->enc, info.code_page);
    if (!idx_push(b, b->bom)) { plat_set_last_error(PLAT_ERR_NOT_ENOUGH_MEMORY); return false; }
    b->lines = 1;
    b->scan_pos = b->bom;
    plat_lock(&b->lock);
    b->info.ready = true;
    b->info.binary = info.kind == ED_KIND_HEX;
    b->info.encoding = info.encoding;
    b->info.code_page = info.code_page;
    b->info.bom = info.bom;
    b->info.size = b->size;
    b->info.scanned = b->scan_pos;
    b->info.lines = 1;
    b->info.new_eol = ED_EOL_CRLF;
    plat_unlock(&b->lock);
    return true;
}

static unsigned big_main(void *arg) {
    EdBig *b = arg;
    if (!begin(b)) {
        PlatErr err = plat_last_error();
        b->scan_done = true;
        b->lines = 0;
        if (!cancelled(b)) {
            plat_lock(&b->lock);
            b->info.failed = true;
            b->info.err = err ? err : PLAT_ERR_NOT_ENOUGH_MEMORY;
            plat_unlock(&b->lock);
            wake_ui(b);
        }
    } else {
        if (b->info.binary) b->scan_done = true;   /* the hex view shows it: no index */
        wake_ui(b);
    }
    while (!cancelled(b)) {
        if (serve_lines(b)) continue;
        if (serve_copy(b)) continue;
        bool found = serve_find(b);
        if (!b->scan_done) { scan_part(b); continue; }
        if (found) continue;
        plat_wait(b->signal, PLAT_FOREVER);
    }
    return 0;
}

/* ---- the UI side -------------------------------------------------------------------------------------------------- */

EdBig *edbig_open(const PlatChar *path, void (*wake)(void *user), void *user) {
    EdBig *b = calloc(1, sizeof *b);
    if (!b) return NULL;
    plat_lock_init(&b->lock);
    b->wake = wake;
    b->user = user;
    b->path = pdup(path);
    b->steps = malloc(sizeof *b->steps * STEPS);
    b->part = malloc(ED_BIG_PART + PAT_MAX + 8);
    b->raw = malloc((size_t)ED_BIG_TEXT * 2 + 8);
    b->signal = plat_event_new(false, false);
    for (int i = 0; i < ED_BIG_BLOCKS; i++) b->blocks[i].index = NONE;
    for (int i = 0; i < LINE_CACHE; i++) b->cache[i].line = NONE;
    if (b->steps) for (int i = 0; i < STEPS; i++) b->steps[i].k = NONE;
    b->info.new_eol = ED_EOL_CRLF;
    if (b->path && b->steps && b->part && b->raw && b->signal) b->thread = plat_thread_start(big_main, b);
    if (!b->thread) {
        if (b->signal) plat_event_free(b->signal);
        free(b->path);
        free(b->steps);
        free(b->part);
        free(b->raw);
        free(b);
        plat_set_last_error(PLAT_ERR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    return b;
}

void edbig_close(EdBig *b) {
    if (!b) return;
    plat_atomic_set(&b->cancel, 1);
    plat_lock(&b->lock);
    if (b->file) plat_file_cancel_io(b->file);
    plat_unlock(&b->lock);
    plat_event_set(b->signal);
    plat_thread_join(b->thread, PLAT_FOREVER);
    plat_thread_free(b->thread);
    plat_event_free(b->signal);
    for (int i = 0; i < ED_BIG_BLOCKS; i++) free(b->blocks[i].data);
    for (int i = 0; i < LINE_CACHE; i++) free(b->cache[i].text);
    ed_codec_free(&b->codec);
    free(b->copy_text);
    free(b->idx);
    free(b->steps);
    free(b->part);
    free(b->raw);
    free(b->path);
    free(b);
}

void edbig_info(EdBig *b, EdBigInfo *out) {
    plat_lock(&b->lock);
    *out = b->info;
    plat_unlock(&b->lock);
}

void edbig_want(EdBig *b, uint64_t first, int count) {
    if (count < 0) count = 0;
    if (count > ED_BIG_WANT_MAX) count = ED_BIG_WANT_MAX;
    plat_lock(&b->lock);
    bool changed = first != b->want_first || count != b->want_count;
    b->want_first = first;
    b->want_count = count;
    plat_unlock(&b->lock);
    if (changed) {
        plat_atomic_inc(&b->want_seq);
        plat_event_set(b->signal);
    }
}

int edbig_line(EdBig *b, uint64_t line, char *out, int cap, uint64_t *full_len) {
    int r = ED_BIG_WAIT;
    if (cap < 1) return r;
    plat_lock(&b->lock);
    Line *c = cache_find(b, line);
    if (c) {
        c->used = ++b->clock;
        if (c->len < 0) {
            r = ED_BIG_FAILED;
        } else {
            int n = c->len < cap - 1 ? c->len : cap - 1;
            while (n > 0 && n < c->len && ((uint8_t)c->text[n] & 0xC0) == 0x80) n--;
            memcpy(out, c->text, (size_t)n);
            out[n] = 0;
            if (full_len) *full_len = c->full;
            r = n;
        }
    }
    plat_unlock(&b->lock);
    return r;
}

uint32_t edbig_find(EdBig *b, const char *query, bool match_case, uint64_t from_line) {
    size_t n = query ? strlen(query) : 0;
    if (!n || n >= QUERY_MAX || strchr(query, '\n') || strchr(query, '\r')) return 0;
    plat_lock(&b->lock);
    if (++b->find_req == 0) b->find_req = 1;
    uint32_t seq = b->find_req;
    memcpy(b->find_query, query, n + 1);
    b->find_case = match_case;
    b->find_from = from_line;
    b->find_stop = false;
    b->info.find = ED_BIG_FIND_RUNNING;
    b->info.find_seq = seq;
    b->info.find_from = from_line;
    b->info.find_start = b->info.find_pos = 0;
    b->info.find_line = 0;
    plat_unlock(&b->lock);
    plat_event_set(b->signal);
    return seq;
}

void edbig_find_stop(EdBig *b) {
    plat_lock(&b->lock);
    b->find_stop = true;
    plat_unlock(&b->lock);
    plat_event_set(b->signal);
}

void edbig_copy(EdBig *b, uint64_t line) {
    plat_lock(&b->lock);
    if (++b->copy_req == 0) b->copy_req = 1;
    b->copy_line = line;
    b->copy_ready = false;
    free(b->copy_text);
    b->copy_text = NULL;
    plat_unlock(&b->lock);
    plat_event_set(b->signal);
}

char *edbig_take_copy(EdBig *b, size_t *len, uint64_t *line, bool *cut, bool *failed) {
    char *t = NULL;
    if (failed) *failed = false;
    plat_lock(&b->lock);
    if (b->copy_ready) {
        t = b->copy_text;
        if (len) *len = b->copy_len;
        if (line) *line = b->copy_of;
        if (cut) *cut = b->copy_cut;
        if (failed) *failed = b->copy_failed;
        b->copy_text = NULL;
        b->copy_ready = false;
    }
    plat_unlock(&b->lock);
    return t;
}
