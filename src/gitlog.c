/* gitlog.c: the commit log of a repository and the model of the Git timeline strip (see gitlog.h). Pure code. */
#include "gitlog.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Small helpers ---- */

static int lower_ascii(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

static bool ieq(const char *a, const char *b) {
    while (*a && *b) {
        if (lower_ascii((unsigned char)*a) != lower_ascii((unsigned char)*b)) return false;
        a++; b++;
    }
    return *a == *b;
}

static bool is_hex40(const char *s) {
    for (int i = 0; i < 40; i++) {
        char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

static int64_t floor_div(int64_t a, int64_t b) { int64_t q = a / b; return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q; }
static int64_t fmod64(int64_t a, int64_t b) { return a - floor_div(a, b) * b; }

static double clampd(double v, double a, double b) { return v < a ? a : (v > b ? b : v); }
static double ease_out(double p) { double q = 1.0 - p; return 1.0 - q * q * q; }

/* A stable merge sort of an index array. cmp gives less than 0, 0 or more than 0 for two indexes. */
typedef int (*IdxCmp)(const void *ctx, int a, int b);
static void msort(int *a, int *tmp, int n, IdxCmp cmp, const void *ctx) {
    for (int w = 1; w < n; w *= 2) {
        for (int lo = 0; lo < n; lo += 2 * w) {
            int mid = lo + w < n ? lo + w : n, hi = lo + 2 * w < n ? lo + 2 * w : n;
            int i = lo, j = mid, k = lo;
            while (i < mid && j < hi) tmp[k++] = cmp(ctx, a[j], a[i]) < 0 ? a[j++] : a[i++];
            while (i < mid) tmp[k++] = a[i++];
            while (j < hi) tmp[k++] = a[j++];
        }
        memcpy(a, tmp, (size_t)n * sizeof(int));
    }
}

/* ---- The pool of strings ---- */

typedef struct Pool { char *p; size_t len, cap; } Pool;

static bool pool_init(Pool *pl) {
    pl->cap = 4096; pl->len = 1;
    pl->p = (char *)malloc(pl->cap);
    if (!pl->p) return false;
    pl->p[0] = 0;
    return true;
}

/* Adds a string of n bytes and a 0 byte. Gives the offset, or 0 when memory ran out (0 is the empty string). */
static uint32_t pool_add(Pool *pl, const char *s, size_t n) {
    if (n == 0) return 0;
    if (pl->len + n + 1 > pl->cap) {
        size_t cap = pl->cap;
        while (pl->len + n + 1 > cap) cap *= 2;
        char *np = (char *)realloc(pl->p, cap);
        if (!np) return 0;
        pl->p = np; pl->cap = cap;
    }
    uint32_t off = (uint32_t)pl->len;
    memcpy(pl->p + off, s, n);
    pl->p[off + n] = 0;
    pl->len += n + 1;
    return off;
}

void gl_tree_free(GlTree *tree) {
    free(tree->entries);
    free(tree->data);
    memset(tree, 0, sizeof *tree);
}

bool gl_tree_parse_paths(const char *data, size_t len, bool recursive, GlTree *out) {
    memset(out, 0, sizeof *out);
    if (!len) return true;
    if (!data || data[len - 1] || len > (size_t)32 << 20) return false;
    size_t count = 0;
    for (size_t i = 0; i < len; i++) if (!data[i]) count++;
    if (count > len / 54) return false;
    out->entries = calloc(count, sizeof *out->entries);
    out->data = malloc(len);
    if (!out->entries || !out->data) goto bad;
    memcpy(out->data, data, len);
    for (char *p = out->data; p < out->data + len; ) {
        GlTreeEntry *e = &out->entries[out->n++];
        char *tab = strchr(p, '\t');
        if (!tab || !tab[1] || tab - p < 52 || (!recursive && strchr(tab + 1, '/'))) goto bad;
        char *oid = tab - 40;
        if (!is_hex40(oid)) goto bad;
        e->folder = oid - p == 12 && !memcmp(p, "040000 tree ", 12);
        e->submodule = oid - p == 14 && !memcmp(p, "160000 commit ", 14);
        if (!e->folder && !e->submodule) {
            if (oid - p != 12 || memcmp(p + 6, " blob ", 6)) goto bad;
            e->link = !memcmp(p, "120000", 6);
            e->executable = !memcmp(p, "100755", 6);
            if (!e->link && !e->executable && memcmp(p, "100644", 6)) goto bad;
        }
        memcpy(e->oid, oid, 40);
        e->name = tab + 1;
        p = e->name + strlen(e->name) + 1;
    }
    return true;
bad:
    gl_tree_free(out);
    return false;
}

bool gl_tree_parse(const char *data, size_t len, GlTree *out) {
    return gl_tree_parse_paths(data, len, false, out);
}

/* Git supplies children before parents. Keep the open edges in lanes. A first
 * parent inherits the lane unless another child already points to it. */
static bool graph_build(GitLog *log) {
    if (!log->n) return true;
    log->graph = calloc((size_t)log->n, sizeof *log->graph);
    if (!log->graph) return false;
    for (int i = 0; i < log->n; i++) log->graph[log->c[i].row].commit = i;
    int pending[GL_LANES];
    for (int i = 0; i < GL_LANES; i++) pending[i] = -1;
    uint32_t active = 0;
    for (int r = 0; r < log->n; r++) {
        GlGraphRow *row = &log->graph[r];
        row->above = active;
        int lane = -1, vacant = -1;
        for (int j = 0; j < GL_LANES; j++) {
            if (pending[j] == row->commit) lane = j;
            if (pending[j] < 0 && vacant < 0) vacant = j;
        }
        if (lane < 0) lane = vacant;
        row->lane = lane;
        if (lane >= 0) {
            pending[lane] = -1;
            active &= ~(1u << lane);
            if (log->lanes <= lane) log->lanes = lane + 1;
        } else row->boundary = true;
        const char *p = log->pool + log->c[row->commit].parent_ids;
        while (*p) {
            const char *end = strchr(p, ' ');
            if (!end) end = p + strlen(p);
            char id[41] = { 0 };
            if (end - p == 40) memcpy(id, p, 40);
            int parent = gl_find(log, id);
            p = *end ? end + 1 : end;
            if (parent < 0 || log->c[parent].row <= r) { row->boundary = true; continue; }
            int next = -1;
            vacant = lane >= 0 && pending[lane] < 0 ? lane : -1;
            for (int j = 0; j < GL_LANES; j++) {
                if (pending[j] == parent) next = j;
                if (pending[j] < 0 && vacant < 0) vacant = j;
            }
            if (next < 0) next = vacant;
            if (next < 0) { row->boundary = true; continue; }
            pending[next] = parent;
            active |= 1u << next;
            row->links |= 1u << next;
            if (log->lanes <= next) log->lanes = next + 1;
        }
        row->below = active;
    }
    return true;
}

/* ---- The log ---- */

void gl_free(GitLog *log) {
    if (!log) return;
    free(log->graph);
    free(log->c);
    free(log->authors);
    free(log->pool);
    free(log->hidx);
    free(log);
}

/* The initials of a name: the first letter of the first word and of the last word (UTF-8). */
static int utf8_len(unsigned char c) { return c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1; }

static void make_initials(char out[8], const char *name, const char *email) {
    const char *first = NULL, *last = NULL;
    const char *p = name;
    while (*p) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        if (!first) first = p;
        last = p;
        while (*p && *p != ' ' && *p != '\t') p++;
    }
    char buf[8] = {0};
    int n = 0;
    const char *w[2] = { first, (last && last != first) ? last : NULL };
    for (int i = 0; i < 2; i++) {
        if (!w[i]) continue;
        int l = utf8_len((unsigned char)w[i][0]);
        if (n + l > 7) break;   /* two characters of 4 bytes do not fit */
        for (int j = 0; j < l && w[i][j] && n < 7; j++) buf[n++] = w[i][j];
        if (l == 1 && w[i][0] >= 'a' && w[i][0] <= 'z') buf[n - 1] = (char)(w[i][0] - 32);
    }
    if (n == 0 && email && email[0]) {
        int l = utf8_len((unsigned char)email[0]);
        for (int j = 0; j < l && email[j] && n < 7; j++) buf[n++] = email[j];
        if (l == 1 && email[0] >= 'a' && email[0] <= 'z') buf[0] = (char)(email[0] - 32);
    }
    if (n == 0) { buf[0] = '?'; n = 1; }
    buf[n] = 0;
    memcpy(out, buf, 8);
}

static int cmp_oid(const void *ctx, int a, int b) {
    const GitCommit *c = (const GitCommit *)ctx;
    return strcmp(c[a].oid, c[b].oid);
}

static int cmp_at(const void *ctx, int a, int b) {
    const GitCommit *c = (const GitCommit *)ctx;
    return (c[a].at > c[b].at) - (c[a].at < c[b].at);
}

static bool parse_i64(const char *s, size_t n, int64_t *out) {
    if (n == 0 || n > 18) return false;
    int64_t v = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') return false;
        v = v * 10 + (s[i] - '0');
    }
    *out = v;
    return true;
}

static uint32_t fnv_lower(const char *s) {
    uint32_t h = 2166136261u;
    for (; *s; s++) { h ^= (uint32_t)lower_ascii((unsigned char)*s); h *= 16777619u; }
    return h;
}

GitLog *gl_parse_log(const char *out, size_t len, const char *me_email) {
    GitLog *log = (GitLog *)calloc(1, sizeof *log);
    if (!log) return NULL;
    log->head = -1;
    log->newest_pushed = -1;
    Pool pool;
    if (!pool_init(&pool)) { free(log); return NULL; }

    size_t maxrec = 1;
    for (size_t i = 0; i < len; i++) if (out[i] == 0) maxrec++;
    GitCommit *tmp = (GitCommit *)malloc(maxrec * sizeof(GitCommit));
    int *ord = (int *)malloc(maxrec * 2 * sizeof(int));
    size_t tcap = 16;
    while (tcap < maxrec * 2) tcap *= 2;
    int *table = (int *)malloc(tcap * sizeof(int));
    GitAuthor *authors = (GitAuthor *)malloc(maxrec * sizeof(GitAuthor));
    if (!tmp || !ord || !table || !authors) {
        free(tmp); free(ord); free(table); free(authors); free(pool.p); free(log);
        return NULL;
    }
    for (size_t i = 0; i < tcap; i++) table[i] = -1;
    int m = 0, an = 0;

    size_t pos = 0;
    while (pos < len) {
        size_t end = pos;
        while (end < len && out[end] != 0) end++;
        const char *r = out + pos;
        size_t rl = end - pos;
        pos = end + 1;
        while (rl > 0 && (*r == '\n' || *r == '\r')) { r++; rl--; }
        if (rl == 0) continue;
        /* Split in 8 fields. The last field (the subject) takes all the rest. */
        const char *f[8];
        size_t fl[8];
        int nf = 0;
        const char *s = r, *re = r + rl;
        while (nf < 7) {
            const char *q = s;
            while (q < re && *q != 0x1f) q++;
            if (q >= re) break;
            f[nf] = s; fl[nf] = (size_t)(q - s); nf++;
            s = q + 1;
        }
        if (nf != 7) continue;
        f[7] = s; fl[7] = (size_t)(re - s);
        if (fl[0] != 40 || !is_hex40(f[0])) continue;
        int64_t at, ct;
        if (!parse_i64(f[4], fl[4], &at) || !parse_i64(f[5], fl[5], &ct)) continue;

        GitCommit *c = &tmp[m];
        memset(c, 0, sizeof *c);
        memcpy(c->oid, f[0], 40);
        c->at = at; c->ct = ct;
        c->row = m;
        c->parent_ids = pool_add(&pool, f[1], fl[1]);
        c->decorations = pool_add(&pool, f[6], fl[6]);
        /* The parents: hashes with a space between them. */
        int np = 0;
        for (size_t i = 0; i < fl[1]; i++) if (f[1][i] != ' ' && (i == 0 || f[1][i - 1] == ' ')) np++;
        c->parents = (uint8_t)(np > 255 ? 255 : np);
        if (np >= 2) c->flags |= GL_MERGE;
        /* The refs: HEAD, "HEAD -> main", "tag: v1.0", branches. */
        char tags[512];
        size_t tl = 0;
        {
            const char *p = f[6], *pe = f[6] + fl[6];
            while (p < pe) {
                const char *q = p;
                while (q < pe && !(q + 1 < pe && q[0] == ',' && q[1] == ' ')) q++;
                size_t l = (size_t)(q - p);
                if ((l == 4 && !memcmp(p, "HEAD", 4)) || (l > 8 && !memcmp(p, "HEAD -> ", 8))) c->flags |= GL_HEAD;
                else if (l > 5 && !memcmp(p, "tag: ", 5)) {
                    c->flags |= GL_TAG;
                    size_t tn = l - 5;
                    if (tl + tn + 2 < sizeof tags) {
                        if (tl) { tags[tl++] = ','; tags[tl++] = ' '; }
                        memcpy(tags + tl, p + 5, tn);
                        tl += tn;
                    }
                }
                p = q < pe ? q + 2 : pe;
            }
        }
        c->refs = pool_add(&pool, tags, tl);
        c->subject = pool_add(&pool, f[7], fl[7]);

        /* The author: unique by e-mail without case. */
        char email[256], name[256];
        size_t en = fl[3] < sizeof email - 1 ? fl[3] : sizeof email - 1;
        size_t nn = fl[2] < sizeof name - 1 ? fl[2] : sizeof name - 1;
        memcpy(email, f[3], en); email[en] = 0;
        memcpy(name, f[2], nn); name[nn] = 0;
        uint32_t h = fnv_lower(email);
        size_t slot = h & (tcap - 1);
        int ai = -1;
        while (table[slot] >= 0) {
            if (ieq(pool.p + authors[table[slot]].email, email)) { ai = table[slot]; break; }
            slot = (slot + 1) & (tcap - 1);
        }
        if (ai < 0) {
            ai = an++;
            table[slot] = ai;
            GitAuthor *a = &authors[ai];
            memset(a, 0, sizeof *a);
            a->name = pool_add(&pool, name, nn);   /* the name of the newest commit of this author */
            a->email = pool_add(&pool, email, en);
            a->hue = (uint8_t)gl_hue(email);
            a->me = me_email && me_email[0] && ieq(me_email, email);
        }
        authors[ai].commits++;
        c->author = ai;
        m++;
    }

    /* git log gives the newest first. Reverse, then sort by author time. A tie keeps the older commit first. */
    for (int i = 0; i < m; i++) ord[i] = m - 1 - i;
    msort(ord, ord + m, m, cmp_at, tmp);
    GitCommit *sorted = (GitCommit *)malloc((size_t)(m ? m : 1) * sizeof(GitCommit));
    int *hidx = (int *)malloc((size_t)(m ? m : 1) * sizeof(int));
    if (!sorted || !hidx) {
        free(sorted); free(hidx); free(tmp); free(ord); free(table); free(authors); free(pool.p); free(log);
        return NULL;
    }
    for (int i = 0; i < m; i++) sorted[i] = tmp[ord[i]];
    for (int i = 0; i < m; i++) hidx[i] = i;
    msort(hidx, ord, m, cmp_oid, sorted);   /* ord has room for m ints after its first m entries */

    for (int i = 0; i < an; i++)
        make_initials(authors[i].initials, pool.p + authors[i].name, pool.p + authors[i].email);

    log->c = sorted;
    log->n = m;
    log->authors = authors;
    log->author_n = an;
    log->pool = pool.p;
    log->pool_len = pool.len;
    log->hidx = hidx;
    log->newest_pushed = m - 1;
    for (int i = 0; i < m; i++) if (sorted[i].flags & GL_HEAD) log->head = i;
    free(tmp); free(ord); free(table);
    if (!graph_build(log)) { gl_free(log); return NULL; }
    return log;
}

int gl_find(const GitLog *log, const char *oid) {
    if (!log || !oid || !log->hidx) return -1;
    char key[41];
    size_t n = strlen(oid);
    if (n < 40) return -1;
    memcpy(key, oid, 40);
    key[40] = 0;
    int lo = 0, hi = log->n - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        int c = strcmp(key, log->c[log->hidx[mid]].oid);
        if (c == 0) return log->hidx[mid];
        if (c < 0) hi = mid - 1; else lo = mid + 1;
    }
    return -1;
}

int gl_mark_unpushed(GitLog *log, const char *out, size_t len) {
    if (!log) return 0;
    int count = 0;
    size_t pos = 0;
    while (pos < len) {
        size_t end = pos;
        while (end < len && out[end] != '\n' && out[end] != 0) end++;
        size_t l = end - pos;
        if (l >= 40 && is_hex40(out + pos)) {
            int i = gl_find(log, out + pos);
            if (i >= 0 && !(log->c[i].flags & GL_UNPUSHED)) { log->c[i].flags |= GL_UNPUSHED; count++; }
        }
        pos = end + 1;
    }
    log->newest_pushed = -1;
    for (int i = log->n - 1; i >= 0; i--)
        if (!(log->c[i].flags & GL_UNPUSHED)) { log->newest_pushed = i; break; }
    return count;
}

int gl_parse_shortstat(const char *out, size_t len, GlSize *sizes, int cap) {
    int n = 0;
    size_t pos = 0;
    while (pos < len && n < cap) {
        while (pos < len && out[pos] != 0x1e) pos++;
        if (pos >= len) break;
        pos++;
        size_t end = pos;
        while (end < len && out[end] != 0x1e) end++;
        if (end - pos >= 40 && is_hex40(out + pos)) {
            GlSize *s = &sizes[n];
            memset(s, 0, sizeof *s);
            memcpy(s->oid, out + pos, 40);
            const char *p = out + pos + 40, *pe = out + end;
            while (p < pe) {
                if (*p >= '0' && *p <= '9') {
                    long v = 0;
                    while (p < pe && *p >= '0' && *p <= '9' && v < 100000000) v = v * 10 + (*p++ - '0');
                    while (p < pe && *p == ' ') p++;
                    size_t rest = (size_t)(pe - p);
                    if (rest >= 4 && !memcmp(p, "file", 4)) s->files = (int)v;
                    else if (rest >= 9 && !memcmp(p, "insertion", 9)) s->ins = (int)v;
                    else if (rest >= 8 && !memcmp(p, "deletion", 8)) s->del = (int)v;
                } else p++;
            }
            n++;
        }
        pos = end;
    }
    return n;
}

float gl_mark_h(int lines, float hmin, float hmax) {
    if (lines < 0) lines = 0;
    float v = log2f(1.0f + (float)lines) / 12.0f;
    if (v > 1.0f) v = 1.0f;
    return hmin + (hmax - hmin) * v;
}

/* ---- Author colours ---- */

int gl_hue(const char *email) { return (int)(fnv_lower(email ? email : "") % GL_HUES); }

static const uint8_t pal_dark[GL_HUES][3] = {
    {0xFF, 0x6B, 0x6B}, {0xFF, 0x9F, 0x43}, {0xF5, 0xCD, 0x47}, {0xA3, 0xD6, 0x5C}, {0x4C, 0xD3, 0x8A}, {0x2D, 0xD4, 0xBF},
    {0x4C, 0xC9, 0xF0}, {0x6C, 0x9B, 0xFF}, {0x8C, 0x8C, 0xFF}, {0xB4, 0x8C, 0xFF}, {0xE0, 0x7B, 0xE0}, {0xFF, 0x7E, 0xB6}};
static const uint8_t pal_light[GL_HUES][3] = {
    {0xD1, 0x34, 0x38}, {0xCA, 0x50, 0x10}, {0x9D, 0x7A, 0x00}, {0x5C, 0x8A, 0x00}, {0x10, 0x7C, 0x41}, {0x00, 0x82, 0x7A},
    {0x00, 0x78, 0xA8}, {0x2B, 0x5F, 0xD9}, {0x5A, 0x4F, 0xCF}, {0x8A, 0x3F, 0xD1}, {0xB0, 0x27, 0x9E}, {0xC2, 0x18, 0x5B}};

void gl_palette(int hue, bool dark, uint8_t rgb[3]) {
    if (hue < 0) hue = 0;
    hue %= GL_HUES;
    const uint8_t *s = dark ? pal_dark[hue] : pal_light[hue];
    rgb[0] = s[0]; rgb[1] = s[1]; rgb[2] = s[2];
}

static double lin(uint8_t v) {
    double c = v / 255.0;
    return c <= 0.03928 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}
static double luminance(const uint8_t c[3]) { return 0.2126 * lin(c[0]) + 0.7152 * lin(c[1]) + 0.0722 * lin(c[2]); }

double gl_contrast(const uint8_t a[3], const uint8_t b[3]) {
    double la = luminance(a), lb = luminance(b);
    if (la < lb) { double t = la; la = lb; lb = t; }
    return (la + 0.05) / (lb + 0.05);
}

/* ---- Words ---- */

static int unit_words(char *out, int cap, long n, const char *unit, const char *tail) {
    if (cap <= 0) return 0;
    return snprintf(out, (size_t)cap, "%ld %s%s%s", n, unit, n == 1 ? "" : "s", tail);
}

int gl_age(char *out, int cap, int64_t now, int64_t t) {
    double s = (double)(now - t);
    if (s < 0) s = 0;
    double minutes = s / 60.0;
    if (minutes < 60) return unit_words(out, cap, (long)fmax(1.0, floor(minutes + 0.5)), "minute", " ago");
    if (minutes < 1440) return unit_words(out, cap, (long)floor(minutes / 60 + 0.5), "hour", " ago");
    if (minutes < 20160) return unit_words(out, cap, (long)floor(minutes / 1440 + 0.5), "day", " ago");
    if (minutes < 9 * 10080) return unit_words(out, cap, (long)floor(minutes / 10080 + 0.5), "week", " ago");
    long months = (long)floor(minutes / 43200 + 0.5);
    if (months >= 24) return unit_words(out, cap, (long)floor(s / (365.25 * 86400) + 0.5), "year", " ago");
    return unit_words(out, cap, months, "month", " ago");
}

int gl_span_words(char *out, int cap, double seconds) {
    double d = seconds / 86400.0;
    if (d < 2) return unit_words(out, cap, (long)fmax(1.0, floor(d * 24 + 0.5)), "hour", "");
    if (d < 14) return unit_words(out, cap, (long)floor(d + 0.5), "day", "");
    if (d < 60) return unit_words(out, cap, (long)floor(d / 7 + 0.5), "week", "");
    return unit_words(out, cap, (long)floor(d / 30.4 + 0.5), "month", "");
}

/* ---- The time scale ---- */

TlView tl_clamp(TlView v, double tmin, double tmax, double minspan) {
    if (!(tmax > tmin)) return v;
    double maxspan = tmax - tmin;
    double span = v.t1 - v.t0;
    if (span < minspan) span = minspan;
    if (span > maxspan) span = maxspan;
    double t1 = v.t1;
    if (t1 > tmax) t1 = tmax;
    double t0 = t1 - span;
    if (t0 < tmin) { t0 = tmin; t1 = t0 + span; }
    TlView r = { t0, t1 };
    return r;
}

double tl_x(TlView v, double t, float x0, float width) {
    double span = v.t1 - v.t0;
    if (span <= 0) return x0;
    return x0 + (t - v.t0) / span * width;
}

double tl_t(TlView v, float x, float x0, float width) {
    if (width <= 0) return v.t0;
    return v.t0 + (x - x0) / width * (v.t1 - v.t0);
}

/* The calendar (Howard Hinnant's algorithms, days since 1970-01-01). */
static int64_t days_from_civil(int64_t y, int m, int d) {
    y -= m <= 2;
    int64_t era = floor_div(y, 400);
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static void civil_from_days(int64_t z, int64_t *y, int *m, int *d) {
    z += 719468;
    int64_t era = floor_div(z, 146097);
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t yy = yoe + era * 400;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = yy + (*m <= 2);
}

static const char *const MONTHS[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };

static const struct { char unit; int n; double seconds; } STEPS[] = {
    {'h', 1, 3600}, {'h', 3, 10800}, {'h', 6, 21600}, {'h', 12, 43200}, {'d', 1, 86400}, {'d', 2, 172800},
    {'w', 1, 604800}, {'w', 2, 1209600}, {'m', 1, 2.63e6}, {'m', 3, 7.89e6}, {'y', 1, 3.156e7}};
#define STEP_COUNT ((int)(sizeof STEPS / sizeof STEPS[0]))

int tl_ticks(TlView v, float px_per_s, float min_px, int utc_offset_s, TlTick *out, int cap) {
    if (cap <= 0 || !(v.t1 > v.t0) || !(px_per_s > 0)) return 0;
    int si = STEP_COUNT - 1;
    for (int i = 0; i < STEP_COUNT; i++) if (STEPS[i].seconds * px_per_s >= min_px) { si = i; break; }
    char u = STEPS[si].unit;
    int n = STEPS[si].n;

    int64_t s0 = (int64_t)floor(v.t0) + utc_offset_s;   /* local seconds */
    int64_t day = floor_div(s0, 86400);
    int64_t cur = 0;       /* local seconds of the tick */
    int64_t step = 0;      /* fixed step in seconds for hours, days and weeks */
    int64_t mi = 0, yr = 0;
    if (u == 'h') {
        int64_t hour = (s0 - day * 86400) / 3600;
        hour = hour / n * n;
        cur = day * 86400 + hour * 3600;
        step = (int64_t)n * 3600;
    } else if (u == 'd') {
        while (fmod64(day, n) != 0) day--;
        cur = day * 86400;
        step = (int64_t)n * 86400;
    } else if (u == 'w') {
        day -= fmod64(day + 3, 7);                     /* back to Monday (1970-01-01 was a Thursday) */
        while (fmod64(floor_div(day - 4, 7), n) != 0) day -= 7;
        cur = day * 86400;
        step = (int64_t)n * 7 * 86400;
    } else if (u == 'm') {
        int64_t y; int mo, d;
        civil_from_days(day, &y, &mo, &d);
        mi = y * 12 + (mo - 1) / n * n;
        cur = days_from_civil(floor_div(mi, 12), (int)fmod64(mi, 12) + 1, 1) * 86400;
    } else {
        int64_t y; int mo, d;
        civil_from_days(day, &y, &mo, &d);
        yr = y;
        cur = days_from_civil(yr, 1, 1) * 86400;
    }

    int count = 0;
    for (int g = 0; g < 300 && count < cap; g++) {
        double t = (double)(cur - utc_offset_s);
        if (t > v.t1) break;
        if (t >= v.t0) {
            int64_t cd = floor_div(cur, 86400);
            int hour = (int)((cur - cd * 86400) / 3600);
            int64_t y; int mo, d;
            civil_from_days(cd, &y, &mo, &d);
            TlTick *tk = &out[count++];
            tk->t = t;
            tk->major = false;
            if (u == 'h') {
                if (hour == 0) { snprintf(tk->text, sizeof tk->text, "%s %d", MONTHS[mo - 1], d); tk->major = true; }
                else snprintf(tk->text, sizeof tk->text, "%02d:00", hour);
            } else if (u == 'd' || u == 'w') {
                snprintf(tk->text, sizeof tk->text, "%s %d", MONTHS[mo - 1], d);
                tk->major = d <= 7 && (u == 'w' || d == 1);
            } else if (u == 'm') {
                if (mo == 1) { snprintf(tk->text, sizeof tk->text, "Jan %d", (int)y); tk->major = true; }
                else snprintf(tk->text, sizeof tk->text, "%s", MONTHS[mo - 1]);
            } else {
                snprintf(tk->text, sizeof tk->text, "%d", (int)y);
                tk->major = true;
            }
        }
        if (u == 'm') {
            mi += n;
            cur = days_from_civil(floor_div(mi, 12), (int)fmod64(mi, 12) + 1, 1) * 86400;
        } else if (u == 'y') {
            yr++;
            cur = days_from_civil(yr, 1, 1) * 86400;
        } else cur += step;
    }
    return count;
}

/* ---- The lens ---- */

float tl_lens(float bx, float cx, float k, float R, float *g) {
    if (g) *g = 0;
    if (k <= 0.001f || R <= 0) return bx;
    float d = bx - cx;
    float t = fabsf(d) / R;
    if (t >= 1.0f) return bx;
    float m = 0.22f * k;   /* At full strength the marks move less than 5% of the radius. */
    if (g) *g = expf(-(2.2f * t) * (2.2f * t));
    float f = (m + 1.0f) * t / (m * t + 1.0f);
    return cx + (d < 0 ? -1.0f : 1.0f) * R * f;
}

int tl_hit(const float *x, const uint8_t *live, int lo, int hi, float cx, float max_d, float now_x, bool now_live,
           float *d) {
    int best = -1;
    float bd = 1e9f;
    for (int i = lo; i < hi; i++) {
        if (live && !live[i]) continue;
        float dd = fabsf(x[i] - cx);
        if (dd < bd) { bd = dd; best = i; }
    }
    float dn = now_live ? fabsf(now_x - cx) : 1e9f;
    int r = -1;
    float rd = 0;
    if (best >= 0 && bd <= max_d && !(dn < bd)) { r = best; rd = bd; }
    else if (dn <= 10.0f) {
        if (dn <= bd || best < 0) { r = TL_NOW; rd = dn; }
        else if (bd <= max_d) { r = best; rd = bd; }
    }
    if (d) *d = rd;
    return r;
}

int tl_group(const float *bx, const uint8_t *live, int lo, int hi, int focus, float px, int *out, int cap) {
    if (focus < 0) return 0;
    int total = 0;
    float f = bx[focus];
    for (int j = lo; j < hi; j++) {
        if (live && !live[j]) continue;
        if (fabsf(bx[j] - f) <= px) {
            if (out && total < cap) out[total] = j;
            total++;
        }
    }
    return total;
}

void tl_range(const GitLog *log, double t0, double t1, int *lo, int *hi) {
    int a = 0, b = log ? log->n : 0;
    while (a < b) { int m = (a + b) / 2; if ((double)log->c[m].at < t0) a = m + 1; else b = m; }
    *lo = a;
    b = log ? log->n : 0;
    int h = a;
    while (h < b) { int m = (h + b) / 2; if ((double)log->c[m].at <= t1) h = m + 1; else b = m; }
    *hi = h;
}

/* ---- The motion of the axis ---- */

void tl_axis_bounds(TlAxis *a, double tmin, double tmax, float px) {
    a->tmin = tmin; a->tmax = tmax; a->px = px;
}

TlView tl_axis_target(const TlAxis *a) { return a->tw.kind ? a->tw.to : a->view; }

void tl_axis_set(TlAxis *a, TlView to, float secs) {
    to = tl_clamp(to, a->tmin, a->tmax, TL_MINSPAN);
    if (secs <= 0) { a->view = to; a->tw.kind = 0; return; }
    a->tw.kind = 1;
    a->tw.from = a->view;
    a->tw.to = to;
    a->tw.start = -1;
    a->tw.dur = secs;
}

void tl_axis_zoom_at(TlAxis *a, float frac, double factor, float secs) {
    if (!(factor > 0)) return;
    TlView b = tl_axis_target(a);
    double span = b.t1 - b.t0;
    double f = clampd(frac, 0, 1);
    double tc = b.t0 + f * span;
    double maxspan = a->tmax > a->tmin ? a->tmax - a->tmin : span;
    double ns = clampd(span / factor, TL_MINSPAN, maxspan);
    TlView to = { tc - f * ns, tc - f * ns + ns };
    to = tl_clamp(to, a->tmin, a->tmax, TL_MINSPAN);
    if (secs <= 0) { a->view = to; a->tw.kind = 0; return; }
    TlView cur = a->view;
    double cs = cur.t1 - cur.t0;
    a->tw.kind = 2;
    a->tw.tc = tc;
    a->tw.f0 = (tc - cur.t0) / cs;
    a->tw.f1 = f;
    a->tw.s0 = cs;
    a->tw.s1 = to.t1 - to.t0;
    a->tw.from = cur;
    a->tw.to = to;
    a->tw.start = -1;
    a->tw.dur = secs;
}

void tl_axis_pan_px(TlAxis *a, float dx, float width) {
    if (width <= 0) return;
    TlView v = a->view;
    double dt = (double)dx * (v.t1 - v.t0) / width;
    TlView nv = tl_clamp((TlView){ v.t0 - dt, v.t1 - dt }, a->tmin, a->tmax, TL_MINSPAN);
    if (fabs(nv.t0 - (v.t0 - dt)) > 1e-3) a->vel = 0;
    a->view = nv;
    a->tw.kind = 0;
}

void tl_axis_drag(TlAxis *a, float dx, float dt_ms, float width) {
    if (dt_ms < 1) dt_ms = 1;
    tl_axis_pan_px(a, dx, width);
    a->vel = 0.7 * a->vel + 0.3 * (dx / dt_ms);
}

bool tl_axis_step(TlAxis *a, double now, float dt, bool reduced, double tmin, double tmax) {
    a->tmin = tmin; a->tmax = tmax;
    bool anim = false;
    float tgt = a->on ? 1.0f : 0.0f;
    if (reduced) a->kp = tgt;
    else if (a->kp != tgt) {
        a->kp += tgt > 0 ? dt / 0.140f : -dt / 0.220f;
        if (a->kp < 0) a->kp = 0;
        if (a->kp > 1) a->kp = 1;
        if (tgt > 0 ? a->kp >= 1 : a->kp <= 0) a->kp = tgt;
    }
    a->k = (float)ease_out(a->kp);
    if (a->kp != tgt) anim = true;

    if (a->tw.kind) {
        TlTween *tw = &a->tw;
        if (reduced) { a->view = tw->to; tw->kind = 0; }
        else {
            if (tw->start < 0) tw->start = now;
            double p = tw->dur > 0 ? clampd((now - tw->start) / tw->dur, 0, 1) : 1;
            if (p >= 1) { a->view = tw->to; tw->kind = 0; }
            else {
                double e = ease_out(p);
                TlView v;
                if (tw->kind == 1) {
                    v.t0 = tw->from.t0 + (tw->to.t0 - tw->from.t0) * e;
                    v.t1 = tw->from.t1 + (tw->to.t1 - tw->from.t1) * e;
                } else {
                    double s = exp(log(tw->s0) + (log(tw->s1) - log(tw->s0)) * e);
                    double f = tw->f0 + (tw->f1 - tw->f0) * e;
                    v.t0 = tw->tc - f * s;
                    v.t1 = v.t0 + s;
                }
                a->view = tl_clamp(v, tmin, tmax, TL_MINSPAN);
                anim = true;
            }
        }
    }
    if (!a->dragging && fabs(a->vel) > 0.02) {
        if (reduced) a->vel = 0;
        else {
            double dtms = (double)dt * 1000.0;
            tl_axis_pan_px(a, (float)(a->vel * dtms), a->px);
            a->vel *= exp(-dtms / 320.0);
            if (fabs(a->vel) <= 0.02) a->vel = 0;
            anim = true;
        }
    }
    return anim;
}

/* ---- The large view: one commit ---- */

bool gl_parse_detail(const char *data, size_t len, GlDetail *out) {
    memset(out, 0, sizeof *out);
    if (!data || len < 41) return false;
    char *b = malloc(len + 1);
    if (!b) return false;
    memcpy(b, data, len);
    b[len] = 0;
    char *f[9];
    size_t at = 0;
    for (int i = 0; i < 9; i++) {
        if (at > len) { free(b); return false; }
        f[i] = b + at;
        if (i == 8) break;
        char *z = memchr(b + at, 0, len - at);
        if (!z) { free(b); return false; }
        at = (size_t)(z - b) + 1;
    }
    if (strlen(f[0]) != 40) { free(b); return false; }
    memcpy(out->oid, f[0], 41);
    out->author = f[1], out->email = f[2], out->committer = f[4], out->cemail = f[5], out->parents = f[7];
    out->at = strtoll(f[3], NULL, 10);
    out->ct = strtoll(f[6], NULL, 10);
    char *m = f[8];
    size_t n = strlen(m);
    while (n && (m[n - 1] == '\n' || m[n - 1] == '\r' || m[n - 1] == ' ')) m[--n] = 0;
    out->message = m;
    out->buf = b;
    return true;
}

void gl_detail_free(GlDetail *d) {
    if (!d) return;
    free(d->buf);
    memset(d, 0, sizeof *d);
}

void gl_message_split(const char *msg, char *subject, int scap, const char **body) {
    if (scap > 0) subject[0] = 0;
    if (body) *body = "";
    if (!msg) return;
    const char *nl = strchr(msg, '\n');
    size_t n = nl ? (size_t)(nl - msg) : strlen(msg);
    if (n && msg[n - 1] == '\r') n--;
    if (scap > 0) {
        if (n >= (size_t)scap) {
            n = (size_t)scap - 1;
            while (n && ((unsigned char)msg[n] & 0xC0) == 0x80) n--;   /* not in the middle of a character */
        }
        memcpy(subject, msg, n);
        subject[n] = 0;
    }
    if (!nl || !body) return;
    const char *b = nl + 1;
    while (*b == '\n' || *b == '\r') b++;
    *body = b;
}

static uint32_t ch_str(GlChanges *c, const char *s, size_t n) {
    if (!c->pool) {
        c->pool_cap = 256;
        c->pool = malloc(c->pool_cap);
        if (!c->pool) return 0;
        c->pool[0] = 0;
        c->pool_len = 1;
    }
    if (c->pool_len + n + 1 > c->pool_cap) {
        uint32_t cap = c->pool_cap;
        while (c->pool_len + n + 1 > cap) cap *= 2;
        char *p = realloc(c->pool, cap);
        if (!p) return 0;
        c->pool = p;
        c->pool_cap = cap;
    }
    uint32_t off = c->pool_len;
    memcpy(c->pool + off, s, n);
    c->pool[off + n] = 0;
    c->pool_len += (uint32_t)n + 1;
    return off;
}

static GlFile *ch_add(GlChanges *c) {
    if (c->n == c->cap) {
        int cap = c->cap ? c->cap * 2 : 16;
        GlFile *f = realloc(c->f, sizeof *f * (size_t)cap);
        if (!f) return NULL;
        c->f = f;
        c->cap = cap;
    }
    GlFile *f = &c->f[c->n++];
    memset(f, 0, sizeof *f);
    return f;
}

/* The next 0-terminated token of data at *at, or NULL at the end. */
static const char *ztok(const char *data, size_t len, size_t *at, size_t *n) {
    if (*at >= len) return NULL;
    const char *s = data + *at;
    const char *z = memchr(s, 0, len - *at);
    size_t k = z ? (size_t)(z - s) : len - *at;
    *n = k;
    *at += k + 1;
    return s;
}

bool gl_parse_changes(const char *data, size_t len, GlChanges *out) {
    if (!data) return false;
    int first = out->n, stat = 0;   /* stat: the next file for a numstat record */
    size_t at = 0, n;
    const char *t;
    while ((t = ztok(data, len, &at, &n)) != NULL) {
        if (n == 0) continue;
        if (t[0] == ':') {   /* raw: ":m1 m2 h1 h2 S[score]" then the path (and the new path for R and C) */
            const char *sp = t + n;
            while (sp > t && sp[-1] != ' ') sp--;
            char st = *sp;
            size_t pn, qn;
            const char *p = ztok(data, len, &at, &pn);
            if (!p) return false;
            GlFile *f = ch_add(out);
            if (!f) return false;
            f->status = st;
            if (st == 'R' || st == 'C') {
                const char *q = ztok(data, len, &at, &qn);
                if (!q) return false;
                f->old = ch_str(out, p, pn);
                f->path = ch_str(out, q, qn);
            } else {
                f->path = ch_str(out, p, pn);
            }
            continue;
        }
        /* numstat: "ins\tdel\tpath", or "ins\tdel\t" and then the old and the new path */
        const char *tab1 = memchr(t, '\t', n);
        const char *tab2 = tab1 ? memchr(tab1 + 1, '\t', (size_t)(t + n - tab1 - 1)) : NULL;
        if (!tab2) return false;
        bool bin = t[0] == '-';
        int32_t ins = bin ? 0 : (int32_t)strtol(t, NULL, 10);
        int32_t del = bin ? 0 : (int32_t)strtol(tab1 + 1, NULL, 10);
        const char *path = tab2 + 1;
        size_t plen = (size_t)(t + n - path);
        if (plen == 0) {   /* a rename: the old and the new path follow */
            size_t on, nn;
            if (!ztok(data, len, &at, &on)) return false;
            path = ztok(data, len, &at, &nn);
            if (!path) return false;
            plen = nn;
        }
        GlFile *f = NULL;
        if (first + stat < out->n) {
            f = &out->f[first + stat];
            if (strlen(out->pool + f->path) != plen || memcmp(out->pool + f->path, path, plen)) {
                f = NULL;   /* not in the same order: find it by its path */
                for (int i = first; i < out->n; i++) {
                    const char *pp = out->pool + out->f[i].path;
                    if (strlen(pp) == plen && !memcmp(pp, path, plen)) { f = &out->f[i]; break; }
                }
            }
        } else {   /* numstat with no raw part */
            f = ch_add(out);
            if (!f) return false;
            f->status = 'M';
            f->path = ch_str(out, path, plen);
        }
        stat++;
        if (!f) continue;
        f->ins = ins, f->del = del;
        if (bin) f->flags |= GL_FILE_BINARY;
        out->ins += ins, out->del += del;
    }
    return true;
}

bool gl_add_untracked(const char *data, size_t len, GlChanges *out) {
    if (!data) return false;
    size_t at = 0, n;
    const char *t;
    while ((t = ztok(data, len, &at, &n)) != NULL) {
        if (!n) continue;
        GlFile *f = ch_add(out);
        if (!f) return false;
        f->status = '?';
        f->path = ch_str(out, t, n);
    }
    return true;
}

void gl_changes_free(GlChanges *c) {
    if (!c) return;
    free(c->f);
    free(c->pool);
    memset(c, 0, sizeof *c);
}

const char *gl_path_name(const char *path) {
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

int gl_diff_pairs(const char *kinds, int lines, GlPair *pairs) {
    int n = 0, i = 0;
    while (i < lines) {
        if (kinds[i] != '-' && kinds[i] != '+') {
            pairs[n++] = (GlPair){ i, i };
            i++;
            continue;
        }
        int left = i;
        while (i < lines && kinds[i] == '-') i++;
        int right = i, split = i;
        while (i < lines && kinds[i] == '+') i++;
        while (left < split || right < i)
            pairs[n++] = (GlPair){ left < split ? left++ : -1, right < i ? right++ : -1 };
    }
    return n;
}

size_t gl_diff_view(const char *data, size_t len, int max_lines, bool *binary, bool *cut) {
    if (binary) *binary = false;
    if (cut) *cut = false;
    if (!data) return 0;
    int lines = 0;
    size_t i = 0;
    while (i < len) {
        const char *s = data + i;
        const char *nl = memchr(s, '\n', len - i);
        size_t n = nl ? (size_t)(nl - s) : len - i;
        if ((n >= 13 && !memcmp(s, "Binary files ", 13)) || (n >= 16 && !memcmp(s, "GIT binary patch", 16))) {
            if (binary) *binary = true;
        }
        lines++;
        i += n + (nl ? 1 : 0);
        if (lines >= max_lines && i < len) {
            if (cut) *cut = true;
            return i;
        }
    }
    return len;
}
