/* text.c: text conversion, case and sort keys on Windows (plat_text.h). */
#include "win.h"
#if defined(_M_X64)
#include <emmintrin.h>
#endif

int plat_utf16_to_utf8(const wchar_t *w, int len, char *out, int cap) {
    if (!w || len == 0) return 0;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, len, out && cap > 0 ? out : NULL, out ? cap : 0, NULL, NULL);
    if (n <= 0) return 0;
    if (len < 0) n--;   /* the NUL that the system counted */
    return n;
}

int plat_utf8_to_utf16(const char *s, int len, wchar_t *out, int cap) {
    if (!s || len == 0) return 0;
    int n = MultiByteToWideChar(CP_UTF8, 0, s, len, out && cap > 0 ? out : NULL, out ? cap : 0);
    if (n <= 0) return 0;
    if (len < 0) n--;
    return n;
}

uint32_t plat_ansi_code_page(void) { return GetACP(); }

int plat_cp_to_utf16(uint32_t cp, const char *s, int len, wchar_t *out, int cap) {
    if (!s || len == 0) return 0;
    int n = MultiByteToWideChar(cp, MB_ERR_INVALID_CHARS, s, len, out && cap > 0 ? out : NULL, out ? cap : 0);
    if (n <= 0 && GetLastError() == ERROR_INVALID_FLAGS)   /* code pages such as 50220 take no flags */
        n = MultiByteToWideChar(cp, 0, s, len, out && cap > 0 ? out : NULL, out ? cap : 0);
    if (n <= 0) return 0;
    if (len < 0) n--;
    return n;
}

int plat_utf16_to_cp(uint32_t cp, const wchar_t *w, int len, char *out, int cap, bool *lossy) {
    if (lossy) *lossy = false;
    if (!w || len == 0) return 0;
    char *o = out && cap > 0 ? out : NULL;
    int ocap = out ? cap : 0;
    int n;
    if (cp == CP_UTF8) {
        /* UTF-8 has a form for every character. Only a lone surrogate is lost (it becomes U+FFFD). */
        n = WideCharToMultiByte(cp, WC_ERR_INVALID_CHARS, w, len, o, ocap, NULL, NULL);
        if (n <= 0 && GetLastError() == ERROR_NO_UNICODE_TRANSLATION) {
            if (lossy) *lossy = true;
            n = WideCharToMultiByte(cp, 0, w, len, o, ocap, NULL, NULL);
        }
    } else {
        BOOL used = FALSE;
        n = WideCharToMultiByte(cp, WC_NO_BEST_FIT_CHARS, w, len, o, ocap, NULL, &used);
        if (n <= 0 && (GetLastError() == ERROR_INVALID_FLAGS || GetLastError() == ERROR_INVALID_PARAMETER)) {
            n = WideCharToMultiByte(cp, 0, w, len, o, ocap, NULL, NULL);
            used = FALSE;
        }
        if (n > 0 && used && lossy) *lossy = true;
    }
    if (n <= 0) return 0;
    if (len < 0) n--;
    return n;
}

int plat_cmp_ci(const wchar_t *a, int an, const wchar_t *b, int bn) {
    int r = CompareStringOrdinal(a, an, b, bn, TRUE);
    return r == CSTR_LESS_THAN ? -1 : r == CSTR_GREATER_THAN ? 1 : r == CSTR_EQUAL ? 0 : (a < b ? -1 : 1);
}

/* One character without its case. A to Z become small, as in _wcsicmp, so the order of such names stays the same. */
static wchar_t fold(wchar_t c) {
    if (c < 128) return c >= L'A' && c <= L'Z' ? c + 32 : c;
    wchar_t up = (wchar_t)(ULONG_PTR)CharUpperW((LPWSTR)(ULONG_PTR)c);
    return up < 128 ? c : up;
}

int plat_path_ncmp(const wchar_t *a, const wchar_t *b, size_t n) {
    for (; n; a++, b++, n--) {
        if (*a != *b) {
            wchar_t x = fold(*a), y = fold(*b);
            if (x != y) return x < y ? -1 : 1;
        } else if (!*a) break;
    }
    return 0;
}

int plat_path_cmp(const wchar_t *a, const wchar_t *b) { return plat_path_ncmp(a, b, SIZE_MAX); }

void plat_lower(wchar_t *s, int n) {
    if (s && n < 0) n = (int)wcslen(s);
    if (!s || n <= 0) return;
    int i = 0;
#if defined(_M_X64)
    for (__m128i high = _mm_set1_epi16(-128), z = _mm_setzero_si128(); i + 8 <= n; i += 8) {
        __m128i v = _mm_loadu_si128((const __m128i *)(s + i));
        if (_mm_movemask_epi8(_mm_cmpeq_epi16(_mm_and_si128(v, high), z)) != 0xFFFF) break;     /* not all ASCII */
        __m128i up = _mm_and_si128(_mm_cmpgt_epi16(v, _mm_set1_epi16('A' - 1)), _mm_cmplt_epi16(v, _mm_set1_epi16('Z' + 1)));
        _mm_storeu_si128((__m128i *)(s + i), _mm_or_si128(v, _mm_and_si128(up, _mm_set1_epi16(32))));
    }
#endif
    for (; i < n && s[i] < 128; i++)        /* plain ASCII needs no call: a search does this for each name */
        if (s[i] >= L'A' && s[i] <= L'Z') s[i] += 32;
    if (i < n) CharLowerBuffW(s + i, (DWORD)(n - i));
}

void plat_change_case(wchar_t *s, int n, PlatCase how) {
    if (!s || n <= 0) return;
    DWORD flags = how == PLAT_CASE_UPPER ? LCMAP_UPPERCASE : how == PLAT_CASE_TITLE ? LCMAP_TITLECASE : LCMAP_LOWERCASE;
    LCMapStringEx(LOCALE_NAME_USER_DEFAULT, flags | LCMAP_LINGUISTIC_CASING, s, n, s, n, NULL, NULL, 0);
}

int plat_sort_key(const wchar_t *name, int len, uint8_t *out, int cap) {
    int n = LCMapStringEx(LOCALE_NAME_USER_DEFAULT, LCMAP_SORTKEY | SORT_DIGITSASNUMBERS | NORM_IGNORECASE, name, len,
                          out ? (wchar_t *)out : NULL, out ? cap : 0, NULL, NULL, 0);
    return n > 0 ? n : 0;
}
