/* gitedit.c: the commit edits of the Git timeline. See gitedit.h for the method. */
#include "gitedit.h"
#include "git.h"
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

static bool bad_ident(const char *s) {
    return !s[0] || strpbrk(s, "<>\n\r") != NULL;
}

/* The state of the repository that an edit needs: no operation in progress, HEAD on a branch, SHA-1 hashes.
 * One run of git. False when git did not run; *why gets a refusal (empty when there is none). */
static bool repo_state(const wchar_t *root, char *branch, size_t bcap, char *why, size_t wcap) {
    why[0] = 0;
    GitOutput o;
    if (!GIT(&o, L"rev-parse", L"--absolute-git-dir", L"--show-object-format", L"--symbolic-full-name", L"HEAD")) {
        snprintf(why, wcap, "Git could not read the repository.");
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
    if (!ok) snprintf(why, wcap, "Git could not read the repository.");
    static const struct { const char *file, *what; } busy[] = {
        { "rebase-merge", "A rebase" }, { "rebase-apply", "A rebase" }, { "MERGE_HEAD", "A merge" },
        { "CHERRY_PICK_HEAD", "A cherry-pick" }, { "REVERT_HEAD", "A revert" }, { "BISECT_LOG", "A bisect" } };
    for (int i = 0; ok && !why[0] && i < countof(busy); i++) {
        char p8[2200];
        wchar_t p[2200];
        snprintf(p8, sizeof p8, "%s/%s", line[0], busy[i].file);
        wide(p, 2200, p8);
        for (wchar_t *c = p; *c; c++) if (*c == L'/') *c = L'\\';
        if (plat_attrs(p) != PLAT_ATTR_INVALID) snprintf(why, wcap, "%s is in progress. Finish it or stop it first.", busy[i].what);
    }
    if (ok && !why[0] && !strncmp(line[1], "sha256", 6))
        snprintf(why, wcap, "Conqueror can change commits only in a SHA-1 repository.");
    if (ok && !why[0] && strncmp(line[2], "refs/heads/", 11))
        snprintf(why, wcap, "HEAD is detached. Conqueror changes commits only on a branch.");
    if (ok && !why[0]) snprintf(branch, bcap, "%s", line[2]);
    git_output_free(&o);
    return ok;
}

bool ge_check(const wchar_t *root, const GeRequest *rq, GeCheck *out) {
    memset(out, 0, sizeof *out);
    char why[320];
    bool ran = repo_state(root, out->branch, sizeof out->branch, why, sizeof why);
    if (why[0]) return refuse(out, ran, "%s", why);
    if (!GIT_LINE(out->tip, L"rev-parse", L"--verify", L"-q", L"HEAD^{commit}") || !is_oid(out->tip))
        return refuse(out, true, "The branch has no commits.");
    if (!is_oid(rq->oid)) return refuse(out, true, "Git could not read this commit.");
    wchar_t oid[48];
    wide(oid, 48, rq->oid);
    int anc = GIT_CODE(L"merge-base", L"--is-ancestor", oid, L"HEAD");
    if (anc < 0) return refuse(out, false, "Git could not read the repository.");
    if (anc == 1) return refuse(out, true, "This commit is not in the history of %s.", short_ref(out->branch));
    if (anc != 0) return refuse(out, true, "Git could not read this commit.");

    GitOutput t;
    if (!read_commit(root, rq->oid, &t)) return refuse(out, true, "Git could not read this commit.");
    char parents[2][41];
    int np = ge_parents(t.data, t.len, parents, 2);
    bool sig = ge_signed(t.data, t.len);
    const char *ev;
    size_t en;
    bool foreign = ge_header(t.data, t.len, "encoding", &ev, &en) && !utf8_name(ev, en);
    char encname[64];
    snprintf(encname, sizeof encname, "%.*s", foreign ? (int)(en < 60 ? en : 60) : 0, foreign ? ev : "");
    git_output_free(&t);
    char clean[GE_MSG_MAX];
    snprintf(out->base, sizeof out->base, "%s", rq->oid);
    if (rq->kind == GE_MESSAGE || rq->kind == GE_SQUASH) {
        if (!ge_clean_message(rq->message, clean, sizeof clean)) return refuse(out, true, "The message is empty.");
    }
    if (rq->kind == GE_AUTHOR) {
        if (bad_ident(rq->name) || bad_ident(rq->email))
            return refuse(out, true, "Type a name and an e-mail. They can not have <, > or a line break.");
        if (foreign)
            return refuse(out, true, "This commit has the text encoding %s. Conqueror can not change its author.", encname);
    }
    if (rq->kind == GE_SQUASH) {
        if (np == 0) return refuse(out, true, "This commit has no parent commit. There is nothing to squash it into.");
        if (np > 1) return refuse(out, true, "Conqueror can not squash a merge commit.");
        GitOutput p;
        if (!read_commit(root, parents[0], &p)) return refuse(out, true, "Git could not read the parent commit.");
        char pp[2][41];
        int pn = ge_parents(p.data, p.len, pp, 2);
        if (ge_signed(p.data, p.len)) out->signed_n++;
        git_output_free(&p);
        if (pn > 1) return refuse(out, true, "Conqueror can not squash a merge commit.");
        snprintf(out->base, sizeof out->base, "%s", parents[0]);
    }
    char ident[600];
    if (!GIT_LINE(ident, L"var", L"GIT_COMMITTER_IDENT") || !ident[0])
        return refuse(out, true, "Git has no name and e-mail for you. Set user.name and user.email in Git.");

    Objs range = { 0 };
    if (!load_range(root, rq->oid, out->tip, &range)) {
        objs_free(&range);
        return refuse(out, true, "Git could not read the commits after this commit.");
    }
    out->count = range.n + 1;
    out->signed_n += sig;
    for (int i = 0; i < range.n; i++) out->signed_n += ge_signed(range.v[i].raw, range.v[i].len);
    objs_free(&range);

    wchar_t base[48];
    wide(base, 48, out->base);
    char up[256];
    if (GIT_LINE(up, L"rev-parse", L"--abbrev-ref", L"--symbolic-full-name", L"@{upstream}") && up[0]) {
        wchar_t wup[300];
        wide(wup, 300, up);
        if (GIT_CODE(L"merge-base", L"--is-ancestor", base, wup) == 0) snprintf(out->upstream, sizeof out->upstream, "%s", up);
    }
    GitOutput refs;
    if (GIT(&refs, L"for-each-ref", L"--contains", base, L"--format=%(refname)", L"refs/heads", L"refs/tags")) {
        if (refs.code == 0) {
            const char *names[64];
            int n = 0, total = 0;
            for (char *s = refs.data, *nl; s && *s; s = nl ? nl + 1 : NULL) {
                nl = strchr(s, '\n');
                if (nl) *nl = 0;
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
        git_output_free(&refs);
    }
    return true;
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
            PlatFile *f = plat_file_open(paths[k], PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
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

/* The numbers of the undo refs, oldest first; returns the count. */
static int undo_refs(const wchar_t *root, int *nums, int cap) {
    GitOutput o;
    int n = 0;
    if (!GIT(&o, L"for-each-ref", L"--format=%(refname)", L"refs/conqueror/undo/")) return 0;
    for (char *s = o.data, *nl; o.code == 0 && s && *s; s = nl ? nl + 1 : NULL) {
        nl = strchr(s, '\n');
        if (nl) *nl = 0;
        if (!strncmp(s, "refs/conqueror/undo/", 20) && n < cap) nums[n++] = atoi(s + 20);
    }
    git_output_free(&o);
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && nums[j - 1] > nums[j]; j--) { int t = nums[j]; nums[j] = nums[j - 1]; nums[j - 1] = t; }
    return n;
}

bool ge_run(const wchar_t *root, const GeRequest *rq, const GeCheck *chk, GeResult *r) {
    memset(r, 0, sizeof *r);
    /* ge_check ran before. Here only the state that can change in a moment: an operation that started, another
     * branch. The tip itself is checked by update-ref (the old value). */
    char why[320], branch[256];
    repo_state(root, branch, sizeof branch, why, sizeof why);
    if (why[0]) return fail(r, "%s", why);
    if (chk->refused || strcmp(branch, chk->branch) || !is_oid(chk->tip) || !is_oid(chk->base))
        return fail(r, "The branch changed after the check. Nothing changed.");
    const GeCheck c = *chk;
    char ident[600];
    if (!GIT_LINE(ident, L"var", L"GIT_COMMITTER_IDENT")) return fail(r, "Git has no name and e-mail for you.");
    char clean[GE_MSG_MAX];
    if (rq->kind != GE_AUTHOR && !ge_clean_message(rq->message, clean, sizeof clean)) return fail(r, "The message is empty.");
    if (rq->kind == GE_AUTHOR && (bad_ident(rq->name) || bad_ident(rq->email)))
        return fail(r, "Type a name and an e-mail. They can not have <, > or a line break.");

    GitOutput t = { 0 }, p = { 0 };
    Objs range = { 0 }, made = { 0 };
    Map map = { 0 };
    GeBuf b = { 0 };
    bool ok = read_commit(root, rq->oid, &t);
    if (!ok) { fail(r, "Git could not read this commit."); goto done; }
    if (rq->kind == GE_SQUASH && !(ok = read_commit(root, c.base, &p))) { fail(r, "Git could not read the parent commit."); goto done; }
    if (!(ok = load_range(root, rq->oid, c.tip, &range))) { fail(r, "Git could not read the commits after this commit."); goto done; }
    if (!(ok = map_init(&map, range.n + 2))) { fail(r, "There is not enough memory."); goto done; }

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
            snprintf(author, sizeof author, "%s <%s>%.*s", rq->name, rq->email, (int)(av + an - gt), gt);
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
        fail(r, "Conqueror could not make the new commit.");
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
    if (!ok) { fail(r, "Conqueror could not make the new commits."); goto done; }

    /* the tree of the tip must not change */
    const Obj *old_tip = range.n ? &range.v[range.n - 1] : NULL;
    const char *ov, *nv;
    size_t on, nn;
    const Obj *new_tip = &made.v[made.n - 1];
    ok = (old_tip ? ge_header(old_tip->raw, old_tip->len, "tree", &ov, &on) : ge_header(t.data, t.len, "tree", &ov, &on)) &&
         ge_header(new_tip->raw, new_tip->len, "tree", &nv, &nn) && on == nn && !memcmp(ov, nv, on);
    if (!ok) { fail(r, "The files of the new tip are not the same. Nothing changed."); goto done; }

    if (!(ok = write_objects(root, &made))) { fail(r, "Git did not accept the new commits. Nothing changed."); goto done; }

    /* keep the old tip for Undo */
    int nums[256], un = undo_refs(root, nums, 256);
    for (int i = 0; i + GE_UNDO_KEEP <= un; i++) {
        wchar_t ref[64];
        swprintf(ref, 64, L"refs/conqueror/undo/%d", nums[i]);
        GIT_CODE(L"update-ref", L"-d", ref);
    }
    int next = un ? nums[un - 1] + 1 : 1;
    snprintf(r->undo_ref, sizeof r->undo_ref, "refs/conqueror/undo/%d", next);
    wchar_t wref[64], wold[48], wnew[48], wbranch[300];
    wide(wref, 64, r->undo_ref);
    wide(wold, 48, c.tip);
    wide(wnew, 48, new_tip->oid);
    wide(wbranch, 300, c.branch);
    if (GIT_CODE(L"update-ref", wref, wold, L"0000000000000000000000000000000000000000") != 0) r->undo_ref[0] = 0;
    const wchar_t *reason = rq->kind == GE_MESSAGE ? L"conqueror: edit message" : rq->kind == GE_AUTHOR ? L"conqueror: edit author"
                                                                                                    : L"conqueror: squash";
    if (GIT_CODE(L"update-ref", L"-m", reason, wbranch, wnew, wold) != 0) {
        if (r->undo_ref[0]) GIT_CODE(L"update-ref", L"-d", wref);
        r->undo_ref[0] = 0;
        ok = false;
        fail(r, "The branch moved after the check. Nothing changed.");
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

bool ge_undo(const wchar_t *root, const GeResult *edit, char *err, int cap) {
    if (err && cap) err[0] = 0;
    wchar_t wbranch[300], wold[48], wnew[48];
    wide(wbranch, 300, edit->branch);
    wide(wold, 48, edit->old_tip);
    wide(wnew, 48, edit->new_tip);
    int code = GIT_CODE(L"update-ref", L"-m", L"conqueror: undo", wbranch, wold, wnew);
    if (code == 0) return true;
    if (err) snprintf(err, (size_t)cap, "%s", code < 0 ? "Git did not run." : "The branch changed after the edit. Conqueror can not undo it.");
    return false;
}

/* ---- jobs ------------------------------------------------------------------------------------------------------ */

struct GeJob {
    GeJobKind kind;
    wchar_t root[2048];
    GeRequest rq;
    GeCheck chk;
    GeResult res;
    PlatAtomic done;
    PlatThread *th;
};

static unsigned job_main(void *arg) {
    GeJob *j = arg;
    if (j->kind == GE_JOB_CHECK) {
        ge_check(j->root, &j->rq, &j->chk);
    } else if (j->kind == GE_JOB_RUN) {
        ge_run(j->root, &j->rq, &j->chk, &j->res);
    } else {
        GeResult e = j->res;
        j->res.ok = ge_undo(j->root, &e, j->res.err, (int)sizeof j->res.err);
    }
    plat_atomic_set(&j->done, 1);
    return 0;
}

GeJob *ge_job_start(GeJobKind kind, const wchar_t *root, const GeRequest *rq, const GeCheck *chk,
                    const GeResult *edit) {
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

bool ge_job_done(GeJob *j) { return j && plat_atomic_get(&j->done); }
GeJobKind ge_job_kind(const GeJob *j) { return j->kind; }
const GeRequest *ge_job_request(const GeJob *j) { return &j->rq; }
const GeCheck *ge_job_check(const GeJob *j) { return &j->chk; }
const GeResult *ge_job_result(const GeJob *j) { return &j->res; }

void ge_job_free(GeJob *j) {
    if (!j) return;
    plat_thread_join(j->th, 0xFFFFFFFFu);
    plat_thread_free(j->th);
    free(j);
}
