/* util.c: strings and paths (see util.h). */
#include "util.h"
#include "rpath.h"

#include "plat/plat.h"

#include <wctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#define SSE 1
#else
#define SSE 0
#endif

#if SSE
static int low_bit(unsigned v) {        /* the position of the lowest set bit. v is not 0 */
    int n = 0;
    while (!(v & 1)) v >>= 1, n++;
    return n;
}
#endif

int u8_from_w(char *out, int cap, const wchar_t *w, int len) {
    if (cap <= 0) return 0;
    out[0] = 0;
    if (!w) return 0;
    if (len < 0) len = (int)wcslen(w);
    if (len == 0) return 0;
    int n = plat_utf16_to_utf8(w, len, out, cap - 1);
    if (n <= 0) {   /* too small: convert what fits, character by character, never splitting one */
        n = 0;
        for (int i = 0; i < len; i++) {
            int step = (w[i] >= 0xD800 && w[i] <= 0xDBFF && i + 1 < len) ? 2 : 1;
            char tmp[8];
            int k = plat_utf16_to_utf8(w + i, step, tmp, sizeof tmp);
            if (k <= 0 || n + k > cap - 1) break;
            memcpy(out + n, tmp, (size_t)k);
            n += k;
            i += step - 1;
        }
    }
    out[n] = 0;
    return n;
}

int w_from_u8(wchar_t *out, int cap, const char *s, int len) {
    if (cap <= 0) return 0;
    out[0] = 0;
    if (!s) return 0;
    if (len < 0) len = (int)strlen(s);
    if (len == 0) return 0;
    int n = plat_utf8_to_utf16(s, len, out, cap - 1);
    if (n <= 0) n = 0;
    out[n] = 0;
    return n;
}

char *u8_dup_w(const wchar_t *w) {
    int len = w ? (int)wcslen(w) : 0;
    int need = len ? plat_utf16_to_utf8(w, len, NULL, 0) : 0;
    char *s = malloc((size_t)need + 1);
    if (!s) return NULL;
    if (need) plat_utf16_to_utf8(w, len, s, need);
    s[need] = 0;
    return s;
}

wchar_t *w_dup_u8(const char *s) {
    int len = s ? (int)strlen(s) : 0;
    int need = len ? plat_utf8_to_utf16(s, len, NULL, 0) : 0;
    wchar_t *w = malloc(((size_t)need + 1) * sizeof(wchar_t));
    if (!w) return NULL;
    if (need) plat_utf8_to_utf16(s, len, w, need);
    w[need] = 0;
    return w;
}

wchar_t *w_dup(const wchar_t *w) {
    size_t n = w ? wcslen(w) : 0;
    wchar_t *d = malloc((n + 1) * sizeof(wchar_t));
    if (!d) return NULL;
    if (n) memcpy(d, w, n * sizeof(wchar_t));
    d[n] = 0;
    return d;
}

/* Case folding through the system (ordinal, ignore case), on short UTF-16 copies. */
static int fold_cmp(const wchar_t *a, int an, const wchar_t *b, int bn) {
    return plat_cmp_ci(a, an, b, bn);
}

bool u8_starts_with_ci(const char *s, const char *prefix) {
    wchar_t ws[512], wp[512];
    int pn = w_from_u8(wp, countof(wp), prefix, -1);
    int sl = (int)strlen(s);
    if (sl >= countof(ws)) {                /* only the start counts: a link can have 1,000 characters */
        sl = countof(ws) - 1;
        while (sl > 0 && ((unsigned char)s[sl] & 0xC0) == 0x80) sl--;
    }
    int sn = w_from_u8(ws, countof(ws), s, sl);
    if (pn > sn) return false;
    return fold_cmp(ws, pn, wp, pn) == 0;
}

static bool all_ascii(const char *s, int n) {
    int i = 0;
#if SSE
    for (; i + 16 <= n; i += 16) if (_mm_movemask_epi8(_mm_loadu_si128((const __m128i *)(s + i)))) return false;
#endif
    for (; i < n; i++) if ((unsigned char)s[i] >= 128) return false;
    return true;
}

static char low(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

static bool same_ci(const char *a, const char *b, int n) {
    for (int k = 0; k < n; k++) if (low(a[k]) != low(b[k])) return false;
    return true;
}

#if SSE
static __m128i low16(__m128i v) {       /* 16 ASCII bytes in lower case */
    __m128i up = _mm_and_si128(_mm_cmpgt_epi8(v, _mm_set1_epi8('A' - 1)), _mm_cmplt_epi8(v, _mm_set1_epi8('Z' + 1)));
    return _mm_or_si128(v, _mm_and_si128(up, _mm_set1_epi8(32)));
}
#endif

bool u8_contains_ci(const char *s, int s_len, const char *needle, int needle_len) {
    if (needle_len <= 0) return true;
    /* ASCII fast path: most names and queries are ASCII */
    if (all_ascii(needle, needle_len) && all_ascii(s, s_len)) {
        int i = 0, end = s_len - needle_len;    /* the last place where it fits */
#if SSE
        /* 16 places at once: only where the first and the last letter fit is the rest compared */
        __m128i a = _mm_set1_epi8(low(needle[0])), z = _mm_set1_epi8(low(needle[needle_len - 1]));
        for (; i + 15 <= end; i += 16) {
            __m128i p = low16(_mm_loadu_si128((const __m128i *)(s + i))), q = low16(_mm_loadu_si128((const __m128i *)(s + i + needle_len - 1)));
            for (unsigned m = (unsigned)_mm_movemask_epi8(_mm_and_si128(_mm_cmpeq_epi8(p, a), _mm_cmpeq_epi8(q, z))); m; m &= m - 1)
                if (same_ci(s + i + low_bit(m), needle, needle_len)) return true;
        }
#endif
        for (; i <= end; i++) if (same_ci(s + i, needle, needle_len)) return true;
        return false;
    }
    wchar_t ws[512], wn[256];
    int sn = w_from_u8(ws, countof(ws), s, s_len);
    int nn = w_from_u8(wn, countof(wn), needle, needle_len);
    for (int i = 0; i + nn <= sn; i++)
        if (fold_cmp(ws + i, nn, wn, nn) == 0) return true;
    return false;
}

const wchar_t *w_find(const wchar_t *s, int n, const wchar_t *needle, int needle_len) {
    if (needle_len <= 0) return s;
    int i = 0, end = n - needle_len;
#if SSE && defined(_WIN32)              /* 16-bit characters: 8 places at once */
    __m128i a = _mm_set1_epi16((short)needle[0]), z = _mm_set1_epi16((short)needle[needle_len - 1]);
    for (; i + 7 <= end; i += 8) {
        __m128i p = _mm_loadu_si128((const __m128i *)(s + i)), q = _mm_loadu_si128((const __m128i *)(s + i + needle_len - 1));
        unsigned m = (unsigned)_mm_movemask_epi8(_mm_and_si128(_mm_cmpeq_epi16(p, a), _mm_cmpeq_epi16(q, z)));
        for (; m; m &= m - 1, m &= m - 1) {     /* two bits for each character */
            const wchar_t *at = s + i + low_bit(m) / 2;
            if (!wmemcmp(at, needle, (size_t)needle_len)) return at;
        }
    }
#endif
    for (; i <= end; i++) if (s[i] == needle[0] && !wmemcmp(s + i, needle, (size_t)needle_len)) return s + i;
    return NULL;
}

bool path_is_unc(const wchar_t *p) {
#ifdef _WIN32
    return p && p[0] == L'\\' && p[1] == L'\\' && p[2] != L'?' && p[2] != L'.';
#else
    (void)p;
    return false;
#endif
}

/* Length of the root: "/" = 1 on Linux, "C:\" = 3, "\\server\share\" up to and including the share's backslash, a remote
 * location's "sftp://host/" (rpath.h). */
static int root_len(const wchar_t *p) {
    if (!p || !p[0]) return 0;
    int remote = rpath_root_len(p);
    if (remote) return remote;
#ifndef _WIN32
    if (p[0] == PLAT_SEP) return 1;
#endif
    if (iswalpha(p[0]) && p[1] == L':') return p[2] == L'\\' ? 3 : 2;
    if (path_is_unc(p)) {
        const wchar_t *s = p + 2;
        const wchar_t *a = wcschr(s, PLAT_SEP);
        if (!a) return (int)wcslen(p);
        const wchar_t *b = wcschr(a + 1, PLAT_SEP);
        if (!b) return (int)wcslen(p);
        return (int)(b - p) + 1;
    }
    return 0;
}

bool path_is_root(const wchar_t *p) {
    int r = root_len(p);
    int n = (int)wcslen(p);
    return r > 0 && n <= r;
}

bool path_same_root(const wchar_t *a, const wchar_t *b) {
    int r = root_len(a);
    return r > 0 && r == root_len(b) && !plat_path_ncmp(a, b, (size_t)r);
}

/* A share has one form, "\\server\share", as a user types it. With a second form ("...\share\", from Up) its saved view, its pin and its
 * recent entry were not found. */
static int share_len(const wchar_t *p, int n) {
    return path_is_unc(p) && n > 3 && n == root_len(p) && p[n - 1] == PLAT_SEP ? n - 1 : n;
}

bool path_parent(const wchar_t *p, wchar_t *out, int cap) {
    int r = root_len(p);
    int n = (int)wcslen(p);
    if (r == 0 || n <= r) return false;
    wchar_t sep = rpath_is_remote(p) ? L'/' : PLAT_SEP;   /* remote folders: "/" between the parts */
    int i = n - 1;
    while (i >= r && p[i] != sep) i--;
    int keep = i < r ? share_len(p, r) : i;
    if (keep >= cap) return false;
    memcpy(out, p, (size_t)keep * sizeof(wchar_t));
    out[keep] = 0;
    return true;
}

const wchar_t *path_leaf(const wchar_t *p) {
    int n = (int)wcslen(p);
    int r = root_len(p);
    if (n <= r) return p;
    const wchar_t *s = wcsrchr(p, rpath_is_remote(p) ? L'/' : PLAT_SEP);
    return s ? s + 1 : p;
}

bool path_join(wchar_t *out, int cap, const wchar_t *dir, const wchar_t *name) {
    size_t a = wcslen(dir), b = wcslen(name);
    wchar_t sc = rpath_is_remote(dir) ? L'/' : PLAT_SEP;
    bool sep = a > 0 && dir[a - 1] != sc;
    if (a + b + (sep ? 1 : 0) + 1 > (size_t)cap) return false;
    memcpy(out, dir, a * sizeof(wchar_t));
    if (sep) out[a++] = sc;
    memcpy(out + a, name, b * sizeof(wchar_t));
    out[a + b] = 0;
    return true;
}

bool path_normalize(wchar_t *out, int cap, const wchar_t *p) {
    wchar_t tmp[32768];
    int n = 0;
    for (const wchar_t *s = p; *s && n < countof(tmp) - 1; s++) tmp[n++] = *s == L'/' ? PLAT_SEP : *s;
    tmp[n] = 0;
#ifdef _WIN32
    if (n == 2 && iswalpha(tmp[0]) && tmp[1] == L':') { tmp[2] = L'\\'; tmp[3] = 0; }   /* "C:" means the root here */
#endif
    int len = plat_full_path(tmp, out, cap);
    if (len == 0) return false;
    int r = root_len(out);
    while (len > r && out[len - 1] == PLAT_SEP) out[--len] = 0;
    out[len = share_len(out, len)] = 0;
    if (r == 2 && len == 2) { if (cap < 4) return false; out[2] = PLAT_SEP; out[3] = 0; }
    if (iswlower(out[0]) && out[1] == L':') out[0] = (wchar_t)towupper(out[0]);
    return true;
}

void path_disk_case(wchar_t *p, int cap) {
#ifndef _WIN32
    (void)p; (void)cap;   /* the case is a part of the name */
#else
    int r = root_len(p);
    if (!r) return;
    wchar_t *out = malloc(sizeof(wchar_t) * (size_t)cap), *api = malloc(sizeof(wchar_t) * 32768);
    if (!out || !api) { free(out); free(api); return; }
    int n = r;
    wmemcpy(out, p, (size_t)r);
    out[n] = 0;
    if (out[1] == L':') out[0] = towupper(out[0]);

    const wchar_t *s = p + r;
    bool ok = true;
    while (*s && ok) {
        const wchar_t *e = wcschr(s, PLAT_SEP);
        int len = e ? (int)(e - s) : (int)wcslen(s);
        if (n && out[n - 1] != PLAT_SEP) { if (n + 1 >= cap) { ok = false; break; } out[n++] = PLAT_SEP; }
        if (n + len >= cap) { ok = false; break; }
        wmemcpy(out + n, s, (size_t)len);
        out[n + len] = 0;
        path_for_api(api, 32768, out);
        PlatDir *f = len && !wcspbrk(out + n, L"*?") ? plat_dir_open(api, PLAT_DIR_PATTERN) : NULL;
        PlatDirEntry fd;
        if (f && plat_dir_next(f, &fd)) {
            int fl = (int)wcslen(fd.name);
            if (n + fl < cap) { wmemcpy(out + n, fd.name, (size_t)fl); len = fl; }   /* its own spelling, long form */
        }
        plat_dir_close(f);
        n += len;
        out[n] = 0;
        s = e ? e + 1 : s + len;
    }
    if (ok) wcscpy(p, out);
    free(out);
    free(api);
#endif
}

bool path_dotted(const wchar_t *p) {
    bool drive = PLAT_ROOT_LEN != 1 && p[0] && p[1] == L':' && p[2] == L'\\';
    if (PLAT_ROOT_LEN == 1 || !(drive || path_is_unc(p)) || wcschr(p, L'/')) return false;
    for (const wchar_t *s = p + 2, *e; *s; s = *e ? e + 1 : e) {
        e = wcschr(s, L'\\');
        if (!e) e = s + wcslen(s);
        size_t n = (size_t)(e - s);
        if (!n || (s[0] == L'.' && (n == 1 || (n == 2 && s[1] == L'.')))) continue;
        if (e[-1] == L'.' || e[-1] == L' ') return true;
    }
    return false;
}

void path_for_api(wchar_t *out, int cap, const wchar_t *p) {
    size_t n = wcslen(p);
    /* Windows removes a dot or a space at the end of a name, and then the path names a different item. The long form
     * keeps it. */
    if (PLAT_ROOT_LEN == 1 || (n < 240 && !path_dotted(p)) || wcsncmp(p, L"\\\\?\\", 4) == 0) {
        if (cap <= 0) return;
        if (n >= (size_t)cap) n = (size_t)cap - 1;   /* not wcsncpy: it fills all of a 64 KB buffer, for each folder of a search */
        wmemcpy(out, p, n);
        out[n] = 0;
        return;
    }
    if (path_is_unc(p)) _snwprintf(out, (size_t)cap, L"\\\\?\\UNC\\%ls", p + 2);
    else _snwprintf(out, (size_t)cap, L"\\\\?\\%ls", p);
    out[cap - 1] = 0;
}

/* Append a distinct argument in the form read by the Windows C runtime and CommandLineToArgvW. */
bool win_arg_append(wchar_t *cmd, int cap, int *n, const wchar_t *arg) {
    int k = *n;
    bool quote = !*arg || wcspbrk(arg, L" \t\"") != NULL;
    if (k && k < cap) cmd[k++] = L' ';
    if (quote && k < cap) cmd[k++] = L'"';
    for (const wchar_t *p = arg;; p++) {
        int slashes = 0;
        while (*p == L'\\') { p++; slashes++; }
        int times = !*p ? (quote ? slashes * 2 : slashes) : *p == L'"' ? slashes * 2 + 1 : slashes;
        for (int i = 0; i < times && k < cap; i++) cmd[k++] = L'\\';
        if (!*p) break;
        if (k < cap) cmd[k++] = *p;
    }
    if (quote && k < cap) cmd[k++] = L'"';
    if (k >= cap) return false;
    cmd[k] = 0;
    *n = k;
    return true;
}

static bool size_binary;
void fmt_size_units(bool binary) { size_binary = binary; }
bool fmt_size_is_binary(void) { return size_binary; }

void fmt_size(char *out, int cap, uint64_t bytes) {
    /* Small sizes in whole KB, rounded up, as Explorer does. Decimal (the default): 1 KB is 1,000 bytes, so a
     * 2 TB drive reads 2 TB, with trailing zeros dropped (1.5 MB, 12.4 GB). Binary: Explorer's 1,024, exactly. */
    static const char *units[] = { "KB", "MB", "GB", "TB", "PB" };
    uint64_t base = size_binary ? 1024 : 1000;
    if (bytes < 1000ull * base) {
        uint64_t kb = (bytes + base - 1) / base;
        if (kb >= 1000) snprintf(out, (size_t)cap, "%llu,%03llu KB", (unsigned long long)(kb / 1000),
                                 (unsigned long long)(kb % 1000));
        else snprintf(out, (size_t)cap, "%llu KB", (unsigned long long)kb);
        return;
    }
    double v = (double)bytes / (double)base;
    int u = 0;
    /* three figures: move up a unit before rounding would show 1000 */
    while (v >= 999.5 && u < 4) { v /= (double)base; u++; }
    int places = v < 9.995 ? 2 : v < 99.95 ? 1 : 0;
    snprintf(out, (size_t)cap, "%.*f %s", places, v, units[u]);
    if (size_binary || !places) return;
    /* decimal: 2.00 TB -> 2 TB, 1.50 MB -> 1.5 MB */
    char *sp = strchr(out, ' '), *dot = strchr(out, '.');
    if (!sp || !dot || dot > sp) return;
    char *end = sp;
    while (end > dot + 1 && end[-1] == '0') end--;
    if (end == dot + 1) end = dot;
    memmove(end, sp, strlen(sp) + 1);
}

void fmt_time(char *out, int cap, uint64_t filetime) {
    PlatDate st;
    if (!filetime || !plat_time_to_local(filetime, &st)) {
        out[0] = 0;
        return;
    }
    char d[128], t[64];
    plat_format_date(d, sizeof d, &st, PLAT_DATE_SHORT);
    plat_format_time(t, sizeof t, &st, false);
    snprintf(out, (size_t)cap, "%s %s", d, t);
}

uint64_t now_ms(void) { return plat_ticks_ms(); }

/* The length of the UTF-8 character at s, 0 when the bytes are not a character. */
static int u8_len(const unsigned char *s) {
    if (s[0] < 0x80) return 1;
    int n = s[0] >= 0xC2 && s[0] < 0xE0 ? 2 : s[0] >= 0xE0 && s[0] < 0xF0 ? 3 : s[0] >= 0xF0 && s[0] < 0xF5 ? 4 : 0;
    for (int i = 1; i < n; i++) if ((s[i] & 0xC0) != 0x80) return 0;
    if ((s[0] == 0xE0 && s[1] < 0xA0) || (s[0] == 0xED && s[1] > 0x9F) || (s[0] == 0xF0 && s[1] < 0x90) || (s[0] == 0xF4 && s[1] > 0x8F)) return 0;
    return n;
}

const char *name_for_view(const char *s, char *buf, size_t cap) {
    const unsigned char *p = (const unsigned char *)s;
    bool good = true;
    for (int n; *p && good; p += n) {
        n = u8_len(p);
        good = n && *p >= 32 && *p != 127;
    }
    if (good || cap < 4) return s;
    size_t o = 0;
    for (p = (const unsigned char *)s; *p && o + 4 < cap; ) {
        int n = u8_len(p);
        if (n && *p >= 32 && *p != 127) { memcpy(buf + o, p, (size_t)n); o += (size_t)n; p += n; }
        else { memcpy(buf + o, "\xEF\xBF\xBD", 3); o += 3; p++; }
    }
    buf[o] = 0;
    return buf;
}

void u8_for_view(char *out, int cap, const wchar_t *w) {
    char b[1024];
    u8_from_w(out, cap, w, -1);
    const char *s = name_for_view(out, b, sizeof b);
    if (s != out) snprintf(out, (size_t)cap, "%s", s);
}
