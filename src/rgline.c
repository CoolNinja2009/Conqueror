/* rgline.c: reads the lines of "rg --json". See rgline.h. */
#include "rgline.h"
#include "plat/plat.h"

#include <stdlib.h>
#include <string.h>

/* Reads a JSON string at p (its opening quote) into out as UTF-8. Returns the position after it, or NULL. */
static const char *json_string(const char *p, const char *end, char *out, int cap, int *len) {
    int n = 0;
    if (p >= end || *p != '"') return NULL;
    for (p++; p < end && *p != '"'; p++) {
        unsigned c = (unsigned char)*p;
        if (c == '\\' && p + 1 < end) {
            c = (unsigned char)*++p;
            switch (c) {
            case 'n': c = '\n'; break;
            case 't': c = '\t'; break;
            case 'r': c = '\r'; break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case 'u': {
                if (end - p < 5) return NULL;
                unsigned u = (unsigned)strtoul((char[5]){ p[1], p[2], p[3], p[4], 0 }, NULL, 16);
                p += 4;
                if (u >= 0xD800 && u < 0xDC00 && end - p >= 7 && p[1] == '\\' && p[2] == 'u') {
                    unsigned lo = (unsigned)strtoul((char[5]){ p[3], p[4], p[5], p[6], 0 }, NULL, 16);
                    if (lo >= 0xDC00 && lo < 0xE000) { u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00); p += 6; }
                }
                char e[4];
                int k = u < 0x80 ? (e[0] = (char)u, 1)
                      : u < 0x800 ? (e[0] = (char)(0xC0 | u >> 6), e[1] = (char)(0x80 | (u & 63)), 2)
                      : u < 0x10000 ? (e[0] = (char)(0xE0 | u >> 12), e[1] = (char)(0x80 | ((u >> 6) & 63)),
                                       e[2] = (char)(0x80 | (u & 63)), 3)
                      : (e[0] = (char)(0xF0 | u >> 18), e[1] = (char)(0x80 | ((u >> 12) & 63)),
                         e[2] = (char)(0x80 | ((u >> 6) & 63)), e[3] = (char)(0x80 | (u & 63)), 4);
                for (int i = 0; i < k; i++) if (n < cap - 1) out[n++] = e[i];
                continue;
            }
            default: break;   /* \" \\ \/ */
            }
        }
        if (n < cap - 1) out[n++] = (char)c;
    }
    if (p >= end) return NULL;
    out[n] = 0;
    if (len) *len = n;
    return p + 1;
}

/* Base64 (rg's "bytes", for text that isn't valid UTF-8) into out, then made valid UTF-8. */
static int from_base64(const char *s, int n, char *out, int cap) {
    static const char *abc = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char *raw = malloc((size_t)n + 1);
    wchar_t *w = malloc(sizeof(wchar_t) * ((size_t)n + 1));
    int k = 0, r = 0;
    unsigned acc = 0;
    int bits = 0;
    for (int i = 0; raw && i < n; i++) {
        const char *c = strchr(abc, s[i]);
        if (!c || !s[i]) continue;
        acc = acc << 6 | (unsigned)(c - abc);
        if ((bits += 6) >= 8) { bits -= 8; raw[k++] = (char)(acc >> bits & 0xFF); }
    }
    int wn = raw && w && k ? plat_utf8_to_utf16(raw, k, w, n + 1) : 0;   /* bad bytes: U+FFFD */
    r = wn > 0 ? plat_utf16_to_utf8(w, wn, out, cap - 1) : 0;
    free(raw);
    free(w);
    out[r > 0 ? r : 0] = 0;
    return r > 0 ? r : 0;
}

/* The value of {"text": ...} or {"bytes": ...} after key in [p, end). */
const char *rg_text_field(const char *p, const char *end, const char *key, char *out, int cap, int *len) {
    const char *k = strstr(p, key);
    if (!k || k >= end) return NULL;
    k += strlen(key);
    if (!strncmp(k, "{\"text\":", 8)) return json_string(k + 8, end, out, cap, len);
    if (!strncmp(k, "{\"bytes\":", 9)) {
        char *tmp = malloc((size_t)cap);
        int tn = 0;
        const char *r = tmp ? json_string(k + 9, end, tmp, cap, &tn) : NULL;
        if (r) *len = from_base64(tmp, tn, out, cap);
        free(tmp);
        return r;
    }
    return NULL;
}

static long json_number(const char *p, const char *end, const char *key) {
    const char *k = strstr(p, key);
    return k && k < end ? strtol(k + strlen(key), NULL, 10) : -1;
}

bool rg_line_match(const char *s, int n, char *path, int path_cap, int *path_len, RgMatch *m) {
    const char *end = s + n, *p = s;
    m->line = NULL;
    m->line_len = m->start = m->stop = 0;
    m->line_no = 0;
    if (path) p = rg_text_field(s, end, "\"path\":", path, path_cap, path_len);
    if (!p) return false;
    /* the whole line (never longer than its JSON), so offsets past the snippet's length still land */
    m->line = malloc((size_t)n + 1);
    if (!m->line) return false;
    const char *after_lines = rg_text_field(p, end, "\"lines\":", m->line, n + 1, &m->line_len);
    if (!after_lines) { free(m->line); m->line = NULL; return false; }
    m->line_no = json_number(after_lines, end, "\"line_number\":");
    const char *sub = strstr(after_lines, "\"submatches\":[");
    if (sub && sub < end) {
        /* skip the match's own text, then its offsets */
        const char *k = strstr(sub, "\"match\":");
        const char *after_match = NULL;
        if (k && k < end) {
            char tmp[8];
            const char *t = strstr(k, ":\"");
            after_match = t && t < end ? json_string(t + 1, end, tmp, sizeof tmp, NULL) : NULL;
        }
        long a = after_match ? json_number(after_match, end, "\"start\":") : -1;
        long b = after_match ? json_number(after_match, end, "\"end\":") : -1;
        m->start = a < 0 ? 0 : (int)a;
        m->stop = b < 0 ? m->start : (int)b;
    }
    return true;
}
