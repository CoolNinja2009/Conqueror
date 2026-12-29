/* edmarks.c: the changed lines of a document (see edmarks.h). */
#include "edmarks.h"
#include "eddiff.h"

#include <stdlib.h>
#include <string.h>

#define WAIT_MS   60       /* the time without an edit before a comparison */
#define WAIT_LONG 300      /* the same for a document with more than LONG_LINES lines */
#define LONG_LINES 100000
#define POLL_MS   15       /* how often the caller looks for the result */

/* ---- pure functions -------------------------------------------------------------------------------------------- */

int edmarks_find(const uint64_t *base, int bn, const uint64_t *now, int n, EdMark **out) {
    *out = NULL;
    EdDiffOp *ops = NULL;
    int k = eddiff_lines(base, bn, now, n, &ops), c = 0;
    if (k <= 0) return k;
    EdMark *m = malloc(sizeof *m * (size_t)k);
    if (!m) { free(ops); return -1; }
    for (int i = 0; i < k; i++) {
        if (ops[i].kind != ED_DIFF_CHANGE) continue;
        m[c++] = (EdMark){ ops[i].b, ops[i].bn,
                           !ops[i].bn ? ED_MARK_DELETED : !ops[i].an ? ED_MARK_ADDED : ED_MARK_CHANGED, ops[i].an };
    }
    free(ops);
    if (!c) { free(m); m = NULL; }
    *out = m;
    return c;
}

/* Where the start of a line is after the edit. The order of two lines stays, so the marks stay sorted. */
static int moved(int line, int first, int old_last, int new_last) {
    if (line <= first) return line;
    if (line > old_last) return line + new_last - old_last;
    return line <= new_last ? line : new_last + 1;
}

int edmarks_shift(EdMark *m, int n, int first, int old_last, int new_last) {
    if (old_last == new_last) return n;
    int k = 0;
    for (int i = 0; i < n; i++) {
        int a = moved(m[i].line, first, old_last, new_last);
        int b = moved(m[i].line + m[i].count, first, old_last, new_last);
        if (b <= a && m[i].kind != ED_MARK_DELETED) continue;   /* the edit removed all its lines */
        m[k++] = (EdMark){ a, m[i].kind == ED_MARK_DELETED ? 0 : b - a, m[i].kind, m[i].base };
    }
    return k;
}

int edmarks_base_line(const EdMark *m, int n, int line) {
    int by = 0;
    for (int i = 0; i < n && m[i].line <= line; i++) {
        if (line < m[i].line + m[i].count) return -1;
        by += m[i].count - m[i].base;
    }
    return line - by;
}

int edmarks_next(const EdMark *m, int n, int line, int dir) {
    if (n <= 0) return -1;
    if (dir >= 0) {
        for (int i = 0; i < n; i++) if (m[i].line > line) return i;
        return 0;
    }
    for (int i = n - 1; i >= 0; i--) if (m[i].line + (m[i].count > 0 ? m[i].count - 1 : 0) < line) return i;
    return n - 1;
}

uint64_t *edmarks_hash(const void *bytes, size_t len, uint32_t code_page, int *n) {
    static const char lfs[] = "version https://git-lfs";
    *n = 0;
    if (len >= sizeof lfs - 1 && !memcmp(bytes, lfs, sizeof lfs - 1)) return NULL;
    EdFileInfo info;
    memset(&info, 0, sizeof info);
    info.disk.size = len;
    edfile_classify(bytes, len, code_page, &info);
    if (info.kind != ED_KIND_TEXT) return NULL;
    uint8_t bom[3];
    size_t skip = info.bom ? (size_t)ed_bom(info.encoding, bom) : 0;
    const uint8_t *b = (const uint8_t *)bytes + skip;
    EdSplit s;
    EdCodec c;
    ed_split_init(&s, b, len - skip, info.encoding);
    ed_codec_init(&c, info.encoding, info.code_page);
    int cap = 1024, k = 0;
    uint64_t *h = malloc(sizeof *h * (size_t)cap);
    size_t at, ln;
    EdEol eol;
    while (h && ed_split_next(&s, &at, &ln, &eol)) {
        bool exact;
        int t = ed_decode_line(&c, b + at, (int)ln, &exact);
        if (t < 0) { free(h); h = NULL; break; }
        if (k == cap) {
            uint64_t *g = realloc(h, sizeof *h * (size_t)(cap *= 2));
            if (!g) { free(h); h = NULL; break; }
            h = g;
        }
        h[k++] = ed_hash(ED_HASH_START, c.text, (size_t)t);
    }
    ed_codec_free(&c);
    if (h) *n = k;
    return h;
}

/* ---- the marks of a document ----------------------------------------------------------------------------------- */

/* A base. The object and a comparison share it. The first comparison makes the hashes of a commit base. */
typedef struct Base {
    PlatAtomic refs;
    char *bytes;               /* the file in the commit, until it has hashes */
    size_t len;
    uint32_t code_page;
    uint64_t *hash;
    int n;
    bool bad;                  /* not text: the text at the open is the base */
} Base;

/* A comparison. Its thread uses only this struct and its base. */
typedef struct Job {
    PlatAtomic refs, done;
    Base *base;
    uint64_t *now;
    int n;
    uint32_t version;
    EdMark *marks;
    int count;                 /* -1: it failed */
} Job;

struct EdMarks {
    uint64_t *now;             /* the hash of each line */
    int n, cap;
    bool lost;                 /* there was no memory for the hashes: there are no marks */
    Base *open, *commit;
    EdMark *marks;
    int count;
    uint32_t version;          /* goes up with each change of the text or the base */
    uint32_t shown;            /* the version of the marks */
    uint64_t due;              /* when the next comparison can start (0: at once) */
    bool touched;              /* an edit came after the last tick */
    Job *job;
};

static void base_free(Base *b) {
    if (!b || plat_atomic_dec(&b->refs) > 0) return;
    free(b->bytes);
    free(b->hash);
    free(b);
}

static void job_free(Job *j) {
    if (!j || plat_atomic_dec(&j->refs) > 0) return;
    base_free(j->base);
    free(j->now);
    free(j->marks);
    free(j);
}

static unsigned job_main(void *arg) {
    Job *j = arg;
    Base *b = j->base;
    if (b->bytes) {            /* one object has one job at a time, and a base has one object */
        b->hash = edmarks_hash(b->bytes, b->len, b->code_page, &b->n);
        b->bad = !b->hash;
        free(b->bytes);
        b->bytes = NULL;
    }
    j->count = b->bad ? -1 : edmarks_find(b->hash, b->n, j->now, j->n, &j->marks);
    plat_atomic_set(&j->done, 1);
    job_free(j);
    return 0;
}

static uint64_t hash_line(const EdText *t, int line) {
    int len = 0;
    const char *s = t->line(t->user, line, &len);
    return ed_hash(ED_HASH_START, s, len > 0 ? (size_t)len : 0);
}

static void hash_all(EdMarks *m, const EdText *t) {
    int n = t->count(t->user);
    m->n = 0;
    if (n > m->cap) {
        uint64_t *h = realloc(m->now, sizeof *h * (size_t)n);
        m->lost = !h;
        if (!h) return;
        m->now = h;
        m->cap = n;
    }
    m->lost = false;
    m->n = n;
    for (int i = 0; i < n; i++) m->now[i] = hash_line(t, i);
}

EdMarks *edmarks_new(const EdText *t) {
    EdMarks *m = calloc(1, sizeof *m);
    Base *b = calloc(1, sizeof *b);
    if (!m || !b) { free(m); free(b); return NULL; }
    b->refs = 1;
    m->open = b;
    hash_all(m, t);
    b->hash = malloc(sizeof *b->hash * (size_t)(m->n > 0 ? m->n : 1));
    if (m->lost || !b->hash) { edmarks_free(m); return NULL; }
    memcpy(b->hash, m->now, sizeof *b->hash * (size_t)m->n);
    b->n = m->n;
    return m;
}

void edmarks_free(EdMarks *m) {
    if (!m) return;
    job_free(m->job);
    base_free(m->open);
    base_free(m->commit);
    free(m->now);
    free(m->marks);
    free(m);
}

void edmarks_reset(EdMarks *m, const EdText *t) {
    if (!m) return;
    hash_all(m, t);
    m->count = 0;
    m->version++;
    m->due = 0;
}

void edmarks_edit(EdMarks *m, const EdText *t, int first, int old_last, int new_last) {
    if (!m) return;
    int delta = new_last - old_last, n = m->n + delta;
    if (m->lost || first < 0 || old_last < first || new_last < first || old_last >= m->n || n != t->count(t->user)) {
        edmarks_reset(m, t);
        return;
    }
    if (n > m->cap) {
        int cap = n + n / 4 + 64;
        uint64_t *h = realloc(m->now, sizeof *h * (size_t)cap);
        if (!h) { m->lost = true; m->count = 0; m->version++; return; }
        m->now = h;
        m->cap = cap;
    }
    memmove(m->now + new_last + 1, m->now + old_last + 1, sizeof *m->now * (size_t)(m->n - old_last - 1));
    m->n = n;
    for (int i = first; i <= new_last; i++) m->now[i] = hash_line(t, i);
    m->count = edmarks_shift(m->marks, m->count, first, old_last, new_last);
    m->version++;
    m->touched = true;
}

void edmarks_commit(EdMarks *m, char *bytes, size_t len, uint32_t code_page) {
    if (!m) { free(bytes); return; }
    Base *b = bytes ? calloc(1, sizeof *b) : NULL;
    if (!b) free(bytes);
    if (!b && !m->commit) return;
    if (b) {
        b->refs = 1;
        b->bytes = bytes;
        b->len = len;
        b->code_page = code_page;
    }
    base_free(m->commit);
    m->commit = b;
    m->version++;
    m->due = 0;
}

bool edmarks_from_commit(const EdMarks *m) { return m && m->commit; }

static void job_start(EdMarks *m) {
    Job *j = calloc(1, sizeof *j);
    if (!j) return;
    j->refs = 2;               /* the object and the thread */
    j->base = m->commit ? m->commit : m->open;
    plat_atomic_inc(&j->base->refs);
    j->n = m->n;
    j->version = m->version;
    j->now = malloc(sizeof *j->now * (size_t)(m->n > 0 ? m->n : 1));
    if (j->now) memcpy(j->now, m->now, sizeof *j->now * (size_t)m->n);
    if (!j->now || !plat_thread_detach(job_main, j)) {
        j->refs = 1;
        job_free(j);
        return;
    }
    m->job = j;
}

bool edmarks_tick(EdMarks *m, uint64_t now_ms, int *wait_ms) {
    *wait_ms = -1;
    if (!m || m->lost) return false;
    bool changed = false;
    if (m->touched) {
        m->touched = false;
        m->due = now_ms + (m->n > LONG_LINES ? WAIT_LONG : WAIT_MS);
        changed = true;
    }
    if (m->job && plat_atomic_get(&m->job->done)) {
        Job *j = m->job;
        m->job = NULL;
        if (j->base == m->commit && j->base->bad) {   /* the file in the commit is not text */
            base_free(m->commit);
            m->commit = NULL;
            m->version++;
            m->due = 0;
        } else if (j->version == m->version) {        /* else the text changed after the start: a new job follows */
            free(m->marks);
            m->marks = j->marks;
            m->count = j->count > 0 ? j->count : 0;
            j->marks = NULL;
            m->shown = m->version;
            changed = true;
        }
        job_free(j);
    }
    if (m->shown != m->version && !m->job) {
        if (now_ms >= m->due) job_start(m);
        else *wait_ms = (int)(m->due - now_ms);
    }
    if (m->job) *wait_ms = POLL_MS;
    return changed;
}

const EdMark *edmarks_get(const EdMarks *m, int *n) {
    *n = m ? m->count : 0;
    return m ? m->marks : NULL;
}

bool edmarks_settled(const EdMarks *m) { return m && !m->lost && !m->touched && m->shown == m->version; }
