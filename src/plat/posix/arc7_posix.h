/* arc7_posix.h: the few Windows calls of the 7-Zip adapter (src/plat/win/arc7/adapter.cpp) that the header MyWindows.h of 7-Zip
 * does not have. The text type of 7-Zip is wchar_t on each system. */
#pragma once
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

extern "C" {
#include "../plat_proc.h"
}

typedef PlatLib *HMODULE;
#define LoadLibraryExW(path, file, flags) plat_lib_open((path), 0)
#define GetProcAddress(m, name) plat_lib_symbol((m), (name))
#define FreeLibrary(m) plat_lib_close(m)

#define InterlockedIncrement(p) __atomic_add_fetch((p), 1, __ATOMIC_SEQ_CST)
#define InterlockedDecrement(p) __atomic_sub_fetch((p), 1, __ATOMIC_SEQ_CST)
#define SecureZeroMemory(p, n) explicit_bzero((p), (n))
#ifndef _TRUNCATE
#define _TRUNCATE ((size_t)-1)
#endif
static void copy_text(wchar_t *out, size_t cap, const wchar_t *s) {
    size_t n = s ? wcslen(s) : 0;
    if (n >= cap) n = cap - 1;
    if (n) memcpy(out, s, n * sizeof *out);
    out[n] = 0;
}
#undef wcsncpy_s
#define wcsncpy_s(out, cap, s, n) copy_text((out), (cap), (s))
#ifndef ERROR_NEGATIVE_SEEK
#define ERROR_NEGATIVE_SEEK 131
#endif
#define PropVariantInit(v) memset((v), 0, sizeof(PROPVARIANT))
#define PropVariantClear(v) VariantClear((VARIANTARG *)(v))
