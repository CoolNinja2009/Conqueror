/* edlsp_read.c: the parts of the answers of a language server (edlsp.h). Pure functions. */
#include "edlsp.h"
#include "../util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- places ----------------------------------------------------------------------------------------------------- */

static int seq_len(unsigned char c) { return c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4; }

int edlsp_units(const char *line, int len, int bytes, bool utf8) {
    if (bytes > len) bytes = len;
    if (utf8) return bytes < 0 ? 0 : bytes;
    int u = 0;
    for (int i = 0; i < bytes;) {
        int k = seq_len((unsigned char)line[i]);
        u += k == 4 ? 2 : 1;
        i += k;
    }
    return u;
}

int edlsp_bytes(const char *line, int len, int units, bool utf8) {
    if (units <= 0) return 0;
    if (utf8) {
        if (units >= len) return len;
        while (units > 0 && ((unsigned char)line[units] & 0xC0) == 0x80) units--;   /* never in a character */
        return units;
    }
    int i = 0;
    for (int u = 0; i < len && u < units;) {
        int k = seq_len((unsigned char)line[i]);
        u += k == 4 ? 2 : 1;
        i += k;
    }
    return i > len ? len : i;
}

static bool range_of(const JsonNode *n, EdLspRange *r) {
    const JsonNode *a = json_get(n, "start"), *b = json_get(n, "end");
    if (!a || !b) return false;
    double v[4] = { json_get_num(a, "line", -1), json_get_num(a, "character", -1), json_get_num(b, "line", -1), json_get_num(b, "character", -1) };
    for (int i = 0; i < 4; i++) {
        if (v[i] < 0) return false;
        if (v[i] > 1e9) v[i] = 1e9;   /* some servers send the largest number for "the end of the line" */
    }
    *r = (EdLspRange){ (int)v[0], (int)v[1], (int)v[2], (int)v[3] };
    return r->line < r->end_line || (r->line == r->end_line && r->col <= r->end_col);
}

/* ---- edits ------------------------------------------------------------------------------------------------------ */

void edlsp_edits_free(EdLspEdit *e, int n) {
    for (int i = 0; e && i < n; i++) free(e[i].text);
    free(e);
}

static char *dup_lf(const char *s) {   /* the documents have "\n" only */
    char *o = malloc(strlen(s) + 1), *q = o;
    if (!o) return NULL;
    for (; *s; s++) if (*s != '\r' || s[1] != '\n') *q++ = *s == '\r' ? '\n' : *s;
    *q = 0;
    return o;
}

static int before(int al, int ac, int bl, int bc) { return al != bl ? al - bl : ac - bc; }

/* A stable sort: inserts at one place keep their order. */
static void sort_edits(EdLspEdit *v, EdLspEdit *tmp, int n) {
    if (n < 2) return;
    int m = n / 2, i = 0, j = m, k = 0;
    sort_edits(v, tmp, m);
    sort_edits(v + m, tmp, n - m);
    if (before(v[m - 1].at.line, v[m - 1].at.col, v[m].at.line, v[m].at.col) <= 0) return;
    while (i < m && j < n) tmp[k++] = before(v[j].at.line, v[j].at.col, v[i].at.line, v[i].at.col) < 0 ? v[j++] : v[i++];
    while (i < m) tmp[k++] = v[i++];
    memcpy(v, tmp, sizeof *v * (size_t)k);      /* the rest is in its place */
}

int edlsp_edits(const JsonNode *list, EdLspEdit **out) {
    *out = NULL;
    if (!list || list->type != JSON_ARRAY || !list->count) return 0;
    EdLspEdit *v = calloc((size_t)list->count, sizeof *v);
    if (!v) return -1;
    int n = 0;
    for (const JsonNode *c = list->child; c; c = c->next) {
        EdLspEdit e = { 0 };
        const char *text = json_get_str(c, "newText");
        if (!text || !range_of(json_get(c, "range"), &e.at) || !(e.text = dup_lf(text))) { edlsp_edits_free(v, n); return -1; }
        v[n++] = e;
    }
    EdLspEdit *tmp = malloc(sizeof *tmp * (size_t)(n ? n : 1));
    if (!tmp) { edlsp_edits_free(v, n); return -1; }
    sort_edits(v, tmp, n);
    free(tmp);
    for (int i = 1; i < n; i++)
        if (before(v[i - 1].at.end_line, v[i - 1].at.end_col, v[i].at.line, v[i].at.col) > 0) { edlsp_edits_free(v, n); return -1; }
    *out = v;
    return n;
}

char *edlsp_apply(const char *text, size_t len, const EdLspEdit *e, int n, bool utf8, size_t *out_len) {
    size_t cap = len + 1;
    for (int i = 0; i < n; i++) cap += strlen(e[i].text);
    char *o = malloc(cap);
    if (!o) return NULL;
    size_t k = 0, at = 0, from = 0;     /* from: what is not copied yet; at: the start of the line `line` */
    int line = 0;
    for (int i = 0; i < n; i++) {
        size_t p[2];
        for (int s = 0; s < 2; s++) {
            int want = s ? e[i].at.end_line : e[i].at.line, col = s ? e[i].at.end_col : e[i].at.col;
            while (line < want) {
                const char *nl = memchr(text + at, '\n', len - at);
                if (!nl) break;
                at = (size_t)(nl - text) + 1;
                line++;
            }
            if (line < want) {          /* one line after the last is the end of the text */
                if (want > line + 1 && !s) { free(o); return NULL; }
                p[s] = len;
                continue;
            }
            const char *nl = memchr(text + at, '\n', len - at);
            size_t ll = nl ? (size_t)(nl - text) - at : len - at;
            p[s] = at + (size_t)edlsp_bytes(text + at, (int)ll, col, utf8);
        }
        if (p[0] < from || p[1] < p[0]) { free(o); return NULL; }
        memcpy(o + k, text + from, p[0] - from);
        k += p[0] - from;
        size_t t = strlen(e[i].text);
        memcpy(o + k, e[i].text, t);
        k += t;
        from = p[1];
    }
    memcpy(o + k, text + from, len - from);
    k += len - from;
    o[k] = 0;
    if (out_len) *out_len = k;
    return o;
}

/* ---- completion ------------------------------------------------------------------------------------------------- */

static const char *kind_name(int k) {
    static const char *const names[] = { "", "", "method", "function", "constructor", "field", "variable", "class", "interface", "module",
        "property", "unit", "value", "enum", "keyword", "snippet", "color", "file", "reference", "folder", "enum value", "constant", "struct",
        "event", "operator", "type" };
    return k > 0 && k < countof(names) ? names[k] : "";
}

/* A snippet without its places: "f(${1:int a}, $2)$0" gives "f(int a, )". */
static char *plain_snippet(const char *s) {
    char *o = malloc(strlen(s) + 1), *q = o;
    int depth = 0;
    if (!o) return NULL;
    while (*s) {
        if (*s == '\\' && s[1]) { *q++ = s[1]; s += 2; continue; }
        if (*s == '$' && s[1] == '{') {
            const char *p = s + 2;
            while (*p && *p != ':' && *p != '}' && *p != '|') p++;
            if (*p == ':') { depth++; s = p + 1; continue; }
            if (*p == '|') {            /* the first choice */
                for (p++; *p && *p != ',' && *p != '|'; p++) *q++ = *p;
                while (*p && *p != '}') p++;
            }
            s = *p ? p + 1 : p;
            continue;
        }
        if (*s == '$' && s[1] >= '0' && s[1] <= '9') { s++; while (*s >= '0' && *s <= '9') s++; continue; }
        if (*s == '}' && depth) { depth--; s++; continue; }
        *q++ = *s++;
    }
    *q = 0;
    return o;
}

typedef struct Sort { const char *key; int i; } Sort;
static int by_key(const void *a, const void *b) {
    const Sort *x = a, *y = b;
    int c = strcmp(x->key, y->key);
    return c ? c : x->i - y->i;
}

int edlsp_items(const JsonNode *r, EdLspItem **out, int max, bool *incomplete) {
    *out = NULL;
    if (incomplete) *incomplete = false;
    const JsonNode *list = r && r->type == JSON_OBJECT ? json_get(r, "items") : r, *defaults = NULL;
    if (r && r->type == JSON_OBJECT) {
        const JsonNode *inc = json_get(r, "isIncomplete");
        if (incomplete) *incomplete = inc && inc->type == JSON_TRUE;
        defaults = json_get(r, "itemDefaults");
    }
    if (!list || list->type != JSON_ARRAY || !list->count) return 0;
    Sort *order = calloc((size_t)list->count, sizeof *order);
    const JsonNode **node = calloc((size_t)list->count, sizeof *node);
    EdLspItem *v = calloc((size_t)(list->count < max ? list->count : max), sizeof *v);
    if (!order || !node || !v) { free(order); free((void *)node); free(v); return 0; }
    int n = 0;
    for (const JsonNode *c = list->child; c; c = c->next) {
        const char *label = json_get_str(c, "label"), *sort = json_get_str(c, "sortText");
        if (!label || !label[0]) continue;
        node[n] = c;
        order[n] = (Sort){ sort ? sort : label, n };
        n++;
    }
    qsort(order, (size_t)n, sizeof *order, by_key);
    int k = 0;
    for (int i = 0; i < n && k < max; i++) {
        const JsonNode *c = node[order[i].i], *edit = json_get(c, "textEdit");
        EdLspItem *t = &v[k];
        const char *label = json_get_str(c, "label"), *text = NULL, *s;
        while (*label == ' ' || ((unsigned char)*label == 0xE2 && label[1] && label[2])) label += *label == ' ' ? 1 : 3;   /* clangd: a mark before the name */
        const JsonNode *range = json_get(edit, "range");
        if (!range) range = json_get(edit, "insert");
        if (edit) text = json_get_str(edit, "newText");
        if (!edit && json_get(defaults, "editRange")) {
            const JsonNode *er = json_get(defaults, "editRange");
            range = json_get(er, "insert") ? json_get(er, "insert") : er;
            text = json_get_str(c, "textEditText");
        }
        t->ranged = range_of(range, &t->at);
        if (!text) text = json_get_str(c, "insertText");
        t->label = _strdup(label);
        s = json_get_str(c, "filterText");
        t->filter = _strdup(s ? s : label);
        if (text) t->insert = (int)json_get_num(c, "insertTextFormat", 1) == 2 ? plain_snippet(text) : dup_lf(text);
        s = json_get_str(c, "detail");
        if (!s || !s[0]) s = json_get_str(json_get(c, "labelDetails"), "detail");
        if (!s || !s[0]) s = kind_name((int)json_get_num(c, "kind", 0));
        if (s[0]) t->detail = _strdup(s);
        if (t->detail) for (char *p = t->detail; *p; p++) if (*p == '\n' || *p == '\r' || *p == '\t') *p = ' ';
        t->more_count = edlsp_edits(json_get(c, "additionalTextEdits"), &t->more);
        t->order = k;
        if (!t->label || !t->filter || t->more_count < 0) {
            free(t->label);
            free(t->filter);
            free(t->detail);
            free(t->insert);
            memset(t, 0, sizeof *t);
            continue;
        }
        k++;
    }
    free(order);
    free((void *)node);
    *out = v;
    return k;
}

void edlsp_items_free(EdLspItem *v, int n) {
    for (int i = 0; v && i < n; i++) {
        free(v[i].label);
        free(v[i].filter);
        free(v[i].detail);
        free(v[i].insert);
        edlsp_edits_free(v[i].more, v[i].more_count);
    }
    free(v);
}

/* ---- locations -------------------------------------------------------------------------------------------------- */

int edlsp_places(const JsonNode *r, EdLspPlace **out, int max) {
    *out = NULL;
    if (!r || (r->type != JSON_ARRAY && r->type != JSON_OBJECT)) return 0;
    int count = r->type == JSON_ARRAY ? r->count : 1, n = 0;
    if (count > max) count = max;
    EdLspPlace *v = calloc((size_t)(count ? count : 1), sizeof *v);
    if (!v) return 0;
    for (const JsonNode *c = r->type == JSON_ARRAY ? r->child : r; c && n < count; c = r->type == JSON_ARRAY ? c->next : NULL) {
        const char *uri = json_get_str(c, "uri");
        const JsonNode *range = json_get(c, "range");
        if (!uri) {                     /* a LocationLink */
            uri = json_get_str(c, "targetUri");
            range = json_get(c, "targetSelectionRange");
            if (!range) range = json_get(c, "targetRange");
        }
        if (!range_of(range, &v[n].at)) continue;
        v[n].path = edlsp_path(uri);
        if (v[n].path) n++;
    }
    *out = v;
    return n;
}

void edlsp_places_free(EdLspPlace *v, int n) {
    for (int i = 0; v && i < n; i++) free(v[i].path);
    free(v);
}

/* ---- a change of the workspace ---------------------------------------------------------------------------------- */

void edlsp_files_free(EdLspFile *v, int n) {
    for (int i = 0; v && i < n; i++) { free(v[i].path); edlsp_edits_free(v[i].edits, v[i].count); }
    free(v);
}

int edlsp_files(const JsonNode *r, EdLspFile **out) {
    *out = NULL;
    const JsonNode *docs = json_get(r, "documentChanges"), *map = json_get(r, "changes");
    const JsonNode *list = docs && docs->count ? docs : map;
    if (!list || !list->count) return 0;
    EdLspFile *v = calloc((size_t)list->count, sizeof *v);
    if (!v) return -1;
    int n = 0;
    for (const JsonNode *c = list->child; c; c = c->next) {
        const JsonNode *doc = list == docs ? json_get(c, "textDocument") : NULL;
        const char *uri = list == docs ? json_get_str(doc, "uri") : c->key;
        EdLspFile *f = &v[n];
        if (list == docs && json_get_str(c, "kind")) { edlsp_files_free(v, n); return -1; }
        f->path = edlsp_path(uri);
        f->version = (int)json_get_num(doc, "version", -1);
        f->count = f->path ? edlsp_edits(list == docs ? json_get(c, "edits") : c, &f->edits) : -1;
        if (f->count < 0) { f->count = 0; edlsp_files_free(v, n + 1); return -1; }
        for (int i = 0; i < n; i++)     /* one file two times: the places of the second would be wrong */
            if (!plat_path_cmp(v[i].path, f->path)) { edlsp_files_free(v, n + 1); return -1; }
        if (f->count) n++;
        else { free(f->path); f->path = NULL; }
    }
    *out = v;
    return n;
}

/* ---- diagnostics ------------------------------------------------------------------------------------------------ */

int edlsp_notes(const JsonNode *params, EdLspNote **out, int max, PlatChar **path, int *version) {
    *out = NULL;
    *path = edlsp_path(json_get_str(params, "uri"));
    *version = (int)json_get_num(params, "version", -1);
    const JsonNode *list = json_get(params, "diagnostics");
    if (!list || list->type != JSON_ARRAY || !list->count) return 0;
    EdLspNote *v = calloc((size_t)(list->count < max ? list->count : max), sizeof *v);
    if (!v) return 0;
    int n = 0;
    for (const JsonNode *c = list->child; c; c = c->next) {
        EdLspNote e = { .severity = (int)json_get_num(c, "severity", 1) };
        const char *s = json_get_str(c, "message");
        if (!s || !range_of(json_get(c, "range"), &e.at)) continue;
        if (e.severity < 1 || e.severity > 4) e.severity = 1;
        if (n == max) {                 /* full: an error takes the place of the last note that is less */
            int low = -1;
            for (int i = 0; e.severity == 1 && i < n; i++) if (v[i].severity > 1) low = i;
            if (low < 0) continue;
            free(v[low].text);
            memmove(v + low, v + low + 1, sizeof *v * (size_t)(n - low - 1));
            n--;
        }
        if (!(e.text = dup_lf(s))) continue;
        int k = n++;
        while (k > 0 && before(e.at.line, e.at.col, v[k - 1].at.line, v[k - 1].at.col) < 0) { v[k] = v[k - 1]; k--; }
        v[k] = e;
    }
    *out = v;
    return n;
}

void edlsp_notes_free(EdLspNote *v, int n) {
    for (int i = 0; v && i < n; i++) free(v[i].text);
    free(v);
}

/* ---- hover ------------------------------------------------------------------------------------------------------ */

/* "[text](url)" starts at p. Other brackets are text ("int[]"). */
static bool link_at(const char *p, const char *end) {
    int deep = 0;
    for (; p < end; p++) {
        if (*p == '[') deep++;
        else if (*p == ']' && --deep == 0) return p + 1 < end && p[1] == '(';
    }
    return false;
}

static void hover_text(const char *s, bool markdown, char *out, int cap, int *n) {
    bool fence = false;
    while (*s && *n < cap - 2) {
        const char *e = strchr(s, '\n');
        int len = e ? (int)(e - s) : (int)strlen(s);
        while (len && (s[len - 1] == '\r' || s[len - 1] == ' ')) len--;
        bool skip = false;
        if (markdown) {
            int a = 0;
            while (a < len && s[a] == ' ') a++;
            if (len - a >= 3 && !strncmp(s + a, "```", 3)) { fence = !fence; skip = true; }
            else if (!fence && len - a >= 3 && (!strncmp(s + a, "---", 3) || !strncmp(s + a, "***", 3))) skip = true;
        }
        if (!skip && !(len == 0 && (*n == 0 || (*n > 1 && out[*n - 1] == '\n' && out[*n - 2] == '\n')))) {
            const char *p = s, *end = s + len;
            if (markdown && !fence) while (p < end && *p == '#') p++;
            if (p > s) while (p < end && *p == ' ') p++;
            bool code = false;
            int links = 0;
            for (; p < end && *n < cap - 2; p++) {
                if (markdown && !fence && *p == '`') { code = !code; continue; }
                if (markdown && !fence && !code) {   /* the text of `code` stays as it is */
                    if (*p == '\\' && p + 1 < end) { out[(*n)++] = *++p; continue; }
                    if ((*p == '*' && p + 1 < end && p[1] == '*') || (*p == '*' && p > s && p[-1] == '*')) continue;
                    if (*p == '[' && link_at(p, end)) { links++; continue; }
                    if (*p == ']' && links && p + 1 < end && p[1] == '(') {   /* a link: its text only */
                        links--;
                        while (p < end && *p != ')') p++;
                        continue;
                    }
                }
                out[(*n)++] = *p;
            }
            out[(*n)++] = '\n';
        }
        if (!e) break;
        s = e + 1;
    }
}

void edlsp_hover(const JsonNode *r, char *out, int cap) {
    const JsonNode *c = json_get(r, "contents");
    int n = 0;
    out[0] = 0;
    if (!c || cap < 4) return;
    for (const JsonNode *p = c->type == JSON_ARRAY ? c->child : c; p; p = c->type == JSON_ARRAY ? p->next : NULL) {
        const char *s = p->type == JSON_STRING ? p->string : json_get_str(p, "value"), *kind = json_get_str(p, "kind");
        if (s) hover_text(s, p->type == JSON_STRING || (kind && !strcmp(kind, "markdown")), out, cap, &n);
    }
    while (n && (out[n - 1] == '\n' || out[n - 1] == ' ')) n--;
    int q = n;                          /* a cut character at the end goes, a complete one stays */
    while (q && n - q < 4 && ((unsigned char)out[q - 1] & 0xC0) == 0x80) q--;
    if (q && (unsigned char)out[q - 1] >= 0xC0 && q - 1 + seq_len((unsigned char)out[q - 1]) > n) n = q - 1;
    out[n] = 0;
}
