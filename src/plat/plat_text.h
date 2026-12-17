/* plat_text.h: text conversion, case and locale order (see plat_base.h). On Windows the wide text is UTF-16. */
#ifndef CONQUEROR_PLAT_TEXT_H
#define CONQUEROR_PLAT_TEXT_H

#include "plat_base.h"

/* UTF-16 to UTF-8 and back, as the system converts (bad surrogates become U+FFFD). len < 0: up to the NUL.
 * out NULL or cap 0: returns the length that the result needs. Returns the units written (no NUL is added),
 * 0 when out is too small or on failure. */
int plat_utf16_to_utf8(const wchar_t *w, int len, char *out, int cap);
int plat_utf8_to_utf16(const char *s, int len, wchar_t *out, int cap);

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
