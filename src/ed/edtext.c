/* edtext.c: the text codec of the editor (edfile.h): one line at a time in UTF-8, UTF-16 LE, UTF-16 BE or the ANSI
 * code page, the split at LF, CRLF and a lone CR, and the lossless check (docs/plans/m10-safe-saving.md, sections
 * 2.1 to 2.3). The loader and the save use these functions, so the proof at load time is the proof of the save. */
#include "edfile.h"

#include <stdlib.h>
#include <string.h>

/* The length of the valid UTF-8 sequence at s (n bytes left), or 0 when it is not valid. */
static int utf8_seq(const uint8_t *s, size_t n) {
    uint8_t c = s[0];
    if (c < 0x80) return 1;
    int len;
    uint32_t cp;
    if (c >= 0xC2 && c <= 0xDF) { len = 2; cp = c & 0x1F; }
    else if (c >= 0xE0 && c <= 0xEF) { len = 3; cp = c & 0x0F; }
    else if (c >= 0xF0 && c <= 0xF4) { len = 4; cp = c & 0x07; }
    else return 0;
    if ((size_t)len > n) return 0;
    for (int i = 1; i < len; i++) {
        if ((s[i] & 0xC0) != 0x80) return 0;
        cp = (cp << 6) | (s[i] & 0x3F);
    }
    if (len == 3 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) return 0;
    if (len == 4 && (cp < 0x10000 || cp > 0x10FFFF)) return 0;
    return len;
}

static bool is_utf16(EdEncoding e) { return e == ED_ENC_UTF16LE || e == ED_ENC_UTF16BE; }

void ed_codec_init(EdCodec *c, EdEncoding enc, uint32_t code_page) {
    memset(c, 0, sizeof *c);
    c->enc = enc;
    c->code_page = code_page;
}

void ed_codec_free(EdCodec *c) {
    free(c->text);
    free(c->bytes);
    free(c->w);
    memset(c, 0, sizeof *c);
}

/* Makes room for n items (plus one) in *buf. */
static bool room(void **buf, int *cap, size_t n, size_t size) {
    if (n + 1 <= (size_t)*cap) return true;
    if (n > 0x3FFFFFFF) return false;
    size_t ncap = (size_t)*cap * 2;
    if (ncap < n + 1) ncap = n + 1;
    if (ncap < 256) ncap = 256;
    void *p = realloc(*buf, ncap * size);
    if (!p) return false;
    *buf = p;
    *cap = (int)ncap;
    return true;
}
#define ROOM_TEXT(c, n)  room((void **)&(c)->text, &(c)->text_cap, (n), 1)
#define ROOM_BYTES(c, n) room((void **)&(c)->bytes, &(c)->bytes_cap, (n), 1)
#define ROOM_W(c, n)     room((void **)&(c)->w, &(c)->w_cap, (n), sizeof(wchar_t))

/* UTF-8 with U+FFFD in place of each byte that does not start a valid sequence. */
static int utf8_display(EdCodec *c, const uint8_t *s, int n) {
    if (!ROOM_TEXT(c, (size_t)n * 3)) return -1;
    int o = 0;
    for (int i = 0; i < n;) {
        int k = utf8_seq(s + i, (size_t)(n - i));
        if (k) { memcpy(c->text + o, s + i, (size_t)k); o += k; i += k; }
        else { memcpy(c->text + o, "\xEF\xBF\xBD", 3); o += 3; i++; }
    }
    c->text[o] = 0;
    return o;
}

/* c->w[0..units) to UTF-8 in c->text. A lone surrogate becomes U+FFFD. */
static int w_to_text(EdCodec *c, int units) {
    if (!ROOM_TEXT(c, (size_t)units * 3)) return -1;
    int k = units ? plat_utf16_to_utf8(c->w, units, c->text, c->text_cap) : 0;
    if (units && k <= 0) return -1;
    c->text[k] = 0;
    return k;
}

/* Where a wchar_t has 32 bits: each surrogate pair becomes one character, and a lone surrogate becomes U+FFFD (the
 * platform layer keeps some of them for bytes that are not UTF-8). Returns the new length. */
static int join_pairs(wchar_t *w, int n) {
#if WCHAR_MAX <= 0xFFFF
    (void)w;
    return n;
#else
    int o = 0;
    for (int i = 0; i < n; i++) {
        uint32_t u = (uint32_t)w[i];
        if (u >= 0xD800 && u < 0xDC00 && i + 1 < n && (uint32_t)w[i + 1] >= 0xDC00 && (uint32_t)w[i + 1] < 0xE000)
            u = 0x10000 + ((u - 0xD800) << 10) + ((uint32_t)w[++i] - 0xDC00);
        else if (u >= 0xD800 && u < 0xE000) u = 0xFFFD;
        w[o++] = (wchar_t)u;
    }
    return o;
#endif
}

static void put_unit(uint8_t *out, unsigned u, bool le) {
    out[0] = (uint8_t)(le ? u & 0xFF : u >> 8);
    out[1] = (uint8_t)(le ? u >> 8 : u & 0xFF);
}

int ed_decode_line(EdCodec *c, const uint8_t *s, int n, bool *exact) {
    *exact = true;
    if (n < 0) return -1;
    if (c->enc == ED_ENC_UTF8 || c->enc == ED_ENC_UNKNOWN) {
        /* UTF-8: the decode is a copy, and the encode copies it back. Only the validity counts. */
        for (int i = 0; i < n;) {
            int k = s[i] < 0x80 ? 1 : utf8_seq(s + i, (size_t)(n - i));
            if (!k) { *exact = false; return utf8_display(c, s, n); }
            i += k;
        }
        if (!ROOM_TEXT(c, (size_t)n)) return -1;
        if (n) memcpy(c->text, s, (size_t)n);
        c->text[n] = 0;
        return n;
    }

    int k;
    if (is_utf16(c->enc)) {
        bool le = c->enc == ED_ENC_UTF16LE;
        int units = n / 2;
        if (n % 2) *exact = false;   /* an odd last byte cannot come back */
        if (!ROOM_W(c, (size_t)units)) return -1;
        for (int i = 0; i < units; i++)
            c->w[i] = le ? (wchar_t)(s[2 * i] | s[2 * i + 1] << 8) : (wchar_t)(s[2 * i] << 8 | s[2 * i + 1]);
        units = join_pairs(c->w, units);
        k = w_to_text(c, units);
    } else {   /* ED_ENC_ANSI */
        int units = n ? plat_cp_to_utf16(c->code_page, (const char *)s, n, NULL, 0) : 0;
        if (n && units <= 0) {
            /* Bytes that are not valid in the code page: decode them one character at a time for display. */
            *exact = false;
            if (!ROOM_W(c, (size_t)n * 2)) return -1;
            int u = 0;
            for (int i = 0; i < n;) {
                wchar_t one[4];
                int got = plat_cp_to_utf16(c->code_page, (const char *)s + i, 1, one, 4);
                int used = 1;
                if (got <= 0 && i + 1 < n) {
                    got = plat_cp_to_utf16(c->code_page, (const char *)s + i, 2, one, 4);
                    used = 2;
                }
                if (got <= 0) { one[0] = 0xFFFD; got = 1; used = 1; }
                for (int j = 0; j < got && j < 2; j++) c->w[u++] = one[j];
                i += used;
            }
            return w_to_text(c, u);
        }
        if (!ROOM_W(c, (size_t)units)) return -1;
        if (units && plat_cp_to_utf16(c->code_page, (const char *)s, n, c->w, c->w_cap) != units) return -1;
        k = w_to_text(c, units);
    }
    if (k < 0 || !*exact) return k;

    /* The lossless check: the encoder must give back the same bytes. */
    int e = ed_encode_line(c, c->text, k, NULL);
    if (e == -1) return -1;
    if (e != n || (n && memcmp(c->bytes, s, (size_t)n))) *exact = false;
    return k;
}

/* The byte column of the first character of s that code page cp cannot store, or -1. */
static int first_unstorable(EdCodec *c, const char *s, int n) {
    for (int i = 0; i < n;) {
        int k = utf8_seq((const uint8_t *)s + i, (size_t)(n - i));
        if (!k) return i;
        wchar_t w[2];
        int units = plat_utf8_to_utf16(s + i, k, w, 2);
        bool lossy = false;
        char out[16];
        if (units <= 0 || plat_utf16_to_cp(c->code_page, w, units, out, (int)sizeof out, &lossy) <= 0 || lossy)
            return i;
        i += k;
    }
    return -1;
}

int ed_encode_line(EdCodec *c, const char *s, int n, int *bad_col) {
    if (bad_col) *bad_col = -1;
    if (n < 0) return -1;
    if (c->enc == ED_ENC_UTF8 || c->enc == ED_ENC_UNKNOWN) {
        if (!ROOM_BYTES(c, (size_t)n)) return -1;
        if (n) memcpy(c->bytes, s, (size_t)n);
        return n;
    }
    /* Bytes that are not UTF-8 have no form in another encoding. */
    for (int i = 0; i < n;) {
        int k = (uint8_t)s[i] < 0x80 ? 1 : utf8_seq((const uint8_t *)s + i, (size_t)(n - i));
        if (!k) { if (bad_col) *bad_col = i; return -2; }
        i += k;
    }
    if (!ROOM_W(c, (size_t)n)) return -1;
    int units = n ? plat_utf8_to_utf16(s, n, c->w, c->w_cap) : 0;
    if (n && units <= 0) return -1;
    if (is_utf16(c->enc)) {
        bool le = c->enc == ED_ENC_UTF16LE;
        if (!ROOM_BYTES(c, (size_t)units * 4)) return -1;
        int got = 0;
        for (int i = 0; i < units; i++) {
            uint32_t u = (uint32_t)c->w[i];
            if (u > 0xFFFF) {                          /* only where a wchar_t has 32 bits */
                put_unit(c->bytes + got, 0xD800 + ((u - 0x10000) >> 10), le);
                got += 2;
                u = 0xDC00 + ((u - 0x10000) & 0x3FF);
            }
            put_unit(c->bytes + got, u, le);
            got += 2;
        }
        return got;
    }
    /* ANSI */
    if (!units) return 0;
    bool lossy = false;
    int need = plat_utf16_to_cp(c->code_page, c->w, units, NULL, 0, &lossy);
    if (need <= 0 || lossy) {
        if (bad_col) { int b = first_unstorable(c, s, n); *bad_col = b < 0 ? 0 : b; }
        return -2;
    }
    if (!ROOM_BYTES(c, (size_t)need)) return -1;
    int got = plat_utf16_to_cp(c->code_page, c->w, units, (char *)c->bytes, c->bytes_cap, &lossy);
    if (got != need) return -1;
    if (lossy) {
        if (bad_col) { int b = first_unstorable(c, s, n); *bad_col = b < 0 ? 0 : b; }
        return -2;
    }
    return got;
}

int ed_encode_eol(EdEncoding enc, EdEol eol, uint8_t out[4]) {
    uint8_t a[2];
    int n = 0;
    if (eol == ED_EOL_LF) a[n++] = '\n';
    else if (eol == ED_EOL_CR) a[n++] = '\r';
    else if (eol == ED_EOL_CRLF) { a[n++] = '\r'; a[n++] = '\n'; }
    if (!is_utf16(enc)) { memcpy(out, a, (size_t)n); return n; }
    bool le = enc == ED_ENC_UTF16LE;
    for (int i = 0; i < n; i++) {
        out[2 * i] = le ? a[i] : 0;
        out[2 * i + 1] = le ? 0 : a[i];
    }
    return n * 2;
}

int ed_bom(EdEncoding enc, uint8_t out[3]) {
    switch (enc) {
    case ED_ENC_UTF8: out[0] = 0xEF; out[1] = 0xBB; out[2] = 0xBF; return 3;
    case ED_ENC_UTF16LE: out[0] = 0xFF; out[1] = 0xFE; return 2;
    case ED_ENC_UTF16BE: out[0] = 0xFE; out[1] = 0xFF; return 2;
    default: return 0;
    }
}

void ed_split_init(EdSplit *s, const uint8_t *b, size_t n, EdEncoding enc) {
    memset(s, 0, sizeof *s);
    s->b = b;
    s->n = b ? n : 0;
    s->unit = is_utf16(enc) ? 2 : 1;
    s->le = enc == ED_ENC_UTF16LE;
}

static unsigned unit_at(const EdSplit *s, size_t i) {
    if (s->unit == 1) return s->b[i];
    return s->le ? (unsigned)(s->b[i] | s->b[i + 1] << 8) : (unsigned)(s->b[i] << 8 | s->b[i + 1]);
}

bool ed_split_next(EdSplit *s, size_t *start, size_t *len, EdEol *eol) {
    if (s->done) return false;
    size_t u = (size_t)s->unit, i = s->pos;
    *start = i;
    if (u == 1) {
        const uint8_t *b = s->b;
        for (; i < s->n; i++) {
            if (b[i] == '\n') { *len = i - *start; *eol = ED_EOL_LF; s->pos = i + 1; return true; }
            if (b[i] == '\r') {
                *len = i - *start;
                if (i + 1 < s->n && b[i + 1] == '\n') { *eol = ED_EOL_CRLF; s->pos = i + 2; }
                else { *eol = ED_EOL_CR; s->pos = i + 1; }
                return true;
            }
        }
    } else {
        for (; i + u <= s->n; i += u) {
            unsigned c = unit_at(s, i);
            if (c == '\n') { *len = i - *start; *eol = ED_EOL_LF; s->pos = i + u; return true; }
            if (c == '\r') {
                *len = i - *start;
                if (i + 2 * u <= s->n && unit_at(s, i + u) == '\n') { *eol = ED_EOL_CRLF; s->pos = i + 2 * u; }
                else { *eol = ED_EOL_CR; s->pos = i + u; }
                return true;
            }
        }
    }
    *len = s->n - *start;   /* the last line (with an odd last byte of UTF-16) */
    *eol = ED_EOL_NONE;
    s->done = true;
    return true;
}
