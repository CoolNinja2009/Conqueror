/* docsearch.c: the documents of a content search. See docsearch.h.
 *
 * Threads: docsearch_run (the caller's thread) starts everything and watches the time limits. Up to MAX_READERS threads
 * get the text of one document after another and write it to rg. One thread reads the matches from rg. d->lock guards
 * the processes, d->feed the standard input of rg.
 *
 * After each document comes the line DOC_MARK 'E' <number>. rg looks for DOC_MARK too, so each mark comes back in the
 * order of the text, and the document is complete when its mark arrives. */
#include "docsearch.h"
#include "doccache.h"
#include "doc_text.h"
#include "util.h"
#include "plat/plat.h"
#include "plat/plat_launch.h"
#include "plat/plat_worker.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_READERS = 4, WATCH_MS = 100, PATH_CAP = 32768, JSON_LINE_MAX = 8 << 20 };
#define HARD_MS 15000
#define HARD_ONLINE_MS 60000               /* the file can need a download first */
#define DOC_MARK_END 'E'

const char *const docsearch_extensions[] = {
    "pdf", "docx", "docm", "dotx", "dotm", "xlsx", "xlsm", "xltx", "xltm", "pptx", "pptm", "ppsx", "ppsm", "potx", "potm",
    "odt", "ods", "odp", NULL
};

typedef struct Reader {
    DocSearch *d;
    PlatThread *thread;
    PlatProc *proc;                        /* ConquerorDoc.exe (d->lock) */
    PlatFile *to, *from;
    uint64_t deadline;                     /* of the document in work, 0: none (d->lock) */
} Reader;

struct DocSearch {
    DocSearchSpec spec;                    /* its texts are copies */
    wchar_t *root, *rg_path, *helper;
    char *pattern;
    DocItems items;
    bool cacheable;                        /* the root is not on a removable drive */
    long generation;
    PlatAtomic next, done, unread, cached, stop, rg_gone;
    PlatLock lock, feed;
    PlatProc *rg;
    PlatFile *rg_in, *rg_out;
    Reader readers[MAX_READERS];
};

/* ---- items ---- */

bool docsearch_is_document(const wchar_t *name) {
    const wchar_t *dot = wcsrchr(name, L'.');
    if (!dot || (wcslen(dot) != 4 && wcslen(dot) != 5)) return false;
    if (name[0] == L'~' && name[1] == L'$') return false;      /* the lock file of an open Office document */
    for (int i = 0; docsearch_extensions[i]; i++) {
        const char *e = docsearch_extensions[i];
        const wchar_t *p = dot + 1;
        while (*e && towlower(*p) == (wint_t)*e) { e++; p++; }
        if (!*e && !*p) return true;
    }
    return false;
}

bool docitems_add(DocItems *d, const wchar_t *rel, int len, uint64_t size, uint64_t written, uint32_t attrs) {
    if (d->n == d->cap) {
        int cap = d->cap ? d->cap * 2 : 64;
        DocItem *v = realloc(d->v, sizeof *v * (size_t)cap);
        if (!v) return false;
        d->v = v;
        d->cap = cap;
    }
    wchar_t *r = malloc(sizeof *r * ((size_t)len + 1));
    if (!r) return false;
    memcpy(r, rel, sizeof *r * (size_t)len);
    r[len] = 0;
    d->v[d->n++] = (DocItem){ r, size, written, attrs };
    return true;
}

void docitems_free(DocItems *d) {
    for (int i = 0; i < d->n; i++) free(d->v[i].rel);
    free(d->v);
    *d = (DocItems){ 0 };
}

static bool helper_path(wchar_t *out, int cap) {
    wchar_t self[PLAT_PATH_MAX], dir[PLAT_PATH_MAX];
    return plat_exe_path(self, countof(self)) && path_parent(self, dir, countof(dir)) &&
           path_join(out, cap, dir, L"ConquerorDoc" PLAT_EXE);
}

bool docsearch_available(void) {
    static PlatAtomic known;               /* 1: no, 2: yes */
    long k = plat_atomic_get(&known);
    if (!k) {
        wchar_t p[PLAT_PATH_MAX];
        k = helper_path(p, countof(p)) && plat_attrs(p) != PLAT_ATTR_INVALID ? 2 : 1;
        plat_atomic_set(&known, k);
    }
    return k == 2;
}

/* ---- clean text ---- */

/* The same text in different characters: 0 removes the character. Used for the text and for the pattern. */
static uint32_t fold(uint32_t c) {
    if (c < 0xA0) return c;
    if (c == 0xA0 || c == 0x202F || c == 0x3000 || (c >= 0x2000 && c <= 0x200A)) return ' ';
    switch (c) {
    case 0xAD: case 0x200B: case 0x2060: case 0xFEFF: return 0;
    case 0x2010: case 0x2011: return '-';
    case 0x2018: case 0x2019: case 0x2BC: return '\'';
    case 0x201C: case 0x201D: return '"';
    default: return c;
    }
}

/* One character of [s, s + n), strictly. Returns its length, 0 when it is not valid. */
static int rune(const unsigned char *s, size_t n, uint32_t *c) {
    if (s[0] < 0x80) { *c = s[0]; return 1; }
    int k = s[0] >= 0xF0 && s[0] < 0xF5 ? 4 : s[0] >= 0xE0 && s[0] < 0xF0 ? 3 : s[0] >= 0xC2 && s[0] < 0xE0 ? 2 : 0;
    if (!k || (size_t)k > n) return 0;
    uint32_t v = s[0] & (0x7F >> k);
    for (int i = 1; i < k; i++) { if ((s[i] & 0xC0) != 0x80) return 0; v = v << 6 | (s[i] & 63); }
    if ((k == 3 && v < 0x800) || (k == 4 && (v < 0x10000 || v > 0x10FFFF)) || (v >= 0xD800 && v < 0xE000)) return 0;
    *c = v;
    return k;
}

/* Folds [s, s + n) to out, which can be s. words: one space between words and none at the ends. */
static size_t fold_text(const char *s, size_t n, char *out, bool words) {
    static const char *const ligature[] = { "ff", "fi", "fl", "ffi", "ffl" };
    size_t k = 0;
    bool gap = false;
    for (size_t i = 0; i < n;) {
        uint32_t c;
        int len = rune((const unsigned char *)s + i, n - i, &c);
        if (!len) { i++; continue; }
        const char *from = s + i;
        i += (size_t)len;
        uint32_t f = fold(c);
        if (!f) continue;
        if (f < 32 || f == 127) f = ' ';
        if (f == ' ' && words) { gap = k > 0; continue; }
        if (gap) out[k++] = ' ';           /* there is room: the space that is left out had at least one byte */
        gap = false;
        if (f != c || f < 0x80) out[k++] = (char)f;
        else if (c >= 0xFB00 && c <= 0xFB04) { const char *l = ligature[c - 0xFB00]; while (*l) out[k++] = *l++; }
        else { memmove(out + k, from, (size_t)len); k += (size_t)len; }
    }
    return k;
}

static bool good_mark(const char *s, size_t n) {
    if (n < 3 || n > 200) return false;
    if (s[1] == DOC_MARK_SHEET) return true;
    if ((s[1] != DOC_MARK_PAGE && s[1] != DOC_MARK_SLIDE) || n > 9) return false;
    for (size_t i = 2; i < n; i++) if (s[i] < '0' || s[i] > '9') return false;
    return true;
}

size_t docsearch_clean(char *t, size_t n) {
    size_t k = 0;
    for (size_t i = 0; i < n;) {
        char *nl = memchr(t + i, '\n', n - i);
        size_t len = nl ? (size_t)(nl - (t + i)) : n - i, made;
        if (!nl && k + len + 1 > n) len--;                       /* the last line needs room for its end */
        if (len && t[i] == DOC_MARK) {
            if (good_mark(t + i, len)) {
                char kind = t[i + 1];
                made = fold_text(t + i + 2, len - 2, t + k + 2, true);
                t[k] = DOC_MARK;
                t[k + 1] = kind;
                made = made ? made + 2 : 0;
            } else made = 0;
        } else made = fold_text(t + i, len, t + k, true);
        if (made) { k += made; t[k++] = '\n'; }
        if (!nl) break;
        i = (size_t)(nl - t) + 1;
    }
    return k;
}

/* ---- the helper ---- */

static void end_helper(Reader *r) {
    DocSearch *d = r->d;
    plat_lock(&d->lock);
    PlatProc *p = r->proc;
    r->proc = NULL;
    r->deadline = 0;
    plat_unlock(&d->lock);
    if (p) plat_proc_free(p);              /* this ends it */
    plat_file_close(r->to);
    plat_file_close(r->from);
    r->to = r->from = NULL;
}

static bool start_helper(Reader *r) {
    DocSearch *d = r->d;
    PlatFile *in = NULL, *out = NULL;
    wchar_t cmd[128];
    PlatProc *p = NULL;
    if (plat_pipe(&in, &r->to, 128 * 1024, false, false) && plat_pipe(&r->from, &out, 256 * 1024, false, false)) {
        swprintf(cmd, countof(cmd), L"ConquerorDoc %llu %llu text", (unsigned long long)plat_worker_pipe_id(in),
                 (unsigned long long)plat_worker_pipe_id(out));
        p = plat_worker_start(d->helper, cmd, in, out);
    }
    plat_file_close(in);
    plat_file_close(out);
    plat_lock(&d->lock);
    r->proc = p;
    if (p && d->stop) plat_proc_kill(p, 1);
    plat_unlock(&d->lock);
    if (!p) end_helper(r);
    return p != NULL;
}

/* The text of one document from the helper. */
static uint32_t ask_helper(Reader *r, const wchar_t *path, const DocItem *it, char **text, uint32_t *len) {
    DocSearch *d = r->d;
    static const uint32_t online = PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_OPEN | PLAT_ATTR_RECALL_ON_DATA_ACCESS;
    wchar_t api[PATH_CAP];
    path_for_api(api, PATH_CAP, path);
    DocTextAsk ask = { (uint32_t)wcslen(api), d->spec.online ? DOC_ASK_ONLINE : 0 };
    DocTextReply reply = { 0 };
    if (!r->proc && !start_helper(r)) return DOC_TEXT_UNREAD;
    uint32_t limit = d->spec.hard_ms ? d->spec.hard_ms : it->attrs & online ? HARD_ONLINE_MS : HARD_MS;
    plat_lock(&d->lock);
    r->deadline = plat_ticks_ms() + limit;
    plat_unlock(&d->lock);
    bool ok = plat_file_write_all(r->to, &ask, sizeof ask) && plat_file_write_all(r->to, api, ask.len * sizeof *api) &&
              plat_file_read_all(r->from, &reply, sizeof reply) && reply.status <= DOC_TEXT_UNREAD &&
              reply.bytes <= DOC_TEXT_BYTES;
    if (ok && reply.bytes) {
        *text = malloc((size_t)reply.bytes + 1);
        ok = *text && plat_file_read_all(r->from, *text, reply.bytes);
        if (ok) *len = (uint32_t)docsearch_clean(*text, reply.bytes);
        else { free(*text); *text = NULL; }
    }
    plat_lock(&d->lock);
    r->deadline = 0;
    plat_unlock(&d->lock);
    if (ok) return reply.status;
    end_helper(r);                         /* it ended, or its answers can not be right: the next document gets a new one */
    return DOC_TEXT_STOPPED;
}

/* ---- the threads that read documents ---- */

static bool halted(DocSearch *d) { return plat_atomic_get(&d->stop) || plat_atomic_get(&d->rg_gone); }

static unsigned read_documents(void *arg) {
    Reader *r = arg;
    DocSearch *d = r->d;
    wchar_t *path = malloc(sizeof *path * PATH_CAP);
    char *key = malloc(PATH_CAP * 3);
    long i;
    while (path && key && !halted(d) && (i = plat_atomic_inc(&d->next) - 1) < d->items.n) {
        const DocItem *it = &d->items.v[i];
        char *text = NULL;
        uint32_t len = 0, status = DOC_TEXT_UNREAD;
        bool had = false;
        if (path_join(path, PATH_CAP, d->root, it->rel)) {
            /* Windows encrypts the file for this user, so its text must not be in a file that is readable */
            bool keep = d->cacheable && !(it->attrs & PLAT_ATTR_ENCRYPTED) && doccache_path(path, key, PATH_CAP * 3);
            DocKey k = { key, it->size, it->written };
            had = keep && doccache_get(&k, &status, &text, &len);
            if (!had) {
                status = ask_helper(r, path, it, &text, &len);
                if (keep && status != DOC_TEXT_UNREAD && !halted(d)) doccache_put(d->generation, &k, status, text, len);
            }
        }
        if (halted(d)) { free(text); break; }
        if (len) {
            char end[24];
            int n = snprintf(end, sizeof end, "%c%c%ld\n", DOC_MARK, DOC_MARK_END, i);
            plat_lock(&d->feed);
            if (!plat_file_write_all(d->rg_in, text, len) || !plat_file_write_all(d->rg_in, end, (size_t)n))
                plat_atomic_set(&d->rg_gone, 1);   /* it refused the pattern (the rg for text files tells why), or ended */
            plat_unlock(&d->feed);
        }
        free(text);
        if (had) plat_atomic_inc(&d->cached);
        if (status != DOC_TEXT_OK) plat_atomic_inc(&d->unread);
        plat_atomic_inc(&d->done);
    }
    free(path);
    free(key);
    end_helper(r);
    return 0;
}

/* ---- the matches ---- */

typedef struct Found { RgMatch first; int hits; char kind, first_kind; char place[256], first_place[256]; } Found;

static void match_line(DocSearch *d, const char *s, int n, Found *f) {
    if (strncmp(s, "{\"type\":\"match\"", 15)) return;
    RgMatch m;
    if (!rg_line_match(s, n, NULL, 0, NULL, &m)) return;
    while (m.line_len && m.line[m.line_len - 1] == '\n') m.line[--m.line_len] = 0;
    if (m.line[0] != DOC_MARK) {
        if (f->hits++) { free(m.line); return; }
        f->first = m;
        f->first_kind = f->kind;
        memcpy(f->first_place, f->place, sizeof f->place);
        return;
    }
    if (m.line[1] != DOC_MARK_END) {
        f->kind = m.line[1];
        snprintf(f->place, sizeof f->place, "%s", m.line + 2);
    } else {
        long i = strtol(m.line + 2, NULL, 10);
        if (f->hits && i >= 0 && i < d->items.n && !plat_atomic_get(&d->stop)) {
            DocHit h = { &d->items.v[i], &f->first, f->hits, f->first_kind, f->first_place };
            d->spec.hit(d->spec.ctx, &h);
        }
        free(f->first.line);
        memset(f, 0, sizeof *f);
    }
    free(m.line);
}

static unsigned read_matches(void *arg) {
    DocSearch *d = arg;
    size_t cap = 1 << 16, len = 0;
    char *line = malloc(cap), *chunk = malloc(1 << 16);
    Found *f = calloc(1, sizeof *f);
    bool skipping = false;
    uint32_t got;
    while (line && chunk && f && plat_file_read(d->rg_out, chunk, 1 << 16, &got) && got) {
        for (uint32_t i = 0; i < got;) {
            char *nl = memchr(chunk + i, '\n', got - i);
            size_t n = nl ? (size_t)(nl - (chunk + i)) : got - i;
            if (!skipping && len + n + 1 > cap) {
                size_t want = cap;
                while (want < len + n + 1) want *= 2;
                char *p = want <= JSON_LINE_MAX ? realloc(line, want) : NULL;
                if (p) { line = p; cap = want; }
                else skipping = true;
            }
            if (!skipping) { memcpy(line + len, chunk + i, n); len += n; }
            i += (uint32_t)n;
            if (!nl) break;
            i++;
            if (!skipping && len) { line[len] = 0; match_line(d, line, (int)len, f); }
            len = 0;
            skipping = false;
        }
    }
    if (f) free(f->first.line);
    free(f);
    free(line);
    free(chunk);
    plat_atomic_set(&d->rg_gone, 1);
    return 0;
}

static bool start_rg(DocSearch *d) {
    enum { CMD = 32768 };
    wchar_t *cl = malloc(sizeof *cl * CMD), pat[4096];
    char *folded = malloc(strlen(d->pattern) + 1);
    PlatFile *in = NULL, *out = NULL, *nul = NULL;
    int n = 0;
    bool ok = cl && folded;
    if (ok) {
        folded[fold_text(d->pattern, strlen(d->pattern), folded, false)] = 0;
        w_from_u8(pat, countof(pat), folded, -1);
        ok = pat[0] && win_arg_append(cl, CMD, &n, d->rg_path);
    }
    const wchar_t *args[] = { L"--json", L"--no-config", L"--no-messages", L"--ignore-case", L"--text", L"--line-buffered",
                              d->spec.regex ? L"--no-fixed-strings" : L"--fixed-strings",
                              /* $ also matches before \r\n. rg then refuses a pattern that looks for \r itself. */
                              d->spec.regex && !strstr(d->pattern, "\\r") ? L"--crlf" : L"--no-crlf",
                              L"--regexp", pat, L"--regexp", L"\x01", L"--", L"-" };
    for (int i = 0; ok && i < countof(args); i++) ok = win_arg_append(cl, CMD, &n, args[i]);
    ok = ok && plat_pipe(&in, &d->rg_in, 1 << 20, true, false) && plat_pipe(&d->rg_out, &out, 1 << 16, false, true) &&
         (nul = plat_file_open(L"NUL", PLAT_OPEN_WRITE | PLAT_SHARE_READ | PLAT_SHARE_WRITE | PLAT_OPEN_INHERIT)) != NULL;
    if (ok) {
        PlatProcSpec s = { .exe = d->rg_path, .cmdline = cl, .flags = PLAT_PROC_NO_WINDOW | PLAT_PROC_KILL_ON_CLOSE | PLAT_PROC_INHERIT,
                           .std_in = in, .std_out = out, .std_err = nul };
        bool refused;
        PlatProc *p = plat_launch_helper(&s, &refused);
        plat_lock(&d->lock);
        d->rg = p;
        if (p && d->stop) plat_proc_kill(p, 1);
        plat_unlock(&d->lock);
        ok = p != NULL;
    }
    plat_file_close(in);
    plat_file_close(out);
    plat_file_close(nul);
    free(cl);
    free(folded);
    return ok;
}

/* ---- the search ---- */

static int by_text(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
typedef struct Paths { char **v; int n; } Paths;
static bool in_paths(void *ctx, const char *path) {
    Paths *p = ctx;
    return bsearch(&path, p->v, (size_t)p->n, sizeof *p->v, by_text) != NULL;
}

/* The text of documents that a person deleted or moved must not stay. */
static void prune(DocSearch *d) {
    enum { CAP = PATH_CAP * 3 };
    Paths p = { calloc((size_t)d->items.n + 1, sizeof *p.v), 0 };
    wchar_t *path = malloc(sizeof *path * PATH_CAP);
    char *key = malloc(CAP);
    bool ok = p.v && path && key;
    for (int i = 0; ok && i < d->items.n; i++) {
        if (!path_join(path, PATH_CAP, d->root, d->items.v[i].rel) || !doccache_path(path, key, CAP)) continue;
        ok = (p.v[p.n] = _strdup(key)) != NULL;
        if (ok) p.n++;
    }
    if (ok && doccache_path(d->root, key, CAP)) {
        qsort(p.v, (size_t)p.n, sizeof *p.v, by_text);
        doccache_prune(key, in_paths, &p);
    }
    for (int i = 0; i < p.n; i++) free(p.v[i]);
    free(p.v);
    free(path);
    free(key);
}

DocSearch *docsearch_new(const DocSearchSpec *spec, DocItems *items) {
    DocSearch *d = calloc(1, sizeof *d);
    if (!d) { docitems_free(items); return NULL; }
    d->items = *items;
    *items = (DocItems){ 0 };
    d->spec = *spec;
    plat_lock_init(&d->lock);
    plat_lock_init(&d->feed);
    d->root = w_dup(spec->root);
    d->rg_path = w_dup(spec->rg);
    d->pattern = _strdup(spec->pattern);
    wchar_t p[PLAT_PATH_MAX] = L"";
    if (!spec->helper) helper_path(p, countof(p));
    d->helper = w_dup(spec->helper ? spec->helper : p);
    if (!d->root || !d->rg_path || !d->pattern || !d->helper) { docsearch_free(d); return NULL; }
    return d;
}

void docsearch_run(DocSearch *d) {
    int n = plat_cpu_count() / 2;
    n = n < 1 ? 1 : n > MAX_READERS ? MAX_READERS : n;
    if (n > d->items.n) n = d->items.n;
    wchar_t drive[PLAT_PATH_MAX];
    d->cacheable = d->spec.cache && !(plat_drive_root(d->root, drive, countof(drive)) && plat_drive_type(drive) == PLAT_DRIVE_REMOVABLE);
    d->generation = doccache_generation();
    PlatThread *matches = NULL;
    if (d->items.n && !d->stop && start_rg(d)) matches = plat_thread_start(read_matches, d);
    if (matches) {
        void *wait[MAX_READERS];
        int started = 0;
        for (int i = 0; i < n; i++) {
            Reader *r = &d->readers[i];
            r->d = d;
            r->thread = plat_thread_start(read_documents, r);
            if (r->thread) wait[started++] = r->thread;
        }
        while (started && !plat_wait_all(wait, started, WATCH_MS)) {
            uint64_t now = plat_ticks_ms();
            plat_lock(&d->lock);
            for (int i = 0; i < n; i++) {
                Reader *r = &d->readers[i];
                if (r->proc && ((r->deadline && now > r->deadline) || halted(d))) plat_proc_kill(r->proc, 1);
            }
            plat_unlock(&d->lock);
        }
        for (int i = 0; i < n; i++) if (d->readers[i].thread) plat_thread_free(d->readers[i].thread);
        plat_file_close(d->rg_in);         /* the end of the text: rg ends */
        d->rg_in = NULL;
        plat_thread_join(matches, PLAT_FOREVER);
        plat_thread_free(matches);
        if (d->cacheable) {
            doccache_flush();
        }
    }
    if (d->stop) return;
    plat_atomic_add(&d->unread, d->items.n - plat_atomic_get(&d->done));   /* rg or the threads did not start */
    if (d->spec.cache && d->spec.all) prune(d);
}

void docsearch_stop(DocSearch *d) {
    if (!d) return;
    plat_atomic_set(&d->stop, 1);
    plat_lock(&d->lock);
    if (d->rg) plat_proc_kill(d->rg, 1);
    for (int i = 0; i < MAX_READERS; i++) if (d->readers[i].proc) plat_proc_kill(d->readers[i].proc, 1);
    plat_unlock(&d->lock);
}

void docsearch_free(DocSearch *d) {
    if (!d) return;
    if (d->rg) plat_proc_free(d->rg);
    plat_file_close(d->rg_in);
    plat_file_close(d->rg_out);
    docitems_free(&d->items);
    free(d->root);
    free(d->rg_path);
    free(d->helper);
    free(d->pattern);
    free(d);
}

void docsearch_progress(DocSearch *d, int *read, int *unread, int *from_cache) {
    *read = (int)plat_atomic_get(&d->done);
    *unread = (int)plat_atomic_get(&d->unread);
    if (from_cache) *from_cache = (int)plat_atomic_get(&d->cached);
}
