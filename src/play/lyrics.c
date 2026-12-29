/* lyrics.c: see lyrics.h. */
#include "lyrics.h"

#include <stdlib.h>
#include <string.h>

#define MAX_LINES 4000
#define MAX_STAMPS 64

static size_t put(char *out, unsigned c) {
    if (c < 0x80) { out[0] = (char)c; return 1; }
    if (c < 0x800) { out[0] = (char)(0xC0 | c >> 6); out[1] = (char)(0x80 | (c & 63)); return 2; }
    if (c < 0x10000) { out[0] = (char)(0xE0 | c >> 12); out[1] = (char)(0x80 | (c >> 6 & 63)); out[2] = (char)(0x80 | (c & 63)); return 3; }
    out[0] = (char)(0xF0 | c >> 18); out[1] = (char)(0x80 | (c >> 12 & 63)); out[2] = (char)(0x80 | (c >> 6 & 63)); out[3] = (char)(0x80 | (c & 63));
    return 4;
}

static bool is_utf8(const unsigned char *s, size_t n) {
    for (size_t i = 0; i < n;) {
        int more = s[i] < 0x80 ? 0 : s[i] >= 0xC2 && s[i] < 0xE0 ? 1 : s[i] >= 0xE0 && s[i] < 0xF0 ? 2 : s[i] >= 0xF0 && s[i] < 0xF5 ? 3 : -1;
        if (more < 0 || i + (size_t)more >= n) return false;
        for (int k = 1; k <= more; k++) if ((s[i + (size_t)k] & 0xC0) != 0x80) return false;
        i += (size_t)more + 1;
    }
    return true;
}

/* The text as UTF-8 with a zero at its end, for free(). */
static char *decode(const char *text, size_t len) {
    static const unsigned short high[32] = { 0x20AC, 0x81, 0x201A, 0x192, 0x201E, 0x2026, 0x2020, 0x2021, 0x2C6, 0x2030, 0x160, 0x2039, 0x152, 0x8D, 0x17D, 0x8F,
        0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x2DC, 0x2122, 0x161, 0x203A, 0x153, 0x9D, 0x17E, 0x178 };
    const unsigned char *s = (const unsigned char *)text;
    char *out = malloc(len * 3 + 4);
    size_t n = 0;
    if (!out) return NULL;
    if (len >= 2 && ((s[0] == 0xFF && s[1] == 0xFE) || (s[0] == 0xFE && s[1] == 0xFF))) {
        int low = s[0] == 0xFF ? 0 : 1;
        for (size_t i = 2; i + 1 < len; i += 2) {
            unsigned c = s[i + (size_t)low] | (unsigned)s[i + (size_t)(1 - low)] << 8;
            if (c >= 0xD800 && c < 0xDC00 && i + 3 < len) {
                unsigned d = s[i + 2 + (size_t)low] | (unsigned)s[i + 2 + (size_t)(1 - low)] << 8;
                if (d >= 0xDC00 && d < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00); i += 2; }
            }
            if (c >= 0xD800 && c < 0xE000) c = 0xFFFD;
            if (c) n += put(out + n, c);
        }
    } else {
        if (len >= 3 && s[0] == 0xEF && s[1] == 0xBB && s[2] == 0xBF) { s += 3; len -= 3; }
        bool ok = is_utf8(s, len);
        for (size_t i = 0; i < len; i++) {
            if (!s[i]) continue;
            if (ok || s[i] < 0x80) out[n++] = (char)s[i];
            else n += put(out + n, s[i] < 0xA0 ? high[s[i] - 0x80] : s[i]);
        }
    }
    out[n] = 0;
    return out;
}

/* "mm:ss.xx" up to the character end. The number of characters with end, or 0. */
static int stamp(const char *s, char end, double *at) {
    double part = 0, unit = 0;
    int digits = 0, colons = 0, i = 0;
    long whole = 0;
    double total = 0;
    for (; s[i] && s[i] != end; i++) {
        if (s[i] >= '0' && s[i] <= '9') {
            if (++digits > 6) return 0;
            if (unit > 0) { part += (s[i] - '0') * unit; unit /= 10; }
            else whole = whole * 10 + (s[i] - '0');
        } else if (s[i] == ':' && digits && !(unit > 0)) {
            if (++colons == 2 && s[i + 1] && s[i + 2] && s[i + 3] == end) unit = 0.1;   /* mm:ss:xx */
            total = total * 60 + (double)whole;
            if (unit > 0) { digits = 1; whole = 0; continue; }
            whole = 0;
            digits = 0;
        } else if ((s[i] == '.' || s[i] == ',') && colons && digits && !(unit > 0)) unit = 0.1;
        else return 0;
    }
    if (s[i] != end || !colons || !digits) return 0;
    if (colons == 2 && unit > 0 && whole == 0 && total >= 0 && s[i - 3] == ':') *at = total + part;
    else *at = total * 60 + (double)whole + part;
    return i + 1;
}

static bool add(Lyrics *l, int *cap, double at, const char *text, size_t n) {
    if (l->n >= MAX_LINES) return false;
    if (l->n == *cap) {
        int c = *cap ? *cap * 2 : 64;
        LyricLine *v = realloc(l->v, sizeof *v * (size_t)c);
        if (!v) return false;
        l->v = v;
        *cap = c;
    }
    char *t = malloc(n + 1);
    if (!t) return false;
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {   /* without the times of single words: <mm:ss.xx> */
        double skip;
        int s = text[i] == '<' ? stamp(text + i + 1, '>', &skip) : 0;
        if (s && i + (size_t)s < n) { i += (size_t)s; continue; }
        t[k++] = text[i] == '\t' ? ' ' : text[i];
    }
    while (k && t[k - 1] == ' ') k--;
    size_t lead = 0;
    while (lead < k && t[lead] == ' ') lead++;
    memmove(t, t + lead, k - lead);
    t[k - lead] = 0;
    l->v[l->n++] = (LyricLine){ at, t };
    return true;
}

static int by_time(const void *a, const void *b) {
    const LyricLine *x = a, *y = b;
    return x->at < y->at ? -1 : x->at > y->at;
}

bool lyrics_read(Lyrics *l, const char *raw, size_t len) {
    *l = (Lyrics){ 0 };
    char *text = decode(raw, len);
    if (!text) return false;
    double offset = 0;
    int cap = 0, plain_cap = 0;
    Lyrics plain = { 0 };
    for (char *s = text; *s;) {
        size_t n = strcspn(s, "\r\n");
        char *next = s + n + (s[n] == '\r' && s[n + 1] == '\n' ? 2 : s[n] ? 1 : 0);
        s[n] = 0;
        double at[MAX_STAMPS];
        int stamps = 0, k;
        char *t = s;
        while (*t == ' ') t++;
        while (*t == '[' && stamps < MAX_STAMPS && (k = stamp(t + 1, ']', &at[stamps])) > 0) { stamps++; t += k + 1; while (*t == ' ' && t[1] == '[') t++; }
        if (stamps) for (int i = 0; i < stamps; i++) add(l, &cap, at[i], t, strlen(t));
        else if (*t == '[' && strchr(t, ':') && t[strlen(t) - 1] == ']') {
            if (!strncmp(t, "[offset:", 8)) offset = strtod(t + 8, NULL) / 1000;   /* above 0: the words come sooner */
        } else add(&plain, &plain_cap, -1, t, strlen(t));
        s = next;
    }
    free(text);
    if (l->n) {
        l->synced = true;
        for (int i = 0; i < l->n; i++) l->v[i].at = l->v[i].at - offset < 0 ? 0 : l->v[i].at - offset;
        qsort(l->v, (size_t)l->n, sizeof *l->v, by_time);   /* mostly in order; two lines at one time keep no order that matters */
        lyrics_free(&plain);
    } else *l = plain;
    while (l->n && !l->v[l->n - 1].text[0]) free(l->v[--l->n].text);   /* empty lines at the end */
    if (!l->synced) {
        int lead = 0;
        while (lead < l->n && !l->v[lead].text[0]) free(l->v[lead++].text);
        if (lead) { memmove(l->v, l->v + lead, sizeof *l->v * (size_t)(l->n - lead)); l->n -= lead; }
    }
    if (!l->n) { lyrics_free(l); return false; }
    return true;
}

void lyrics_free(Lyrics *l) {
    for (int i = 0; i < l->n; i++) free(l->v[i].text);
    free(l->v);
    *l = (Lyrics){ 0 };
}

int lyrics_at(const Lyrics *l, double t) {
    if (!l->synced) return -1;
    int lo = 0, hi = l->n;
    while (lo < hi) {
        int m = (lo + hi) / 2;
        if (l->v[m].at <= t + 1e-6) lo = m + 1; else hi = m;
    }
    return lo - 1;
}
