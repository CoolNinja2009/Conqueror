/* edmd.c: Markdown as blocks (edmd.h). Each function goes over its text a limited number of times. */
#include "edmd.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MOST_BYTES (1024 * 1024)
#define LOOK 4000                       /* bytes to look ahead for the end of a style */
#define DEEP 12

/* ---- memory: strings that never move ----------------------------------------------------------------------------- */

typedef struct Page { struct Page *next; size_t used, cap; char at[1]; } Page;

static char *keep(EdMd *m, const char *s, size_t n) {
    Page *p = m->text;
    if (!p || p->cap - p->used < n + 1) {
        size_t cap = n + 1 > 16384 ? n + 1 : 16384;
        Page *q = malloc(sizeof *q + cap);
        if (!q) return NULL;
        *q = (Page){ .next = p, .cap = cap };
        m->text = p = q;
    }
    char *o = p->at + p->used;
    memcpy(o, s, n);
    o[n] = 0;
    p->used += n + 1;
    return o;
}

void edmd_free(EdMd *m) {
    for (Page *p = m->text, *q; p; p = q) { q = p->next; free(p); }
    free(m->blocks);
    free(m->spans);
    memset(m, 0, sizeof *m);
}

static EdMdBlock *block_add(EdMd *m, EdMdKind kind, int line) {
    if (m->count == m->cap) {
        int cap = m->cap ? m->cap * 2 : 64;
        EdMdBlock *b = realloc(m->blocks, sizeof *b * (size_t)cap);
        if (!b) return NULL;
        m->blocks = b;
        m->cap = cap;
    }
    EdMdBlock *b = &m->blocks[m->count++];
    *b = (EdMdBlock){ .kind = kind, .line = line, .lines = 1, .task = -1, .span = m->nspans };
    return b;
}

static void span_add(EdMd *m, const char *s, size_t n, uint8_t style, const char *url, int cell) {
    if (!n) return;
    if (m->nspans == m->scap) {
        int cap = m->scap ? m->scap * 2 : 128;
        EdMdSpan *v = realloc(m->spans, sizeof *v * (size_t)cap);
        if (!v) return;
        m->spans = v;
        m->scap = cap;
    }
    const char *t = keep(m, s, n);
    if (t) m->spans[m->nspans++] = (EdMdSpan){ t, url, style, cell };
}

/* ---- the text of a block ----------------------------------------------------------------------------------------- */

typedef struct Ref { char *name, *url; } Ref;
typedef struct Refs { Ref *v; int n; } Refs;

static bool space(char c) { return c == ' ' || c == '\t' || c == '\n' || !c; }
static bool punct(char c) { return (c > 32 && c < 48) || (c > 57 && c < 65) || (c > 90 && c < 97) || (c > 122 && c < 127); }
static bool word(char c) { return !space(c) && !punct(c); }
static char low(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

static const char *ref_find(const Refs *r, const char *s, size_t n) {
    for (int i = 0; i < r->n; i++) {
        size_t k = 0;
        while (k < n && r->v[i].name[k] && low(r->v[i].name[k]) == low(s[k])) k++;
        if (k == n && !r->v[i].name[k]) return r->v[i].url;
    }
    return NULL;
}

typedef struct Out { char *s; size_t n; } Out;     /* the text of the span that is made now; it has room for all */

typedef struct In { EdMd *m; const Refs *refs; int cell; int depth; } In;

static void flush(In *in, Out *o, uint8_t style, const char *url) {
    span_add(in->m, o->s, o->n, style, url, in->cell);
    o->n = 0;
}

/* The end of a run of c with n characters that can close, or NULL. Code is skipped. */
static const char *closer(EdMd *m, const char *s, const char *e, char c, int n) {
    const char *stop = e - s > LOOK ? s + LOOK : e;
    if (m->left < 0) return NULL;
    for (const char *p = s; p < stop;) {
        if (*p == '\\' && p + 1 < e) { p += 2; continue; }
        if (*p == '`') {
            int k = 0;
            while (p + k < stop && p[k] == '`') k++;
            const char *q = p + k;
            for (int run = 0; q < stop; q++) {
                run = *q == '`' ? run + 1 : 0;
                if (run == k && (q + 1 >= stop || q[1] != '`')) break;
            }
            p = q < stop ? q + 1 : p + k;
            continue;
        }
        if (*p == c) {
            int k = 0;
            while (p + k < e && p[k] == c) k++;
            bool can = p > s && !space(p[-1]) && (c != '_' || p + k >= e || !word(p[k]));
            if (can && (k == n || k == 3 || (k > n && n == 2))) { m->left -= (long)(p - s); return n == 1 && k == 3 ? p + 2 : p; }
            p += k;
            continue;
        }
        p++;
    }
    m->left -= (long)(stop - s);
    return NULL;
}

static void put_utf8(Out *o, unsigned long c) {
    if (!c || c > 0x10FFFF || (c >= 0xD800 && c < 0xE000)) c = 0xFFFD;
    if (c < 0x80) o->s[o->n++] = (char)c;
    else if (c < 0x800) { o->s[o->n++] = (char)(0xC0 | c >> 6); o->s[o->n++] = (char)(0x80 | (c & 63)); }
    else if (c < 0x10000) { o->s[o->n++] = (char)(0xE0 | c >> 12); o->s[o->n++] = (char)(0x80 | (c >> 6 & 63)); o->s[o->n++] = (char)(0x80 | (c & 63)); }
    else { o->s[o->n++] = (char)(0xF0 | c >> 18); o->s[o->n++] = (char)(0x80 | (c >> 12 & 63)); o->s[o->n++] = (char)(0x80 | (c >> 6 & 63)); o->s[o->n++] = (char)(0x80 | (c & 63)); }
}

/* "[...]" with brackets inside: the closing one, or NULL. */
static const char *bracket(EdMd *m, const char *s, const char *e) {
    int depth = 0;
    if (m->left < 0) return NULL;
    if (e - s > LOOK) e = s + LOOK;
    for (const char *p = s; p < e; p++) {
        if (*p == '\\') { p++; continue; }
        if (*p == '[') depth++;
        if (*p == ']' && --depth == 0) { m->left -= (long)(p - s); return p; }
    }
    m->left -= (long)(e - s);
    return NULL;
}

/* The address after "](": *end is after the ")". NULL: this is no link. */
static const char *address(EdMd *m, const char *s, const char *e, const char **end) {
    const char *p = s, *a, *b;
    int depth = 0;
    if (e - s > LOOK) e = s + LOOK;
    while (p < e && space(*p)) p++;
    if (p < e && *p == '<') {
        a = ++p;
        while (p < e && *p != '>' && *p != '\n') p++;
        if (p >= e || *p != '>') return NULL;
        b = p++;
    } else {
        a = p;
        while (p < e && !space(*p)) {
            if (*p == '(') depth++;
            if (*p == ')' && depth-- == 0) break;
            p++;
        }
        b = p;
    }
    while (p < e && space(*p)) p++;
    if (p < e && (*p == '"' || *p == '\'')) {          /* the title */
        char q = *p++;
        while (p < e && *p != q) p += *p == '\\' && p + 1 < e ? 2 : 1;
        p++;
        while (p < e && space(*p)) p++;
    }
    if (p >= e || *p != ')') return NULL;
    *end = p + 1;
    return keep(m, a, (size_t)(b - a));
}

static void inlines(In *in, const char *s, const char *e, uint8_t style, const char *url) {
    Out o = { malloc((size_t)(e - s) * 2 + 8), 0 };
    if (!o.s) return;
    bool deep = ++in->depth > DEEP;
    const char *all = s;
    for (const char *p = s; p < e;) {
        char c = *p;
        if (c == '\\' && p + 1 < e && punct(p[1])) { o.s[o.n++] = p[1]; p += 2; continue; }
        if (c == '\\' && p + 1 < e && p[1] == '\n') { o.s[o.n++] = '\n'; p += 2; continue; }
        if (c == '\n') {                                   /* two spaces before it: a line break; else a space */
            bool hard = o.n >= 2 && o.s[o.n - 1] == ' ' && o.s[o.n - 2] == ' ';
            while (o.n && o.s[o.n - 1] == ' ') o.n--;
            o.s[o.n++] = hard ? '\n' : ' ';
            p++;
            continue;
        }
        if (c == '`') {
            int k = 0;
            while (p + k < e && p[k] == '`') k++;
            const char *q = p + k;
            for (int run = 0; q < e && q - p < LOOK && in->m->left >= 0; q++) {
                run = *q == '`' ? run + 1 : 0;
                if (run == k && (q + 1 >= e || q[1] != '`')) break;
            }
            in->m->left -= (long)(q - p);
            if (q < e && q - p < LOOK && in->m->left >= 0) {
                const char *a = p + k, *b = q - k + 1;
                if (b - a > 2 && *a == ' ' && b[-1] == ' ') { a++; b--; }
                flush(in, &o, style, url);
                for (; a < b; a++) o.s[o.n++] = *a == '\n' ? ' ' : *a;
                flush(in, &o, style | ED_MD_MONO, url);
                p = q + 1;
            } else { while (k--) o.s[o.n++] = *p++; }
            continue;
        }
        if ((c == '*' || c == '_' || c == '~') && !deep) {
            int k = 0;
            while (p + k < e && p[k] == c) k++;
            bool open = p + k < e && !space(p[k]) && (c != '_' || p == all || !word(p[-1]));
            int n = c == '~' ? 2 : k >= 3 ? 3 : k;
            if (open && k <= 3 && !(c == '~' && k != 2)) {
                const char *q = closer(in->m, p + k, e, c, n == 3 ? 3 : n);
                if (q) {
                    flush(in, &o, style, url);
                    inlines(in, p + k, q, style | (c == '~' ? ED_MD_STRUCK : n == 3 ? ED_MD_BOLD | ED_MD_ITALIC : n == 2 ? ED_MD_BOLD : ED_MD_ITALIC), url);
                    p = q + n;
                    continue;
                }
            }
            while (k--) o.s[o.n++] = *p++;
            continue;
        }
        bool image = c == '!' && p + 1 < e && p[1] == '[';
        if ((c == '[' || image) && !deep && (image || !(style & ED_MD_LINK))) {
            const char *a = p + image, *b = bracket(in->m, a, e), *after = b ? b + 1 : NULL, *to = NULL;
            if (b && after < e && *after == '(') to = address(in->m, after + 1, e, &after);
            else if (b && after < e && *after == '[') {
                const char *b2 = bracket(in->m, after, e);
                if (b2) { to = b2 == after + 1 ? ref_find(in->refs, a + 1, (size_t)(b - a - 1)) : ref_find(in->refs, after + 1, (size_t)(b2 - after - 1)); after = b2 + 1; }
            } else if (b) to = ref_find(in->refs, a + 1, (size_t)(b - a - 1));
            if (to) {
                flush(in, &o, style, url);
                if (image) {
                    size_t n = (size_t)(b - a - 1);
                    if (n) span_add(in->m, a + 1, n, style | ED_MD_IMAGE, to, in->cell);
                    else span_add(in->m, "picture", 7, style | ED_MD_IMAGE, to, in->cell);
                } else inlines(in, a + 1, b, style | ED_MD_LINK, to);
                p = after;
                continue;
            }
        }
        if (c == '<') {
            const char *q = p + 1;
            while (q < e && *q != '>' && *q != '<' && q - p < LOOK) q++;
            in->m->left -= (long)(q - p);
            if (q < e && *q == '>' && q > p + 1 && !space(p[1])) {
                size_t n = (size_t)(q - p - 1);
                const char *colon = memchr(p + 1, ':', n), *at = memchr(p + 1, '@', n);
                bool letter = (p[1] | 32) >= 'a' && (p[1] | 32) <= 'z';
                if ((colon ? letter : at != NULL) && !memchr(p + 1, ' ', n) && p[1] != '/') {   /* "<10:30>" is text */
                    char *t = keep(in->m, p + 1, n), *u = t;
                    if (t && !colon) {
                        char *with = malloc(n + 8);
                        if (with) { memcpy(with, "mailto:", 7); memcpy(with + 7, t, n); u = keep(in->m, with, n + 7); }
                        free(with);
                    }
                    flush(in, &o, style, url);
                    span_add(in->m, p + 1, n, style | ED_MD_LINK, u, in->cell);
                    p = q + 1;
                    continue;
                } else if (n >= 2 && low(p[1]) == 'b' && low(p[2]) == 'r' && (n == 2 || !word(p[3]))) o.s[o.n++] = '\n';
                if (letter || p[1] == '/' || p[1] == '!') { p = q + 1; continue; }     /* a tag */
            }
        }
        if (c == '&') {
            static const struct { const char *name, *text; } ent[] = { { "amp;", "&" }, { "lt;", "<" }, { "gt;", ">" }, { "quot;", "\"" }, { "apos;", "'" },
                { "nbsp;", "\xC2\xA0" }, { "copy;", "\xC2\xA9" }, { "mdash;", "\xE2\x80\x94" }, { "ndash;", "\xE2\x80\x93" }, { "hellip;", "\xE2\x80\xA6" } };
            size_t left = (size_t)(e - p - 1), used = 0;
            for (int i = 0; i < (int)(sizeof ent / sizeof *ent) && !used; i++) {
                size_t n = strlen(ent[i].name);
                if (n > left || memcmp(p + 1, ent[i].name, n) != 0) continue;
                memcpy(o.s + o.n, ent[i].text, strlen(ent[i].text));
                o.n += strlen(ent[i].text);
                used = n + 1;
            }
            if (!used && left > 2 && p[1] == '#') {
                char num[12] = "", *end;
                bool hex = p[2] == 'x' || p[2] == 'X';
                const char *a = p + 2 + hex;
                size_t n = (size_t)(e - a) < 10 ? (size_t)(e - a) : 10;
                memcpy(num, a, n);
                unsigned long v = strtoul(num, &end, hex ? 16 : 10);
                if (end > num && *end == ';') { put_utf8(&o, v); used = (size_t)(a - p) + (size_t)(end - num) + 1; }
            }
            if (used) { p += used; continue; }
        }
        if (c == 'h' && !(style & ED_MD_LINK) && (p == all || !word(p[-1])) && e - p > 8 && (!memcmp(p, "http://", 7) || !memcmp(p, "https://", 8))) {
            const char *q = p;
            while (q < e && !space(*q) && *q != '<' && *q != '>' && *q != '"' && *q != '|') q++;
            while (q > p && strchr(".,:;!?'*_~", q[-1])) q--;
            if (q > p && q[-1] == ')' && !memchr(p, '(', (size_t)(q - p))) q--;
            flush(in, &o, style, url);
            span_add(in->m, p, (size_t)(q - p), style | ED_MD_LINK, keep(in->m, p, (size_t)(q - p)), in->cell);
            p = q;
            continue;
        }
        o.s[o.n++] = c;
        p++;
    }
    flush(in, &o, style, url);
    free(o.s);
    in->depth--;
}

/* ---- blocks ------------------------------------------------------------------------------------------------------ */

typedef struct Line { const char *s; int n; int quote; int col; } Line;    /* without its quotes and its indent */

static int indent_of(const char **s, int *n, int col) {
    int c = col;
    while (*n && (**s == ' ' || **s == '\t')) { c = **s == '\t' ? (c / 4 + 1) * 4 : c + 1; (*s)++; (*n)--; }
    return c;
}

static Line line_at(const EdText *t, int i) {
    Line l = { 0 };
    l.s = t->line(t->user, i, &l.n);
    if (l.n && l.s[l.n - 1] == '\r') l.n--;
    l.col = indent_of(&l.s, &l.n, 0);
    while (l.n && *l.s == '>' && l.quote < DEEP && l.col < 4) {
        l.quote++;
        l.s++;
        l.n--;
        if (l.n && *l.s == ' ') { l.s++; l.n--; }
        l.col = indent_of(&l.s, &l.n, 0);
    }
    return l;
}

static bool is_rule(const Line *l) {
    int k = 0;
    if (!l->n || !strchr("-*_", *l->s)) return false;
    for (int i = 0; i < l->n; i++) {
        if (l->s[i] == *l->s) k++;
        else if (l->s[i] != ' ' && l->s[i] != '\t') return false;
    }
    return k >= 3;
}
static int heading(const Line *l) {
    int k = 0;
    while (k < l->n && l->s[k] == '#') k++;
    return k >= 1 && k <= 6 && (k == l->n || l->s[k] == ' ' || l->s[k] == '\t') ? k : 0;
}
static int fence(const Line *l) {
    int k = 0;
    if (!l->n || (*l->s != '`' && *l->s != '~')) return 0;
    while (k < l->n && l->s[k] == *l->s) k++;
    if (k < 3 || (*l->s == '`' && memchr(l->s + k, '`', (size_t)(l->n - k)))) return 0;
    return k;
}
/* The bytes of the sign of a list item, or 0. */
static int item(const Line *l) {
    int k = 0;
    if (!l->n) return 0;
    if (strchr("-+*", *l->s)) k = 1;
    else {
        while (k < l->n && k < 9 && l->s[k] >= '0' && l->s[k] <= '9') k++;
        if (!k || k == l->n || (l->s[k] != '.' && l->s[k] != ')')) return 0;
        k++;
    }
    return k == l->n || l->s[k] == ' ' || l->s[k] == '\t' ? k : 0;
}
static bool html(const Line *l) { return l->n > 2 && *l->s == '<' && (l->s[1] == '!' || l->s[1] == '/' || ((l->s[1] | 32) >= 'a' && (l->s[1] | 32) <= 'z')); }

/* The row under the head of a table: |---|:--:|. The number of columns, or 0. */
static int table_bar(const Line *l) {
    int cols = 0, dash = 0;
    if (!memchr(l->s, '|', (size_t)l->n)) return 0;
    for (int i = 0; i <= l->n; i++) {
        char c = i < l->n ? l->s[i] : '|';
        if (c == '|') { if (dash) cols++; else if (i && i < l->n) return 0; dash = 0; }
        else if (c == '-') dash++;
        else if (c != ':' && c != ' ' && c != '\t') return 0;
    }
    return cols < 64 ? cols : 64;
}

static void table_row(EdMd *m, const Refs *refs, const Line *l, int i, int cols, bool head, int level) {
    EdMdBlock *b = block_add(m, ED_MD_ROW, i);
    if (!b) return;
    b->head = head;
    b->cells = cols;
    b->quote = l->quote;
    b->level = level;
    int at = m->count - 1, cell = 0;
    const char *p = l->s, *e = l->s + l->n;
    if (p < e && *p == '|') p++;
    for (const char *q = p; cell < cols && q <= e; q++) {
        if (q + 1 < e && *q == '\\') { q++; continue; }
        if (q < e && *q != '|') continue;
        const char *a = p, *z = q > e ? e : q;
        while (a < z && space(*a)) a++;
        while (z > a && space(z[-1])) z--;
        In in = { m, refs, cell, 0 };
        inlines(&in, a, z, 0, NULL);
        cell++;
        p = q + 1;
    }
    m->blocks[at].spans = m->nspans - m->blocks[at].span;
}

typedef struct Buf { char *s; size_t n, cap; } Buf;
static void buf_add(Buf *b, const char *s, size_t n, bool line) {
    if (b->n + n + 2 > b->cap) {
        size_t cap = (b->n + n + 2) * 2;
        char *p = realloc(b->s, cap);
        if (!p) return;
        b->s = p;
        b->cap = cap;
    }
    if (line) b->s[b->n++] = '\n';
    memcpy(b->s + b->n, s, n);
    b->n += n;
    b->s[b->n] = 0;
}

/* The end of a block with text: its spans. */
static void text_end(EdMd *m, const Refs *refs, int *open, Buf *b) {
    if (*open >= 0 && b->n) {
        In in = { m, refs, 0, 0 };
        m->blocks[*open].span = m->nspans;
        inlines(&in, b->s, b->s + b->n, 0, NULL);
        m->blocks[*open].spans = m->nspans - m->blocks[*open].span;
    }
    *open = -1;
    b->n = 0;
}

static bool ref_line(EdMd *m, const Line *l, const char **name, int *nn, const char **url, int *un) {
    if (l->n < 5 || *l->s != '[' || l->col > 3) return false;
    const char *e = l->s + l->n, *b = bracket(m, l->s, e);
    if (!b || b + 1 >= e || b[1] != ':' || b == l->s + 1) return false;
    const char *p = b + 2;
    while (p < e && space(*p)) p++;
    if (p < e && *p == '<') p++;
    *name = l->s + 1;
    *nn = (int)(b - l->s - 1);
    *url = p;
    while (p < e && !space(*p) && *p != '>') p++;
    *un = (int)(p - *url);
    return *un > 0;
}

void edmd_parse(EdMd *m, const EdText *t) {
    memset(m, 0, sizeof *m);
    m->left = 20L * 1000 * 1000;       /* a text that is made to be slow loses its styles, not the window */
    int all = t->count(t->user), lines = 0;
    Refs refs = { 0 };
    size_t size = 0;
    bool code = false;
    for (; lines < all; lines++) {      /* the addresses that have a name */
        Line l = line_at(t, lines);
        const char *name, *url;
        int nn, un;
        size += (size_t)l.n + 1;
        if (size > MOST_BYTES) break;
        if (fence(&l)) code = !code;
        if (code || !ref_line(m, &l, &name, &nn, &url, &un)) continue;
        Ref *v = realloc(refs.v, sizeof *v * (size_t)(refs.n + 1));
        if (!v) continue;
        refs.v = v;
        v[refs.n] = (Ref){ keep(m, name, (size_t)nn), keep(m, url, (size_t)un) };
        if (v[refs.n].name && v[refs.n].url && refs.n < 2000) refs.n++;
    }
    struct { int col, quote; } st[DEEP];
    int depth = 0, open = -1;           /* open: the block that takes more lines */
    bool blank = true;
    Buf b = { 0 };
    int start = 0;
    Line first = line_at(t, 0);
    if (all > 1 && first.n == 3 && !memcmp(first.s, "---", 3) && !first.quote)     /* the data at the top */
        for (int i = 1; i < lines && i < 200; i++) {
            Line l = line_at(t, i);
            if (l.n == 3 && !memcmp(l.s, "---", 3)) { start = i + 1; break; }
        }
    for (int i = start; i < lines; i++) {
        Line l = line_at(t, i);
        const char *x;
        int xn, k;
        if (!l.n) { text_end(m, &refs, &open, &b); blank = true; continue; }
        bool starts = heading(&l) || fence(&l) || is_rule(&l) || item(&l) || html(&l);
        if (open >= 0 && !blank && l.quote <= m->blocks[open].quote) {
            char c = *l.s;
            bool line = (c == '=' || c == '-') && m->blocks[open].kind == ED_MD_TEXT && l.col < 4;
            for (int j = 0; line && j < l.n; j++) if (l.s[j] != c && l.s[j] != ' ') line = false;
            if (line) {                 /* a heading with a line under it */
                m->blocks[open].kind = ED_MD_HEADING;
                m->blocks[open].level = c == '=' ? 1 : 2;
                m->blocks[open].lines = i + 1 - m->blocks[open].line;
                text_end(m, &refs, &open, &b);
                blank = true;
                continue;
            }
            if (!starts) {
                buf_add(&b, l.s, (size_t)l.n, true);
                m->blocks[open].lines = i + 1 - m->blocks[open].line;
                continue;
            }
        }
        text_end(m, &refs, &open, &b);
        blank = false;
        while (depth && (st[depth - 1].quote > l.quote || l.col < st[depth - 1].col)) depth--;
        int in = depth ? st[depth - 1].col : 0, level = depth;
        if (ref_line(m, &l, &x, &xn, &x, &xn)) { blank = true; continue; }
        if (is_rule(&l)) {
            EdMdBlock *q = block_add(m, ED_MD_RULE, i);
            if (q) { q->quote = l.quote; q->level = level; }
            blank = true;
            continue;
        }
        if ((k = heading(&l)) != 0) {
            EdMdBlock *q = block_add(m, ED_MD_HEADING, i);
            const char *a = l.s + k, *e = l.s + l.n;
            while (a < e && space(*a)) a++;
            while (e > a && space(e[-1])) e--;
            const char *z = e;
            while (z > a && z[-1] == '#') z--;
            if (z < e && (z == a || space(z[-1]))) { e = z; while (e > a && space(e[-1])) e--; }
            if (!q) continue;
            q->level = k;
            q->quote = l.quote;
            open = m->count - 1;
            buf_add(&b, a, (size_t)(e - a), false);
            text_end(m, &refs, &open, &b);
            blank = true;
            continue;
        }
        k = fence(&l);
        if (k || l.col >= in + 4) {     /* code: between fences, or with more indent */
            EdMdBlock *q = block_add(m, ED_MD_CODE, i);
            int at = m->count - 1, base = k ? l.col : in + 4, last = i;
            char mark = *l.s;
            if (!q) continue;
            q->level = level;
            q->quote = l.quote;
            for (int j = k ? i + 1 : i; j < lines; j++) {
                int n;
                Line c = line_at(t, j);
                if (k && fence(&c) >= k && *c.s == mark) { last = j; break; }
                if ((!k && c.n && c.col < base) || c.quote < l.quote) break;
                if (k || c.n) last = j;
                const char *raw = t->line(t->user, j, &n);
                if (n && raw[n - 1] == '\r') n--;
                for (int z = c.quote; z > 0 && n; ) { if (*raw == '>') z--; raw++; n--; }
                if (c.quote && n && *raw == ' ') { raw++; n--; }
                for (int z = 0; z < base && n && (*raw == ' ' || *raw == '\t'); ) { z = *raw == '\t' ? (z / 4 + 1) * 4 : z + 1; raw++; n--; }
                buf_add(&b, raw, (size_t)n, b.n > 0 || j > (k ? i + 1 : i));
            }
            while (!k && b.n && b.s[b.n - 1] == '\n') b.n--;
            m->blocks[at].code = keep(m, b.s ? b.s : "", b.n);
            m->blocks[at].lines = last + 1 - i;
            b.n = 0;
            i = last;
            blank = true;
            continue;
        }
        if ((k = item(&l)) != 0) {
            EdMdBlock *q = block_add(m, ED_MD_ITEM, i);
            if (!q) continue;
            q->level = depth;
            q->quote = l.quote;
            if (k == 1) snprintf(q->mark, sizeof q->mark, "\xE2\x80\xA2");
            else snprintf(q->mark, sizeof q->mark, "%.*s.", k - 1, l.s);
            const char *a = l.s + k;
            int n = l.n - k, col = indent_of(&a, &n, l.col + k);
            if (!n || col > l.col + k + 4) col = l.col + k + 1;
            if (n >= 3 && a[0] == '[' && a[2] == ']' && (n == 3 || a[3] == ' ')) {
                q->task = a[1] == 'x' || a[1] == 'X' ? 1 : a[1] == ' ' ? 0 : -1;
                if (q->task >= 0) { a += 3; n -= 3; if (n) { a++; n--; } }
            }
            if (depth < DEEP) { st[depth].col = col; st[depth++].quote = l.quote; }
            open = m->count - 1;
            buf_add(&b, a, (size_t)n, false);
            continue;
        }
        if (i + 1 < lines && memchr(l.s, '|', (size_t)l.n)) {
            Line bar = line_at(t, i + 1);
            int cols = bar.quote == l.quote ? table_bar(&bar) : 0;
            if (cols) {
                table_row(m, &refs, &l, i, cols, true, level);
                for (i += 2; i < lines; i++) {
                    Line r = line_at(t, i);
                    if (!r.n || r.quote != l.quote || !memchr(r.s, '|', (size_t)r.n)) break;
                    table_row(m, &refs, &r, i, cols, false, level);
                }
                i--;
                blank = true;
                continue;
            }
        }
        EdMdBlock *q = block_add(m, ED_MD_TEXT, i);
        if (!q) continue;
        q->level = level;
        q->quote = l.quote;
        open = m->count - 1;
        buf_add(&b, l.s, (size_t)l.n, false);
    }
    text_end(m, &refs, &open, &b);
    free(b.s);
    free(refs.v);
    int k = 0;                          /* a block that had only tags has nothing to show */
    for (int i = 0; i < m->count; i++)
        if (m->blocks[i].kind != ED_MD_TEXT || m->blocks[i].spans) m->blocks[k++] = m->blocks[i];
    m->count = k;
}
