/* edconfig.c: .editorconfig files (edconfig.h). */
#include "edconfig.h"
#include "../util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FILES_MAX 32
#define AT_MAX 4096                     /* characters of a path */
#define STEPS 20000                     /* a pattern with many stars stops here */

void edconfig_init(EdConfig *c) { *c = (EdConfig){ -1, -1, -1, -1, -1, false }; }

/* ---- patterns ---------------------------------------------------------------------------------------------------- */

static int char_len(const char *s) {
    unsigned char c = (unsigned char)*s;
    int n = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
    for (int i = 1; i < n; i++) if (((unsigned char)s[i] & 0xC0) != 0x80) return i;
    return n;
}

/* p: a pattern that ends at pe, then the text at `rest` (NULL: the end) that has its own end. */
typedef struct Rest { const char *p, *e; const struct Rest *next; } Rest;

static bool match(const char *p, const char *pe, const Rest *next, const char *s, int *steps) {
    while (*steps > 0) {
        (*steps)--;
        if (p == pe) {
            if (!next) return !*s;
            p = next->p;
            pe = next->e;
            next = next->next;
            continue;
        }
        /* two stars between two "/" can also be nothing: the files of the folder itself match too */
        if (*p == '/' && pe - p >= 4 && p[1] == '*' && p[2] == '*' && p[3] == '/' && match(p + 3, pe, next, s, steps)) return true;
        if (*p == '*') {
            bool deep = p + 1 < pe && p[1] == '*';
            p += deep ? 2 : 1;
            for (;; s += char_len(s)) {
                if (match(p, pe, next, s, steps)) return true;
                if (!*s || (!deep && *s == '/')) return false;
            }
        }
        if (*p == '?') {
            if (!*s || *s == '/') return false;
            s += char_len(s);
            p++;
            continue;
        }
        if (*p == '[') {
            const char *e = p + 1;
            bool no = e < pe && (*e == '!' || *e == '^'), hit = false, slash = false;
            if (no) e++;
            const char *first = e;
            while (e < pe && (*e != ']' || e == first)) {
                slash |= *e == '/';
                if (*e == '\\' && e + 1 < pe) e++;
                e++;
            }
            if (e < pe && !slash) {
                if (!*s || *s == '/') return false;
                int n = char_len(s);
                for (const char *q = first; q < e;) {
                    if (*q == '\\' && q + 1 < e) q++;
                    int k = char_len(q);
                    if (q + k < e && q[k] == '-' && q + k + 1 < e && k == 1 && n == 1) {
                        if (*s >= *q && *s <= q[2]) hit = true;
                        q += 3;
                        continue;
                    }
                    if (k == n && !memcmp(q, s, (size_t)n)) hit = true;
                    q += k;
                }
                if (hit == no) return false;
                s += n;
                p = e + 1;
                continue;
            }
        }
        if (*p == '{') {
            int depth = 0, commas = 0;
            const char *e = p;
            for (; e < pe; e++) {
                if (*e == '\\' && e + 1 < pe) { e++; continue; }
                if (*e == '{') depth++;
                else if (*e == '}' && --depth == 0) break;
                else if (*e == ',' && depth == 1) commas++;
            }
            if (e < pe) {
                Rest after = { e + 1, pe, next };
                long a, b;
                int used = 0;
                if (!commas && sscanf(p, "{%ld..%ld}%n", &a, &b, &used) == 2 && used == (int)(e + 1 - p)) {
                    char *end;
                    if (a > b) { long t = a; a = b; b = t; }
                    if (!((*s >= '0' && *s <= '9') || *s == '-' || *s == '+')) return false;
                    long v = strtol(s, &end, 10);
                    while (end > s) {           /* also fewer digits, for a pattern such as {1..9}0 */
                        if (v >= a && v <= b && match(after.p, after.e, next, end, steps)) return true;
                        end--;
                        v /= 10;
                    }
                    return false;
                }
                if (commas) {
                    depth = 0;
                    for (const char *q = p + 1, *from = q; q <= e; q++) {
                        if (*q == '\\' && q + 1 < e) { q++; continue; }
                        if (q == e || (*q == ',' && !depth)) {
                            if (match(from, q, &after, s, steps)) return true;
                            from = q + 1;
                        } else if (*q == '{') depth++;
                        else if (*q == '}') depth--;
                    }
                    return false;
                }
            }
        }
        if (*p == '\\' && p + 1 < pe) p++;
        if (*p != *s) return false;
        p++;
        s++;
    }
    return false;
}

bool edconfig_match(const char *pattern, const char *path) {
    int steps = STEPS;
    const char *e = pattern + strlen(pattern);
    if (*pattern == '/') pattern++;
    else if (!strchr(pattern, '/')) {   /* a name in any folder */
        const char *leaf = strrchr(path, '/');
        if (leaf) path = leaf + 1;
    }
    if (!strncmp(pattern, "**/", 3) && match(pattern + 3, e, NULL, path, &steps)) return true;   /* no folder */
    return match(pattern, e, NULL, path, &steps);
}

/* ---- one file ---------------------------------------------------------------------------------------------------- */

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

static void value(EdConfig *c, const char *k, const char *v) {
    bool yes = !strcmp(v, "true"), no = !strcmp(v, "false"), unset = !strcmp(v, "unset");
    int n = atoi(v);
    if (n < 1 || n > 32) n = -1;
    if (!strcmp(k, "indent_style")) c->tabs = !strcmp(v, "tab") ? 1 : !strcmp(v, "space") ? 0 : unset ? -1 : c->tabs;
    else if (!strcmp(k, "indent_size")) {
        c->size_is_tab = !strcmp(v, "tab");
        if (c->size_is_tab || unset || n > 0) c->size = n;
    } else if (!strcmp(k, "tab_width")) { if (unset || n > 0) c->tab_width = n; }
    else if (!strcmp(k, "trim_trailing_whitespace")) c->trim = yes ? 1 : no ? 0 : unset ? -1 : c->trim;
    else if (!strcmp(k, "insert_final_newline")) c->final_newline = yes ? 1 : no ? 0 : unset ? -1 : c->final_newline;
}

bool edconfig_apply(EdConfig *c, const char *text, const char *path) {
    bool root = false, top = true, on = false;
    char line[1100];
    while (*text) {
        size_t n = strcspn(text, "\r\n"), k = n;
        const char *s = text;
        text += n;
        while (*text == '\r' || *text == '\n') text++;
        while (k && (*s == ' ' || *s == '\t')) { s++; k--; }
        while (k && (s[k - 1] == ' ' || s[k - 1] == '\t')) k--;
        if (!k || *s == '#' || *s == ';' || k >= sizeof line) continue;
        memcpy(line, s, k);
        line[k] = 0;
        if (*line == '[') {
            char *e = strrchr(line, ']');
            top = false;
            on = false;
            if (!e) continue;
            *e = 0;
            on = edconfig_match(line + 1, path);
            continue;
        }
        char *eq = strchr(line, '=');
        if (!eq || (!top && !on)) continue;
        char *ke = eq, *v = eq + 1;
        while (ke > line && (ke[-1] == ' ' || ke[-1] == '\t')) ke--;
        *ke = 0;
        while (*v == ' ' || *v == '\t') v++;
        for (char *p = line; *p; p++) *p = lower(*p);
        for (char *p = v; *p; p++) *p = lower(*p);
        if (top) { if (!strcmp(line, "root")) root = !strcmp(v, "true"); }
        else value(c, line, v);
    }
    return root;
}

/* ---- the files of a document ------------------------------------------------------------------------------------- */

void edconfig_read(const PlatChar *path, EdConfig *c, PlatAtomic *cancel) {
    struct { char *text; size_t from; } f[FILES_MAX];
    int n = 0;
    PlatChar at[AT_MAX];
    edconfig_init(c);
    size_t len = wcslen(path);
    if (len + 16 >= AT_MAX) return;
    wmemcpy(at, path, len + 1);
    for (;;) {                          /* from the folder of the document up */
        const PlatChar *leaf = path_leaf(at);
        size_t k = (size_t)(leaf - at);
        if (!k || n == FILES_MAX || (cancel && plat_atomic_get(cancel))) break;
        wmemcpy(at + k, L".editorconfig", 14);
        EdLoad *l = plat_attrs(at) != PLAT_ATTR_INVALID ? edload_read(at, 0, cancel) : NULL;
        bool root = false;
        if (l && l->text && l->info.kind == ED_KIND_TEXT && l->len < 256 * 1024) {
            EdConfig none;
            f[n].text = l->text;
            f[n].from = k;
            l->text = NULL;
            root = edconfig_apply(&none, f[n++].text, "");
        }
        edload_free(l);
        at[k - 1] = 0;                  /* without the separator: the next leaf is this folder */
        if (root) break;
    }
    while (n--) {                       /* the nearest file has the last word */
        char *rel = malloc((len + 1) * 4);
        if (rel) {
            u8_from_w(rel, (int)((len + 1) * 4), path + f[n].from, -1);
            for (char *p = rel; *p; p++) if (*p == (char)PLAT_SEPC) *p = '/';
            edconfig_apply(c, f[n].text, rel);
        }
        free(rel);
        free(f[n].text);
    }
}

EdIndent edconfig_indent(const EdConfig *c, EdIndent now) {
    int tab = c->tab_width > 0 ? c->tab_width : c->size > 0 ? c->size : 0;
    if (c->tabs >= 0) now.tabs = c->tabs == 1;
    int w = now.tabs || c->size_is_tab ? tab : c->size;
    if (w > 0) now.width = w;
    return now;
}
