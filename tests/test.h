/* test.h: a tiny test runner and disposable fixtures under %TEMP%.
 * On POSIX systems the build changes the \\ of a text in a test file to / (cmake/linux_tests.cmake), so that the paths fit. */
#ifndef SPLORER_TEST_H
#define SPLORER_TEST_H

#ifdef _WIN32
#include <windows.h>
#define FX_SEP L"\\"
#define FX_DOT L""       /* before a name that the test hides */
#else
#include "posix/win.h"
#include <locale.h>
#define FX_SEP L"/"
#define FX_DOT L"."      /* a name with a dot is hidden */
#endif
#include <stdio.h>
#include <string.h>
#include <wchar.h>

static int test_failures, test_checks;

#define CHECK(cond) do { test_checks++; if (!(cond)) { test_failures++; \
    printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_WSTR(a, b) do { test_checks++; if (wcscmp((a), (b)) != 0) { test_failures++; \
    printf("  FAIL %s:%d: \"%ls\" != \"%ls\"\n", __FILE__, __LINE__, (a), (b)); } } while (0)
#define TEST(name) static void name(void)
#define RUN(name) do { printf("%s\n", #name); name(); } while (0)
#define TEST_EXIT() (printf("%d checks, %d failed\n", test_checks, test_failures), test_failures ? 1 : 0)

static wchar_t fixture_root[MAX_PATH];

static void fx_path(wchar_t *out, const wchar_t *rel) {
    _snwprintf(out, MAX_PATH * 2, L"%ls" FX_SEP L"%ls", fixture_root, rel);
}
static void fx_dir(const wchar_t *rel) { wchar_t p[MAX_PATH * 2]; fx_path(p, rel); CreateDirectoryW(p, NULL); }
static void fx_file(const wchar_t *rel, const char *data) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    HANDLE h = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD w;
    if (data) WriteFile(h, data, (DWORD)strlen(data), &w, NULL);
    CloseHandle(h);
}

static void fx_remove_tree(const wchar_t *dir) {
    wchar_t pat[MAX_PATH * 2];
    _snwprintf(pat, MAX_PATH * 2, L"%ls" FX_SEP L"*", dir);
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW(pat, &fd);
    if (f != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            wchar_t p[MAX_PATH * 2];
            _snwprintf(p, MAX_PATH * 2, L"%ls" FX_SEP L"%ls", dir, fd.cFileName);
            if ((fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) RemoveDirectoryW(p);   /* a junction: never its target */
            else if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) fx_remove_tree(p);
            else { SetFileAttributesW(p, FILE_ATTRIBUTE_NORMAL); DeleteFileW(p); }
        } while (FindNextFileW(f, &fd));
        FindClose(f);
    }
    RemoveDirectoryW(dir);
}

/* A fresh fixture folder for this run: %TEMP%\Conqueror-<name>-<pid>. */
static void fx_begin(const wchar_t *name) {
#ifndef _WIN32
    setlocale(LC_CTYPE, "C.UTF-8");      /* printf stops at wide text without it */
#endif
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    _snwprintf(fixture_root, MAX_PATH, L"%lsConqueror-%ls-%lu", tmp, name, GetCurrentProcessId());
    fx_remove_tree(fixture_root);
    CreateDirectoryW(fixture_root, NULL);
    wchar_t full[MAX_PATH];
    GetLongPathNameW(fixture_root, full, MAX_PATH);   /* 8.3 forms in %TEMP% would confuse comparisons */
    wcscpy(fixture_root, full);
}
static void fx_end(void) { fx_remove_tree(fixture_root); }

#endif
