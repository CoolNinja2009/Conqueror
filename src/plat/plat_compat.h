/* plat_compat.h: the Microsoft C functions that the shared code uses, for systems that do not have them.
 *
 * The build includes this file before each source file on these systems (cmake/linux.cmake, -include), so the shared
 * code needs no change. On Windows the file has nothing.
 *
 * The wide printf is Conqueror's own (src/plat/posix/compat.c). It has the rules of the Microsoft functions where the
 * shared code depends on them:
 *   - %s and %ls are wide text in a wide format, %hs and %S are UTF-8 text. %c and %lc are a wide character.
 *   - The result is -1 when the text does not fit. The text in the buffer is then cut, and it always has a NUL.
 *   - The locale has no effect, and a character that is not valid (U+DC80 to U+DCFF, plat_base.h) stays as it is. */
#ifndef CONQUEROR_PLAT_COMPAT_H
#define CONQUEROR_PLAT_COMPAT_H

#ifndef _WIN32

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <wchar.h>
#include <wctype.h>

#ifdef __cplusplus
extern "C" {
#endif

int plat_vswprintf(wchar_t *out, size_t cap, const wchar_t *fmt, va_list ap);
int plat_swprintf(wchar_t *out, size_t cap, const wchar_t *fmt, ...);
#undef swprintf
#undef vswprintf
#define swprintf plat_swprintf
#define vswprintf plat_vswprintf
#define _snwprintf plat_swprintf
#define _vsnwprintf plat_vswprintf
#define _snprintf snprintf

int      plat_wcsicmp(const wchar_t *a, const wchar_t *b);
int      plat_wcsnicmp(const wchar_t *a, const wchar_t *b, size_t n);
wchar_t *plat_wcsdup(const wchar_t *s);
char    *plat_strdup(const char *s);
wchar_t *plat_wgetenv(const wchar_t *name);        /* valid until the next call on this thread */
FILE    *plat_wfopen(const wchar_t *path, const wchar_t *mode);
#define _wcsicmp plat_wcsicmp
#define _wcsnicmp plat_wcsnicmp
#define _wcsdup plat_wcsdup
#define _strdup plat_strdup
#define _wgetenv plat_wgetenv
#define _wfopen plat_wfopen
#define _stricmp strcasecmp
#define _strnicmp strncasecmp
#define strtok_s strtok_r
#define wcstok_s wcstok
#define _fseeki64 fseeko
#define _ftelli64 ftello
#define _strtoui64 strtoull
#define _wcstoui64 wcstoull
#define _atoi64 atoll
#define _wtoi(s) ((int)wcstol((s), NULL, 10))
#define _wtoi64(s) ((int64_t)wcstoll((s), NULL, 10))

/* The bounded copies: the text is cut only with _TRUNCATE, else a text that is too long gives "" and an error. */
#define _TRUNCATE ((size_t)-1)
int plat_wcsncpy_s(wchar_t *out, size_t cap, const wchar_t *s, size_t n);
int plat_strncpy_s(char *out, size_t cap, const char *s, size_t n);
#define wcsncpy_s plat_wcsncpy_s
#define strncpy_s plat_strncpy_s
#define wcscpy_s(out, cap, s) plat_wcsncpy_s((out), (cap), (s), (size_t)-2)
#define wcscat_s(out, cap, s) plat_wcsncpy_s((out) + wcslen(out), (cap) - wcslen(out), (s), (size_t)-2)
#define strcpy_s(out, cap, s) plat_strncpy_s((out), (cap), (s), (size_t)-2)

/* The Microsoft order of the arguments: the result comes first. */
static inline int plat_localtime_s(struct tm *out, const time_t *t) { return localtime_r(t, out) ? 0 : 1; }
static inline int plat_gmtime_s(struct tm *out, const time_t *t) { return gmtime_r(t, out) ? 0 : 1; }
#define localtime_s plat_localtime_s
#define gmtime_s plat_gmtime_s
#define _mkgmtime timegm

#ifdef __cplusplus
}
#endif

#endif
#endif
