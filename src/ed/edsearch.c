/* edsearch.c: regular expressions over PCRE2, the folder search worker and the folder replace worker
 * (edsearch.h). */
#include "edsearch.h"
#include "util.h"

#define PCRE2_CODE_UNIT_WIDTH 8
#include "pcre2.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- regular expressions --------------------------------------------------------------------------------------- */

struct EdRegex {
    pcre2_code *code;
    pcre2_match_data *md;
    pcre2_match_context *mctx;
    bool stopped, slow;
    bool literal;                      /* compiled without ED_FIND_REGEX: the replacement is literal text too */
    uint64_t deadline;                 /* plat_perf_counter value; 0: no time limit */
    int sub_err;                       /* the PCRE2 error of the last edregex_substitute; 0: none */
};

/* Appends s to the pattern buffer. */
static bool put(char **buf, size_t *len, size_t *cap, const char *s, size_t n) {
    if (*len + n + 1 > *cap) {
        size_t ncap = (*len + n + 1) * 2;
        char *nb = realloc(*buf, ncap);
        if (!nb) return false;
        *buf = nb;
        *cap = ncap;
    }
    memcpy(*buf + *len, s, n);
    *len += n;
    (*buf)[*len] = 0;
    return true;
}

EdRegex *edregex_compile(const char *query, int flags, char *err, int cap) {
    if (err && cap > 0) err[0] = 0;
    size_t qlen = query ? strlen(query) : 0;
    if (qlen > ED_RE_PATTERN_MAX && !(flags & ED_FIND_ANY_LENGTH)) {
        if (err) snprintf(err, (size_t)cap, "the pattern is longer than %u bytes", ED_RE_PATTERN_MAX);
        return NULL;
    }
    char *pat = NULL;
    size_t len = 0, pcap = 0;
    bool ok = put(&pat, &len, &pcap, "", 0);
    if (flags & ED_FIND_WORD) ok = ok && put(&pat, &len, &pcap, "\\b(?:", 5);
    if (flags & ED_FIND_REGEX) {
        ok = ok && put(&pat, &len, &pcap, query ? query : "", qlen);
    } else {
        /* Literal text: \Q...\E. A "\E" in the query ends the quote, so it becomes \E\\E\Q. */
        ok = ok && put(&pat, &len, &pcap, "\\Q", 2);
        for (size_t i = 0; ok && i < qlen; i++) {
            if (query[i] == '\\' && i + 1 < qlen && query[i + 1] == 'E') {
                ok = put(&pat, &len, &pcap, "\\E\\\\E\\Q", 7);
                i++;
            } else {
                ok = put(&pat, &len, &pcap, query + i, 1);
            }
        }
        ok = ok && put(&pat, &len, &pcap, "\\E", 2);
    }
    if (flags & ED_FIND_WORD) ok = ok && put(&pat, &len, &pcap, ")\\b", 3);
    if (!ok) {
        free(pat);
        if (err) snprintf(err, (size_t)cap, "not enough memory");
        return NULL;
    }

    uint32_t options = PCRE2_UTF | PCRE2_MATCH_INVALID_UTF | PCRE2_NEVER_BACKSLASH_C | PCRE2_UCP;
    if (!(flags & ED_FIND_CASE)) options |= PCRE2_CASELESS;
    pcre2_compile_context *cctx = pcre2_compile_context_create(NULL);
    if (cctx) pcre2_set_parens_nest_limit(cctx, ED_RE_NEST_MAX);
    int code = 0;
    PCRE2_SIZE off = 0;
    pcre2_code *re = pcre2_compile((PCRE2_SPTR)pat, len, options, &code, &off, cctx);
    pcre2_compile_context_free(cctx);
    free(pat);
    if (!re) {
        if (err && cap > 0) {
            PCRE2_UCHAR msg[256];
            if (pcre2_get_error_message(code, msg, sizeof msg) < 0) snprintf((char *)msg, sizeof msg, "error %d", code);
            /* The offset counts in the query: remove the "\b(?:" in front. */
            size_t at = off;
            if ((flags & ED_FIND_WORD) && at >= 5) at -= 5;
            if (flags & ED_FIND_REGEX) snprintf(err, (size_t)cap, "%s at %zu", (const char *)msg, at);
            else snprintf(err, (size_t)cap, "%s", (const char *)msg);
        }
        return NULL;
    }
    EdRegex *r = calloc(1, sizeof *r);
    if (r) {
        r->code = re;
        r->literal = !(flags & ED_FIND_REGEX);
        r->md = pcre2_match_data_create_from_pattern(re, NULL);
        r->mctx = pcre2_match_context_create(NULL);
    }
    if (!r || !r->md || !r->mctx) {
        if (r) { pcre2_match_data_free(r->md); pcre2_match_context_free(r->mctx); free(r); }
        pcre2_code_free(re);
        if (err) snprintf(err, (size_t)cap, "not enough memory");
        return NULL;
    }
    pcre2_set_match_limit(r->mctx, ED_RE_MATCH_LIMIT);
    pcre2_set_depth_limit(r->mctx, ED_RE_DEPTH_LIMIT);
    pcre2_set_heap_limit(r->mctx, ED_RE_HEAP_KB);
    return r;
}

void edregex_free(EdRegex *re) {
    if (!re) return;
    pcre2_match_data_free(re->md);
    pcre2_match_context_free(re->mctx);
    pcre2_code_free(re->code);
    free(re);
}

bool edregex_stopped(const EdRegex *re) { return re && re->stopped; }
bool edregex_too_slow(const EdRegex *re) { return re && re->slow; }
void edregex_clear_stopped(EdRegex *re) { if (re) re->stopped = re->slow = false; }

void edregex_time_limit(EdRegex *re, double ms) {
    if (!re) return;
    if (ms <= 0) { re->deadline = 0; return; }
    re->deadline = plat_perf_counter() + (uint64_t)(ms * (double)plat_perf_frequency() / 1000.0);
}

static bool limit_error(int rc) {
    return rc == PCRE2_ERROR_MATCHLIMIT || rc == PCRE2_ERROR_DEPTHLIMIT || rc == PCRE2_ERROR_HEAPLIMIT ||
           rc == PCRE2_ERROR_NOMEMORY;
}

/* One pcre2_match with the limits. 1: a match, 0: none. */
static int run(EdRegex *re, const char *s, int len, int from, uint32_t options) {
    if (re->deadline && plat_perf_counter() > re->deadline) { re->stopped = re->slow = true; return 0; }
    int rc = pcre2_match(re->code, (PCRE2_SPTR)s, (PCRE2_SIZE)len, (PCRE2_SIZE)from, options, re->md, re->mctx);
    if (rc >= 0) return 1;
    if (limit_error(rc)) re->stopped = true;
    return 0;
}

bool edregex_match(EdRegex *re, const char *s, int len, int from, int *start, int *end) {
    if (!re || !s || from < 0) return false;
    while (from <= len) {
        if (!run(re, s, len, from, PCRE2_NOTEMPTY)) return false;
        PCRE2_SIZE *ov = pcre2_get_ovector_pointer(re->md);
        if (ov[1] > ov[0]) {
            *start = (int)ov[0];
            *end = (int)ov[1];
            return true;
        }
        /* \K can still give an empty match: look again after it. */
        from = (int)(ov[1] > ov[0] ? ov[1] : ov[0]) + 1;
    }
    return false;
}

int edregex_substitute(EdRegex *re, const char *s, int len, int start, const char *with, char *out, int cap) {
    if (re) re->sub_err = 0;
    if (!re || !s || start < 0 || start > len) return -1;
    uint32_t anchored = PCRE2_ANCHORED;
    int sfrom = start;
    PCRE2_SIZE *ov = pcre2_get_ovector_pointer(re->md);
    if (!run(re, s, len, start, PCRE2_NOTEMPTY | PCRE2_ANCHORED)) {
        /* A pattern with \K gives a match start after the real start of the match. Search from the start of the
         * line, as edregex_match does, and find the search offset that gives this match start. */
        if (re->literal) return -1;
        int from = 0;
        bool found = false;
        while (from <= len && run(re, s, len, from, PCRE2_NOTEMPTY)) {
            if (ov[0] == (PCRE2_SIZE)start && ov[1] > ov[0]) { found = true; break; }
            /* the next match can start at the end of this one */
            from = ov[1] > ov[0] && (int)ov[1] > from ? (int)ov[1] : (int)(ov[1] > ov[0] ? ov[1] : ov[0]) + 1;
        }
        if (!found) return -1;
        anchored = 0;
        sfrom = from;
    }
    if (ov[1] <= ov[0]) return -1;
    if (re->literal) {
        /* Literal mode: "$" and "\\" in the replacement are text, as in the replace bar of the document. */
        size_t wl = with ? strlen(with) : 0;
        if (wl > (size_t)0x7FFFFFFE) return -1;
        if ((size_t)cap > wl) { memcpy(out, with, wl); out[wl] = 0; return (int)wl; }
        return (int)wl + 1;                                  /* the room that the text and its 0 byte need */
    }
    PCRE2_UCHAR dummy[1];
    PCRE2_SIZE outlen = cap > 0 ? (PCRE2_SIZE)cap : 0;
    int rc = pcre2_substitute(re->code, (PCRE2_SPTR)s, (PCRE2_SIZE)len, (PCRE2_SIZE)sfrom,
                              PCRE2_SUBSTITUTE_MATCHED | PCRE2_SUBSTITUTE_REPLACEMENT_ONLY |
                                  PCRE2_SUBSTITUTE_EXTENDED | PCRE2_SUBSTITUTE_OVERFLOW_LENGTH |
                                  PCRE2_NOTEMPTY | anchored,   /* the options of the match */
                              re->md, re->mctx, (PCRE2_SPTR)(with ? with : ""), PCRE2_ZERO_TERMINATED,
                              cap > 0 ? (PCRE2_UCHAR *)out : dummy, &outlen);
    if (rc == PCRE2_ERROR_NOMEMORY) return (int)outlen;   /* the room that the text and its 0 byte need */
    if (rc < 0) {
        if (limit_error(rc)) re->stopped = true;
        else re->sub_err = rc;
        return -1;
    }
    return (int)outlen;
}

bool edregex_error(const EdRegex *re, char *buf, int cap) {
    if (buf && cap > 0) buf[0] = 0;
    if (!re || !re->sub_err) return false;
    if (buf && cap > 0) {
        PCRE2_UCHAR msg[256];
        if (pcre2_get_error_message(re->sub_err, msg, sizeof msg) < 0)
            snprintf((char *)msg, sizeof msg, "error %d", re->sub_err);
        snprintf(buf, (size_t)cap, "%s", (const char *)msg);
    }
    return true;
}

/* ---- reading a file for the search and the replace ------------------------------------------------------------- */

static PlatChar *pdup(const PlatChar *s) {
    size_t n = wcslen(s) + 1;
    PlatChar *d = malloc(n * sizeof *d);
    if (d) memcpy(d, s, n * sizeof *d);
    return d;
}

/* Reads all bytes of a file of ED_TEXT_MAX bytes or less. 1: read, 0: too large, -1: error. */
static int read_all(const PlatChar *path, uint8_t **out, size_t *n, PlatFileInfo *info, PlatAtomic *cancel) {
    *out = NULL;
    *n = 0;
    PlatChar *io = malloc(sizeof(PlatChar) * PLAT_LONG_PATH_MAX);
    if (!io) return -1;
    path_for_api(io, PLAT_LONG_PATH_MAX, path);
    PlatFile *f = plat_file_open(io, PLAT_OPEN_READ | PLAT_SHARE_ALL | PLAT_OPEN_SEQUENTIAL);
    free(io);
    if (!f) return -1;
    if (!plat_file_info(f, info)) { plat_file_close(f); return -1; }
    if (info->size > ED_TEXT_MAX) { plat_file_close(f); return 0; }
    size_t cap = (size_t)info->size + 1, len = 0;
    uint8_t *buf = malloc(cap);
    int r = buf ? 1 : -1;
    while (r == 1) {
        if (cancel && plat_atomic_get(cancel)) { r = -1; break; }
        if (len == cap) {
            if (cap > ED_TEXT_MAX) { r = 0; break; }
            size_t ncap = cap * 2 > (size_t)ED_TEXT_MAX + 1 ? (size_t)ED_TEXT_MAX + 1 : cap * 2;
            uint8_t *nb = realloc(buf, ncap);
            if (!nb) { r = -1; break; }
            buf = nb;
            cap = ncap;
        }
        size_t want = cap - len < (1u << 20) ? cap - len : (1u << 20);
        uint32_t got = 0;
        if (!plat_file_read(f, buf + len, (uint32_t)want, &got)) { r = -1; break; }
        if (got == 0) break;
        len += got;
    }
    plat_file_close(f);
    if (r != 1) { free(buf); return r; }
    *out = buf;
    *n = len;
    info->size = len;
    return 1;
}

static bool valid_utf8(const uint8_t *b, size_t n) {
    size_t i = 0;
    while (i < n) {
        uint8_t c = b[i];
        if (c < 0x80) { i++; continue; }
        int len;
        uint32_t cp;
        if (c >= 0xC2 && c <= 0xDF) { len = 2; cp = c & 0x1F; }
        else if (c >= 0xE0 && c <= 0xEF) { len = 3; cp = c & 0x0F; }
        else if (c >= 0xF0 && c <= 0xF4) { len = 4; cp = c & 0x07; }
        else return false;
        if (i + (size_t)len > n) return false;
        for (int k = 1; k < len; k++) {
            if ((b[i + (size_t)k] & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (b[i + (size_t)k] & 0x3F);
        }
        if (len == 3 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) return false;
        if (len == 4 && (cp < 0x10000 || cp > 0x10FFFF)) return false;
        i += (size_t)len;
    }
    return true;
}

static bool has_bom(const uint8_t *b, size_t n) { return n >= 3 && b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF; }

/* ---- folder search --------------------------------------------------------------------------------------------- */

#define BLOCK 1024
#define BLOCKS (ED_FIND_MAX_MATCHES / BLOCK + 2)

struct EdFind {
    PlatThread *thread;
    PlatLock lock;
    PlatAtomic cancel;
    EdRegex *re;
    PlatChar *root;
    bool show_hidden;
    void (*wake)(void *user);
    void *user;
    EdFindFile *files[BLOCKS];         /* blocks of BLOCK items; a block never moves */
    EdFindMatch *matches[BLOCKS];
    EdFindProgress work;               /* the worker's own counts */
    EdFindProgress pub;                /* the published counts (under lock) */
    uint64_t last_wake;
};

static void publish(EdFind *f, bool wake) {
    plat_lock(&f->lock);
    f->pub = f->work;
    plat_unlock(&f->lock);
    uint64_t now = plat_ticks_ms();
    if (f->wake && (wake || now - f->last_wake >= 50)) {
        f->last_wake = now;
        f->wake(f->user);
    }
}

static EdFindFile *new_file(EdFind *f) {
    int i = f->work.files_with_matches;
    if (i / BLOCK >= BLOCKS) return NULL;
    if (!f->files[i / BLOCK] && !(f->files[i / BLOCK] = calloc(BLOCK, sizeof(EdFindFile)))) return NULL;
    return &f->files[i / BLOCK][i % BLOCK];
}

static EdFindMatch *new_match(EdFind *f) {
    int i = f->work.matches;
    if (i >= ED_FIND_MAX_MATCHES) return NULL;
    if (!f->matches[i / BLOCK] && !(f->matches[i / BLOCK] = malloc(BLOCK * sizeof(EdFindMatch)))) return NULL;
    return &f->matches[i / BLOCK][i % BLOCK];
}

/* Searches the bytes of one file. Returns false when the search must stop (the match limit or no memory). */
static bool search_bytes(EdFind *f, const PlatChar *path, const uint8_t *b, size_t n, const PlatFileInfo *info,
                         uint64_t hash) {
    size_t i = has_bom(b, n) ? 3 : 0;
    int line = 0, count = 0, file_index = f->work.files_with_matches;
    EdFindFile *rec = NULL;
    bool go_on = true;
    for (;;) {
        /* A line ends at LF, CR or CRLF, as in ed_split_next. */
        size_t end = i;
        while (end < n && b[end] != '\n' && b[end] != '\r') end++;
        bool has_eol = end < n;
        size_t next = end;
        if (has_eol) next = (b[end] == '\r' && end + 1 < n && b[end + 1] == '\n') ? end + 2 : end + 1;
        const char *s = (const char *)b + i;
        int len = (int)(end - i), from = 0, ms, me;
        while (edregex_match(f->re, s, len, from, &ms, &me)) {
            if (count >= ED_FIND_FILE_MATCHES) {   /* keep no record, but count the match for the replace */
                rec->total++;
                from = me;
                continue;
            }
            EdFindMatch *m = new_match(f);
            if (!m) { f->work.limit = f->work.matches >= ED_FIND_MAX_MATCHES; go_on = false; break; }
            if (!rec) {
                rec = new_file(f);
                if (!rec) { go_on = false; break; }
                rec->path = pdup(path);
                rec->size = info->size;
                rec->written = info->written;
                rec->hash = hash;
                rec->first = f->work.matches;
            }
            m->file = file_index;
            m->line = line;
            m->col = ms;
            m->len = me - ms;
            /* The preview starts some bytes before the match, at the start of a character. */
            int t0 = ms > 60 ? ms - 60 : 0;
            while (t0 > 0 && ((unsigned char)s[t0] & 0xC0) == 0x80) t0--;
            int tl = len - t0 < ED_FIND_PREVIEW ? len - t0 : ED_FIND_PREVIEW;
            memcpy(m->text, s + t0, (size_t)tl);
            m->text_len = tl;
            m->text_col = t0;
            f->work.matches++;
            rec->count = ++count;
            rec->total = count;
            from = me;
        }
        if (edregex_stopped(f->re)) { f->work.slow_lines++; edregex_clear_stopped(f->re); }
        if (!go_on || !has_eol) break;
        i = next;
        line++;
        if (plat_atomic_get(&f->cancel)) break;
    }
    if (rec) f->work.files_with_matches++;
    return go_on;
}

typedef enum { WALK_GO, WALK_STOP } Walk;

static Walk search_file(EdFind *f, const PlatChar *path) {
    uint8_t *b = NULL;
    size_t n = 0;
    PlatFileInfo info;
    int r = read_all(path, &b, &n, &info, &f->cancel);
    if (plat_atomic_get(&f->cancel)) { free(b); return WALK_STOP; }
    if (r == 0) { f->work.skipped_large++; f->work.skipped++; return WALK_GO; }
    if (r < 0) { f->work.skipped_error++; f->work.skipped++; return WALK_GO; }
    size_t probe = n < ED_FIND_BINARY_PROBE ? n : ED_FIND_BINARY_PROBE;
    Walk w = WALK_GO;
    if (memchr(b, 0, probe)) { f->work.skipped_binary++; f->work.skipped++; }
    else if (!valid_utf8(b, n)) { f->work.skipped_encoding++; f->work.skipped++; }
    else {
        f->work.files++;
        int before = f->work.matches;
        if (!search_bytes(f, path, b, n, &info, ed_hash(ED_HASH_START, b, n))) w = WALK_STOP;
        if (f->work.matches > before || w == WALK_STOP) { free(b); publish(f, true); return w; }
    }
    free(b);
    publish(f, false);
    return w;
}

static Walk walk(EdFind *f, PlatChar *path, size_t len, int depth) {
    if (depth > ED_FIND_DEPTH) { f->work.skipped_depth++; f->work.skipped++; return WALK_GO; }
    PlatChar *io = malloc(sizeof(PlatChar) * PLAT_LONG_PATH_MAX);
    if (!io) return WALK_STOP;
    path_for_api(io, PLAT_LONG_PATH_MAX, path);
    PlatDir *d = plat_dir_open(io, PLAT_DIR_LARGE_FETCH);
    free(io);
    if (!d) { f->work.skipped_error++; f->work.skipped++; return WALK_GO; }
    Walk w = WALK_GO;
    PlatDirEntry e;
    while (w == WALK_GO && plat_dir_next(d, &e)) {
        if (plat_atomic_get(&f->cancel)) { w = WALK_STOP; break; }
        if (!wcscmp(e.name, L".") || !wcscmp(e.name, L"..")) continue;
        size_t nlen = wcslen(e.name);
        if (len + 1 + nlen + 1 > PLAT_LONG_PATH_MAX - 8) { f->work.skipped_error++; f->work.skipped++; continue; }
        if (!f->show_hidden && (e.attrs & (PLAT_ATTR_HIDDEN | PLAT_ATTR_SYSTEM))) {
            f->work.skipped_hidden++;
            f->work.skipped++;
            continue;
        }
        if ((e.attrs & PLAT_ATTR_REPARSE_POINT) && plat_reparse_is_name_surrogate(e.reparse_tag)) {
            f->work.skipped_links++;
            f->work.skipped++;
            continue;
        }
        size_t k = len;
        if (k && path[k - 1] != PLAT_SEP) path[k++] = PLAT_SEP;
        memcpy(path + k, e.name, (nlen + 1) * sizeof(PlatChar));
        if (e.attrs & PLAT_ATTR_DIRECTORY) {
            w = walk(f, path, k + nlen, depth + 1);
        } else if (ed_online_only(e.attrs)) {
            f->work.skipped_online++;
            f->work.skipped++;
        } else if (e.size > ED_TEXT_MAX) {
            f->work.skipped_large++;
            f->work.skipped++;
        } else {
            w = search_file(f, path);
        }
        path[len] = 0;
    }
    plat_dir_close(d);
    return w;
}

static unsigned find_main(void *arg) {
    EdFind *f = arg;
    plat_thread_priority(NULL, PLAT_PRIORITY_BACKGROUND_BEGIN);
    PlatChar *path = malloc(sizeof(PlatChar) * PLAT_LONG_PATH_MAX);
    if (path) {
        size_t n = wcslen(f->root);
        if (n < PLAT_LONG_PATH_MAX - 8) {
            memcpy(path, f->root, (n + 1) * sizeof(PlatChar));
            while (n > 3 && path[n - 1] == PLAT_SEP) path[--n] = 0;
            walk(f, path, n, 0);
        }
        free(path);
    }
    plat_thread_priority(NULL, PLAT_PRIORITY_BACKGROUND_END);
    f->work.cancelled = plat_atomic_get(&f->cancel) != 0;
    f->work.done = true;
    publish(f, true);
    return 0;
}

EdFind *edfind_start(const EdFindSpec *spec, void (*wake)(void *user), void *user, char *err, int cap) {
    EdRegex *re = edregex_compile(spec->query, spec->flags, err, cap);
    if (!re) return NULL;
    EdFind *f = calloc(1, sizeof *f);
    if (f) f->root = pdup(spec->folder);
    if (!f || !f->root) {
        if (f) free(f);
        edregex_free(re);
        if (err) snprintf(err, (size_t)cap, "not enough memory");
        return NULL;
    }
    plat_lock_init(&f->lock);
    f->re = re;
    f->show_hidden = spec->show_hidden;
    f->wake = wake;
    f->user = user;
    f->thread = plat_thread_start(find_main, f);
    if (!f->thread) {
        edregex_free(re);
        free(f->root);
        free(f);
        if (err) snprintf(err, (size_t)cap, "the search couldn't start");
        return NULL;
    }
    return f;
}

void edfind_cancel(EdFind *f) { if (f) plat_atomic_set(&f->cancel, 1); }

bool edfind_wait(EdFind *f, uint32_t ms) { return f && plat_thread_join(f->thread, ms); }

void edfind_free(EdFind *f) {
    if (!f) return;
    edfind_cancel(f);
    plat_thread_join(f->thread, PLAT_FOREVER);
    plat_thread_free(f->thread);
    for (int b = 0; b < BLOCKS; b++) {
        if (f->files[b])
            for (int i = 0; i < BLOCK; i++) free(f->files[b][i].path);
        free(f->files[b]);
        free(f->matches[b]);
    }
    edregex_free(f->re);
    free(f->root);
    free(f);
}

void edfind_progress(EdFind *f, EdFindProgress *out) {
    plat_lock(&f->lock);
    *out = f->pub;
    plat_unlock(&f->lock);
}

const EdFindFile *edfind_file(EdFind *f, int i) {
    plat_lock(&f->lock);
    const EdFindFile *r = i >= 0 && i < f->pub.files_with_matches ? &f->files[i / BLOCK][i % BLOCK] : NULL;
    plat_unlock(&f->lock);
    return r;
}

const EdFindMatch *edfind_match(EdFind *f, int i) {
    plat_lock(&f->lock);
    const EdFindMatch *r = i >= 0 && i < f->pub.matches ? &f->matches[i / BLOCK][i % BLOCK] : NULL;
    plat_unlock(&f->lock);
    return r;
}

/* ---- folder replace -------------------------------------------------------------------------------------------- */

struct EdReplace {
    PlatThread *thread;
    PlatLock lock;
    PlatAtomic cancel;
    EdRegex *re;
    char *with;
    EdReplaceFile *files;
    EdReplaceResult *results;
    int count;
    EdOpenSet *open;                   /* the UI's set (not owned); NULL: none */
    int done;                          /* published under lock */
    bool finished;
    void (*wake)(void *user);
    void *user;
};

typedef struct Buf { char *p; size_t len, cap; bool failed; } Buf;

static void buf_put(Buf *b, const void *s, size_t n) {
    if (b->failed || !n) return;
    if (b->len + n > b->cap) {
        size_t ncap = (b->len + n) * 2 + 1024;
        char *np = realloc(b->p, ncap);
        if (!np) { b->failed = true; return; }
        b->p = np;
        b->cap = ncap;
    }
    memcpy(b->p + b->len, s, n);
    b->len += n;
}

/* replace_bytes: the count of replacements, or one of these. */
enum { RB_NO_MEMORY = -1, RB_REPLACEMENT = -2, RB_SLOW = -3 };

/* Replaces all matches inside the lines of b. Returns the count, or RB_*: then out has no use and nothing may be
 * written. All bytes outside the matches stay as they are. A replacement that is not valid, or a line where the
 * pattern gets to a limit, fails the whole file: a part of the matches is never replaced. */
static int replace_bytes(EdRegex *re, const char *with, const uint8_t *b, size_t n, Buf *out) {
    edregex_clear_stopped(re);
    size_t i = has_bom(b, n) ? 3 : 0;
    buf_put(out, b, i);
    int count = 0;
    char small[1024];
    for (;;) {
        /* The same lines as in search_bytes: LF, CR or CRLF. */
        size_t end = i;
        while (end < n && b[end] != '\n' && b[end] != '\r') end++;
        size_t next = end < n && b[end] == '\r' && end + 1 < n && b[end + 1] == '\n' ? end + 2 : end + 1;
        const char *s = (const char *)b + i;
        int len = (int)(end - i), from = 0, ms, me, copied = 0;
        while (edregex_match(re, s, len, from, &ms, &me)) {
            int k = edregex_substitute(re, s, len, ms, with, small, (int)sizeof small);
            if (k < 0) return edregex_stopped(re) ? RB_SLOW : RB_REPLACEMENT;
            buf_put(out, s + copied, (size_t)(ms - copied));
            if (k > (int)sizeof small) {
                char *big = malloc((size_t)k + 1);
                if (!big) return RB_NO_MEMORY;
                int k2 = edregex_substitute(re, s, len, ms, with, big, k + 1);
                if (k2 >= 0 && k2 <= k) buf_put(out, big, (size_t)k2);
                free(big);
                if (k2 < 0 || k2 > k) return edregex_stopped(re) ? RB_SLOW : RB_REPLACEMENT;
            } else {
                buf_put(out, small, (size_t)k);
            }
            copied = me;
            from = me;
            count++;
        }
        if (edregex_stopped(re)) return RB_SLOW;   /* the rest of the line was not searched */
        buf_put(out, s + copied, end - i - (size_t)copied);   /* the rest of the line */
        if (end >= n) break;
        buf_put(out, b + end, next - end);
        i = next;
    }
    return out->failed ? RB_NO_MEMORY : count;
}

/* ---- the set of open files ------------------------------------------------------------------------------------- */

struct EdOpenSet {
    PlatLock lock;
    EdOpenEntry *items;                /* the paths are in one block after the items */
    int count;
};

EdOpenSet *edopenset_new(void) {
    EdOpenSet *s = calloc(1, sizeof *s);
    if (s) plat_lock_init(&s->lock);
    return s;
}

void edopenset_free(EdOpenSet *s) {
    if (!s) return;
    free(s->items);
    free(s);
}

bool edopenset_put(EdOpenSet *s, const EdOpenEntry *entries, int n) {
    if (!s) return false;
    if (n < 0 || !entries) n = 0;
    size_t chars = 0;
    for (int i = 0; i < n; i++) chars += (entries[i].path ? wcslen(entries[i].path) : 0) + 1;
    EdOpenEntry *items = NULL;
    if (n) {
        items = malloc(sizeof *items * (size_t)n + sizeof(PlatChar) * chars);
        if (!items) return false;
        PlatChar *p = (PlatChar *)(items + n);
        for (int i = 0; i < n; i++) {
            size_t k = entries[i].path ? wcslen(entries[i].path) : 0;
            if (k) memcpy(p, entries[i].path, sizeof *p * k);
            p[k] = 0;
            items[i] = entries[i];
            items[i].path = p;
            p += k + 1;
        }
    }
    plat_lock(&s->lock);
    EdOpenEntry *old = s->items;
    s->items = items;
    s->count = n;
    plat_unlock(&s->lock);
    free(old);
    return true;
}

static bool known_id(const EdOpenEntry *e) {
    if (e->volume) return true;
    for (int i = 0; i < 16; i++)
        if (e->id[i]) return true;
    return false;
}

bool edopenset_has(EdOpenSet *s, const PlatChar *path, const PlatFileInfo *info) {
    if (!s) return false;
    bool has = false;
    plat_lock(&s->lock);
    for (int i = 0; i < s->count && !has; i++) {
        const EdOpenEntry *e = &s->items[i];
        if (path && e->path[0] && plat_path_equal(e->path, -1, path, -1)) has = true;
        else if (info && known_id(e) && e->volume == info->volume && !memcmp(e->id, info->id, sizeof e->id))
            has = true;
    }
    plat_unlock(&s->lock);
    return has;
}

int edopenset_count(EdOpenSet *s) {
    if (!s) return 0;
    plat_lock(&s->lock);
    int n = s->count;
    plat_unlock(&s->lock);
    return n;
}

/* ---- the replace worker ---------------------------------------------------------------------------------------- */

static void (*test_hook)(void *user, const PlatChar *path);
static void *test_hook_user;

void edreplace_test_hook(void (*hook)(void *user, const PlatChar *path), void *user) {
    test_hook = hook;
    test_hook_user = user;
}

static EdReplaceResult replace_one(EdReplace *r, const EdReplaceFile *file) {
    EdReplaceResult res = { ED_REPL_FAILED, 0, PLAT_ERR_SUCCESS, ED_SAVE_FAILED, ED_WHY_NONE };
    /* The first check of the open set: the path, before the read. */
    if (edopenset_has(r->open, file->path, NULL)) { res.outcome = ED_REPL_SKIP_OPEN; return res; }
    uint8_t *b = NULL;
    size_t n = 0;
    PlatFileInfo info;
    int rd = read_all(file->path, &b, &n, &info, &r->cancel);
    if (rd <= 0) {
        res.err = rd == 0 ? PLAT_ERR_FILE_EXISTS : plat_last_error();
        if (rd == 0) res.outcome = ED_REPL_SKIP_CHANGED;   /* it was smaller at the search */
        return res;
    }
    if (info.size != file->size || info.written != file->written || ed_hash(ED_HASH_START, b, n) != file->hash) {
        free(b);
        res.outcome = ED_REPL_SKIP_CHANGED;
        return res;
    }
    if (edopenset_has(r->open, file->path, &info)) {   /* another spelling of an open file: its identity */
        free(b);
        res.outcome = ED_REPL_SKIP_OPEN;
        return res;
    }
    Buf out = { 0 };
    int count = replace_bytes(r->re, r->with, b, n, &out);
    free(b);
    if (count < 0) {
        free(out.p);
        if (count == RB_REPLACEMENT) res.why = ED_WHY_REPLACEMENT;
        else if (count == RB_SLOW) res.why = ED_WHY_SLOW;
        else res.err = PLAT_ERR_NOT_ENOUGH_MEMORY;
        return res;
    }
    if (count == 0) { free(out.p); res.outcome = ED_REPL_REPLACED; return res; }
    if (test_hook) test_hook(test_hook_user, file->path);
    /* The last check: a document can get its first change while the worker reads and replaces. A change after
     * this check makes the save of that document ask first (the file changed on disk), so no text is lost. */
    if (edopenset_has(r->open, file->path, &info)) {
        free(out.p);
        res.outcome = ED_REPL_SKIP_OPEN;
        return res;
    }
    EdFileInfo fi;
    memset(&fi, 0, sizeof fi);
    fi.disk = info;
    PlatChar *io = malloc(sizeof(PlatChar) * PLAT_LONG_PATH_MAX);
    if (!io) { free(out.p); res.err = PLAT_ERR_NOT_ENOUGH_MEMORY; return res; }
    path_for_api(io, PLAT_LONG_PATH_MAX, file->path);
    PlatErr err = PLAT_ERR_SUCCESS;
    EdSave s = edfile_save_bytes(io, &fi, out.p, out.len, false, &err);
    free(io);
    free(out.p);
    res.save = s;
    res.err = err;
    if (s == ED_SAVE_OK) { res.outcome = ED_REPL_REPLACED; res.count = count; }
    else if (s == ED_SAVE_CHANGED) res.outcome = ED_REPL_SKIP_CHANGED;
    return res;
}

static unsigned replace_main(void *arg) {
    EdReplace *r = arg;
    for (int i = 0; i < r->count; i++) {
        if (plat_atomic_get(&r->cancel)) break;
        EdReplaceResult res = replace_one(r, &r->files[i]);
        plat_lock(&r->lock);
        r->results[i] = res;
        r->done = i + 1;
        plat_unlock(&r->lock);
        if (r->wake) r->wake(r->user);
    }
    plat_lock(&r->lock);
    r->finished = true;
    plat_unlock(&r->lock);
    if (r->wake) r->wake(r->user);
    return 0;
}

static void replace_release(EdReplace *r) {
    if (!r) return;
    for (int i = 0; r->files && i < r->count; i++) free((void *)r->files[i].path);
    free(r->files);
    free(r->results);
    free(r->with);
    edregex_free(r->re);
    free(r);
}

EdReplace *edreplace_start(const EdReplaceSpec *spec, void (*wake)(void *user), void *user, char *err, int cap) {
    EdRegex *re = edregex_compile(spec->query, spec->flags, err, cap);
    if (!re) return NULL;
    EdReplace *r = calloc(1, sizeof *r);
    if (!r) { edregex_free(re); return NULL; }
    plat_lock_init(&r->lock);
    r->re = re;
    r->wake = wake;
    r->user = user;
    size_t wl = spec->with ? strlen(spec->with) : 0;
    r->with = malloc(wl + 1);
    r->count = spec->file_count;
    r->files = calloc((size_t)(r->count > 0 ? r->count : 1), sizeof *r->files);
    r->results = calloc((size_t)(r->count > 0 ? r->count : 1), sizeof *r->results);
    r->open = spec->open;
    bool ok = r->with && r->files && r->results;
    if (ok) memcpy(r->with, spec->with ? spec->with : "", wl + 1);
    for (int i = 0; ok && i < r->count; i++) {
        r->files[i] = spec->files[i];
        r->files[i].path = pdup(spec->files[i].path);
        ok = r->files[i].path != NULL;
    }
    if (ok) r->thread = plat_thread_start(replace_main, r);
    if (!ok || !r->thread) {
        if (err) snprintf(err, (size_t)cap, "the replace couldn't start");
        replace_release(r);
        return NULL;
    }
    return r;
}

void edreplace_cancel(EdReplace *r) { if (r) plat_atomic_set(&r->cancel, 1); }

bool edreplace_wait(EdReplace *r, uint32_t ms) { return r && plat_thread_join(r->thread, ms); }

void edreplace_free(EdReplace *r) {
    if (!r) return;
    edreplace_cancel(r);
    plat_thread_join(r->thread, PLAT_FOREVER);
    plat_thread_free(r->thread);
    replace_release(r);
}

int edreplace_done_count(EdReplace *r) {
    plat_lock(&r->lock);
    int n = r->done;
    plat_unlock(&r->lock);
    return n;
}

bool edreplace_finished(EdReplace *r) {
    plat_lock(&r->lock);
    bool f = r->finished;
    plat_unlock(&r->lock);
    return f;
}

EdReplaceResult edreplace_result(EdReplace *r, int i) {
    EdReplaceResult res = { ED_REPL_PENDING, 0, PLAT_ERR_SUCCESS, ED_SAVE_OK, ED_WHY_NONE };
    if (!r || i < 0 || i >= r->count) return res;
    plat_lock(&r->lock);
    if (i < r->done) res = r->results[i];
    plat_unlock(&r->lock);
    return res;
}
