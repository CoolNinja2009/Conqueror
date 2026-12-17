/* edfile.c: classification, the loader thread, the safe save and the indentation detection (edfile.h). */
#include "edfile.h"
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

static EdEol eol_of(size_t lf, size_t crlf, size_t cr) {
    int kinds = (lf > 0) + (crlf > 0) + (cr > 0);
    if (kinds == 0) return ED_EOL_NONE;
    if (kinds > 1) return ED_EOL_MIXED;
    return lf ? ED_EOL_LF : crlf ? ED_EOL_CRLF : ED_EOL_CR;
}

void edfile_classify(const uint8_t *b, size_t n, EdFileInfo *info) {
    PlatFileInfo disk = info->disk;
    memset(info, 0, sizeof *info);
    info->disk = disk;
    info->encoding = ED_ENC_UTF8;
    info->hash = ED_HASH_START;
    if (disk.attrs != PLAT_ATTR_INVALID && (disk.attrs & PLAT_ATTR_READONLY)) info->read_only |= ED_RO_ATTR;
    if (disk.links > 1) info->read_only |= ED_RO_LINKS;
    if (ed_online_only(disk.attrs)) { info->kind = ED_KIND_ONLINE_ONLY; return; }
    if (disk.size > ED_TEXT_MAX || n > ED_TEXT_MAX) { info->kind = ED_KIND_TOO_LARGE; return; }
    if (!b) n = 0;
    info->hash = ed_hash(ED_HASH_START, b, n);
    info->kind = ED_KIND_TEXT;

    /* longest: the longest line as Bare gets it. Bare splits the UTF-8 text only at LF and removes a CR just before
     * the LF. A lone CR stays inside the line. */
    size_t lf = 0, crlf = 0, cr = 0, line = 0, longest = 0;
    bool nul = false, valid = true;
    if (n >= 2 && ((b[0] == 0xFF && b[1] == 0xFE) || (b[0] == 0xFE && b[1] == 0xFF))) {
        bool le = b[0] == 0xFF;
        info->encoding = le ? ED_ENC_UTF16LE : ED_ENC_UTF16BE;
        info->bom = true;
        info->read_only |= ED_RO_ENCODING;
        if (n % 2) valid = false;
        for (size_t i = 2; i + 1 < n; i += 2) {
            unsigned u = le ? (unsigned)(b[i] | b[i + 1] << 8) : (unsigned)(b[i] << 8 | b[i + 1]);
            unsigned next = 0;
            if (i + 3 < n) next = le ? (unsigned)(b[i + 2] | b[i + 3] << 8) : (unsigned)(b[i + 2] << 8 | b[i + 3]);
            if (u == 0) nul = true;
            if (u == '\r' && next == '\n') { crlf++; i += 2; if (line > longest) longest = line; line = 0; }
            else if (u == '\r') { cr++; line++; }
            else if (u == '\n') { lf++; if (line > longest) longest = line; line = 0; }
            else if (u >= 0xD800 && u <= 0xDBFF && next >= 0xDC00 && next <= 0xDFFF) { line += 4; i += 2; }
            else line += u < 0x80 ? 1 : u < 0x800 ? 2 : 3;   /* the UTF-8 length (a lone surrogate gives U+FFFD) */
        }
        unsigned last = n >= 4 ? (le ? b[n - 2] : b[n - 1]) : 0;
        info->final_newline = n >= 4 && (last == '\n' || last == '\r');
    } else {
        size_t i = 0;
        if (n >= 3 && b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF) { info->bom = true; i = 3; }
        while (i < n) {
            uint8_t c = b[i];
            if (c == '\n') { lf++; if (line > longest) longest = line; line = 0; i++; continue; }
            if (c == '\r') {
                if (i + 1 < n && b[i + 1] == '\n') { crlf++; i += 2; if (line > longest) longest = line; line = 0; }
                else { cr++; i++; line++; }
                continue;
            }
            if (c == 0) nul = true;
            int k = c < 0x80 ? 1 : utf8_seq(b + i, n - i);
            if (!k) { valid = false; k = 1; }
            line += (size_t)k;
            i += (size_t)k;
        }
        info->final_newline = n > 0 && (b[n - 1] == '\n' || b[n - 1] == '\r');
        if (!valid) { info->encoding = ED_ENC_UNKNOWN; info->read_only |= ED_RO_ENCODING; }
    }
    if (line > longest) longest = line;
    info->longest_line = longest > (size_t)0x7FFFFFFF ? 0x7FFFFFFF : (int)longest;
    info->eol = eol_of(lf, crlf, cr);
    if (info->eol == ED_EOL_MIXED || info->eol == ED_EOL_CR) info->read_only |= ED_RO_EOL;
    if (!valid && info->encoding != ED_ENC_UNKNOWN) info->read_only |= ED_RO_ENCODING;   /* odd UTF-16 length */
    if (nul || longest > ED_LINE_MAX) info->kind = ED_KIND_HEX;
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

/* UTF-16 bytes (after the BOM) as UTF-8 text. */
static char *utf16_to_utf8(const uint8_t *b, size_t n, bool le, size_t *out_len) {
    size_t units = n / 2;
    *out_len = 0;
    if (units == 0) return calloc(1, 1);
    wchar_t *w = malloc(units * sizeof *w);
    if (!w) return NULL;
    for (size_t i = 0; i < units; i++)
        w[i] = le ? (wchar_t)(b[2 * i] | b[2 * i + 1] << 8) : (wchar_t)(b[2 * i] << 8 | b[2 * i + 1]);
    int need = plat_utf16_to_utf8(w, (int)units, NULL, 0);
    char *s = need > 0 ? malloc((size_t)need + 1) : NULL;
    if (s) {
        int got = plat_utf16_to_utf8(w, (int)units, s, need);
        s[got > 0 ? got : 0] = 0;
        *out_len = got > 0 ? (size_t)got : 0;
    }
    free(w);
    return s;
}

static EdLoad *load_file(const PlatChar *path, uint32_t flags, PlatAtomic *cancel, struct EdLoader *l) {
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
        edfile_classify(NULL, 0, &r->info);
        goto done;
    }
    PlatFile *f = plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_ALL | PLAT_OPEN_SEQUENTIAL);
    if (!f) { r->err = plat_last_error(); return r; }
    if (!plat_file_info(f, &r->info.disk)) { r->err = plat_last_error(); plat_file_close(f); return r; }
    if (ed_online_only(r->info.disk.attrs) || r->info.disk.size > ED_TEXT_MAX) {
        plat_file_close(f);
        edfile_classify(NULL, 0, &r->info);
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
    edfile_classify(buf, n, &r->info);
    if (flags & ED_LOAD_COPY) r->info.read_only |= ED_RO_COPY;
    if (r->info.kind == ED_KIND_TEXT) {
        if (r->info.encoding == ED_ENC_UTF16LE || r->info.encoding == ED_ENC_UTF16BE) {
            r->text = utf16_to_utf8(buf + 2, n - 2, r->info.encoding == ED_ENC_UTF16LE, &r->len);
            free(buf);
            if (!r->text) { r->info.kind = ED_KIND_ERROR; r->err = PLAT_ERR_NOT_ENOUGH_MEMORY; }
        } else {
            size_t skip = r->info.bom ? 3 : 0;
            memmove(buf, buf + skip, n - skip);
            buf[n - skip] = 0;
            r->text = (char *)buf;
            r->len = n - skip;
        }
    } else {
        free(buf);
    }
done:
    if (flags & ED_LOAD_COPY) r->info.read_only |= ED_RO_COPY;
    return r;
}

EdLoad *edload_read(const PlatChar *path, uint32_t flags, PlatAtomic *cancel) {
    return load_file(path, flags, cancel, NULL);
}

void edload_free(EdLoad *r) {
    if (!r) return;
    free(r->path);
    free(r->text);
    free(r);
}

/* ---- loader thread --------------------------------------------------------------------------------------------- */

typedef struct LoadReq {
    uint64_t ticket;
    PlatChar *path;
    uint32_t flags;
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

        EdLoad *r = load_file(q->path, q->flags, &l->cancel_current, l);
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
    LoadReq *q = calloc(1, sizeof *q);
    if (!q) return 0;
    q->path = pdup(path);
    if (!q->path) { free(q); return 0; }
    q->flags = flags;
    plat_lock(&l->lock);
    q->ticket = ++l->next_ticket;
    if (l->tail) l->tail->next = q;
    else l->head = q;
    l->tail = q;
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

#define SAVE_BUF (64u * 1024u)

typedef struct Writer {
    PlatFile *f;
    uint8_t *buf;
    size_t used;
    uint64_t total;
    uint64_t hash;
    bool too_large;
    bool failed;
    PlatErr err;
} Writer;

static bool w_flush(Writer *w) {
    if (w->failed) return false;
    if (w->used && !plat_file_write_all(w->f, w->buf, w->used)) {
        w->failed = true;
        w->err = plat_last_error();
        return false;
    }
    w->used = 0;
    return true;
}

static bool w_put(Writer *w, const void *data, size_t n) {
    if (w->failed || w->too_large) return false;
    if (w->total + n > ED_TEXT_MAX) { w->too_large = true; return false; }
    w->hash = ed_hash(w->hash, data, n);
    w->total += n;
    const uint8_t *p = data;
    while (n) {
        size_t k = SAVE_BUF - w->used < n ? SAVE_BUF - w->used : n;
        memcpy(w->buf + w->used, p, k);
        w->used += k;
        p += k;
        n -= k;
        if (w->used == SAVE_BUF && !w_flush(w)) return false;
    }
    return true;
}

typedef bool (*Produce)(Writer *w, void *ctx);

static bool is_missing(PlatErr e) { return e == PLAT_ERR_FILE_NOT_FOUND; }

static EdSave save_with(const PlatChar *path, EdFileInfo *info, Produce produce, void *ctx, bool force,
                        PlatErr *err_out) {
    PlatErr dummy;
    PlatErr *err = err_out ? err_out : &dummy;
    *err = PLAT_ERR_SUCCESS;
    if (info->read_only) return ED_SAVE_READ_ONLY;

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

    /* 3. A change on the disk after the read. */
    if (!force) {
        bool had_file = info->disk.size || info->disk.written;
        if (exists ? (now.size != info->disk.size || now.written != info->disk.written) : had_file) {
            result = ED_SAVE_CHANGED;
            goto out;
        }
    }

    /* 4. The temporary file, in the same folder. */
    static PlatAtomic counter;
    PlatFile *f = NULL;
    for (int tries = 0; tries < 50 && !f; tries++) {
        _snwprintf(tmp, PLAT_LONG_PATH_MAX + 64, L"%ls.~conq-%lu-%ld.tmp", final, (unsigned long)plat_process_id(),
                   plat_atomic_inc(&counter));
        tmp[PLAT_LONG_PATH_MAX + 63] = 0;
        f = plat_file_open(tmp, PLAT_OPEN_WRITE | PLAT_CREATE_NEW);
        if (!f) {
            PlatErr e = plat_last_error();
            if (e != PLAT_ERR_FILE_EXISTS && e != PLAT_ERR_ALREADY_EXISTS) { *err = e; goto out; }
        }
    }
    if (!f) { *err = PLAT_ERR_FILE_EXISTS; goto out; }

    /* 5. Write, flush, close, check the size. */
    Writer w = { .f = f, .buf = malloc(SAVE_BUF), .hash = ED_HASH_START };
    bool ok = w.buf != NULL;
    if (!ok) { w.err = PLAT_ERR_NOT_ENOUGH_MEMORY; }
    if (ok) ok = produce(&w, ctx) && w_flush(&w);
    if (ok && !plat_file_flush(f)) { ok = false; w.err = plat_last_error(); }
    uint64_t size = 0;
    if (ok && (!plat_file_size(f, &size) || size != w.total)) {
        ok = false;
        w.err = plat_last_error();
        if (!w.err) w.err = PLAT_ERR_WRITE_FAULT;
    }
    plat_file_close(f);
    free(w.buf);

    /* 6. Replace the target. */
    bool keep = false;
    if (ok) {
        PlatErr e;
        if (exists) {
            e = plat_replace_file(final, tmp);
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
        if (e != PLAT_ERR_SUCCESS) { ok = false; w.err = e; }
    }

    /* 7. A failure: the temporary file goes, the original stays. When the original is gone, the temporary file
     * stays (ED_SAVE_KEPT). */
    if (!ok) {
        if (!keep) plat_delete_file(tmp);
        *err = w.err;
        result = keep ? ED_SAVE_KEPT : w.too_large ? ED_SAVE_TOO_LARGE : ED_SAVE_FAILED;
        goto out;
    }

    /* 8. The new state of the disk. */
    PlatFileInfo after;
    if (plat_path_info(final, false, &after)) info->disk = after;
    else { info->disk.size = w.total; }
    info->hash = w.hash;
    result = ED_SAVE_OK;
out:
    free(final);
    free(tmp);
    return result;
}

typedef struct LinesCtx {
    const EdText *t;
    EdFileInfo *info;
    int longest;
    bool final_newline;
} LinesCtx;

static bool produce_lines(Writer *w, void *ctx) {
    LinesCtx *c = ctx;
    static const uint8_t bom[3] = { 0xEF, 0xBB, 0xBF };
    if (c->info->bom && !w_put(w, bom, 3)) return false;
    const char *eol = c->info->eol == ED_EOL_CRLF ? "\r\n" : "\n";
    size_t eol_len = strlen(eol);
    int n = c->t->count(c->t->user);
    for (int i = 0; i < n; i++) {
        if (i && !w_put(w, eol, eol_len)) return false;
        int len = 0;
        const char *s = c->t->line(c->t->user, i, &len);
        if (len > c->longest) c->longest = len;
        if (len > 0 && !w_put(w, s, (size_t)len)) return false;
        if (i == n - 1) c->final_newline = n > 1 && len == 0;
    }
    return true;
}

EdSave edfile_save_lines(const PlatChar *path, EdFileInfo *info, const EdText *t, bool force, PlatErr *err) {
    LinesCtx c = { .t = t, .info = info };
    EdSave r = save_with(path, info, produce_lines, &c, force, err);
    if (r == ED_SAVE_OK) {
        info->longest_line = c.longest;
        info->final_newline = c.final_newline;
        if (info->eol == ED_EOL_NONE && t->count(t->user) > 1) info->eol = ED_EOL_LF;
    }
    return r;
}

typedef struct BytesCtx { const void *bytes; size_t n; } BytesCtx;

static bool produce_bytes(Writer *w, void *ctx) {
    BytesCtx *c = ctx;
    return c->n == 0 || w_put(w, c->bytes, c->n);
}

EdSave edfile_save_bytes(const PlatChar *path, EdFileInfo *info, const void *bytes, size_t n, bool force,
                         PlatErr *err) {
    BytesCtx c = { bytes, n };
    return save_with(path, info, produce_bytes, &c, force, err);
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
