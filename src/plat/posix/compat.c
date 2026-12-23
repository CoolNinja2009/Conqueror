/* compat.c: the Microsoft C functions of plat_compat.h on POSIX systems, and the start of the C library: the character
 * type of UTF-8, and no signal when a pipe has no reader. */
#include "posix.h"

#include <locale.h>
#include <signal.h>

__attribute__((constructor)) static void begin(void) {
    /* Only the character type: numbers, dates and sort order of the C library keep the "C" rules. */
    if (!setlocale(LC_CTYPE, "C.UTF-8") && !setlocale(LC_CTYPE, "C.utf8") && !setlocale(LC_CTYPE, "en_US.UTF-8"))
        setlocale(LC_CTYPE, "");
    signal(SIGPIPE, SIG_IGN);
}

/* ---- the wide printf --------------------------------------------------------------------------------------------- */

typedef struct Out { wchar_t *p; size_t cap, n; } Out;

static void put(Out *o, wchar_t c) {
    if (o->n + 1 < o->cap) o->p[o->n] = c;
    o->n++;
}
static void pad(Out *o, int n, wchar_t c) { while (n-- > 0) put(o, c); }

/* len characters of w in a field of width characters. */
static void put_text(Out *o, const wchar_t *w, size_t len, int width, bool left) {
    int fill = width > 0 && (size_t)width > len ? width - (int)len : 0;
    if (!left) pad(o, fill, L' ');
    for (size_t i = 0; i < len; i++) put(o, w[i]);
    if (left) pad(o, fill, L' ');
}

int plat_vswprintf(wchar_t *out, size_t cap, const wchar_t *fmt, va_list in) {
    va_list ap;
    va_copy(ap, in);
    Out o = { out, cap, 0 };
    for (const wchar_t *f = fmt; *f; f++) {
        if (*f != L'%') { put(&o, *f); continue; }
        f++;
        if (*f == L'%') { put(&o, L'%'); continue; }
        char spec[48];
        int sn = 0;
        spec[sn++] = '%';
        bool left = false;
        while (*f && wcschr(L"-+ #0", *f)) {
            if (*f == L'-') left = true;
            if (sn < 8) spec[sn++] = (char)*f;
            f++;
        }
        int width = -1, prec = -1;
        if (*f == L'*') { width = va_arg(ap, int); f++; if (width < 0) { left = true; width = -width; if (sn < 9) spec[sn++] = '-'; } }
        else if (*f >= L'0' && *f <= L'9') { width = 0; while (*f >= L'0' && *f <= L'9') width = width * 10 + (*f++ - L'0'); }
        if (*f == L'.') {
            f++;
            prec = 0;
            if (*f == L'*') { prec = va_arg(ap, int); f++; }
            else while (*f >= L'0' && *f <= L'9') prec = prec * 10 + (*f++ - L'0');
        }
        enum { M_NONE, M_H, M_HH, M_L, M_LL, M_Z, M_J, M_T, M_BIGL } m = M_NONE;
        for (;; f++) {
            if (*f == L'h') m = m == M_H ? M_HH : M_H;
            else if (*f == L'l') m = m == M_L ? M_LL : M_L;
            else if (*f == L'z') m = M_Z;
            else if (*f == L'j') m = M_J;
            else if (*f == L't') m = M_T;
            else if (*f == L'L') m = M_BIGL;
            else if (*f == L'I' && f[1] == L'6' && f[2] == L'4') { m = M_LL; f += 2; }
            else break;
        }
        wchar_t c = *f;
        if (!c) break;
        if (c == L'c' || c == L'C') {
            wchar_t ch = (wchar_t)va_arg(ap, wint_t);
            put_text(&o, &ch, 1, width, left);
            continue;
        }
        if (c == L's' || c == L'S') {
            if (m == M_H || c == L'S') {
                const char *s = va_arg(ap, const char *);
                if (!s) s = "(null)";
                size_t len = prec >= 0 ? strnlen(s, (size_t)prec) : strlen(s);
                wchar_t small[256], *w = len < 256 ? small : malloc((len + 1) * sizeof *w);
                int k = w && len ? plat_utf8_to_utf16(s, (int)len, w, (int)len + 1) : 0;
                put_text(&o, w ? w : L"", (size_t)k, width, left);
                if (w != small) free(w);
            } else {
                const wchar_t *s = va_arg(ap, const wchar_t *);
                if (!s) s = L"(null)";
                put_text(&o, s, prec >= 0 ? wcsnlen(s, (size_t)prec) : wcslen(s), width, left);
            }
            continue;
        }
        /* numbers: the C library makes the text in ASCII */
        if (width >= 0) sn += snprintf(spec + sn, 12, "%d", width);
        if (prec >= 0) sn += snprintf(spec + sn, 12, ".%d", prec);
        char num[512];
        int k = 0;
        switch (c) {
        case L'd': case L'i': {
            intmax_t v = m == M_LL ? va_arg(ap, long long) : m == M_L ? va_arg(ap, long) : m == M_Z ? (intmax_t)va_arg(ap, size_t)
                       : m == M_J ? va_arg(ap, intmax_t) : m == M_T ? va_arg(ap, ptrdiff_t) : va_arg(ap, int);
            if (m == M_H) v = (short)v;
            if (m == M_HH) v = (signed char)v;
            snprintf(spec + sn, 4, "jd");
            k = snprintf(num, sizeof num, spec, v);
            break;
        }
        case L'u': case L'x': case L'X': case L'o': {
            uintmax_t v = m == M_LL ? va_arg(ap, unsigned long long) : m == M_L ? va_arg(ap, unsigned long)
                        : m == M_Z ? va_arg(ap, size_t) : m == M_J ? va_arg(ap, uintmax_t)
                        : m == M_T ? (uintmax_t)va_arg(ap, ptrdiff_t) : va_arg(ap, unsigned);
            if (m == M_H) v = (unsigned short)v;
            if (m == M_HH) v = (unsigned char)v;
            snprintf(spec + sn, 4, "j%c", (char)c);
            k = snprintf(num, sizeof num, spec, v);
            break;
        }
        case L'f': case L'F': case L'e': case L'E': case L'g': case L'G': {
            snprintf(spec + sn, 4, m == M_BIGL ? "L%c" : "%c", (char)c);
            if (m == M_BIGL) k = snprintf(num, sizeof num, spec, va_arg(ap, long double));
            else k = snprintf(num, sizeof num, spec, va_arg(ap, double));
            break;
        }
        case L'p': k = snprintf(num, sizeof num, "%p", va_arg(ap, void *)); break;
        default: put(&o, c); continue;
        }
        for (int i = 0; i < k && i < (int)sizeof num - 1; i++) put(&o, (wchar_t)(unsigned char)num[i]);
    }
    va_end(ap);
    if (cap) out[o.n < cap ? o.n : cap - 1] = 0;
    return o.n < cap ? (int)o.n : -1;
}

int plat_swprintf(wchar_t *out, size_t cap, const wchar_t *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = plat_vswprintf(out, cap, fmt, ap);
    va_end(ap);
    return n;
}

/* ---- strings ------------------------------------------------------------------------------------------------------ */

int plat_wcsicmp(const wchar_t *a, const wchar_t *b) { return plat_wcsnicmp(a, b, SIZE_MAX); }

int plat_wcsnicmp(const wchar_t *a, const wchar_t *b, size_t n) {
    for (; n; a++, b++, n--) {
        wchar_t x = *a, y = *b;
        if (x != y) {
            x = (wchar_t)towlower((wint_t)x);
            y = (wchar_t)towlower((wint_t)y);
            if (x != y) return x < y ? -1 : 1;
        }
        if (!x) return 0;
    }
    return 0;
}

wchar_t *plat_wcsdup(const wchar_t *s) {
    size_t n = wcslen(s) + 1;
    wchar_t *d = malloc(n * sizeof *d);
    return d ? memcpy(d, s, n * sizeof *d) : NULL;
}

char *plat_strdup(const char *s) {
    size_t n = strlen(s) + 1;
    char *d = malloc(n);
    return d ? memcpy(d, s, n) : NULL;
}

int plat_wcsncpy_s(wchar_t *out, size_t cap, const wchar_t *s, size_t n) {
    if (!out || !cap) return EINVAL;
    size_t len = s ? wcslen(s) : 0;
    if (n < len) len = n;            /* n characters at most; _TRUNCATE and the wcscpy_s value are larger than all */
    if (len >= cap) {
        if (n != _TRUNCATE) { out[0] = 0; return ERANGE; }
        len = cap - 1;
    }
    if (len) wmemcpy(out, s, len);
    out[len] = 0;
    return 0;
}

int plat_strncpy_s(char *out, size_t cap, const char *s, size_t n) {
    if (!out || !cap) return EINVAL;
    size_t len = s ? strlen(s) : 0;
    if (n < len) len = n;
    if (len >= cap) {
        if (n != _TRUNCATE) { out[0] = 0; return ERANGE; }
        len = cap - 1;
    }
    if (len) memcpy(out, s, len);
    out[len] = 0;
    return 0;
}

wchar_t *plat_wgetenv(const wchar_t *name) {
    static _Thread_local wchar_t *last;
    char *n8 = px_u8(name);
    const char *v = n8 ? getenv(n8) : NULL;
    free(n8);
    free(last);
    last = v ? px_wide(v) : NULL;
    return last;
}

FILE *plat_wfopen(const wchar_t *path, const wchar_t *mode) {
    PxPath p;
    char m[8];
    int k = 0;
    for (; mode[k] && k < 6; k++) m[k] = (char)mode[k];
    m[k] = 0;
    char *t = strchr(m, 't');        /* the text mode of Windows */
    if (t) memmove(t, t + 1, strlen(t));
    if (!px_path(&p, path)) return NULL;
    FILE *f = fopen(p.s, m);
    if (!f) px_errno();
    px_path_free(&p);
    return f;
}
