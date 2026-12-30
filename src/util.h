/* util.h: strings and paths. Filesystem paths are wide (UTF-16) everywhere
 * below the UI; the UI gets UTF-8, converted here. */
#ifndef SPLORER_UTIL_H
#define SPLORER_UTIL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

#include "plat/plat_text.h"   /* PLAT_SEP, plat_is_sep, plat_path_cmp */

#define countof(a) ((int)(sizeof(a) / sizeof((a)[0])))

/* UTF-16 -> UTF-8 into out (always NUL-terminated). len < 0: up to the NUL. Returns bytes written. */
int   u8_from_w(char *out, int cap, const wchar_t *w, int len);
/* UTF-8 -> UTF-16 into out (always NUL-terminated). Returns characters written. */
int   w_from_u8(wchar_t *out, int cap, const char *s, int len);
/* Heap copies (free()). */
char    *u8_dup_w(const wchar_t *w);
wchar_t *w_dup_u8(const char *s);
wchar_t *w_dup(const wchar_t *w);

/* Case-insensitive (Unicode, ordinal) comparisons of UTF-8. */
bool  u8_starts_with_ci(const char *s, const char *prefix);
bool  u8_contains_ci(const char *s, int s_len, const char *needle, int needle_len);
/* wcsstr with lengths: the first place of the needle, or NULL. Both have the same case already. */
const wchar_t *w_find(const wchar_t *s, int n, const wchar_t *needle, int needle_len);

/* Paths. A "dir path" is absolute, uses backslashes, has no trailing backslash
 * except for roots ("C:\", "\\server\share\"). */
bool  path_is_root(const wchar_t *p);
bool   path_same_root(const wchar_t *a, const wchar_t *b);   /* the same drive, share or remote location. No disk call */
/* Parent of p into out; false at a root. */
bool  path_parent(const wchar_t *p, wchar_t *out, int cap);
/* The last component ("Documents"), or the drive ("C:") for a root. */
const wchar_t *path_leaf(const wchar_t *p);
/* dir + "\" + name into out. */
bool  path_join(wchar_t *out, int cap, const wchar_t *dir, const wchar_t *name);
/* Normalises: full path, backslashes, no trailing backslash unless a root.
 * Doesn't touch the disk. */
bool  path_normalize(wchar_t *out, int cap, const wchar_t *p);
/* Each part of an existing path as the disk spells it ("c:\USERS\me" -> "C:\Users\me", short 8.3 names made
 * long). Parts that can't be found stay as they are. Touches the disk once per part. */
void  path_disk_case(wchar_t *p, int cap);
/* The \\?\ form when needed for Win32 calls on long paths. */
void  path_for_api(wchar_t *out, int cap, const wchar_t *p);
bool  path_dotted(const wchar_t *p);   /* Windows: a name in the full path ends in a dot or a space */
bool  win_arg_append(wchar_t *cmd, int cap, int *n, const wchar_t *arg);
bool  path_is_unc(const wchar_t *p);

/* Sizes and times for display. */
/* A name as the UI shows it. A control character and a byte that is not UTF-8 (both can be in a Linux name) become
 * U+FFFD. Returns s itself when it needs no change, else buf. Never use the result as a path. */
const char *name_for_view(const char *s, char *buf, size_t cap);
/* u8_from_w and name_for_view: a name that is only shown. */
void u8_for_view(char *out, int cap, const wchar_t *w);
void  fmt_size(char *out, int cap, uint64_t bytes);   /* "12.4 GB"; decimal unless fmt_size_units(true) */
void  fmt_size_units(bool binary);                      /* true: 1 KB is 1,024 bytes, as Explorer */
bool  fmt_size_is_binary(void);
void  fmt_time(char *out, int cap, uint64_t filetime);

uint64_t now_ms(void);

#endif
