/* json.c: see json.h. A recursive reader. Each node and each string has its own allocation. */
#include "json.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define MAX_DEPTH 64

typedef struct Reader {
    const char *p, *end;
    int depth;
} Reader;

static void skip_space(Reader *r) {
    while (r->p < r->end && (*r->p == ' ' || *r->p == '\t' || *r->p == '\n' || *r->p == '\r')) r->p++;
}

static bool literal(Reader *r, const char *word) {
    size_t n = strlen(word);
    if ((size_t)(r->end - r->p) < n || memcmp(r->p, word, n)) return false;
    r->p += n;
    return true;
}

static int hex4(const char *p) {
    int v = 0;
    for (int i = 0; i < 4; i++) {
        char c = p[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= c - '0';
        else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
        else return -1;
    }
    return v;
}

static size_t put_utf8(char *o, uint32_t c) {
    if (c < 0x80) { o[0] = (char)c; return 1; }
    if (c < 0x800) { o[0] = (char)(0xC0 | c >> 6); o[1] = (char)(0x80 | (c & 0x3F)); return 2; }
    if (c < 0x10000) {
        o[0] = (char)(0xE0 | c >> 12); o[1] = (char)(0x80 | (c >> 6 & 0x3F)); o[2] = (char)(0x80 | (c & 0x3F));
        return 3;
    }
    o[0] = (char)(0xF0 | c >> 18); o[1] = (char)(0x80 | (c >> 12 & 0x3F));
    o[2] = (char)(0x80 | (c >> 6 & 0x3F)); o[3] = (char)(0x80 | (c & 0x3F));
    return 4;
}

/* A string at r->p (on its opening quote). The decoded text is never longer than the source text. */
static char *read_string(Reader *r, size_t *len_out) {
    if (r->p >= r->end || *r->p != '"') return NULL;
    const char *s = ++r->p;
    while (r->p < r->end && *r->p != '"') {
        if ((unsigned char)*r->p < 0x20) return NULL;
        if (*r->p == '\\') r->p++;
        r->p++;
    }
    if (r->p >= r->end) return NULL;
    const char *e = r->p++;
    char *out = malloc((size_t)(e - s) + 1), *o = out;
    if (!out) return NULL;
    while (s < e) {
        if (*s != '\\') { *o++ = *s++; continue; }
        s++;
        switch (*s++) {
            case '"': *o++ = '"'; break;
            case '\\': *o++ = '\\'; break;
            case '/': *o++ = '/'; break;
            case 'b': *o++ = '\b'; break;
            case 'f': *o++ = '\f'; break;
            case 'n': *o++ = '\n'; break;
            case 'r': *o++ = '\r'; break;
            case 't': *o++ = '\t'; break;
            case 'u': {
                int c = e - s >= 4 ? hex4(s) : -1;
                if (c < 0) { free(out); return NULL; }
                s += 4;
                uint32_t cp = (uint32_t)c;
                if (cp >= 0xD800 && cp < 0xDC00 && e - s >= 6 && s[0] == '\\' && s[1] == 'u') {
                    int lo = hex4(s + 2);
                    if (lo >= 0xDC00 && lo < 0xE000) {
                        cp = 0x10000 + ((cp - 0xD800) << 10) + ((uint32_t)lo - 0xDC00);
                        s += 6;
                    }
                }
                if (cp >= 0xD800 && cp < 0xE000) cp = 0xFFFD;   /* a lone surrogate */
                o += put_utf8(o, cp);   /* 6 source bytes give 3 at most, 12 give 4 */
                break;
            }
            default: free(out); return NULL;
        }
    }
    *o = 0;
    if (len_out) *len_out = (size_t)(o - out);
    return out;
}

static JsonNode *read_value(Reader *r);

static JsonNode *node(JsonType t) {
    JsonNode *n = calloc(1, sizeof *n);
    if (n) n->type = t;
    return n;
}

static JsonNode *read_container(Reader *r, bool object) {
    if (++r->depth > MAX_DEPTH) return NULL;
    JsonNode *n = node(object ? JSON_OBJECT : JSON_ARRAY), **tail = n ? &n->child : NULL;
    if (!n) return NULL;
    r->p++;   /* [ or { */
    skip_space(r);
    char close = object ? '}' : ']';
    if (r->p < r->end && *r->p == close) { r->p++; r->depth--; return n; }
    for (;;) {
        char *key = NULL;
        if (object) {
            skip_space(r);
            key = read_string(r, NULL);
            skip_space(r);
            if (!key || r->p >= r->end || *r->p != ':') { free(key); json_free(n); return NULL; }
            r->p++;
        }
        JsonNode *item = read_value(r);
        if (!item) { free(key); json_free(n); return NULL; }
        item->key = key;
        *tail = item;
        tail = &item->next;
        n->count++;
        skip_space(r);
        if (r->p < r->end && *r->p == ',') { r->p++; continue; }
        if (r->p < r->end && *r->p == close) { r->p++; r->depth--; return n; }
        json_free(n);
        return NULL;
    }
}

static JsonNode *read_number(Reader *r) {
    const char *s = r->p;
    if (r->p < r->end && *r->p == '-') r->p++;
    if (r->p >= r->end || *r->p < '0' || *r->p > '9') return NULL;
    while (r->p < r->end && ((*r->p >= '0' && *r->p <= '9') || *r->p == '.' || *r->p == 'e' || *r->p == 'E' ||
                             *r->p == '+' || *r->p == '-'))
        r->p++;
    char buf[64];
    size_t n = (size_t)(r->p - s);
    if (n >= sizeof buf) return NULL;
    memcpy(buf, s, n);
    buf[n] = 0;
    char *end;
    double v = strtod(buf, &end);
    if (*end) return NULL;
    JsonNode *nd = node(JSON_NUMBER);
    if (nd) nd->number = v;
    return nd;
}

static JsonNode *read_value(Reader *r) {
    skip_space(r);
    if (r->p >= r->end) return NULL;
    switch (*r->p) {
        case '{': return read_container(r, true);
        case '[': return read_container(r, false);
        case '"': {
            size_t len = 0;
            char *s = read_string(r, &len);
            JsonNode *n = s ? node(JSON_STRING) : NULL;
            if (n) { n->string = s; n->length = len; }
            else free(s);
            return n;
        }
        case 't': return literal(r, "true") ? node(JSON_TRUE) : NULL;
        case 'f': return literal(r, "false") ? node(JSON_FALSE) : NULL;
        case 'n': return literal(r, "null") ? node(JSON_NULL) : NULL;
        default: return read_number(r);
    }
}

JsonNode *json_parse(const char *text, size_t len) {
    if (!text) return NULL;
    Reader r = { text, text + len, 0 };
    if (len >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF)
        r.p += 3;   /* a UTF-8 byte order mark */
    JsonNode *n = read_value(&r);
    skip_space(&r);
    if (n && r.p != r.end) { json_free(n); return NULL; }
    return n;
}

/* A text can be a password or a recovery key, so no text stays in the free memory. */
static void wipe(char *s, size_t n) {
    volatile char *v = s;
    while (v && n--) *v++ = 0;
}

void json_free(JsonNode *n) {
    while (n) {
        JsonNode *next = n->next;
        json_free(n->child);
        wipe(n->string, n->length);
        free(n->string);
        free(n->key);
        free(n);
        n = next;
    }
}

const JsonNode *json_get(const JsonNode *o, const char *key) {
    if (!o || o->type != JSON_OBJECT) return NULL;
    for (const JsonNode *c = o->child; c; c = c->next)
        if (c->key && !strcmp(c->key, key)) return c;
    return NULL;
}

const JsonNode *json_at(const JsonNode *a, int index) {
    if (!a || a->type != JSON_ARRAY || index < 0) return NULL;
    const JsonNode *c = a->child;
    while (c && index--) c = c->next;
    return c;
}

const char *json_str(const JsonNode *n) { return n && n->type == JSON_STRING ? n->string : NULL; }
const char *json_get_str(const JsonNode *o, const char *key) { return json_str(json_get(o, key)); }
double json_num(const JsonNode *n, double def) { return n && n->type == JSON_NUMBER ? n->number : def; }
double json_get_num(const JsonNode *o, const char *key, double def) { return json_num(json_get(o, key), def); }
