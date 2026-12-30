/* text.c: text conversion, case and sort order on POSIX systems (plat_text.h). */
#include "posix.h"

#include <iconv.h>
#include <langinfo.h>
#include <locale.h>

#include "latin_base.h"

/* ---- UTF-8 ----
 *
 * A byte that is not valid UTF-8 becomes U+DC80 to U+DCFF, and those characters become the byte again. */

int plat_utf16_to_utf8(const wchar_t *w, int len, char *out, int cap) {
    if (!w) return 0;
    size_t n = len < 0 ? wcslen(w) : (size_t)len, o = 0;
    bool count = !out || cap <= 0;
    for (size_t i = 0; i < n; i++) {
        uint32_t c = (uint32_t)w[i];
        char b[4];
        int k;
        if (c < 0x80) { b[0] = (char)c; k = 1; }
        else if (c >= 0xDC80 && c <= 0xDCFF) { b[0] = (char)(c - 0xDC00); k = 1; }
        else if (c < 0x800) { b[0] = (char)(0xC0 | c >> 6); b[1] = (char)(0x80 | (c & 63)); k = 2; }
        else {
            if (c > 0x10FFFF) c = 0xFFFD;
            if (c >= 0xD800 && c < 0xDC00 && i + 1 < n && (uint32_t)w[i + 1] >= 0xDC00 && (uint32_t)w[i + 1] < 0xE000)
                c = 0x10000 + ((c - 0xD800) << 10) + ((uint32_t)w[++i] - 0xDC00);     /* a pair from UTF-16 text */
            else if (c >= 0xD800 && c < 0xE000) c = 0xFFFD;
            if (c < 0x10000) {
                b[0] = (char)(0xE0 | c >> 12); b[1] = (char)(0x80 | (c >> 6 & 63)); b[2] = (char)(0x80 | (c & 63)); k = 3;
            } else {
                b[0] = (char)(0xF0 | c >> 18); b[1] = (char)(0x80 | (c >> 12 & 63));
                b[2] = (char)(0x80 | (c >> 6 & 63)); b[3] = (char)(0x80 | (c & 63)); k = 4;
            }
        }
        if (!count) {
            if (o + (size_t)k > (size_t)cap) { px_fail(PLAT_ERR_INSUFFICIENT_BUFFER); return 0; }
            memcpy(out + o, b, (size_t)k);
        }
        o += (size_t)k;
    }
    if (len < 0 && !count && o < (size_t)cap) out[o] = 0;
    return o > INT_MAX ? 0 : (int)o;
}

/* The length of the valid character at s (n bytes), and its value. 0 when the bytes are not valid. */
static int decode(const unsigned char *s, size_t n, uint32_t *c) {
    unsigned b = s[0];
    if (b < 0x80) { *c = b; return 1; }
    int k = b >= 0xC2 && b < 0xE0 ? 2 : b >= 0xE0 && b < 0xF0 ? 3 : b >= 0xF0 && b < 0xF5 ? 4 : 0;
    if (!k || (size_t)k > n) return 0;
    uint32_t v = b & (0x7Fu >> k);
    for (int i = 1; i < k; i++) {
        if ((s[i] & 0xC0) != 0x80) return 0;
        v = v << 6 | (s[i] & 0x3F);
    }
    if ((k == 3 && (v < 0x800 || (v >= 0xD800 && v < 0xE000))) || (k == 4 && (v < 0x10000 || v > 0x10FFFF))) return 0;
    *c = v;
    return k;
}

int plat_utf8_to_utf16(const char *s, int len, wchar_t *out, int cap) {
    if (!s) return 0;
    size_t n = len < 0 ? strlen(s) : (size_t)len, i = 0;
    int o = 0;
    bool count = !out || cap <= 0;
    while (i < n) {
        uint32_t c;
        int k = decode((const unsigned char *)s + i, n - i, &c);
        if (!k) { c = 0xDC00u + (unsigned char)s[i]; k = 1; }
        if (!count) {
            if (o >= cap) { px_fail(PLAT_ERR_INSUFFICIENT_BUFFER); return 0; }
            out[o] = (wchar_t)c;
        }
        o++;
        i += (size_t)k;
    }
    if (len < 0 && !count && o < cap) out[o] = 0;
    return o;
}

char *px_u8n(const wchar_t *w, int n) {
    int k = plat_utf16_to_utf8(w, n, NULL, 0);
    char *s = malloc((size_t)k + 1);
    if (!s) { px_fail(PLAT_ERR_NOT_ENOUGH_MEMORY); return NULL; }
    if (k) plat_utf16_to_utf8(w, n, s, k);
    s[k] = 0;
    return s;
}
char *px_u8(const wchar_t *w) { return w ? px_u8n(w, -1) : NULL; }

wchar_t *px_widen(const char *s, int n) {
    int k = plat_utf8_to_utf16(s, n, NULL, 0);
    wchar_t *w = malloc(((size_t)k + 1) * sizeof *w);
    if (!w) { px_fail(PLAT_ERR_NOT_ENOUGH_MEMORY); return NULL; }
    if (k) plat_utf8_to_utf16(s, n, w, k);
    w[k] = 0;
    return w;
}
wchar_t *px_wide(const char *s) { return s ? px_widen(s, -1) : NULL; }

int px_wide_into(wchar_t *out, int cap, const char *s) {
    if (cap <= 0) return 0;
    out[0] = 0;
    int k = plat_utf8_to_utf16(s, -1, NULL, 0);
    if (k >= cap) { px_fail(PLAT_ERR_INSUFFICIENT_BUFFER); return 0; }
    if (k) plat_utf8_to_utf16(s, -1, out, k);
    out[k] = 0;
    return k;
}

bool px_path(PxPath *p, const wchar_t *w) {
    p->s = p->small;
    p->small[0] = 0;
    if (!w || !w[0]) return px_fail(w ? PLAT_ERR_PATH_NOT_FOUND : PLAT_ERR_INVALID_PARAMETER);
    int k = plat_utf16_to_utf8(w, -1, NULL, 0);
    if (k >= (int)sizeof p->small && !(p->s = malloc((size_t)k + 1))) {
        p->s = p->small;
        return px_fail(PLAT_ERR_NOT_ENOUGH_MEMORY);
    }
    plat_utf16_to_utf8(w, -1, p->s, k);
    p->s[k] = 0;
    return true;
}
void px_path_free(PxPath *p) { if (p->s != p->small) free(p->s); p->s = p->small; }

/* ---- other encodings ---- */

/* The encoding of old text files in the user's language. Text that is valid UTF-8 never comes here. */
uint32_t plat_ansi_code_page(void) {
    static uint32_t page;
    if (page) return page;
    static const struct { const char *lang; uint32_t page; } P[] = {
        { "ja", 932 }, { "zh_TW", 950 }, { "zh_HK", 950 }, { "zh", 936 }, { "ko", 949 }, { "ru", 1251 }, { "uk", 1251 },
        { "bg", 1251 }, { "be", 1251 }, { "mk", 1251 }, { "sr", 1251 }, { "pl", 1250 }, { "cs", 1250 }, { "sk", 1250 },
        { "hu", 1250 }, { "sl", 1250 }, { "hr", 1250 }, { "ro", 1250 }, { "el", 1253 }, { "tr", 1254 }, { "az", 1254 },
        { "he", 1255 }, { "ar", 1256 }, { "fa", 1256 }, { "ur", 1256 }, { "lt", 1257 }, { "lv", 1257 }, { "et", 1257 },
        { "vi", 1258 }, { "th", 874 },
    };
    const char *l = getenv("LC_ALL");
    if (!l || !*l) l = getenv("LC_CTYPE");
    if (!l || !*l) l = getenv("LANG");
    uint32_t found = 1252;
    for (size_t i = 0; l && i < sizeof P / sizeof P[0]; i++) {
        size_t n = strlen(P[i].lang);
        if (!strncmp(l, P[i].lang, n) && !((l[n] >= 'a' && l[n] <= 'z'))) { found = P[i].page; break; }
    }
    return page = found;
}

static iconv_t open_page(uint32_t cp, bool to_page) {
    static const char wide[] = "WCHAR_T";
    char name[24];
    if (cp == 65001) snprintf(name, sizeof name, "UTF-8");
    else if (cp == 20127) snprintf(name, sizeof name, "ASCII");
    else if (cp >= 28591 && cp <= 28606) snprintf(name, sizeof name, "ISO-8859-%u", cp - 28590);
    else if (cp == 936) snprintf(name, sizeof name, "GBK");
    else if (cp == 54936) snprintf(name, sizeof name, "GB18030");
    else if (cp == 20866) snprintf(name, sizeof name, "KOI8-R");
    else if (cp == 21866) snprintf(name, sizeof name, "KOI8-U");
    else if (cp == 949) snprintf(name, sizeof name, "CP949");       /* EUC-KR has not all its characters */
    else if (cp == 950) snprintf(name, sizeof name, "BIG5");
    else snprintf(name, sizeof name, "CP%u", cp);
    return to_page ? iconv_open(name, wide) : iconv_open(wide, name);
}

int plat_cp_to_utf16(uint32_t cp, const char *s, int len, wchar_t *out, int cap) {
    size_t n = !s ? 0 : len < 0 ? strlen(s) : (size_t)len;
    if (!n) return 0;
    if (cp == 65001) {
        uint32_t c;
        for (size_t i = 0; i < n; ) {
            int k = decode((const unsigned char *)s + i, n - i, &c);
            if (!k) { px_fail(PLAT_ERR_INVALID_DATA); return 0; }
            i += (size_t)k;
        }
        return plat_utf8_to_utf16(s, (int)n, out, cap);
    }
    iconv_t c = open_page(cp, false);
    if (c == (iconv_t)-1) { px_fail(PLAT_ERR_INVALID_PARAMETER); return 0; }
    char *in = (char *)s;
    int o = 0;
    bool count = !out || cap <= 0, ok = true;
    while (n && ok) {
        wchar_t buf[256];
        char *b = (char *)buf;
        const size_t kept = 4 * sizeof *buf;                 /* room for a character that iconv keeps for a mark after it */
        size_t room = sizeof buf - kept;
        size_t r = iconv(c, &in, &n, &b, &room);
        const int err = r == (size_t)-1 ? errno : 0;
        room += kept;
        if (!n || err == EILSEQ) iconv(c, NULL, NULL, &b, &room);
        int k = (int)((sizeof buf - room) / sizeof *buf);
        if (!count) {
            if (o + k > cap) { px_fail(PLAT_ERR_INSUFFICIENT_BUFFER); ok = false; break; }
            wmemcpy(out + o, buf, (size_t)k);
        }
        o += k;
        if (err && err != E2BIG) {
            /* The bytes that Windows-1252 and the others leave open are control characters there. */
            if (err == EILSEQ && cp >= 1250 && cp <= 1258 && (unsigned char)*in >= 0x80 && (unsigned char)*in < 0xA0) {
                if (!count) { if (o >= cap) { ok = false; break; } out[o] = (wchar_t)(unsigned char)*in; }
                o++; in++; n--;
                continue;
            }
            px_fail(PLAT_ERR_INVALID_DATA);
            ok = false;
        }
    }
    iconv_close(c);
    return ok ? o : 0;
}

int plat_utf16_to_cp(uint32_t cp, const wchar_t *w, int len, char *out, int cap, bool *lossy) {
    size_t n = !w ? 0 : len < 0 ? wcslen(w) : (size_t)len;
    if (lossy) *lossy = false;
    if (!n) return 0;
    if (cp == 65001) {
        for (size_t i = 0; lossy && i < n; i++) if ((uint32_t)w[i] >= 0xD800 && (uint32_t)w[i] < 0xE000) *lossy = true;
        return plat_utf16_to_utf8(w, (int)n, out, cap);
    }
    iconv_t c = open_page(cp, true);
    if (c == (iconv_t)-1) { px_fail(PLAT_ERR_INVALID_PARAMETER); return 0; }
    int o = 0;
    bool count = !out || cap <= 0, ok = true;
    for (size_t i = 0; i < n && ok; i++) {
        char b[16], *bp = b, *in = (char *)&w[i];
        size_t room = sizeof b, rest = sizeof *w;
        uint32_t ch = (uint32_t)w[i];
        int k;
        size_t r = iconv(c, &in, &rest, &bp, &room);
        if (r == 0) k = (int)(sizeof b - room);
        else {
            if (r != (size_t)-1 || errno != EILSEQ) {}
            iconv(c, NULL, NULL, NULL, NULL);
            if (ch >= 0x80 && ch < 0xA0 && cp >= 1250 && cp <= 1258) { b[0] = (char)ch; k = 1; }
            else { b[0] = '?'; k = 1; if (lossy) *lossy = true; }
        }
        if (!count) {
            if (o + k > cap) { px_fail(PLAT_ERR_INSUFFICIENT_BUFFER); ok = false; break; }
            memcpy(out + o, b, (size_t)k);
        }
        o += k;
    }
    iconv_close(c);
    return ok ? o : 0;
}

int plat_fileop_utf8_strict(const wchar_t *w, int len, char *out, int cap) {
    size_t n = len < 0 ? wcslen(w) + 1 : (size_t)len;
    for (size_t i = 0; i < n; i++) {
        uint32_t c = (uint32_t)w[i];
        if ((c >= 0xD800 && c < 0xE000 && !(c >= 0xDC80 && c <= 0xDCFF)) || c > 0x10FFFF) { px_fail(PLAT_ERR_INVALID_DATA); return 0; }
    }
    return plat_utf16_to_utf8(w, (int)n, out, cap);
}

/* ---- case and order ----------------------------------------------------------------------------------------------- */

int plat_cmp_ci(const wchar_t *a, int an, const wchar_t *b, int bn) {
    size_t x = an < 0 ? wcslen(a) : (size_t)an, y = bn < 0 ? wcslen(b) : (size_t)bn, n = x < y ? x : y;
    for (size_t i = 0; i < n; i++) {
        if (a[i] == b[i]) continue;
        wint_t p = towupper((wint_t)a[i]), q = towupper((wint_t)b[i]);
        if (p != q) return p < q ? -1 : 1;
    }
    return x == y ? 0 : x < y ? -1 : 1;
}

void plat_lower(wchar_t *s, int n) {
    size_t k = n < 0 ? wcslen(s) : (size_t)n;
    for (size_t i = 0; i < k; i++) s[i] = (wchar_t)towlower((wint_t)s[i]);
}

void plat_change_case(wchar_t *s, int n, PlatCase how) {
    size_t k = n < 0 ? wcslen(s) : (size_t)n;
    bool start = true;
    for (size_t i = 0; i < k; i++) {
        bool letter = iswalnum((wint_t)s[i]) || s[i] == L'\'' || s[i] == 0x2019;
        s[i] = (wchar_t)(how == PLAT_CASE_UPPER || (how == PLAT_CASE_TITLE && start) ? towupper((wint_t)s[i]) : towlower((wint_t)s[i]));
        start = !letter;
    }
}

typedef struct Key { uint8_t *p; int cap, n; } Key;
static void kput(Key *k, unsigned b) { if (k->p && k->n < k->cap) k->p[k->n] = (uint8_t)b; k->n++; }

/* The order: spaces and signs, digits as numbers, Latin letters, then the other characters by their code. Marks on Latin
 * letters count only when two names are equal without them. */
int plat_sort_key(const wchar_t *name, int len, uint8_t *out, int cap) {
    static const char signs[] = " _-,;:!?.'\"()[]{}@*/\\&#%`^+<=>|~$";
    size_t n = len < 0 ? wcslen(name) : (size_t)len;
    Key k = { out, cap, 0 };
    bool marks = false;
    for (size_t i = 0; i < n; i++) {
        uint32_t c = (uint32_t)towlower((wint_t)name[i]);
        if (c >= L'0' && c <= L'9') {
            size_t a = i, b;
            while (a < n && name[a] == L'0') a++;
            for (b = a; b < n && name[b] >= L'0' && name[b] <= L'9'; b++) {}
            size_t digits = b - a;
            kput(&k, 0x30);
            for (; digits >= 200; digits -= 200) kput(&k, 200);      /* a longer number is a larger number */
            kput(&k, (unsigned)digits + 1);
            for (; a < b; a++) kput(&k, (unsigned)name[a]);
            i = b - 1;
            continue;
        }
        uint32_t base = c < 0x80 ? c : c >= 0xC0 && c < 0x250 ? latin_base[c - 0xC0]
                      : c >= 0x1E00 && c < 0x1F00 ? latin_base[0x190 + c - 0x1E00] : 0;
        if (base && base != c) marks = true;
        if (base >= 'a' && base <= 'z') { kput(&k, 0x40 + base - 'a'); continue; }
        const char *s = c && c < 0x80 ? strchr(signs, (int)c) : NULL;
        if (s) { kput(&k, 3 + (unsigned)(s - signs)); continue; }
        if (c < 0x80) { kput(&k, 2); continue; }
        kput(&k, 0x80); kput(&k, c >> 16); kput(&k, c >> 8 & 0xFF); kput(&k, c & 0xFF);
    }
    kput(&k, 1);
    if (marks)
        for (size_t i = 0; i < n; i++) {
            uint32_t c = (uint32_t)towlower((wint_t)name[i]);
            kput(&k, c < 0x80 ? 2 : 3);
            if (c >= 0x80) { kput(&k, c >> 8 & 0xFF); kput(&k, c & 0xFF); }
        }
    if (!out) return k.n;
    if (k.n > cap) { px_fail(PLAT_ERR_INSUFFICIENT_BUFFER); return 0; }
    return k.n;
}
