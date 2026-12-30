/* gitedit.c: the commit edits of the Git timeline. See gitedit.h for the method. */
#include "gitedit.h"
#include "git.h"
#include "ops.h"
#include "util.h"
#include "plat/plat_file.h"
#include "plat/plat_hash.h"
#include "plat/plat_proc.h"
#include "plat/plat_sync.h"
#include "plat/plat_time.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RUN_MS 30000u
#define RUN_LONG_MS (60u * 60u * 1000u)   /* a clone, a fetch, a submodule update and a write of the work tree */
#define BIG ((size_t)512 << 20)

/* ---- the buffer ------------------------------------------------------------------------------------------------ */

void ge_buf_add(GeBuf *b, const void *data, size_t n) {
    if (b->failed) return;
    if (b->len + n + 1 > b->cap) {
        size_t c = b->cap ? b->cap * 2 : 1024;
        while (c < b->len + n + 1) c *= 2;
        char *p = realloc(b->p, c);
        if (!p) { b->failed = true; return; }
        b->p = p;
        b->cap = c;
    }
    if (n) memcpy(b->p + b->len, data, n);
    b->len += n;
    b->p[b->len] = 0;
}

static void buf_str(GeBuf *b, const char *s) { ge_buf_add(b, s, strlen(s)); }

void ge_buf_free(GeBuf *b) {
    free(b->p);
    memset(b, 0, sizeof *b);
}

/* ---- raw commits ----------------------------------------------------------------------------------------------- */

/* The offset of the empty line after the headers, len when there is none. */
static size_t head_end(const char *raw, size_t len) {
    if (len && raw[0] == '\n') return 0;
    for (size_t i = 0; i + 1 < len; i++)
        if (raw[i] == '\n' && raw[i + 1] == '\n') return i + 1;
    return len;
}

size_t ge_message_at(const char *raw, size_t len) {
    size_t h = head_end(raw, len);
    return h < len ? h + 1 : len;
}

/* The end of the header line at `at` (after its LF), with its continuation lines (they start with a space). */
static size_t line_end(const char *raw, size_t h, size_t at) {
    size_t e = at;
    for (;;) {
        while (e < h && raw[e] != '\n') e++;
        if (e < h) e++;
        if (e < h && raw[e] == ' ') continue;
        return e;
    }
}

static bool key_is(const char *raw, size_t at, size_t end, const char *key) {
    size_t k = strlen(key);
    return end - at > k && !memcmp(raw + at, key, k) && raw[at + k] == ' ';
}

bool ge_header(const char *raw, size_t len, const char *key, const char **val, size_t *vlen) {
    size_t h = head_end(raw, len), k = strlen(key);
    for (size_t at = 0, e; at < h; at = e) {
        e = line_end(raw, h, at);
        if (!key_is(raw, at, e, key)) continue;
        const char *v = raw + at + k + 1;
        const char *nl = memchr(v, '\n', (size_t)(raw + e - v));
        *val = v;
        *vlen = nl ? (size_t)(nl - v) : (size_t)(raw + e - v);
        return true;
    }
    return false;
}

int ge_parents(const char *raw, size_t len, char (*out)[41], int cap) {
    size_t h = head_end(raw, len);
    int n = 0;
    for (size_t at = 0, e; at < h; at = e) {
        e = line_end(raw, h, at);
        if (!key_is(raw, at, e, "parent") || e - at < 7 + 40) continue;
        if (n < cap) {
            memcpy(out[n], raw + at + 7, 40);
            out[n][40] = 0;
        }
        n++;
    }
    return n;
}

bool ge_signed(const char *raw, size_t len) {
    size_t h = head_end(raw, len);
    for (size_t at = 0, e; at < h; at = e) {
        e = line_end(raw, h, at);
        if (key_is(raw, at, e, "gpgsig") || key_is(raw, at, e, "gpgsig-sha256")) return true;
    }
    return false;
}

static void add_parents(GeBuf *b, const char (*parents)[41], int np) {
    for (int i = 0; i < np; i++) {
        buf_str(b, "parent ");
        ge_buf_add(b, parents[i], 40);
        buf_str(b, "\n");
    }
}

bool ge_rebuild(const char *raw, size_t len, const char *tree, const char (*parents)[41], int np,
                const char *author, const char *committer, const char *message, bool drop_encoding, GeBuf *out) {
    size_t h = head_end(raw, len);
    if (h >= len) return false;
    bool parents_done = false;
    for (size_t at = 0, e; at < h; at = e) {
        e = line_end(raw, h, at);
        if (key_is(raw, at, e, "gpgsig") || key_is(raw, at, e, "gpgsig-sha256")) continue;
        if (drop_encoding && key_is(raw, at, e, "encoding")) continue;
        bool is_tree = key_is(raw, at, e, "tree");
        if (parents && key_is(raw, at, e, "parent")) {
            if (!parents_done) add_parents(out, parents, np);
            parents_done = true;
            continue;
        }
        if (parents && !parents_done && !is_tree) {   /* the old commit had no parents */
            add_parents(out, parents, np);
            parents_done = true;
        }
        if (tree && is_tree) {
            buf_str(out, "tree ");
            buf_str(out, tree);
            buf_str(out, "\n");
        } else if (author && key_is(raw, at, e, "author")) {
            buf_str(out, "author ");
            buf_str(out, author);
            buf_str(out, "\n");
        } else if (committer && key_is(raw, at, e, "committer")) {
            buf_str(out, "committer ");
            buf_str(out, committer);
            buf_str(out, "\n");
        } else {
            ge_buf_add(out, raw + at, e - at);
        }
    }
    if (parents && !parents_done) add_parents(out, parents, np);
    buf_str(out, "\n");
    if (message) buf_str(out, message);
    else ge_buf_add(out, raw + h + 1, len - h - 1);
    return !out->failed;
}

bool ge_object_id(const char *raw, size_t len, char out[41]) {
    char head[40];
    int hn = snprintf(head, sizeof head, "commit %zu", len);
    PlatHash *h = plat_hash_new(PLAT_HASH_SHA1);
    if (!h) return false;
    uint8_t d[20];
    bool ok = plat_hash_add(h, head, (size_t)hn + 1) && plat_hash_add(h, raw, len) &&
              plat_hash_finish(h, d, (int)sizeof d) == 20;
    plat_hash_free(h);
    if (!ok) return false;
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 20; i++) {
        out[2 * i] = hex[d[i] >> 4];
        out[2 * i + 1] = hex[d[i] & 15];
    }
    out[40] = 0;
    return true;
}

bool ge_clean_message(const char *in, char *out, size_t cap) {
    if (cap < 2) return false;
    size_t o = 0, line = 0;   /* line: where the current output line starts */
    bool any = false;
    for (const char *s = in;; s++) {
        char c = *s;
        if (c == '\r') {
            if (s[1] == '\n') continue;
            c = '\n';
        }
        if (c == '\n' || c == 0) {
            while (o > line && (out[o - 1] == ' ' || out[o - 1] == '\t')) o--;   /* the space at the end of the line */
            if (o > line) any = true;
            else if (!any) { if (!c) break; continue; }                     /* the empty lines at the start */
            if (!c) break;
            if (o + 1 >= cap) return false;
            out[o++] = '\n';
            line = o;
            continue;
        }
        if (o + 1 >= cap) return false;
        out[o++] = c;
    }
    while (o && out[o - 1] == '\n') o--;
    if (!o) { out[0] = 0; return false; }
    if (o + 2 > cap) return false;
    out[o++] = '\n';
    out[o] = 0;
    return true;
}

bool ge_header_record(const char *rec, size_t n, char oid[41], GeBuf *raw) {
    while (n && (*rec == '\n' || *rec == '\r')) rec++, n--;
    if (n < 41 || rec[40] != '\n') return false;
    memcpy(oid, rec, 40);
    oid[40] = 0;
    rec += 41;
    n -= 41;
    size_t h = head_end(rec, n);
    if (h >= n) return false;
    ge_buf_add(raw, rec, h + 1);   /* the headers and the empty line */
    const char *s = rec + h + 1, *end = rec + n;
    size_t start = raw->len;
    while (s < end) {
        const char *nl = memchr(s, '\n', (size_t)(end - s));
        const char *le = nl ? nl : end;
        if (le - s >= 4 && !memcmp(s, "    ", 4)) s += 4;
        ge_buf_add(raw, s, (size_t)(le - s));
        ge_buf_add(raw, "\n", 1);
        s = nl ? nl + 1 : end;
    }
    while (raw->len > start && raw->p[raw->len - 1] == '\n') raw->len--;
    if (raw->len > start) ge_buf_add(raw, "\n", 1);
    else if (raw->p) raw->p[raw->len] = 0;
    return !raw->failed;
}

/* ---- git -------------------------------------------------------------------------------------------------------- */

static bool git(const wchar_t *root, GitOutput *o, size_t max, int argc, const wchar_t *const *a) {
    return git_exec(root, a, argc, RUN_MS, max, NULL, o, NULL, 0);
}
#define GIT(o, ...) git(root, (o), BIG, countof(((const wchar_t *const[]){ __VA_ARGS__ })), \
                        (const wchar_t *const[]){ __VA_ARGS__ })

static void trim(GitOutput *o) {
    while (o->len && (o->data[o->len - 1] == '\n' || o->data[o->len - 1] == '\r')) o->data[--o->len] = 0;
}

static bool is_oid(const char *s) {
    for (int i = 0; i < 40; i++)
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return false;
    return s[40] == 0;
}

/* One line of output, trimmed, into out. False when git failed or the code is not 0. */
static bool git_line(const wchar_t *root, char *out, size_t cap, int argc, const wchar_t *const *a) {
    GitOutput o;
    out[0] = 0;
    if (!git(root, &o, 1 << 20, argc, a)) return false;
    bool ok = o.code == 0;
    trim(&o);
    if (o.len >= cap) ok = false;
    if (ok) snprintf(out, cap, "%s", o.data ? o.data : "");
    git_output_free(&o);
    return ok;
}
#define GIT_LINE(out, ...) git_line(root, (out), sizeof(out), countof(((const wchar_t *const[]){ __VA_ARGS__ })), \
                                    (const wchar_t *const[]){ __VA_ARGS__ })

/* The exit code of a run, or -1 when git did not run. */
static int git_code(const wchar_t *root, int argc, const wchar_t *const *a) {
    GitOutput o;
    if (!git(root, &o, 1 << 20, argc, a)) return -1;
    int c = (int)o.code;
    git_output_free(&o);
    return c;
}
#define GIT_CODE(...) git_code(root, countof(((const wchar_t *const[]){ __VA_ARGS__ })), \
                               (const wchar_t *const[]){ __VA_ARGS__ })

/* GIT_CODE for a command that can take long. *stopped tells why it ended early. */
static int long_code(const wchar_t *root, const volatile long *cancel, int *stopped, int argc, const wchar_t *const *a) {
    GitOutput o;
    char err[160] = "";
    if (git_exec(root, a, argc, RUN_LONG_MS, 1 << 20, cancel, &o, err, (int)sizeof err)) {
        int c = (int)o.code;
        git_output_free(&o);
        return c;
    }
    if (cancel && *cancel) *stopped = 2;
    else if (!strncmp(err, "git took", 8)) *stopped = 1;
    return -1;
}
#define LONG_CODE(cancel, ...) long_code(root, (cancel), &p->stopped, countof(((const wchar_t *const[]){ __VA_ARGS__ })), \
                                         (const wchar_t *const[]){ __VA_ARGS__ })

static void wide(wchar_t *w, int cap, const char *s) { w_from_u8(w, cap, s, -1); }

/* A raw commit, exactly: git cat-file commit <oid>. The caller frees it. */
static bool read_commit(const wchar_t *root, const char *oid, GitOutput *o) {
    wchar_t w[48];
    wide(w, 48, oid);
    if (!GIT(o, L"cat-file", L"commit", w)) return false;
    char id[41];
    if (o->code != 0 || !ge_object_id(o->data, o->len, id) || strcmp(id, oid)) {
        git_output_free(o);
        return false;
    }
    return true;
}

typedef struct Obj { char oid[41]; char *raw; size_t len; } Obj;
typedef struct Objs { Obj *v; int n, cap; } Objs;

static void objs_free(Objs *s) {
    for (int i = 0; i < s->n; i++) free(s->v[i].raw);
    free(s->v);
    memset(s, 0, sizeof *s);
}

static bool objs_add(Objs *s, const char *oid, const char *raw, size_t len) {
    if (s->n == s->cap) {
        int c = s->cap ? s->cap * 2 : 64;
        Obj *v = realloc(s->v, sizeof *v * (size_t)c);
        if (!v) return false;
        s->v = v;
        s->cap = c;
    }
    char *p = malloc(len + 1);
    if (!p) return false;
    memcpy(p, raw, len);
    p[len] = 0;
    Obj *o = &s->v[s->n++];
    memcpy(o->oid, oid, 41);
    o->raw = p;
    o->len = len;
    return true;
}

/* The commits after `from` to `tip`, on the ancestry path, oldest first, each one exact. */
static bool load_range(const wchar_t *root, const char *from, const char *tip, Objs *out) {
    wchar_t range[100];
    char r8[100];
    snprintf(r8, sizeof r8, "%s..%s", from, tip);
    wide(range, 100, r8);
    GitOutput o;
    if (!GIT(&o, L"rev-list", L"--header", L"--topo-order", L"--reverse", L"--ancestry-path", range)) return false;
    bool ok = o.code == 0;
    const char *s = o.data, *end = o.data + o.len;
    while (ok && s < end) {
        const char *z = memchr(s, 0, (size_t)(end - s));
        const char *re = z ? z : end;
        GeBuf raw = { 0 };
        char oid[41], id[41];
        bool blank = true;
        for (const char *c = s; c < re && blank; c++) blank = *c == '\n' || *c == '\r';
        if (!blank) {
            ok = ge_header_record(s, (size_t)(re - s), oid, &raw) && is_oid(oid);
            if (ok && ge_object_id(raw.p, raw.len, id) && !strcmp(id, oid)) {
                ok = objs_add(out, oid, raw.p, raw.len);
            } else if (ok) {   /* not exact: read it alone */
                GitOutput one;
                ok = read_commit(root, oid, &one);
                if (ok) ok = objs_add(out, oid, one.data, one.len);
                if (ok) git_output_free(&one);
            }
        }
        ge_buf_free(&raw);
        s = re + 1;
    }
    git_output_free(&o);
    return ok;
}

/* ---- a map of old to new hashes ---------------------------------------------------------------------------------- */

typedef struct Map { char (*key)[41], (*val)[41]; int cap, n; } Map;

static unsigned map_slot(const char *oid, int cap) {
    unsigned h = 0;
    for (int i = 0; i < 8; i++) h = h * 16 + (unsigned)(oid[i] <= '9' ? oid[i] - '0' : oid[i] - 'a' + 10);
    return h & (unsigned)(cap - 1);
}

static bool map_init(Map *m, int n) {
    int cap = 64;
    while (cap < n * 2 + 2) cap *= 2;
    m->key = calloc((size_t)cap, 41);
    m->val = calloc((size_t)cap, 41);
    m->cap = cap;
    m->n = 0;
    return m->key && m->val;
}

static void map_put(Map *m, const char *k, const char *v) {
    unsigned i = map_slot(k, m->cap);
    while (m->key[i][0] && strcmp(m->key[i], k)) i = (i + 1) & (unsigned)(m->cap - 1);
    memcpy(m->key[i], k, 41);
    memcpy(m->val[i], v, 41);
}

static const char *map_get(const Map *m, const char *k) {
    unsigned i = map_slot(k, m->cap);
    while (m->key[i][0]) {
        if (!strcmp(m->key[i], k)) return m->val[i];
        i = (i + 1) & (unsigned)(m->cap - 1);
    }
    return NULL;
}

static void map_free(Map *m) {
    free(m->key);
    free(m->val);
    memset(m, 0, sizeof *m);
}

/* ---- the check ----------------------------------------------------------------------------------------------- */

static bool refuse(GeCheck *c, bool ran, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(c->reason, sizeof c->reason, fmt, ap);
    va_end(ap);
    c->refused = true;
    return ran;
}

static const char *short_ref(const char *ref) {
    if (!strncmp(ref, "refs/heads/", 11)) return ref + 11;
    if (!strncmp(ref, "refs/tags/", 10)) return ref + 10;
    return ref;
}

/* "a", "a and b", "a, b and c", "a, b, c and 2 more" (n names known, total in all) */
static void join_names(char *out, size_t cap, const char *const *names, int n, int total) {
    out[0] = 0;
    int show = total > 4 ? 3 : n;
    size_t o = 0;
    for (int i = 0; i < show && o < cap; i++) {
        const char *sep = i == 0 ? "" : (i == show - 1 && show == n) ? " and " : ", ";
        o += (size_t)snprintf(out + o, cap - o, "%s%s", sep, names[i]);
    }
    if (show < total && o < cap) snprintf(out + o, cap - o, " and %d more", total - show);
}

static bool same_ci(const char *a, size_t n, const char *b) {
    if (strlen(b) != n) return false;
    for (size_t i = 0; i < n; i++) {
        char c = a[i] >= 'A' && a[i] <= 'Z' ? (char)(a[i] + 32) : a[i];
        if (c != b[i]) return false;
    }
    return true;
}

static bool utf8_name(const char *v, size_t n) { return same_ci(v, n, "utf-8") || same_ci(v, n, "utf8"); }

/* The author line of a raw commit has bytes that are not ASCII. */
static bool author_not_ascii(const char *raw, size_t len) {
    const char *v;
    size_t n;
    if (!ge_header(raw, len, "author", &v, &n)) return false;
    for (size_t i = 0; i < n; i++) if ((unsigned char)v[i] >= 0x80) return true;
    return false;
}

static bool bad_ident(const char *s) {
    return !s[0] || strpbrk(s, "<>\n\r") != NULL;
}

/* The state of the repository that an edit needs: no operation in progress, HEAD on a branch, SHA-1 hashes.
 * One run of git. False when git did not run; *why gets a refusal (empty when there is none). */
static bool repo_state(const wchar_t *root, char *branch, size_t bcap, char *why, size_t wcap) {
    why[0] = 0;
    GitOutput o;
    if (!GIT(&o, L"rev-parse", L"--absolute-git-dir", L"--show-object-format", L"--symbolic-full-name", L"HEAD")) {
        snprintf(why, wcap, "Git couldn't read the repository.");
        return false;
    }
    char *line[3] = { 0 };
    int n = 0;
    for (char *s = o.data, *nl; o.code == 0 && s && *s && n < 3; s = nl ? nl + 1 : NULL) {
        nl = strchr(s, '\n');
        if (nl) *nl = 0;
        if (nl && nl > s && nl[-1] == '\r') nl[-1] = 0;
        line[n++] = s;
    }
    bool ok = n == 3;
    if (!ok) snprintf(why, wcap, "Git couldn't read the repository.");
    static const struct { const char *file, *what; } busy[] = {
        { "rebase-merge", "A rebase" }, { "rebase-apply", "A rebase" }, { "MERGE_HEAD", "A merge" },
        { "CHERRY_PICK_HEAD", "A cherry-pick" }, { "REVERT_HEAD", "A revert" }, { "BISECT_LOG", "A bisect" } };
    for (int i = 0; ok && !why[0] && i < countof(busy); i++) {
        char p8[2200];
        wchar_t p[2200];
        snprintf(p8, sizeof p8, "%s/%s", line[0], busy[i].file);
        wide(p, 2200, p8);
        for (wchar_t *c = p; *c; c++) if (*c == L'/') *c = PLAT_SEP;
        if (plat_attrs(p) != PLAT_ATTR_INVALID) snprintf(why, wcap, "%s is in progress. Finish it or stop it first.", busy[i].what);
    }
    if (ok && !why[0] && !strncmp(line[1], "sha256", 6))
        snprintf(why, wcap, "Conqueror can change commits only in a SHA-1 repository.");
    if (ok && !why[0] && strncmp(line[2], "refs/heads/", 11))
        snprintf(why, wcap, "HEAD is detached. Conqueror changes commits only on a branch.");
    if (ok && !why[0] && strlen(line[2]) >= bcap)
        snprintf(why, wcap, "The branch name is too long for this edit.");
    if (ok && !why[0]) snprintf(branch, bcap, "%s", line[2]);
    git_output_free(&o);
    return ok;
}

/* A date entered in UTC has no daylight saving ambiguity. */
static bool author_stamp(const char *s, long long *stamp) {
    static const int month_days[] = { 31,28,31,30,31,30,31,31,30,31,30,31 };
    if (strlen(s) != 19) return false;
    for (int i = 0; i < 19; i++) {
        char sep = i == 4 || i == 7 ? '-' : i == 10 ? ' ' : i == 13 || i == 16 ? ':' : 0;
        if (sep ? s[i] != sep : s[i] < '0' || s[i] > '9') return false;
    }
    int y, m, d, h, min, sec;
    if (sscanf(s, "%4d-%2d-%2d %2d:%2d:%2d", &y, &m, &d, &h, &min, &sec) != 6 ||
        y < 1970 || y > 3000 || m < 1 || m > 12 || h > 23 || min > 59 || sec > 59) return false;
    int days = 0;
    for (int year = 1970; year <= y; year++) {
        int leap = !(year % 4) && (year % 100 || !(year % 400));
        if (year < y) days += 365 + leap;
        else {
            if (d < 1 || d > month_days[m - 1] + (m == 2 && leap)) return false;
            for (int j = 1; j < m; j++) days += month_days[j - 1] + (j == 2 && leap);
        }
    }
    *stamp = (days + d - 1) * 86400LL + h * 3600 + min * 60 + sec;
    return true;
}

static bool rewrite(const wchar_t *root, const GeRequest *rq, const GeCheck *chk, GeResult *r, bool preview);

bool ge_check(const wchar_t *root, const GeRequest *rq, GeCheck *out) {
    memset(out, 0, sizeof *out);
    if (rq->kind != GE_AUTHOR && rq->kind != GE_MESSAGE && rq->kind != GE_SQUASH)
        return refuse(out, true, "Select a history edit.");
    char why[320];
    bool ran = repo_state(root, out->branch, sizeof out->branch, why, sizeof why);
    if (why[0]) return refuse(out, ran, "%s", why);
    if (!GIT_LINE(out->tip, L"rev-parse", L"--verify", L"-q", L"HEAD^{commit}") || !is_oid(out->tip))
        return refuse(out, true, "The branch has no commits.");
    if (!is_oid(rq->oid)) return refuse(out, true, "Git couldn't read this commit.");
    wchar_t oid[48];
    wide(oid, 48, rq->oid);
    int anc = GIT_CODE(L"merge-base", L"--is-ancestor", oid, L"HEAD");
    if (anc < 0) return refuse(out, false, "Git couldn't read the repository.");
    if (anc == 1) return refuse(out, true, "This commit isn't in the history of %s.", short_ref(out->branch));
    if (anc != 0) return refuse(out, true, "Git couldn't read this commit.");

    GitOutput t;
    if (!read_commit(root, rq->oid, &t)) return refuse(out, true, "Git couldn't read this commit.");
    char parents[2][41];
    int np = ge_parents(t.data, t.len, parents, 2);
    bool sig = ge_signed(t.data, t.len);
    const char *ev;
    size_t en;
    bool foreign = ge_header(t.data, t.len, "encoding", &ev, &en) && !utf8_name(ev, en);
    char encname[64];
    snprintf(encname, sizeof encname, "%.*s", foreign ? (int)(en < 60 ? en : 60) : 0, foreign ? ev : "");
    bool foreign_author = foreign && author_not_ascii(t.data, t.len);
    git_output_free(&t);
    char clean[GE_MSG_MAX];
    snprintf(out->base, sizeof out->base, "%s", rq->oid);
    if (rq->kind == GE_MESSAGE || rq->kind == GE_SQUASH) {
        if (!ge_clean_message(rq->message, clean, sizeof clean)) return refuse(out, true, "The message is empty.");
    }
    if (rq->kind == GE_AUTHOR) {
        long long stamp;
        if (rq->date[0] && !author_stamp(rq->date, &stamp))
            return refuse(out, true, "Use a UTC date from 1970 to 3000 in YYYY-MM-DD HH:MM:SS format.");
        if (bad_ident(rq->name) || bad_ident(rq->email))
            return refuse(out, true, "Enter a name and an email. They can't have <, > or a line break.");
        if (foreign)
            return refuse(out, true, "This commit has the text encoding %s, so its author can't be changed.", encname);
    }
    /* The new message is UTF-8, so the encoding header goes. The author line of the old encoding would then be wrong. */
    if (rq->kind == GE_MESSAGE && foreign_author)
        return refuse(out, true, "This commit has the text encoding %s, so its message can't be changed.", encname);
    if (rq->kind == GE_SQUASH) {
        if (np == 0) return refuse(out, true, "This commit has no parent commit. There is nothing to squash it into.");
        if (np > 1) return refuse(out, true, "A merge commit can't be squashed.");
        GitOutput p;
        if (!read_commit(root, parents[0], &p)) return refuse(out, true, "Git couldn't read the parent commit.");
        char pp[2][41];
        int pn = ge_parents(p.data, p.len, pp, 2);
        if (ge_signed(p.data, p.len)) out->signed_n++;
        foreign_author = ge_header(p.data, p.len, "encoding", &ev, &en) && !utf8_name(ev, en) &&
                         author_not_ascii(p.data, p.len);
        if (foreign_author) snprintf(encname, sizeof encname, "%.*s", (int)(en < 60 ? en : 60), ev);
        git_output_free(&p);
        if (pn > 1) return refuse(out, true, "A merge commit can't be squashed.");
        if (foreign_author)
            return refuse(out, true, "The commit before this one has the text encoding %s, so it can't be squashed.", encname);
        np = pn;
        snprintf(out->base, sizeof out->base, "%s", parents[0]);
    }
    /* The oldest commit of a shallow clone names parents that are not in the repository. .git/shallow hides this only for
     * the old hash: with a new one, git can't read the history. */
    if (np) {
        wchar_t first[48];
        char shown[41 * 64];
        wide(first, 48, out->base);
        if (!GIT_LINE(shown, L"show", L"-s", L"--no-show-signature", L"--format=%P", first, L"--"))
            return refuse(out, true, "Git couldn't read this commit.");
        if (!shown[0])
            return refuse(out, true, "This is the oldest commit of a shallow clone. Get the full history first (git fetch --unshallow).");
    }
    if (!GIT_LINE(out->committer, L"var", L"GIT_COMMITTER_IDENT") || !out->committer[0])
        return refuse(out, true, "Git has no name and email for you. Set user.name and user.email in Git.");

    Objs range = { 0 };
    if (!load_range(root, rq->oid, out->tip, &range)) {
        objs_free(&range);
        return refuse(out, true, "Git couldn't read the commits after this commit.");
    }
    out->count = range.n + 1;
    out->signed_n += sig;
    for (int i = 0; i < range.n; i++) out->signed_n += ge_signed(range.v[i].raw, range.v[i].len);
    objs_free(&range);

    wchar_t base[48];
    wide(base, 48, out->base);
    GitOutput refs;
    if (GIT(&refs, L"for-each-ref", L"--contains", base, L"--format=%(refname)", L"refs/heads", L"refs/tags", L"refs/remotes")) {
        if (refs.code == 0) {
            const char *names[64];
            int n = 0, total = 0;
            for (char *s = refs.data, *nl; s && *s; s = nl ? nl + 1 : NULL) {
                nl = strchr(s, '\n');
                if (nl) *nl = 0;
                if (!strncmp(s, "refs/remotes/", 13)) {
                    if (!out->upstream[0]) snprintf(out->upstream, sizeof out->upstream, "%s", s + 13);
                    continue;
                }
                if (s[0] && strcmp(s, out->branch)) {
                    if (n < countof(names)) names[n++] = short_ref(s);
                    total++;
                }
            }
            if (total) {
                char joined[512];
                join_names(joined, sizeof joined, names, n, total);
                snprintf(out->keep, sizeof out->keep, "%s", joined);
            }
        }
        bool listed = refs.code == 0;
        git_output_free(&refs);
        if (listed) {
            GeResult plan;
            if (!rewrite(root, rq, out, &plan, true)) return refuse(out, true, "%s", plan.err);
            memcpy(out->preview_oid, plan.new_oid, 41);
            memcpy(out->preview_tip, plan.new_tip, 41);
            return true;
        }
    }
    return refuse(out, false, "Git couldn't check which branches contain this commit. Check the repository.");
}

/* ---- the edit -------------------------------------------------------------------------------------------------- */

static bool fail(GeResult *r, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(r->err, sizeof r->err, fmt, ap);
    va_end(ap);
    r->ok = false;
    return false;
}

/* Writes the new objects with git hash-object and checks each hash. */
static bool write_objects(const wchar_t *root, const Objs *objs) {
    wchar_t tmp[1024];
    int tn = plat_temp_dir(tmp, 1024);
    if (tn <= 0 || tn > 900) return false;
    unsigned long long stamp = (unsigned long long)plat_ticks_ms();
    enum { BATCH = 120 };
    wchar_t (*paths)[1100] = malloc(sizeof *paths * BATCH);
    const wchar_t **args = malloc(sizeof *args * (BATCH + 8));
    bool ok = paths && args;
    for (int at = 0; ok && at < objs->n; at += BATCH) {
        int n = objs->n - at < BATCH ? objs->n - at : BATCH, made = 0;
        int a = 0;
        args[a++] = L"hash-object";
        args[a++] = L"-t";
        args[a++] = L"commit";
        args[a++] = L"-w";
        args[a++] = L"--no-filters";
        args[a++] = L"--";
        for (int k = 0; ok && k < n; k++) {
            swprintf(paths[k], 1100, L"%lsconq-gitedit-%llu-%d.obj", tmp, stamp, at + k);
            PlatFile *f = plat_file_open(paths[k], PLAT_OPEN_WRITE | PLAT_CREATE_NEW);
            if (!f) { ok = false; break; }
            made++;
            const Obj *o = &objs->v[at + k];
            size_t done = 0;
            while (ok && done < o->len) {
                uint32_t put = 0, want = (uint32_t)(o->len - done > (1u << 30) ? 1u << 30 : o->len - done);
                ok = plat_file_write(f, o->raw + done, want, &put) && put > 0;
                done += put;
            }
            plat_file_close(f);
            args[a++] = paths[k];
        }
        if (ok) {
            GitOutput out;
            ok = git(root, &out, 1 << 20, a, args) && out.code == 0;
            if (ok) {
                const char *s = out.data;
                for (int k = 0; ok && k < n; k++) {
                    ok = s && strlen(s) >= 40 && !strncmp(s, objs->v[at + k].oid, 40);
                    s = ok ? strchr(s, '\n') : NULL;
                    if (s) s++;
                }
                git_output_free(&out);
            }
        }
        for (int k = 0; k < made; k++) plat_delete_file(paths[k]);
    }
    free(paths);
    free(args);
    return ok;
}

/* Use only the numbered recovery refs that Conqueror owns. Keep the oldest
 * object ID so a concurrent change to that ref cancels the whole transaction. */
static bool recovery_plan(const wchar_t *root, char next[64], char prune[128]) {
    GitOutput o;
    if (!GIT(&o, L"for-each-ref", L"--format=%(objectname) %(refname) %(symref)", L"refs/conqueror/undo/")) return false;
    unsigned long first = 0, last = 0;
    int count = 0;
    char oldest[41];
    for (char *s = o.data, *nl; s && *s; s = nl ? nl + 1 : NULL) {
        nl = strchr(s, '\n');
        if (nl) *nl = 0;
        if (strlen(s) < 63 || strncmp(s + 40, " refs/conqueror/undo/", 21)) continue;
        s[40] = 0;
        char *num = s + 61, *end;
        if (!is_oid(s) || *num < '1' || *num > '9') continue;
        unsigned long id = strtoul(num, &end, 10);
        if (strcmp(end, " ")) continue;
        if (!count || id < first) { first = id; memcpy(oldest, s, 41); }
        if (id > last) last = id;
        count++;
    }
    bool ok = !o.code && last < 2147483647UL;
    git_output_free(&o);
    if (!ok) return false;
    snprintf(next, 64, "refs/conqueror/undo/%lu", last + 1);
    prune[0] = 0;
    if (count >= GE_UNDO_KEEP) snprintf(prune, 128, "delete refs/conqueror/undo/%lu %s\n", first, oldest);
    return true;
}

static bool update_refs(const wchar_t *root, const wchar_t *reason, const char *commands) {
    const wchar_t *args[] = { L"update-ref", L"--no-deref", L"-m", reason, L"--stdin" };
    GitOutput o;
    bool ok = git_exec_input(commands, root, args, countof(args), RUN_MS, 4096, NULL, &o, NULL, 0) && !o.code;
    git_output_free(&o);
    return ok;
}

bool ge_run(const wchar_t *root, const GeRequest *rq, const GeCheck *chk, GeResult *r) {
    return rewrite(root, rq, chk, r, false);
}

static bool rewrite(const wchar_t *root, const GeRequest *rq, const GeCheck *chk, GeResult *r, bool preview) {
    memset(r, 0, sizeof *r);
    /* ge_check ran before. Here only the state that can change in a moment: an operation that started, another
     * branch. The tip itself is checked by update-ref (the old value). */
    char why[320], branch[256];
    repo_state(root, branch, sizeof branch, why, sizeof why);
    if (why[0]) return fail(r, "%s", why);
    if (chk->refused || strcmp(branch, chk->branch) || !is_oid(chk->tip) || !is_oid(chk->base))
        return fail(r, "The branch changed after the check. Nothing changed.");
    const GeCheck c = *chk;
    const char *ident = c.committer;
    if (!is_oid(rq->oid) || !ident[0] || (rq->kind != GE_MESSAGE && rq->kind != GE_AUTHOR && rq->kind != GE_SQUASH))
        return fail(r, "Review the edit again.");
    char clean[GE_MSG_MAX];
    if (rq->kind != GE_AUTHOR && !ge_clean_message(rq->message, clean, sizeof clean)) return fail(r, "The message is empty.");
    if (rq->kind == GE_AUTHOR && (bad_ident(rq->name) || bad_ident(rq->email)))
        return fail(r, "Enter a name and an email. They can't have <, > or a line break.");

    GitOutput t = { 0 }, p = { 0 };
    Objs range = { 0 }, made = { 0 };
    Map map = { 0 };
    GeBuf b = { 0 };
    bool ok = read_commit(root, rq->oid, &t);
    if (!ok) { fail(r, "Git couldn't read this commit."); goto done; }
    if (rq->kind == GE_SQUASH && !(ok = read_commit(root, c.base, &p))) { fail(r, "Git couldn't read the parent commit."); goto done; }
    if (!(ok = load_range(root, rq->oid, c.tip, &range))) { fail(r, "Git couldn't read the commits after this commit."); goto done; }
    if (!(ok = map_init(&map, range.n + 2))) { fail(r, "There isn't enough memory."); goto done; }

    /* the edited commit */
    if (rq->kind == GE_MESSAGE) {
        ok = ge_rebuild(t.data, t.len, NULL, NULL, 0, NULL, ident, clean, true, &b);
    } else if (rq->kind == GE_AUTHOR) {
        const char *av;
        size_t an;
        ok = ge_header(t.data, t.len, "author", &av, &an);
        const char *gt = ok ? av + an : NULL;
        while (gt && gt > av && gt[-1] != '>') gt--;
        ok = ok && gt > av;
        if (ok) {
            char author[800];
            if (rq->date[0]) {
                long long stamp;
                if (!author_stamp(rq->date, &stamp)) { ok = fail(r, "Check the UTC date."); goto done; }
                snprintf(author, sizeof author, "%s <%s> %lld +0000", rq->name, rq->email, stamp);
            } else snprintf(author, sizeof author, "%s <%s>%.*s", rq->name, rq->email, (int)(av + an - gt), gt);
            ok = ge_rebuild(t.data, t.len, NULL, NULL, 0, author, ident, NULL, false, &b);
        }
    } else {
        const char *tv;
        size_t tn;
        char tree[41];
        ok = ge_header(t.data, t.len, "tree", &tv, &tn) && tn == 40;
        if (ok) {
            memcpy(tree, tv, 40);
            tree[40] = 0;
            ok = ge_rebuild(p.data, p.len, tree, NULL, 0, NULL, ident, clean, true, &b);
        }
    }
    char id[41];
    if (!ok || !ge_object_id(b.p, b.len, id) || !objs_add(&made, id, b.p, b.len)) {
        ok = false;
        fail(r, "Couldn't create the new commit.");
        goto done;
    }
    map_put(&map, rq->oid, id);
    snprintf(r->new_oid, sizeof r->new_oid, "%s", id);

    /* the later commits: new parents, all other bytes stay */
    for (int i = 0; ok && i < range.n; i++) {
        const Obj *o = &range.v[i];
        char par[64][41];
        int np = ge_parents(o->raw, o->len, par, 64);
        if (np > 64) { ok = false; break; }
        for (int k = 0; k < np; k++) {
            const char *m = map_get(&map, par[k]);
            if (m) memcpy(par[k], m, 41);
        }
        b.len = 0;
        ok = ge_rebuild(o->raw, o->len, NULL, (const char (*)[41])par, np, NULL, NULL, NULL, false, &b) &&
             ge_object_id(b.p, b.len, id) && objs_add(&made, id, b.p, b.len);
        if (ok) map_put(&map, o->oid, id);
    }
    if (!ok) { fail(r, "Couldn't create the new commits."); goto done; }

    /* the tree of the tip must not change */
    const Obj *old_tip = range.n ? &range.v[range.n - 1] : NULL;
    const char *ov, *nv;
    size_t on, nn;
    const Obj *new_tip = &made.v[made.n - 1];
    ok = (old_tip ? ge_header(old_tip->raw, old_tip->len, "tree", &ov, &on) : ge_header(t.data, t.len, "tree", &ov, &on)) &&
         ge_header(new_tip->raw, new_tip->len, "tree", &nv, &nn) && on == nn && !memcmp(ov, nv, on);
    if (!ok) { fail(r, "The files of the new tip aren't the same. Nothing changed."); goto done; }

    if (preview) {
        memcpy(r->new_tip, new_tip->oid, 41);
        goto done;
    }
    if (strcmp(c.preview_tip, new_tip->oid) || strcmp(c.preview_oid, r->new_oid)) {
        ok = fail(r, "The result differs from the preview. Review the edit again.");
        goto done;
    }
    if (!(ok = write_objects(root, &made))) { fail(r, "Git didn't accept the new commits. Nothing changed."); goto done; }

    wchar_t base_oid[48];
    wide(base_oid, 48, c.base);
    char remote[256];
    if (!GIT_LINE(remote, L"for-each-ref", L"--contains", base_oid, L"--count=1",
                  L"--format=%(refname:strip=2)", L"refs/remotes") || strcmp(remote, c.upstream)) {
        ok = false;
        fail(r, "Git couldn't confirm the same remote branches. Review the commit again.");
        goto done;
    }
    char prune[128], commands[1024];
    if (!(ok = recovery_plan(root, r->undo_ref, prune))) {
        fail(r, "Git couldn't read the Undo references. Check the repository.");
        goto done;
    }
    snprintf(commands, sizeof commands, "create %s %s\nupdate %s %s %s\n%s",
             r->undo_ref, c.tip, c.branch, new_tip->oid, c.tip, prune);
    const wchar_t *reason = rq->kind == GE_MESSAGE ? L"conqueror: edit message" : rq->kind == GE_AUTHOR ? L"conqueror: edit author"
                                                                                                    : L"conqueror: squash";
    if (!update_refs(root, reason, commands)) {
        r->undo_ref[0] = 0;
        ok = false;
        fail(r, "The branch moved after the check or Git couldn't save the edit and Undo together. Check the branch and repository locks.");
        goto done;
    }
    r->ok = true;
    snprintf(r->branch, sizeof r->branch, "%s", c.branch);
    snprintf(r->old_tip, sizeof r->old_tip, "%s", c.tip);
    snprintf(r->new_tip, sizeof r->new_tip, "%s", new_tip->oid);
    r->count = made.n;
done:
    git_output_free(&t);
    git_output_free(&p);
    objs_free(&range);
    objs_free(&made);
    map_free(&map);
    ge_buf_free(&b);
    return ok;
}

static bool move_edit(const wchar_t *root, const GeResult *edit, char *err, int cap, bool redo) {
    if (err && cap) err[0] = 0;
    char branch[256], why[320], commands[512];
    repo_state(root, branch, sizeof branch, why, sizeof why);
    if (why[0] || strcmp(branch, edit->branch) || !is_oid(edit->old_tip) || !is_oid(edit->new_tip)) {
        if (err && cap) snprintf(err, (size_t)cap, "%s", why[0] ? why : "Return to the edited branch before Undo.");
        return false;
    }
    const char *from = redo ? edit->old_tip : edit->new_tip;
    const char *to = redo ? edit->new_tip : edit->old_tip;
    wchar_t source[41], target[41];
    wide(source, 41, from);
    wide(target, 41, to);
    char remote[512], type[32];
    if (!GIT_LINE(remote, L"for-each-ref", L"--contains", source, L"--count=1",
                  L"--format=%(refname)", L"refs/remotes") || remote[0]) {
        if (err && cap) snprintf(err, (size_t)cap, "Git can't confirm that this tip is local. Check the remote branches.");
        return false;
    }
    if (!GIT_LINE(type, L"--no-lazy-fetch", L"cat-file", L"-t", target) || strcmp(type, "commit")) {
        if (err && cap) snprintf(err, (size_t)cap, "Git can't find the saved commit. Check the repository.");
        return false;
    }
    snprintf(commands, sizeof commands, "update %s %s %s\n", branch, to, from);
    if (update_refs(root, redo ? L"conqueror: redo" : L"conqueror: undo", commands)) return true;
    if (err && cap) snprintf(err, (size_t)cap, "Couldn't %s this edit. Check the branch tip and repository locks.",
                             redo ? "redo" : "undo");
    return false;
}

bool ge_undo(const wchar_t *root, const GeResult *edit, char *err, int cap) {
    return move_edit(root, edit, err, cap, false);
}

bool ge_redo(const wchar_t *root, const GeResult *edit, char *err, int cap) {
    return move_edit(root, edit, err, cap, true);
}

bool ge_save_blob(const wchar_t *root, const GeRequest *rq, GeResult *out) {
    memset(out, 0, sizeof *out);
    wchar_t name[256], oid[41];
    if (!rq->folder[0] || !is_oid(rq->oid) || !w_from_u8(name, countof(name), rq->name, -1) ||
        ops_check_name(name) != OPS_NAME_OK)
        return fail(out, "Choose a file name without a path or reserved characters.");
    wide(oid, 41, rq->oid);
    const wchar_t *args[] = { L"--no-lazy-fetch", L"cat-file", L"blob", oid };
    GitOutput data;
    if (!git(root, &data, (size_t)64 << 20, countof(args), args))
        return fail(out, "Git couldn't read the file. Save a local file of 64 MiB or less.");
    if (data.code) {
        git_output_free(&data);
        return fail(out, "Git couldn't find the file in the local repository.");
    }
    uint32_t error = ops_new_data(rq->folder, name, data.data, (uint32_t)data.len);
    git_output_free(&data);
    if (error) return fail(out, "Couldn't save a new file. Check folder access or choose an unused name.");
    out->ok = true;
    return true;
}

bool ge_create_ref(const wchar_t *root, const GeRequest *rq, GeResult *out) {
    memset(out, 0, sizeof *out);
    if ((rq->kind != GE_BRANCH && rq->kind != GE_TAG) || !is_oid(rq->oid))
        return fail(out, "Select a commit first.");
    if (!rq->name[0] || rq->name[0] == '-' || !strcmp(rq->name, "HEAD") || !strcmp(rq->name, "@"))
        return fail(out, "Choose a different name.");
    char ref[300];
    snprintf(ref, sizeof ref, "refs/%s/%s", rq->kind == GE_BRANCH ? "heads" : "tags", rq->name);
    wchar_t name[300], oid[41];
    if (!w_from_u8(name, countof(name), ref, -1) || GIT_CODE(L"check-ref-format", name) != 0)
        return fail(out, "Git can't use this name. Check the punctuation and remove any spaces.");
    wide(oid, 41, rq->oid);
    char type[32];
    if (!GIT_LINE(type, L"--no-lazy-fetch", L"cat-file", L"-t", oid) || strcmp(type, "commit"))
        return fail(out, "Git can't find this commit locally. Refresh the timeline.");
    /* Pass the name as a separate argument. The zero old ID requires a new ref. */
    if (GIT_CODE(L"update-ref", L"--no-deref", L"-m", L"conqueror: create reference",
                 name, oid, L"0000000000000000000000000000000000000000") != 0)
        return fail(out, "Git couldn't create this name. Check for an existing name or a repository lock.");
    out->ok = true;
    memcpy(out->new_oid, rq->oid, 41);
    return true;
}


/* The tools worker takes a snapshot of the form. Never interpret form text as a command. */
static bool tool_read(const wchar_t *root, const char *input, char *out, size_t cap,
                      int argc, const wchar_t *const *args) {
    GitOutput o;
    bool ok = git_exec_input(input, root, args, argc, 90000, cap, NULL, &o, NULL, 0) &&
              !o.code && o.len < cap && !memchr(o.data, 0, o.len);
    if (ok) memcpy(out, o.data, o.len + 1);
    git_output_free(&o);
    return ok;
}
#define READ_TOOL(in, dst, ...) tool_read(root, in, dst, sizeof(dst), countof(((const wchar_t *[]){__VA_ARGS__})), \
                                          (const wchar_t *[]){__VA_ARGS__})

static bool tool_object(const wchar_t *root, const char *input, char oid[41], int argc, const wchar_t *const *args) {
    char result[64];
    if (!tool_read(root, input, result, sizeof result, argc, args)) return false;
    result[strcspn(result, "\r\n")] = 0;
    if (!is_oid(result)) return false;
    memcpy(oid, result, 41);
    return true;
}
#define OBJECT(in, dst, ...) tool_object(root, in, dst, countof(((const wchar_t *[]){__VA_ARGS__})), \
                                         (const wchar_t *[]){__VA_ARGS__})

/* Rebuild only the trees along this path, retaining modes and untouched entries. */
static bool replace_entry(const wchar_t *root, const char *tree, const char *path, const char *blob,
                          char out[41], int depth) {
    if (depth > 48) return false;
    wchar_t id[64];
    wide(id, 64, tree);
    GitOutput o;
    if (!git(root, &o, 16u << 20, 2, (const wchar_t *[]){L"ls-tree", id})) return false;
    size_t n = strcspn(path, "/");
    bool ok = false;
    for (char *s = o.data; !o.code && s && *s;) {
        char *end = strchr(s, '\n'), *tab = strchr(s, '\t');
        if (!end || !tab || tab >= end || tab - s < 52) break;
        if ((size_t)(end - tab - 1) == n && !memcmp(tab + 1, path, n)) {
            char old[41], next[41];
            memcpy(old, tab - 40, 40);
            old[40] = 0;
            if (path[n]) {
                if (strncmp(s, "040000 tree ", 12) ||
                    !replace_entry(root, old, path + n + 1, blob, next, depth + 1)) break;
                blob = next;
            } else if (strncmp(s, "100644 blob ", 12) && strncmp(s, "100755 blob ", 12)) break;
            memcpy(tab - 40, blob, 40);
            ok = OBJECT(o.data, out, L"mktree", L"--missing");
            break;
        }
        s = end + 1;
    }
    git_output_free(&o);
    return ok;
}

static bool tool_commit(const wchar_t *root, const char *source, const char *tree, const char *parent,
                        const char *message, char tip[41]) {
    GitOutput raw;
    if (!read_commit(root, source, &raw)) return false;
    GeBuf b = {0};
    char parents[1][41], who[1024];
    if (parent) memcpy(parents[0], parent, 41);
    bool ok = GIT_LINE(who, L"var", L"GIT_COMMITTER_IDENT") &&
              ge_rebuild(raw.data, raw.len, tree, parents, parent ? 1 : 0, message ? who : NULL, who, message,
                         message != NULL, &b) && b.len == strlen(b.p) &&
              OBJECT(b.p, tip, L"hash-object", L"-w", L"-t", L"commit", L"--stdin");
    ge_buf_free(&b);
    git_output_free(&raw);
    return ok;
}

static bool replay_one(const wchar_t *root, const char *source, bool revert, char tip[41]) {
    wchar_t id[48], onto[48], base[80], side[48];
    char parent[41], tree[41], msg[100];
    wide(id, 48, source);
    wide(onto, 48, tip);
    if (!GIT_LINE(parent, L"show", L"-s", L"--format=%P", id, L"--") || !is_oid(parent)) return false;
    swprintf(base, 80, L"--merge-base=%hs", revert ? source : parent);
    wide(side, 48, revert ? parent : source);
    snprintf(msg, sizeof msg, "Revert %s\n", source);
    return OBJECT(NULL, tree, L"merge-tree", L"--write-tree", base, onto, side) &&
           tool_commit(root, source, tree, tip, revert ? msg : NULL, tip);
}

static bool publish_tool(const wchar_t *root, const char *name, const char *tip) {
    wchar_t ref[600], id[48];
    if (!*name || *name == '-' || !is_oid(tip) || !w_from_u8(ref + 11, 589, name, -1)) return false;
    wmemcpy(ref, L"refs/heads/", 11);
    wide(id, 48, tip);
    return !GIT_CODE(L"check-ref-format", ref) &&
           !GIT_CODE(L"update-ref", L"--no-deref", ref, id, L"0000000000000000000000000000000000000000");
}

/* Replay the descendants of an edited commit so a current-branch edit
 * never silently discards the commits above it. Refuse non-linear ranges. */
static bool replay_tail(const wchar_t *root, const GePanel *p, char tip[41]) {
    wchar_t range[96], id[48];
    wide(id, 48, p->oid);
    swprintf(range, countof(range), L"%hs..%hs", p->oid, p->expected_head);
    if (GIT_CODE(L"merge-base", L"--is-ancestor", id, L"HEAD")) return false;
    GitOutput o;
    if (!GIT(&o, L"rev-list", L"--reverse", range, L"--")) return false;
    bool ok = !o.code;
    char *ctx = NULL;
    for (char *s = strtok_s(o.data, "\r\n", &ctx); ok && s; s = strtok_s(NULL, "\r\n", &ctx))
        ok = is_oid(s) && replay_one(root, s, false, tip);
    git_output_free(&o);
    return ok;
}

static bool apply_current(const wchar_t *root, GePanel *p, const char *tip) {
    char branch[256], why[320], head[41], state[8], ref[64], prune[128], commands[1024];
    wchar_t old[48], next[48];
    if (!repo_state(root, branch, sizeof branch, why, sizeof why) || *why || strcmp(branch, p->branch) ||
        !GIT_LINE(head, L"rev-parse", L"HEAD") || strcmp(head, p->expected_head) ||
        !GIT_LINE(state, L"status", L"--porcelain", L"--untracked-files=normal") || *state ||
        !recovery_plan(root, ref, prune)) return false;
    wide(old, 48, head);
    wide(next, 48, tip);
    snprintf(commands, sizeof commands, "verify %s %s\ncreate %s %s\n%s", branch, head, ref, head, prune);
    if (!update_refs(root, L"Conqueror before branch edit", commands)) return false;
    /* read-tree refuses a file with a new time and the same bytes, unless the index knows the new time */
    LONG_CODE(NULL, L"update-index", L"-q", L"--refresh");
    if (LONG_CODE(NULL, L"read-tree", L"-m", L"-u", old, next)) return false;
    char active[256];
    snprintf(commands, sizeof commands, "update %s %s %s\n", branch, tip, head);
    if (GIT_LINE(active, L"symbolic-ref", L"-q", L"HEAD") && !strcmp(active, branch) &&
        update_refs(root, L"Conqueror branch edit", commands)) return true;
    /* Two-tree checkout refuses to overwrite a concurrent local change. */
    LONG_CODE(NULL, L"read-tree", L"-m", L"-u", next, old);
    return false;
}

static bool tool_history(const wchar_t *root, GePanel *p, const wchar_t *id, const wchar_t *path) {
    char tip[41], parent[41], tree[41], blob[41], changed[41];
    wchar_t spec[1120];
    swprintf(spec, countof(spec), L"%ls:%ls", id, path);
    if (!p->apply) {
        GIT_LINE(p->branch, L"symbolic-ref", L"-q", L"HEAD");
        if (!GIT_LINE(p->expected_head, L"rev-parse", L"HEAD")) return false;
        if (p->tool == GT_EDIT) return *path && READ_TOOL(NULL, p->text, L"cat-file", L"blob", spec);
        if (p->tool == GT_REBASE) {
            if (GIT_CODE(L"merge-base", L"--is-ancestor", id, L"HEAD")) return false;
            swprintf(spec, countof(spec), L"%ls^..HEAD", id);
            return READ_TOOL(NULL, p->text, L"log", L"--reverse", L"--format=pick %H %s", spec, L"--");
        }
        return READ_TOOL(NULL, p->text, L"show", L"--stat", L"--no-ext-diff", L"--no-textconv", id, L"--");
    }
    if ((!p->current && !*p->value) || !GIT_LINE(tip, L"rev-parse", L"HEAD") || !is_oid(tip)) return false;
    if (*p->expected_head && strcmp(tip, p->expected_head)) return false;
    if (p->tool == GT_REBASE) {
        swprintf(spec, countof(spec), L"%ls^{commit}", path);
        if (*path && !OBJECT(NULL, tip, L"rev-parse", L"--verify", L"--end-of-options", spec)) return false;
        if (!*path && (!GIT_LINE(tip, L"show", L"-s", L"--format=%P", id, L"--") || !is_oid(tip))) return false;
        char *plan = malloc(strlen(p->text) + 1);
        if (!plan) return false;
        strcpy(plan, p->text);
        char *ctx = NULL;
        bool ok = true;
        for (char *line = strtok_s(plan, "\r\n", &ctx); line; line = strtok_s(NULL, "\r\n", &ctx)) {
            if (strncmp(line, "pick ", 5) && strncmp(line, "drop ", 5)) { ok = false; break; }
            line[5 + strcspn(line + 5, " ")] = 0;
            if (!is_oid(line + 5) || (*line == 'p' && !replay_one(root, line + 5, false, tip))) { ok = false; break; }
        }
        free(plan);
        if (!ok) return false;
    } else if (p->tool == GT_PICK || p->tool == GT_REVERT) {
        if (!replay_one(root, p->oid, p->tool == GT_REVERT, tip)) return false;
    } else {
        if (!*path || !GIT_LINE(parent, L"show", L"-s", L"--format=%P", id, L"--") ||
            (*parent && !is_oid(parent)) || !GIT_LINE(tree, L"show", L"-s", L"--format=%T", id, L"--")) return false;
        if (p->tool == GT_EDIT) {
            if (!OBJECT(p->text, blob, L"hash-object", L"-w", L"--stdin") ||
                !replace_entry(root, tree, p->path, blob, changed, 0) ||
                !tool_commit(root, p->oid, changed, *parent ? parent : NULL, NULL, tip)) return false;
        } else {
            char original[41];
            swprintf(spec, countof(spec), L"%ls^:", id);
            if (!OBJECT(NULL, original, L"rev-parse", spec)) return false;
            swprintf(spec, countof(spec), L"%ls:%ls", id, path);
            if (!OBJECT(NULL, blob, L"rev-parse", spec) ||
                !replace_entry(root, original, p->path, blob, changed, 0) ||
                !strcmp(changed, original) || !strcmp(changed, tree) ||
                !tool_commit(root, p->oid, changed, parent, "Split file change\n", tip) ||
                !tool_commit(root, p->oid, tree, tip, NULL, tip)) return false;
        }
    }
    if (p->current) {
        if ((p->tool == GT_EDIT || p->tool == GT_SPLIT) && !replay_tail(root, p, tip)) return false;
        return apply_current(root, p, tip);
    }
    return publish_tool(root, p->value, tip);
}

/* Keep a durable, named commit before changing the index or applying a stash.
 * Stash create does not touch the working tree. Recovery always creates a fresh branch. */
static bool tool_checkpoint(const wchar_t *root, bool index_only) {
    char id[41], tree[41];
    wchar_t ref[128], oid[48], wt[48];
    if (index_only) {
        if (!OBJECT(NULL, tree, L"write-tree")) return false;
        wide(wt, countof(wt), tree);
        if (!OBJECT(NULL, id, L"-c", L"commit.gpgsign=false", L"commit-tree", wt, L"-p", L"HEAD",
                    L"-m", L"Conqueror index before line edit")) return false;
    } else {
        if (!GIT_LINE(id, L"stash", L"create", L"Conqueror tracked changes")) return false;
        if (!*id) return true;
    }
    if (!is_oid(id)) return false;
    wide(oid, countof(oid), id);
    swprintf(ref, countof(ref), L"refs/conqueror/checkpoints/%ls", oid);
    return !GIT_CODE(L"update-ref", L"--no-deref", ref, oid);
}

/* Read changes from the index towards either HEAD or disk. Number only +/- records. */
static bool line_changes(const wchar_t *root, GePanel *p, const wchar_t *path, char (*buffers)[GE_TEXT_CAP]) {
    char *diff = buffers[0], *index = buffers[1], spec[1100];
    wchar_t obj[1100];
    snprintf(spec, sizeof spec, ":%s", p->path);
    wide(obj, 1100, spec);
    if (!*path || !READ_TOOL(NULL, buffers[1], L"cat-file", L"blob", obj)) return false;
    bool ok = p->tool == GT_STAGE ?
        READ_TOOL(NULL, buffers[0], L"diff", L"--no-ext-diff", L"--no-textconv", L"--no-renames", L"-U0",
                  L"--inter-hunk-context=0", L"--", path) :
        READ_TOOL(NULL, buffers[0], L"diff", L"--cached", L"-R", L"--no-ext-diff", L"--no-textconv", L"--no-renames", L"-U0",
                  L"--inter-hunk-context=0", L"--", path);
    if (!ok || !*diff || strstr(diff, "\n\\ No newline") || strstr(diff, "\nnew file mode")) return false;
    if (p->apply && (strcmp(diff, p->sides[0]) || strcmp(index, p->sides[1]))) return false;
    strcpy(p->sides[0], diff);
    strcpy(p->sides[1], index);
    char *tail;
    long wanted = strtol(p->value, &tail, 10);
    if (p->apply && (*tail || wanted < 1 || wanted >= GE_TEXT_CAP)) return false;
    int count = 0, pos = -1;
    GeBuf display = {0}, result = {0};
    for (char *line = diff, *end; (end = strchr(line, '\n')) != NULL; line = end + 1) {
        if (!strncmp(line, "@@ -", 4)) {
            char *after;
            pos = (int)strtol(line + 4, &after, 10);
            if (strncmp(after, ",0 ", 3)) pos--;
        } else if (pos >= 0 && (*line == '+' || *line == '-')) {
            char label[32];
            snprintf(label, sizeof label, "%4d  ", ++count);
            buf_str(&display, label);
            ge_buf_add(&display, line, end - line + 1);
            if (p->apply && count == wanted) {
                char *at = index;
                for (int i = 0; i < pos && at; i++) {
                    at = strchr(at, '\n');
                    if (at) at++;
                }
                size_t len = end - line;
                if (!at || (*line == '-' && strncmp(at, line + 1, len))) break;
                ge_buf_add(&result, index, at - index);
                if (*line == '+') ge_buf_add(&result, line + 1, len);
                else at += len;
                buf_str(&result, at);
            }
            if (*line == '-') pos++;
        }
    }
    ok = !display.failed && display.len && display.len < sizeof p->text;
    if (ok && !p->apply) strcpy(p->text, display.p);
    if (ok && p->apply) {
        char mode[128], blob[41];
        wchar_t wmode[8], id[48];
        ok = result.p && !result.failed && GIT_LINE(mode, L"ls-files", L"--format=%(objectmode)", L"--", path) &&
             (!strcmp(mode, "100644") || !strcmp(mode, "100755")) &&
             tool_checkpoint(root, true) && OBJECT(result.p, blob, L"hash-object", L"-w", L"--stdin");
        if (ok) {
            wide(id, 48, blob);
            wide(wmode, 8, mode);
            ok = !GIT_CODE(L"update-index", L"--cacheinfo", wmode, id, path);
        }
    }
    ge_buf_free(&display);
    ge_buf_free(&result);
    return ok;
}

static bool tool_lines(const wchar_t *root, GePanel *p, const wchar_t *path) {
    char (*buffers)[GE_TEXT_CAP] = malloc(2 * sizeof *buffers);
    bool ok = buffers && line_changes(root, p, path, buffers);
    free(buffers);
    return ok;
}

static bool tool_merge(const wchar_t *root, GePanel *p, const wchar_t *path) {
    wchar_t obj[1100], id[48], mode[8];
    char stages[80], blob[41], work[41];
    if (!*path || !GIT_LINE(stages, L"ls-files", L"--format=%(objectmode)", L"--", path)) return false;
    if (!strcmp(stages, "100644\n100644\n100644")) wcscpy(mode, L"100644");
    else if (!strcmp(stages, "100755\n100755\n100755")) wcscpy(mode, L"100755");
    else return false;
    if (!OBJECT(NULL, work, L"hash-object", L"--no-filters", L"--", path) ||
        (p->apply && strcmp(work, p->work_oid))) return false;
    strcpy(p->work_oid, work);
    for (int i = 0; i < 3; i++) {
        swprintf(obj, 1100, L":%d:%ls", i + 1, path);
        GitOutput side;
        if (!git(root, &side, GE_TEXT_CAP - 1, 3, (const wchar_t *[]){L"cat-file", L"blob", obj})) return false;
        bool valid = !side.code && !memchr(side.data, 0, side.len) && (!p->apply || !strcmp(p->sides[i], side.data));
        if (valid) memcpy(p->sides[i], side.data, side.len + 1);
        git_output_free(&side);
        if (!valid) return false;
    }
    if (!p->apply) {
        strcpy(p->text, p->sides[1]);
        return true;
    }
    if (!OBJECT(p->text, blob, L"hash-object", L"-w", L"--stdin")) return false;
    wide(id, 48, blob);
    char tree[41], backup[41], checkpoint[41], original[41];
    wchar_t wt[48], ref[112], saved[48];
    if (!OBJECT(NULL, original, L"hash-object", L"-w", L"--no-filters", L"--", path) ||
        strcmp(original, work) || !OBJECT(NULL, tree, L"rev-parse", L"HEAD^{tree}") ||
        !replace_entry(root, tree, p->path, original, backup, 0)) return false;
    wide(wt, 48, backup);
    if (!OBJECT(NULL, checkpoint, L"commit-tree", wt, L"-p", L"HEAD", L"-m", L"Before merge resolution")) return false;
    wide(saved, 48, checkpoint);
    swprintf(ref, countof(ref), L"refs/conqueror/checkpoints/%ls", saved);
    if (GIT_CODE(L"update-ref", L"--no-deref", ref, saved) ||
        !OBJECT(NULL, original, L"hash-object", L"--no-filters", L"--", path) || strcmp(original, work) ||
        GIT_CODE(L"update-index", L"--add", L"--cacheinfo", mode, id, path)) return false;
    return !GIT_CODE(L"checkout-index", L"--force", L"--", path);
}

static bool tool_manage(const wchar_t *root, GePanel *p, const wchar_t *path, const wchar_t *value) {
    if (p->apply && (*path == '-' || *value == '-')) return false;
    switch (p->tool) {
    case GT_REPORT: {
        char authors[12000], stats[12000], status[8000];
        if (!READ_TOOL(NULL, authors, L"shortlog", L"-sne", L"--all", L"--no-merges") ||
            !READ_TOOL(NULL, stats, L"log", L"-12", L"--shortstat", L"--format=%as  %h  %s", L"--no-ext-diff", L"--no-textconv") ||
            !READ_TOOL(NULL, status, L"status", L"-sb")) return false;
        snprintf(p->text, sizeof p->text, "%s\nContributions across refs   /   non-merge commits\n%s\nRecent activity\n%s", status, authors, stats);
        return true;
    }
    case GT_REMOTE:
        if (!p->apply) return READ_TOOL(NULL, p->text, L"remote");
        if (!*path) return false;
        if (!strcmp(p->value, "fetch")) {
            char remote[2048];
            return GIT_LINE(remote, L"remote", L"get-url", path) &&
                   !LONG_CODE(p->cancel, L"fetch", L"--no-recurse-submodules", L"--", path);
        }
        if (!strcmp(p->value, "remove")) return !GIT_CODE(L"remote", L"remove", path);
        return !strncmp(p->value, "https://", 8) && !GIT_CODE(L"remote", L"add", path, value);
    case GT_STASH:
        if (!p->apply) return READ_TOOL(NULL, p->text, L"stash", L"list", L"--format=%gd  %H  %s");
        if (!strcmp(p->value, "save")) return tool_checkpoint(root, false) && !LONG_CODE(NULL, L"stash", L"push", L"-m", path);
        return *path && !strcmp(p->value, "apply") && tool_checkpoint(root, false) && !LONG_CODE(NULL, L"stash", L"apply", path);
    case GT_WORKTREE:
        if (!p->apply) return READ_TOOL(NULL, p->text, L"worktree", L"list");
        if (!*path) return false;
        if (!strcmp(p->value, "lock")) return !GIT_CODE(L"worktree", L"lock", path);
        if (!strcmp(p->value, "unlock")) return !GIT_CODE(L"worktree", L"unlock", path);
        if (!strcmp(p->value, "remove")) return !LONG_CODE(NULL, L"worktree", L"remove", path);
        return !strcmp(p->value, "add") && !LONG_CODE(NULL, L"worktree", L"add", L"--detach", path, L"HEAD");
    case GT_MODULE:
        if (!p->apply) return READ_TOOL(NULL, p->text, L"submodule", L"status");
        if (!*path) return false;
        if (!strcmp(p->value, "sync")) return !GIT_CODE(L"submodule", L"sync", L"--", path);
        return !strcmp(p->value, "update") && !LONG_CODE(p->cancel, L"submodule", L"update", L"--init", L"--checkout", L"--", path);
    case GT_RECOVER: {
        if (!p->apply) return READ_TOOL(NULL, p->text, L"for-each-ref", L"--sort=-committerdate", L"--count=120",
            L"--format=%(refname)  %(subject)", L"refs/conqueror/undo/", L"refs/conqueror/checkpoints/");
        char tip[41];
        return (!strncmp(p->path, "refs/conqueror/undo/", strlen("refs/conqueror/undo/")) ||
                !strncmp(p->path, "refs/conqueror/checkpoints/", strlen("refs/conqueror/checkpoints/"))) &&
               GIT_LINE(tip, L"show-ref", L"--verify", L"--hash", path) && publish_tool(root, p->value, tip);
    }
    case GT_HOST: {
        if (*path == '-' || (strcmp(p->value, "GitLab") && strcmp(p->value, "GitHub") &&
                            strcmp(p->value, "Forgejo"))) return false;
        char url[2048];
        if (!GIT_LINE(url, L"remote", L"get-url", *path ? path : L"origin")) return false;
        char *base = url;
        if (!strncmp(url, "git@", 4)) {
            base += 4;
            char *colon = strchr(base, ':');
            if (!colon) return false;
            *colon = '/';
        } else if (!strncmp(url, "https://", 8)) base += 8;
        else return false;
        if (strspn(base, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-_/") != strlen(base) ||
            !strchr(base, '/') || *base == '/' || strstr(base, "..")) return false;
        if (strlen(base) > 4 && !strcmp(base + strlen(base) - 4, ".git")) base[strlen(base) - 4] = 0;
        if (p->apply) {
            if (!*p->review_id || strspn(p->review_id, "0123456789") != strlen(p->review_id)) return false;
            wchar_t source[96];
            swprintf(source, countof(source), L"refs/%ls/%hs/head",
                     !strcmp(p->value, "GitLab") ? L"merge-requests" : L"pull", p->review_id);
            char branch[80], tip[41];
            snprintf(branch, sizeof branch, "review/%s-%s", p->value, p->review_id);
            return !LONG_CODE(p->cancel, L"fetch", L"--no-tags", L"--no-recurse-submodules", L"--refmap=", L"--",
                             *path ? path : L"origin", source) &&
                   GIT_LINE(tip, L"rev-parse", L"--verify", L"FETCH_HEAD^{commit}") && publish_tool(root, branch, tip);
        }
        const char *route = !strcmp(p->value, "GitLab") ? "/-/" : "/";
        const char *view = !strcmp(p->value, "GitLab") ? "merge_requests" : "pulls";
        snprintf(p->text, sizeof p->text, "https://%s%scommit/%s\nhttps://%s%sissues\nhttps://%s%s%s",
                 base, route, p->oid, base, route, base, route, view);
        return true;
    }
    default: return false;
    }
}

bool ge_tool(const wchar_t *root, GePanel *p) {
    wchar_t path[1024] = L"", value[512] = L"", id[48];
    bool ok = (!*p->path || w_from_u8(path, countof(path), p->path, -1)) &&
              (!*p->value || w_from_u8(value, countof(value), p->value, -1));
    wide(id, 48, p->oid);
    p->stopped = 0;
    if (!p->apply) {
        p->text[0] = 0;
        p->expected_head[0] = 0;
    }
    if (ok && p->tool >= GT_REBASE && p->tool <= GT_REVERT)
        ok = is_oid(p->oid) && tool_history(root, p, id, path);
    else if (ok && (p->tool == GT_STAGE || p->tool == GT_UNSTAGE)) ok = tool_lines(root, p, path);
    else if (ok && p->tool == GT_MERGE) ok = tool_merge(root, p, path);
    else if (ok) ok = tool_manage(root, p, path, value);
    snprintf(p->status, sizeof p->status, "%s", !ok && p->stopped == 1 ?
        "Git took too long, so Conqueror stopped it. Check the repository status, then reload." : !ok && p->stopped == 2 ?
        "Stopped. Check the repository status, then reload." : !ok ?
        "Git couldn't finish. Check the inputs, conflicts and repository status, then reload." :
        !p->apply ? "Loaded" : p->tool == GT_MERGE ? "Resolution staged and written to the working file." :
        p->current && p->tool >= GT_REBASE && p->tool <= GT_REVERT ? "Updated the current branch. The previous tip is in Recovery." :
        (p->tool >= GT_REBASE && p->tool <= GT_REVERT) || p->tool == GT_RECOVER || p->tool == GT_HOST ?
        "Created a new branch. Your checkout is unchanged." : "Done. Reload to see the current state.");
    return ok;
}

/* ---- jobs ------------------------------------------------------------------------------------------------------ */

struct GeJob {
    GePanel *panel;
    GeJobKind kind;
    wchar_t root[2048];
    GeRequest rq;
    GeCheck chk;
    GeResult res;
    PlatAtomic done;
    PlatThread *th;
    volatile long cancel;
};

/* A shallow clone of one commit into rq->folder. A clone that does not complete leaves no partial copy. */
static void clone_commit(const wchar_t *root, const GeRequest *rq, const volatile long *cancel, GeResult *r) {
    wchar_t rev[96];
    swprintf(rev, countof(rev), L"--revision=%hs", rq->oid);
    const wchar_t *args[] = { L"-c", L"core.hooksPath=NUL", L"clone", L"--quiet", L"--no-local",
                              L"--depth=1", L"--no-tags", L"--no-recurse-submodules", rev, L"--", L".", rq->folder };
    GitOutput o;
    char err[160] = "";
    if (git_exec(root, args, countof(args), RUN_LONG_MS, 65536, cancel, &o, err, (int)sizeof err)) {
        r->ok = !o.code;
        git_output_free(&o);
    }
    if (r->ok) return;
    plat_delete_tree_quiet(rq->folder);   /* the caller made this folder for the copy */
    snprintf(r->err, sizeof r->err, "%s", *cancel ? "Stopped the copy." :
             !strncmp(err, "git took", 8) ? "Git took too long, so Conqueror removed the partial copy." :
             "Couldn't open the copy. Check free space and that Git supports clone --revision.");
}

static unsigned job_main(void *arg) {
    GeJob *j = arg;
    if (j->kind == GE_JOB_TOOL) j->res.ok = ge_tool(j->root, j->panel);
    else if (j->kind == GE_JOB_CLONE) clone_commit(j->root, &j->rq, &j->cancel, &j->res);
    else if (j->kind == GE_JOB_EXPORT) {
        ge_save_blob(j->root, &j->rq, &j->res);
    } else if (j->kind == GE_JOB_CREATE) {
        ge_create_ref(j->root, &j->rq, &j->res);
    } else if (j->kind == GE_JOB_CHECK) {
        ge_check(j->root, &j->rq, &j->chk);
    } else if (j->kind == GE_JOB_RUN) {
        ge_run(j->root, &j->rq, &j->chk, &j->res);
    } else {
        GeResult e = j->res;
        j->res.ok = move_edit(j->root, &e, j->res.err, (int)sizeof j->res.err, j->kind == GE_JOB_REDO);
    }
    plat_atomic_set(&j->done, 1);
    return 0;
}

GeJob *ge_job_start(GeJobKind kind, const wchar_t *root, const GeRequest *rq, const GeCheck *chk,
                    const GeResult *edit) {
    if (kind == GE_JOB_TOOL) return NULL;
    GeJob *j = calloc(1, sizeof *j);
    if (!j || wcslen(root) >= 2048) { free(j); return NULL; }
    j->kind = kind;
    wcscpy(j->root, root);
    if (rq) j->rq = *rq;
    if (chk) j->chk = *chk;
    if (edit) j->res = *edit;
    j->th = plat_thread_start(job_main, j);
    if (!j->th) { free(j); return NULL; }
    return j;
}

const wchar_t *ge_job_root(const GeJob *j) { return j->root; }
bool ge_job_done(GeJob *j) { return j && plat_atomic_get(&j->done); }
GeJobKind ge_job_kind(const GeJob *j) { return j->kind; }
const GeRequest *ge_job_request(const GeJob *j) { return &j->rq; }
const GeCheck *ge_job_check(const GeJob *j) { return &j->chk; }
const GeResult *ge_job_result(const GeJob *j) { return &j->res; }

GeJob *ge_tool_start(const wchar_t *root, const GePanel *panel) {
    GeJob *j = calloc(1, sizeof *j);
    if (!j || wcslen(root) >= 2048 || !(j->panel = malloc(sizeof *panel))) { free(j); return NULL; }
    *j->panel = *panel;
    j->panel->cancel = &j->cancel;
    j->kind = GE_JOB_TOOL;
    wcscpy(j->root, root);
    j->th = plat_thread_start(job_main, j);
    if (!j->th) { free(j->panel); free(j); return NULL; }
    return j;
}

const GePanel *ge_tool_result(GeJob *job) { return job->panel; }

void ge_job_cancel(GeJob *j) { if (j) j->cancel = 1; }

void ge_job_free(GeJob *j) {
    if (!j) return;
    plat_thread_join(j->th, 0xFFFFFFFFu);
    plat_thread_free(j->th);
    free(j->panel);
    free(j);
}
