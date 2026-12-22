/* plat_text.h: text conversion, case and locale order (see plat_base.h). */
#ifndef CONQUEROR_PLAT_TEXT_H
#define CONQUEROR_PLAT_TEXT_H

#include "plat_base.h"

#include <wctype.h>

/* Wide text to UTF-8 and back, as the system converts (bad surrogates become U+FFFD). The wide text is UTF-16 on
 * Windows and UTF-32 on Linux, where U+DC80 to U+DCFF stand for the bytes that are not valid UTF-8 (plat_base.h). len < 0: up to the NUL.
 * out NULL or cap 0: returns the length that the result needs. Returns the units written without the NUL (with len < 0 a NUL follows them when there is room),
 * 0 when out is too small or on failure. */
int plat_utf16_to_utf8(const wchar_t *w, int len, char *out, int cap);
int plat_utf8_to_utf16(const char *s, int len, wchar_t *out, int cap);

/* The system ANSI code page (Windows: GetACP). 65001 means UTF-8. */
uint32_t plat_ansi_code_page(void);
/* Bytes in code page cp to UTF-16, with the same return rules as plat_utf8_to_utf16. Returns 0 on a byte sequence
 * that is not valid in cp (Windows: MB_ERR_INVALID_CHARS). */
int plat_cp_to_utf16(uint32_t cp, const char *s, int len, wchar_t *out, int cap);
/* UTF-16 to code page cp, with the same return rules. A character that has no form in cp does not get a similar
 * character (Windows: WC_NO_BEST_FIT_CHARS): it gets the default character, and *lossy (can be NULL) becomes true.
 * For cp 65001 (UTF-8), a lone surrogate sets *lossy. */
int plat_utf16_to_cp(uint32_t cp, const wchar_t *w, int len, char *out, int cap, bool *lossy);

/* Ordinal comparison that ignores case (the file system's rule): <0, 0 or >0. len < 0: up to the NUL. */
int  plat_cmp_ci(const wchar_t *a, int an, const wchar_t *b, int bn);
static inline bool plat_equal_ci(const wchar_t *a, int an, const wchar_t *b, int bn) { return plat_cmp_ci(a, an, b, bn) == 0; }
/* Two paths or names of files by the rule of the file system: Windows ignores the case, other systems do not. Do not
 * use these for extensions, search text or sort order: those ignore the case on all systems. */
#ifdef _WIN32
static inline int  plat_path_cmp(const wchar_t *a, const wchar_t *b) { return _wcsicmp(a, b); }
static inline int  plat_path_ncmp(const wchar_t *a, const wchar_t *b, size_t n) { return _wcsnicmp(a, b, n); }
static inline bool plat_path_equal(const wchar_t *a, int an, const wchar_t *b, int bn) { return plat_cmp_ci(a, an, b, bn) == 0; }
#else
static inline int  plat_path_cmp(const wchar_t *a, const wchar_t *b) { return wcscmp(a, b); }
static inline int  plat_path_ncmp(const wchar_t *a, const wchar_t *b, size_t n) { return wcsncmp(a, b, n); }
static inline bool plat_path_equal(const wchar_t *a, int an, const wchar_t *b, int bn) {
    size_t x = an < 0 ? wcslen(a) : (size_t)an, y = bn < 0 ? wcslen(b) : (size_t)bn;
    return x == y && (x == 0 || wmemcmp(a, b, x) == 0);
}
#endif
/* Lower case in place, n characters (Windows: CharLowerBuffW). */
void plat_lower(wchar_t *s, int n);   /* in place; n < 0: up to the NUL */

/* The form of a path that is a key (hash, database row): lower case on Windows, no change on other systems. */
static inline void plat_path_fold(wchar_t *s, int n) {
#ifdef _WIN32
    plat_lower(s, n);
#else
    (void)s; (void)n;
#endif
}
static inline wchar_t plat_path_fold_char(wchar_t c) {
#ifdef _WIN32
    return (wchar_t)towlower(c);
#else
    return c;
#endif
}

/* Changes case in place with the user's language rules. */
typedef enum PlatCase { PLAT_CASE_LOWER, PLAT_CASE_UPPER, PLAT_CASE_TITLE } PlatCase;
void plat_change_case(wchar_t *s, int n, PlatCase how);

/* A sort key for name in the user's order: case ignored, digits as numbers (LCMapStringEx LCMAP_SORTKEY).
 * Compare two keys with memcmp. out NULL: returns the size the key needs. Returns the bytes written, 0 on
 * failure. */
int plat_sort_key(const wchar_t *name, int len, uint8_t *out, int cap);

#endif
