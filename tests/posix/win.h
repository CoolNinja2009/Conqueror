/* win.h: the Win32 calls that the tests use for their fixtures, on the POSIX platform layer. Only the tests include it (test.h),
 * so one test file serves all systems. It is not an emulation: each call does what the tests need. A test of a part that only
 * Windows has stays in #ifdef _WIN32. */
#ifndef CONQUEROR_TEST_WIN_H
#define CONQUEROR_TEST_WIN_H

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>

#include "../../src/plat/plat.h"
#include "../../src/plat/plat_fileop.h"
#include "../../src/plat/plat_proc.h"
#include "../../src/plat/plat_sync.h"
#include "../../src/plat/plat_text.h"

#define WX static __attribute__((unused))

typedef int BOOL;
typedef uint32_t DWORD, ULONG, UINT;
typedef uint16_t WORD;
typedef uint8_t BYTE;
typedef long LONG;                                 /* as PlatAtomic */
typedef int32_t HRESULT;
typedef uint64_t ULONGLONG, ULONG64;
typedef wchar_t *LPWSTR;
typedef const wchar_t *LPCWSTR;
typedef void *PSID, *PSECURITY_DESCRIPTOR;
typedef struct WxAcl { uint32_t mode; bool deny; } *PACL;
typedef struct FILETIME { DWORD dwLowDateTime, dwHighDateTime; } FILETIME;
typedef union LARGE_INTEGER { int64_t QuadPart; struct { DWORD LowPart; int32_t HighPart; }; } LARGE_INTEGER;
typedef union ULARGE_INTEGER { uint64_t QuadPart; struct { DWORD LowPart, HighPart; }; } ULARGE_INTEGER;
#define TRUE 1
#define FALSE 0
#define WINAPI
#define MAX_PATH 260
#define INFINITE PLAT_FOREVER
#define CP_UTF8 65001u
#define WAIT_OBJECT_0 0u
#define WAIT_TIMEOUT 258u
#define STILL_ACTIVE 259u

enum { ERROR_SUCCESS = 0, ERROR_FILE_NOT_FOUND = 2, ERROR_PATH_NOT_FOUND = 3, ERROR_ACCESS_DENIED = 5, ERROR_SHARING_VIOLATION = 32, ERROR_LOCK_VIOLATION = 33, ERROR_FILE_EXISTS = 80,
       ERROR_INVALID_PASSWORD = 86, ERROR_INVALID_PARAMETER = 87, ERROR_INVALID_NAME = 123, ERROR_DIR_NOT_EMPTY = 145, ERROR_ALREADY_EXISTS = 183 };
#define GENERIC_READ 0x80000000u
#define GENERIC_WRITE 0x40000000u
#define FILE_WRITE_ATTRIBUTES 0x100u
#define FILE_LIST_DIRECTORY 1u
#define FILE_ADD_FILE 2u
#define FILE_APPEND_DATA 4u
#define FILE_FLAG_SEQUENTIAL_SCAN 0u
#define FILE_SHARE_READ 1u
#define FILE_SHARE_WRITE 2u
#define FILE_SHARE_DELETE 4u
enum { CREATE_NEW = 1, CREATE_ALWAYS, OPEN_EXISTING, OPEN_ALWAYS, TRUNCATE_EXISTING };
enum { FILE_BEGIN, FILE_CURRENT, FILE_END };
#define FILE_ATTRIBUTE_READONLY 1u
#define FILE_ATTRIBUTE_HIDDEN 2u
#define FILE_ATTRIBUTE_SYSTEM 4u
#define FILE_ATTRIBUTE_DIRECTORY 0x10u
#define FILE_ATTRIBUTE_NORMAL 0x80u
#define FILE_ATTRIBUTE_REPARSE_POINT 0x400u
#define FILE_ATTRIBUTE_OFFLINE 0x1000u
#define FILE_ATTRIBUTE_PINNED 0x80000u
#define FILE_FLAG_BACKUP_SEMANTICS 0x02000000u
#define INVALID_FILE_ATTRIBUTES 0xFFFFFFFFu
#define MOVEFILE_REPLACE_EXISTING 1u
#define CREATE_NO_WINDOW 0x08000000u

/* ---- handles ---- */

typedef struct WxHandle { int kind, fd; void *object; bool dir; } *HANDLE;       /* kind: 1 file, 2 event, 3 process, 4 thread */
#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)
WX HANDLE wx_handle(int kind, int fd, void *object) {
    HANDLE h = object || kind == 1 ? calloc(1, sizeof *h) : NULL;
    if (h) { h->kind = kind; h->fd = fd; h->object = object; }
    return h;
}
WX BOOL CloseHandle(HANDLE h) {
    if (!h || h == INVALID_HANDLE_VALUE) return FALSE;
    if (h->kind == 1 || h->kind == 6) close(h->fd);
    if (h->kind == 1 && h->object) closedir(h->object);
    if (h->kind == 2) plat_event_free(h->object);
    if (h->kind == 3) plat_proc_free(h->object);
    if (h->kind == 4) plat_thread_free(h->object);
    free(h);
    return TRUE;
}
WX bool access_ok(const char *p) { return access(p, F_OK) == 0; }
WX DWORD GetLastError(void) { return plat_last_error(); }
WX void SetLastError(DWORD e) { plat_set_last_error(e); }
WX BOOL wx_result(int r) {
    if (r == 0) return TRUE;
    plat_set_last_error(errno == ENOENT ? ERROR_FILE_NOT_FOUND : errno == EEXIST ? ERROR_ALREADY_EXISTS : errno == ENOTEMPTY ? ERROR_DIR_NOT_EMPTY : errno == EACCES || errno == EPERM ? ERROR_ACCESS_DENIED : ERROR_INVALID_PARAMETER);
    return FALSE;
}

/* A path in UTF-8, in one of some buffers. */
WX const char *wx(const wchar_t *w) {
    static __thread char b[8][PATH_MAX];
    static __thread int n;
    char *o = b[n++ & 7];
    int k = plat_utf16_to_utf8(w ? w : L"", (int)wcslen(w ? w : L""), o, PATH_MAX - 1);
    o[k > 0 ? k : 0] = 0;
    return o;
}

/* ---- files ---- */

WX HANDLE CreateFileW(LPCWSTR path, DWORD access, DWORD share, void *sec, DWORD how, DWORD flags, HANDLE like) {
    (void)sec; (void)like;
    struct stat st;
    bool there = stat(wx(path), &st) == 0, write = (access & (GENERIC_WRITE | FILE_APPEND_DATA)) != 0;
    int f = write ? (access & GENERIC_READ ? O_RDWR : O_WRONLY) : O_RDONLY;
    if (access & FILE_APPEND_DATA) f |= O_APPEND;
    if (there && S_ISDIR(st.st_mode)) f = O_RDONLY | O_DIRECTORY;
    else if (how == CREATE_NEW) f |= O_CREAT | O_EXCL;
    else if (how == CREATE_ALWAYS) f |= O_CREAT | O_TRUNC;
    else if (how == OPEN_ALWAYS) f |= O_CREAT;
    else if (how == TRUNCATE_EXISTING) f |= O_TRUNC;
    int fd = open(wx(path), f | O_CLOEXEC, flags & FILE_ATTRIBUTE_READONLY ? 0444 : 0666);
    if (fd < 0) { wx_result(-1); return INVALID_HANDLE_VALUE; }
    /* the rule of plat_file_open (src/plat/posix/file.c) */
    if (!(share & FILE_SHARE_WRITE) && access && fstat(fd, &st) == 0 && S_ISREG(st.st_mode) &&
        flock(fd, (write || !share ? LOCK_EX : LOCK_SH) | LOCK_NB) && errno == EWOULDBLOCK) {
        close(fd);
        plat_set_last_error(PLAT_ERR_SHARING_VIOLATION);
        return INVALID_HANDLE_VALUE;
    }
    HANDLE h = wx_handle(1, fd, NULL);
    h->dir = (f & O_DIRECTORY) != 0;
    return h;
}
WX BOOL WriteFile(HANDLE h, const void *b, DWORD n, DWORD *put, void *o) {
    (void)o;
    DWORD k = 0;
    while (k < n) { ssize_t r = write(h->fd, (const char *)b + k, n - k); if (r <= 0) return wx_result(-1); k += (DWORD)r; }
    if (put) *put = k;
    return TRUE;
}
WX BOOL ReadFile(HANDLE h, void *b, DWORD n, DWORD *got, void *o) {
    (void)o;
    ssize_t r = read(h->fd, b, n);
    if (got) *got = r > 0 ? (DWORD)r : 0;
    return r >= 0;
}
WX BOOL FlushFileBuffers(HANDLE h) { return wx_result(fsync(h->fd)); }
WX BOOL GetFileSizeEx(HANDLE h, LARGE_INTEGER *n) { struct stat st; if (fstat(h->fd, &st)) return FALSE; n->QuadPart = st.st_size; return TRUE; }
WX DWORD GetFileSize(HANDLE h, DWORD *high) { LARGE_INTEGER n = { 0 }; GetFileSizeEx(h, &n); if (high) *high = (DWORD)n.HighPart; return n.LowPart; }
WX BOOL SetFilePointerEx(HANDLE h, LARGE_INTEGER to, LARGE_INTEGER *now, DWORD from) {
    off_t r = lseek(h->fd, to.QuadPart, from == FILE_BEGIN ? SEEK_SET : from == FILE_CURRENT ? SEEK_CUR : SEEK_END);
    if (now) now->QuadPart = r;
    return r >= 0;
}
WX DWORD SetFilePointer(HANDLE h, LONG to, LONG *high, DWORD from) {
    LARGE_INTEGER t = { .QuadPart = high ? (int64_t)((uint64_t)(uint32_t)*high << 32 | (uint32_t)to) : to }, n;
    SetFilePointerEx(h, t, &n, from);
    return n.LowPart;
}
WX BOOL SetEndOfFile(HANDLE h) { return wx_result(ftruncate(h->fd, lseek(h->fd, 0, SEEK_CUR))); }

enum { STD_INPUT_HANDLE = 0, STD_OUTPUT_HANDLE = 1, STD_ERROR_HANDLE = 2 };
WX HANDLE GetStdHandle(int fd) { return wx_handle(1, fd, NULL); }

/* The server end of a pipe: plat_pipe_client.h uses a Unix socket. */
enum { PIPE_ACCESS_DUPLEX = 3, PIPE_TYPE_BYTE = 0, PIPE_WAIT = 0 };
WX HANDLE CreateNamedPipeW(LPCWSTR name, DWORD a, DWORD b, DWORD n, DWORD out, DWORD in, DWORD ms, void *sec) {
    (void)a; (void)b; (void)n; (void)out; (void)in; (void)ms; (void)sec;
    struct sockaddr_un u = { .sun_family = AF_UNIX };
    snprintf(u.sun_path, sizeof u.sun_path, "%s", wx(name));
    unlink(u.sun_path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0 || bind(fd, (struct sockaddr *)&u, sizeof u) || listen(fd, 4)) { wx_result(-1); if (fd >= 0) close(fd); return INVALID_HANDLE_VALUE; }
    return wx_handle(1, fd, NULL);
}
WX BOOL ConnectNamedPipe(HANDLE h, void *o) {
    (void)o;
    int fd = accept(h->fd, NULL, NULL);
    if (fd < 0) return FALSE;
    close(h->fd);
    h->fd = fd;
    return TRUE;
}
WX BOOL DisconnectNamedPipe(HANDLE h) { shutdown(h->fd, SHUT_RDWR); return TRUE; }

WX uint64_t wx_ft(const struct timespec *t) { return ((uint64_t)t->tv_sec + 11644473600ull) * 10000000 + (uint64_t)t->tv_nsec / 100; }
WX struct timespec wx_ts(const FILETIME *f) {
    if (!f) return (struct timespec){ 0, UTIME_OMIT };
    uint64_t v = (uint64_t)f->dwHighDateTime << 32 | f->dwLowDateTime;
    return (struct timespec){ (time_t)((int64_t)(v / 10000000) - 11644473600ll), (long)(v % 10000000) * 100 };
}
WX FILETIME wx_filetime(uint64_t v) { return (FILETIME){ (DWORD)v, (DWORD)(v >> 32) }; }
WX BOOL SetFileTime(HANDLE h, const FILETIME *made, const FILETIME *read_, const FILETIME *written) {
    (void)made;                                                 /* Linux has no call for the birth time */
    struct timespec t[2] = { wx_ts(read_), wx_ts(written) };
    return wx_result(futimens(h->fd, t));
}
WX void GetSystemTimeAsFileTime(FILETIME *f) { struct timespec t; clock_gettime(CLOCK_REALTIME, &t); *f = wx_filetime(wx_ft(&t)); }
typedef struct SYSTEMTIME { WORD wYear, wMonth, wDayOfWeek, wDay, wHour, wMinute, wSecond, wMilliseconds; } SYSTEMTIME;
WX BOOL SystemTimeToFileTime(const SYSTEMTIME *s, FILETIME *f) {
    struct tm m = { .tm_year = s->wYear - 1900, .tm_mon = s->wMonth - 1, .tm_mday = s->wDay, .tm_hour = s->wHour, .tm_min = s->wMinute, .tm_sec = s->wSecond };
    struct timespec t = { timegm(&m), s->wMilliseconds * 1000000L };
    *f = wx_filetime(wx_ft(&t));
    return TRUE;
}

/* A hidden item has a dot at the start of its name. A read-only file has no write permission. */
WX DWORD wx_attrs(const char *p, const struct stat *st) {
    const char *leaf = strrchr(p, '/');
    leaf = leaf ? leaf + 1 : p;
    DWORD a = (S_ISDIR(st->st_mode) ? FILE_ATTRIBUTE_DIRECTORY : 0u) | (S_ISLNK(st->st_mode) ? FILE_ATTRIBUTE_REPARSE_POINT : 0u) | (st->st_mode & 0222 || S_ISLNK(st->st_mode) ? 0u : FILE_ATTRIBUTE_READONLY) |
              (leaf[0] == '.' && leaf[1] && strcmp(leaf, "..") ? FILE_ATTRIBUTE_HIDDEN : 0u);
    return a ? a : FILE_ATTRIBUTE_NORMAL;
}
WX DWORD GetFileAttributesW(LPCWSTR path) {
    struct stat st;
    if (lstat(wx(path), &st)) { wx_result(-1); return INVALID_FILE_ATTRIBUTES; }
    return wx_attrs(wx(path), &st);
}
WX BOOL SetFileAttributesW(LPCWSTR path, DWORD a) {
    struct stat st;
    if (stat(wx(path), &st)) return wx_result(-1);
    return wx_result(chmod(wx(path), a & FILE_ATTRIBUTE_READONLY ? st.st_mode & 07555 : (st.st_mode & 07777) | 0200));
}
typedef struct WIN32_FILE_ATTRIBUTE_DATA { DWORD dwFileAttributes; FILETIME ftCreationTime, ftLastAccessTime, ftLastWriteTime; DWORD nFileSizeHigh, nFileSizeLow; } WIN32_FILE_ATTRIBUTE_DATA;
enum { GetFileExInfoStandard };
WX BOOL GetFileAttributesExW(LPCWSTR path, int level, void *out) {
    WIN32_FILE_ATTRIBUTE_DATA *d = out;
    struct stat st;
    (void)level;
    if (lstat(wx(path), &st)) return wx_result(-1);
    *d = (WIN32_FILE_ATTRIBUTE_DATA){ wx_attrs(wx(path), &st), wx_filetime(wx_ft(&st.st_ctim)), wx_filetime(wx_ft(&st.st_atim)), wx_filetime(wx_ft(&st.st_mtim)), (DWORD)((uint64_t)st.st_size >> 32), (DWORD)st.st_size };
    return TRUE;
}

WX BOOL DeleteFileW(LPCWSTR p) { return wx_result(unlink(wx(p))); }
WX BOOL CreateDirectoryW(LPCWSTR p, void *sec) { (void)sec; return wx_result(mkdir(wx(p), 0777)); }
WX BOOL RemoveDirectoryW(LPCWSTR p) { struct stat st; return wx_result(lstat(wx(p), &st) == 0 && S_ISLNK(st.st_mode) ? unlink(wx(p)) : rmdir(wx(p))); }
WX BOOL MoveFileExW(LPCWSTR a, LPCWSTR b, DWORD flags) {
    if (!(flags & MOVEFILE_REPLACE_EXISTING) && access(wx(b), F_OK) == 0) { errno = EEXIST; return wx_result(-1); }
    return wx_result(rename(wx(a), wx(b)));
}
WX BOOL MoveFileW(LPCWSTR a, LPCWSTR b) { return MoveFileExW(a, b, 0); }
WX BOOL CreateHardLinkW(LPCWSTR new_, LPCWSTR old, void *sec) { (void)sec; return wx_result(link(wx(old), wx(new_))); }
WX BOOL CreateSymbolicLinkW(LPCWSTR new_, LPCWSTR target, DWORD flags) { (void)flags; return wx_result(symlink(wx(target), wx(new_))); }
WX BOOL CopyFileW(LPCWSTR a, LPCWSTR b, BOOL fail) {
    struct stat st;
    char buf[65536];
    int in = open(wx(a), O_RDONLY | O_CLOEXEC), out = in < 0 || fstat(in, &st) ? -1 : open(wx(b), O_WRONLY | O_CREAT | O_CLOEXEC | (fail ? O_EXCL : O_TRUNC), st.st_mode & 07777);
    bool ok = out >= 0;
    if (!ok) wx_result(-1);
    for (ssize_t n; ok && (n = read(in, buf, sizeof buf)) != 0; ) ok = n > 0 && write(out, buf, (size_t)n) == n;
    if (ok) futimens(out, (struct timespec[2]){ st.st_atim, st.st_mtim });
    if (in >= 0) close(in);
    if (out >= 0) close(out);
    return ok;
}

/* "mklink /J" is the only command: a symbolic link does the work of a junction. */
WX int _wsystem(const wchar_t *cmd) {
    char b[PATH_MAX * 2], *q[4];
    snprintf(b, sizeof b, "%s", wx(cmd));
    char *s = strstr(b, "mklink");
    for (int i = 0; s && i < 4; i++) { s = strchr(s, '"'); if (s) { q[i] = s; *s++ = 0; } }
    return s && symlink(q[2] + 1, q[0] + 1) == 0 ? 0 : 1;
}

typedef struct WIN32_FIND_DATAW { DWORD dwFileAttributes; FILETIME ftCreationTime, ftLastAccessTime, ftLastWriteTime; DWORD nFileSizeHigh, nFileSizeLow; wchar_t cFileName[MAX_PATH]; } WIN32_FIND_DATAW;
typedef struct WxFind { DIR *d; char dir[PATH_MAX], mask[256]; } WxFind;
WX BOOL FindNextFileW(HANDLE h, WIN32_FIND_DATAW *out) {
    WxFind *f = (WxFind *)(void *)h;
    for (struct dirent *e; (e = readdir(f->d)) != NULL; ) {
        char p[PATH_MAX + 300];
        struct stat st;
        if (strcmp(f->mask, "*.*") && fnmatch(f->mask, e->d_name, FNM_CASEFOLD | FNM_NOESCAPE)) continue;
        snprintf(p, sizeof p, "%s/%s", f->dir, e->d_name);
        if (lstat(p, &st)) continue;
        *out = (WIN32_FIND_DATAW){ .dwFileAttributes = wx_attrs(p, &st), .ftCreationTime = wx_filetime(wx_ft(&st.st_ctim)), .ftLastAccessTime = wx_filetime(wx_ft(&st.st_atim)),
                                   .ftLastWriteTime = wx_filetime(wx_ft(&st.st_mtim)), .nFileSizeHigh = (DWORD)((uint64_t)st.st_size >> 32), .nFileSizeLow = (DWORD)st.st_size };
        int n = plat_utf8_to_utf16(e->d_name, (int)strlen(e->d_name), out->cFileName, MAX_PATH - 1);
        out->cFileName[n > 0 ? n : 0] = 0;
        return TRUE;
    }
    return FALSE;
}
WX BOOL FindClose(HANDLE h) { WxFind *f = (WxFind *)(void *)h; if (!f || h == INVALID_HANDLE_VALUE) return FALSE; closedir(f->d); free(f); return TRUE; }
WX HANDLE FindFirstFileW(LPCWSTR pattern, WIN32_FIND_DATAW *out) {
    WxFind *f = calloc(1, sizeof *f);
    snprintf(f->dir, sizeof f->dir, "%s", wx(pattern));
    char *s = strrchr(f->dir, '/');
    snprintf(f->mask, sizeof f->mask, "%s", s ? s + 1 : f->dir);
    if (s) *s = 0; else strcpy(f->dir, ".");
    f->d = opendir(f->dir[0] ? f->dir : "/");
    if (!f->d) { wx_result(-1); free(f); return INVALID_HANDLE_VALUE; }
    if (FindNextFileW((HANDLE)(void *)f, out)) return (HANDLE)(void *)f;
    FindClose((HANDLE)(void *)f);
    plat_set_last_error(ERROR_FILE_NOT_FOUND);
    return INVALID_HANDLE_VALUE;
}

enum { FindExInfoBasic, FindExSearchNameMatch };
WX HANDLE FindFirstFileExW(LPCWSTR p, int level, void *out, int what, void *filter, DWORD flags) { (void)level; (void)what; (void)filter; (void)flags; return FindFirstFileW(p, out); }

WX DWORD GetTempPathW(DWORD cap, LPWSTR out) {
    const char *t = getenv("TMPDIR");
    int n = plat_utf8_to_utf16(t && *t ? t : "/tmp", t && *t ? (int)strlen(t) : 4, out, (int)cap - 2);
    wcscpy(out + n, L"/");
    return (DWORD)n + 1;
}
WX DWORD GetLongPathNameW(LPCWSTR p, LPWSTR out, DWORD cap) { size_t n = wcslen(p); if (n >= cap) return (DWORD)n + 1; if (out != p) wcscpy(out, p); return (DWORD)n; }
WX DWORD GetShortPathNameW(LPCWSTR p, LPWSTR out, DWORD cap) { return GetLongPathNameW(p, out, cap); }
WX DWORD GetModuleFileNameW(void *m, LPWSTR out, DWORD cap) { (void)m; return plat_exe_path(out, (int)cap) ? (DWORD)wcslen(out) : 0; }

/* ---- text and the environment ---- */

WX int WideCharToMultiByte(UINT cp, DWORD f, LPCWSTR w, int n, char *out, int cap, const char *d, BOOL *used) {
    (void)cp; (void)f; (void)d; (void)used;
    int all = n < 0 ? (int)wcslen(w) + 1 : n;
    return plat_utf16_to_utf8(w, all, out, cap);
}
WX int MultiByteToWideChar(UINT cp, DWORD f, const char *s, int n, LPWSTR out, int cap) { (void)cp; (void)f; return plat_utf8_to_utf16(s, n < 0 ? (int)strlen(s) + 1 : n, out, cap); }
WX BOOL SetEnvironmentVariableW(LPCWSTR name, LPCWSTR value) {
    if (!value) return wx_result(unsetenv(wx(name)));
    size_t cap = wcslen(value) * 4 + 1;
    char *v = malloc(cap);
    int k = plat_utf16_to_utf8(value, (int)wcslen(value), v, (int)cap - 1);
    v[k > 0 ? k : 0] = 0;
    BOOL ok = wx_result(setenv(wx(name), v, 1));
    free(v);
    return ok;
}

/* As in the C library of Microsoft, no value removes the variable. */
WX int _putenv_s(const char *name, const char *value) { return *value ? setenv(name, value, 1) : unsetenv(name); }

WX int _putenv(const char *text) {
    const char *eq = strchr(text, '=');
    char name[128];
    if (!eq || eq == text || (size_t)(eq - text) >= sizeof name) return -1;
    memcpy(name, text, (size_t)(eq - text));
    name[eq - text] = 0;
    return _putenv_s(name, eq + 1);
}
WX int _wputenv(const wchar_t *pair) {   /* "NAME=value", or "NAME=" to remove it */
    wchar_t name[256];
    const wchar_t *eq = wcschr(pair, L'=');
    if (!eq || eq - pair >= 256) return -1;
    wmemcpy(name, pair, (size_t)(eq - pair));
    name[eq - pair] = 0;
    return SetEnvironmentVariableW(name, eq[1] ? eq + 1 : NULL) ? 0 : -1;
}
WX DWORD GetEnvironmentVariableW(LPCWSTR name, LPWSTR out, DWORD cap) { return (DWORD)plat_env_get(wcscmp(name, L"USERPROFILE") ? name : L"HOME", out, (int)cap); }
WX DWORD GetEnvironmentVariableA(const char *name, char *out, DWORD cap) {
    const char *v = getenv(name);
    if (!v) return 0;
    size_t n = strlen(v);
    if (n >= cap) return (DWORD)n + 1;
    memcpy(out, v, n + 1);
    return (DWORD)n;
}
enum { SEM_FAILCRITICALERRORS = 1, COINIT_APARTMENTTHREADED = 2 };
#define SetErrorMode(m) ((void)(m))
#define CoInitializeEx(a, b) ((void)(b))
#define CoUninitialize() ((void)0)
WX BOOL SetConsoleOutputCP(UINT cp) { (void)cp; return TRUE; }
WX wchar_t *_wcsupr(wchar_t *s) { for (wchar_t *p = s; *p; p++) *p = (wchar_t)towupper((wint_t)*p); return s; }
WX wchar_t *CharUpperW(wchar_t *s) { for (wchar_t *p = s; *p; p++) *p = (wchar_t)towupper((wint_t)*p); return s; }
WX DWORD CharUpperBuffW(wchar_t *s, DWORD n) { for (DWORD i = 0; i < n; i++) s[i] = (wchar_t)towupper((wint_t)s[i]); return n; }
WX DWORD CharLowerBuffW(wchar_t *s, DWORD n) { for (DWORD i = 0; i < n; i++) s[i] = (wchar_t)towlower((wint_t)s[i]); return n; }

/* ---- time, events, threads and processes ---- */

WX void Sleep(DWORD ms) { plat_sleep(ms); }
WX ULONGLONG GetTickCount64(void) { return plat_ticks_ms(); }
WX DWORD GetTickCount(void) { return (DWORD)plat_ticks_ms(); }
WX BOOL QueryPerformanceFrequency(LARGE_INTEGER *f) { f->QuadPart = 1000000000; return TRUE; }
WX BOOL QueryPerformanceCounter(LARGE_INTEGER *c) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); c->QuadPart = t.tv_sec * 1000000000ll + t.tv_nsec; return TRUE; }
WX HANDLE GetCurrentThread(void) { return NULL; }
WX BOOL QueryThreadCycleTime(HANDLE h, ULONG64 *n) { (void)h; struct timespec t; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t); *n = (ULONG64)t.tv_sec * 1000000000u + (ULONG64)t.tv_nsec; return TRUE; }
#define InterlockedIncrement(p) __atomic_add_fetch(p, 1, __ATOMIC_SEQ_CST)
#define InterlockedDecrement(p) __atomic_sub_fetch(p, 1, __ATOMIC_SEQ_CST)
#define InterlockedExchange(p, v) __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST)
#define InterlockedExchangeAdd(p, v) __atomic_fetch_add(p, v, __ATOMIC_SEQ_CST)

WX HANDLE CreateEventW(void *sec, BOOL manual, BOOL set, LPCWSTR name) { (void)sec; (void)name; return wx_handle(2, -1, plat_event_new(manual, set)); }
WX BOOL SetEvent(HANDLE h) { plat_event_set(h->object); return TRUE; }
WX BOOL ResetEvent(HANDLE h) { plat_event_reset(h->object); return TRUE; }
WX DWORD WaitForSingleObject(HANDLE h, DWORD ms) {
    if (h && h->kind == 7) {
        char p[64];
        snprintf(p, sizeof p, "/proc/self/task/%u", (unsigned)(uintptr_t)h->object);
        for (DWORD t = 0; ; t += 10) { if (!access_ok(p)) return WAIT_OBJECT_0; if (t >= ms) return WAIT_TIMEOUT; plat_sleep(10); }
    }
    if (h && h->kind == 6) { struct pollfd p = { h->fd, POLLIN, 0 }; return poll(&p, 1, (int)ms) > 0 ? WAIT_OBJECT_0 : WAIT_TIMEOUT; }
    return h && h->object && plat_wait(h->object, ms) ? WAIT_OBJECT_0 : WAIT_TIMEOUT;
}
WX DWORD WaitForMultipleObjects(DWORD n, const HANDLE *h, BOOL all, DWORD ms) {
    (void)all;                                                 /* the tests wait for all */
    for (DWORD i = 0; i < n; i++) if (WaitForSingleObject(h[i], ms)) return WAIT_TIMEOUT;
    return WAIT_OBJECT_0;
}
typedef struct WxThread { DWORD (*fn)(void *); void *arg; } WxThread;
WX unsigned wx_thread(void *p) { WxThread t = *(WxThread *)p; free(p); return t.fn(t.arg); }
WX HANDLE CreateThread(void *sec, size_t stack, DWORD (*fn)(void *), void *arg, DWORD flags, DWORD *id) {
    (void)sec; (void)stack; (void)flags; (void)id;
    WxThread *t = malloc(sizeof *t);
    *t = (WxThread){ fn, arg };
    return wx_handle(4, -1, plat_thread_start(wx_thread, t));
}

WX DWORD GetCurrentProcessId(void) { return (DWORD)getpid(); }
typedef struct STARTUPINFOW { DWORD cb, dwFlags; WORD wShowWindow; HANDLE hStdInput, hStdOutput, hStdError; } STARTUPINFOW;
typedef struct PROCESS_INFORMATION { HANDLE hProcess, hThread; DWORD dwProcessId, dwThreadId; } PROCESS_INFORMATION;
WX BOOL CreateProcessW(LPCWSTR exe, LPWSTR cl, void *a, void *b, BOOL inherit, DWORD flags, void *env, LPCWSTR cwd, STARTUPINFOW *si, PROCESS_INFORMATION *pi) {
    (void)a; (void)b; (void)inherit; (void)flags; (void)env; (void)si;
    PlatProcSpec s = { .exe = exe, .cmdline = cl, .cwd = cwd };
    PlatProc *p = plat_proc_start(&s);
    *pi = (PROCESS_INFORMATION){ .hProcess = p ? wx_handle(3, -1, p) : NULL };
    if (p) pi->dwProcessId = plat_proc_id(p);
    return p != NULL;
}
WX BOOL GetExitCodeProcess(HANDLE h, DWORD *code) {
    if (h->kind == 6) { *code = WaitForSingleObject(h, 0) == WAIT_OBJECT_0 ? 0 : STILL_ACTIVE; return TRUE; }
    if (!plat_proc_exit_code(h->object, code)) *code = STILL_ACTIVE;
    return TRUE;
}
WX BOOL TerminateProcess(HANDLE h, UINT code) {
    if (!h) _exit((int)code);                      /* GetCurrentProcess() */
    if (h->kind == 6) return syscall(SYS_pidfd_send_signal, h->fd, SIGKILL, NULL, 0) == 0;
    plat_proc_kill(h->object, code); return TRUE; }
/* The process table, and another process by its id. */
typedef struct PROCESSENTRY32W { DWORD dwSize, th32ProcessID, th32ParentProcessID; wchar_t szExeFile[MAX_PATH]; } PROCESSENTRY32W;
enum { TH32CS_SNAPPROCESS = 2, PROCESS_TERMINATE = 1, PROCESS_QUERY_LIMITED_INFORMATION = 0x1000, SYNCHRONIZE = 0x100000 };
WX bool wx_stat(int pid, char *name, int *parent, unsigned long long *start) {
    char p[64], b[1024], state;
    snprintf(p, sizeof p, "/proc/%d/stat", pid);
    FILE *f = fopen(p, "re");
    size_t n = f ? fread(b, 1, sizeof b - 1, f) : 0;
    if (f) fclose(f);
    b[n] = 0;
    char *l = strchr(b, '('), *r = strrchr(b, ')');
    if (!l || !r) return false;
    *r = 0;
    snprintf(name, 64, "%s", l + 1);
    return sscanf(r + 2, "%c %d %*d %*d %*d %*d %*u %*u %*u %*u %*u %*u %*u %*d %*d %*d %*d %*d %*d %llu", &state, parent, start) == 3 && state != 'Z';
}
WX HANDLE CreateToolhelp32Snapshot(DWORD what, DWORD pid) { (void)what; (void)pid; HANDLE h = wx_handle(1, open("/proc", O_RDONLY | O_CLOEXEC), NULL); h->object = fdopendir(dup(h->fd)); return h; }
WX BOOL Process32NextW(HANDLE h, PROCESSENTRY32W *e) {
    for (struct dirent *d; (d = readdir(h->object)) != NULL; ) {
        char name[64];
        int pid = atoi(d->d_name), parent;
        unsigned long long start;
        if (pid <= 0 || !wx_stat(pid, name, &parent, &start)) continue;
        e->th32ProcessID = (DWORD)pid;
        e->th32ParentProcessID = (DWORD)parent;
        swprintf(e->szExeFile, MAX_PATH, L"%hs", name);
        return TRUE;
    }
    return FALSE;
}
WX BOOL Process32FirstW(HANDLE h, PROCESSENTRY32W *e) { rewinddir(h->object); return Process32NextW(h, e); }
WX HANDLE OpenProcess(DWORD access, BOOL inherit, DWORD pid) {
    (void)access; (void)inherit;
    int fd = (int)syscall(SYS_pidfd_open, (pid_t)pid, 0);
    return fd < 0 ? NULL : wx_handle(6, fd, (void *)(intptr_t)pid);
}
WX BOOL QueryFullProcessImageNameW(HANDLE h, DWORD how, LPWSTR out, DWORD *cap) {
    char link[64], path[PATH_MAX];
    (void)how;
    snprintf(link, sizeof link, "/proc/%d/exe", (int)(intptr_t)h->object);
    ssize_t n = readlink(link, path, sizeof path - 1);
    if (n < 0) return wx_result(-1);
    path[n] = 0;
    int k = plat_utf8_to_utf16(path, -1, out, (int)*cap);
    *cap = (DWORD)k;
    return k > 0;
}
WX BOOL GetProcessTimes(HANDLE h, FILETIME *c, FILETIME *e, FILETIME *k, FILETIME *u) {
    char name[64];
    int parent;
    unsigned long long start = 0;
    (void)e; (void)k; (void)u;
    if (!wx_stat((int)(intptr_t)h->object, name, &parent, &start)) return FALSE;
    *c = wx_filetime(start + 1);
    return TRUE;
}
/* A thread by its id: it can be waited for only to see if it ended. */
WX HANDLE OpenThread(DWORD access, BOOL inherit, DWORD id) {
    char p[64];
    (void)access; (void)inherit;
    snprintf(p, sizeof p, "/proc/self/task/%u", id);
    for (int i = 0; i < 100 && access_ok(p); i++) plat_sleep(5);    /* the system removes an ended thread a moment later */
    return access_ok(p) ? wx_handle(7, -1, (void *)(uintptr_t)id) : NULL;
}

/* The arguments of a command line, as the platform layer reads them when it starts a program. */
char **px_argv(const wchar_t *cl, int *argc);
WX wchar_t **CommandLineToArgvW(const wchar_t *cl, int *n) {
    char **v = px_argv(cl, n);
    size_t size = (wcslen(cl) + 2) * sizeof(wchar_t) * 2 + ((size_t)*n + 1) * sizeof(wchar_t *);
    wchar_t **out = v ? calloc(1, size) : NULL, *o = (wchar_t *)(out + *n + 1);
    for (int i = 0; out && i < *n; i++) {
        out[i] = o;
        o += plat_utf8_to_utf16(v[i], (int)strlen(v[i]), o, (int)strlen(v[i]) + 1) + 1;
    }
    free(v);
    return out;
}
WX wchar_t **wx_args(int argc, char **argv) {
    static wchar_t **w;                     /* it stays for the life of the test */
    w = calloc((size_t)argc + 1, sizeof *w);
    for (int i = 0; i < argc; i++) {
        size_t n = strlen(argv[i]) + 1;
        w[i] = calloc(n, sizeof **w);
        plat_utf8_to_utf16(argv[i], (int)n, w[i], (int)n);
    }
    return w;
}
WX void *LocalFree(void *p) { free(p); return NULL; }

/* ---- a folder that nobody can read: the tests change the ACL, here the mode changes ---- */

#define TOKEN_QUERY 8u
enum { TokenUser = 1, SE_FILE_OBJECT = 1, DACL_SECURITY_INFORMATION = 4, UNPROTECTED_DACL_SECURITY_INFORMATION = 0, DENY_ACCESS = 3, REVOKE_ACCESS = 4, TRUSTEE_IS_SID = 0, TRUSTEE_IS_USER = 1, NO_INHERITANCE = 0 };
#define FILE_GENERIC_READ 0x120089u
typedef struct TOKEN_USER { struct { PSID Sid; DWORD Attributes; } User; } TOKEN_USER;
typedef struct EXPLICIT_ACCESS_W { DWORD grfAccessPermissions, grfAccessMode, grfInheritance; struct { int TrusteeForm, TrusteeType; LPWSTR ptstrName; } Trustee; } EXPLICIT_ACCESS_W, EXPLICIT_ACCESSW;
WX HANDLE GetCurrentProcess(void) { return NULL; }
WX BOOL OpenProcessToken(HANDLE p, DWORD a, HANDLE *out) { (void)p; (void)a; *out = wx_handle(5, -1, (void *)1); return TRUE; }
WX BOOL GetTokenInformation(HANDLE t, int what, void *out, DWORD cap, DWORD *n) {
    static int sid;
    (void)t; (void)what;
    if (n) *n = sizeof(TOKEN_USER);
    if (cap < sizeof(TOKEN_USER)) return FALSE;
    ((TOKEN_USER *)out)->User.Sid = &sid;
    return TRUE;
}
WX DWORD GetLengthSid(PSID s) { (void)s; return sizeof(int); }
WX BOOL CopySid(DWORD n, PSID to, PSID from) { memcpy(to, from, n < sizeof(int) ? n : sizeof(int)); return TRUE; }
WX DWORD GetNamedSecurityInfoW(LPCWSTR p, int type, DWORD what, PSID *o, PSID *g, PACL *dacl, PACL *sacl, PSECURITY_DESCRIPTOR *sd) {
    struct stat st;
    (void)type; (void)what; (void)o; (void)g; (void)sacl;
    if (stat(wx(p), &st)) return ERROR_FILE_NOT_FOUND;
    PACL a = calloc(1, sizeof *a);
    a->mode = st.st_mode & 07777;
    if (dacl) *dacl = a;
    *sd = a;
    return ERROR_SUCCESS;
}
WX DWORD SetEntriesInAclW(ULONG n, EXPLICIT_ACCESS_W *e, PACL old, PACL *out) {
    (void)n;
    *out = calloc(1, sizeof **out);
    (*out)->mode = old ? old->mode : 0755;
    if (e->grfAccessMode == DENY_ACCESS) (*out)->mode = e->grfAccessPermissions == FILE_ADD_FILE ? (*out)->mode & 0555 : 0;
    else if (e->grfAccessMode == REVOKE_ACCESS) (*out)->mode |= 0755;
    return ERROR_SUCCESS;
}
WX DWORD SetNamedSecurityInfoW(LPWSTR p, int type, DWORD what, PSID o, PSID g, PACL dacl, PACL sacl) {
    (void)type; (void)what; (void)o; (void)g; (void)sacl;
    return chmod(wx(p), dacl ? dacl->mode : 0755) ? ERROR_ACCESS_DENIED : ERROR_SUCCESS;
}

#endif
