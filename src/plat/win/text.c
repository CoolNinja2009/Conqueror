/* text.c: text conversion, case and sort keys on Windows (plat_text.h). */
#include "win.h"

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

int plat_cmp_ci(const wchar_t *a, int an, const wchar_t *b, int bn) {
    int r = CompareStringOrdinal(a, an, b, bn, TRUE);
    return r == CSTR_LESS_THAN ? -1 : r == CSTR_GREATER_THAN ? 1 : r == CSTR_EQUAL ? 0 : (a < b ? -1 : 1);
}

void plat_lower(wchar_t *s, int n) {
    if (s && n < 0) n = (int)wcslen(s);
    if (s && n > 0) CharLowerBuffW(s, (DWORD)n);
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
