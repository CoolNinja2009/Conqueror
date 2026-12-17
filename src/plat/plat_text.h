/* plat_text.h: text conversion, case and locale order (see plat_base.h). On Windows the wide text is UTF-16. */
#ifndef CONQUEROR_PLAT_TEXT_H
#define CONQUEROR_PLAT_TEXT_H

#include "plat_base.h"

/* UTF-16 to UTF-8 and back, as the system converts (bad surrogates become U+FFFD). len < 0: up to the NUL.
 * out NULL or cap 0: returns the length that the result needs. Returns the units written (no NUL is added),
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
/* Lower case in place, n characters (Windows: CharLowerBuffW). */
void plat_lower(wchar_t *s, int n);   /* in place; n < 0: up to the NUL */

/* Changes case in place with the user's language rules. */
typedef enum PlatCase { PLAT_CASE_LOWER, PLAT_CASE_UPPER, PLAT_CASE_TITLE } PlatCase;
void plat_change_case(wchar_t *s, int n, PlatCase how);

/* A sort key for name in the user's order: case ignored, digits as numbers (LCMapStringEx LCMAP_SORTKEY).
 * Compare two keys with memcmp. out NULL: returns the size the key needs. Returns the bytes written, 0 on
 * failure. */
int plat_sort_key(const wchar_t *name, int len, uint8_t *out, int cap);

#endif
