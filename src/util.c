/* util.c: strings and paths (see util.h). */
#include "util.h"

#include <windows.h>
#include <shlwapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int u8_from_w(char *out, int cap, const wchar_t *w, int len) {
    if (cap <= 0) return 0;
    out[0] = 0;
    if (!w) return 0;
    if (len < 0) len = (int)wcslen(w);
    if (len == 0) return 0;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, len, out, cap - 1, NULL, NULL);
    if (n <= 0) {   /* too small: convert what fits, character by character, never splitting one */
        n = 0;
        for (int i = 0; i < len; i++) {
            int step = (w[i] >= 0xD800 && w[i] <= 0xDBFF && i + 1 < len) ? 2 : 1;
            char tmp[8];
            int k = WideCharToMultiByte(CP_UTF8, 0, w + i, step, tmp, sizeof tmp, NULL, NULL);
            if (k <= 0 || n + k > cap - 1) break;
            memcpy(out + n, tmp, (size_t)k);
            n += k;
            i += step - 1;
        }
    }
    out[n] = 0;
    return n;
}

int w_from_u8(wchar_t *out, int cap, const char *s, int len) {
    if (cap <= 0) return 0;
    out[0] = 0;
    if (!s) return 0;
    if (len < 0) len = (int)strlen(s);
    if (len == 0) return 0;
    int n = MultiByteToWideChar(CP_UTF8, 0, s, len, out, cap - 1);
    if (n <= 0) n = 0;
    out[n] = 0;
    return n;
}

char *u8_dup_w(const wchar_t *w) {
    int len = w ? (int)wcslen(w) : 0;
    int need = len ? WideCharToMultiByte(CP_UTF8, 0, w, len, NULL, 0, NULL, NULL) : 0;
    char *s = malloc((size_t)need + 1);
    if (!s) return NULL;
    if (need) WideCharToMultiByte(CP_UTF8, 0, w, len, s, need, NULL, NULL);
    s[need] = 0;
    return s;
}

wchar_t *w_dup_u8(const char *s) {
    int len = s ? (int)strlen(s) : 0;
    int need = len ? MultiByteToWideChar(CP_UTF8, 0, s, len, NULL, 0) : 0;
    wchar_t *w = malloc(((size_t)need + 1) * sizeof(wchar_t));
    if (!w) return NULL;
    if (need) MultiByteToWideChar(CP_UTF8, 0, s, len, w, need);
    w[need] = 0;
    return w;
}

wchar_t *w_dup(const wchar_t *w) {
    size_t n = w ? wcslen(w) : 0;
    wchar_t *d = malloc((n + 1) * sizeof(wchar_t));
    if (!d) return NULL;
    if (n) memcpy(d, w, n * sizeof(wchar_t));
    d[n] = 0;
    return d;
}

/* Case folding through the system (ordinal, ignore case), on short UTF-16 copies. */
static int fold_cmp(const wchar_t *a, int an, const wchar_t *b, int bn) {
    return CompareStringOrdinal(a, an, b, bn, TRUE);
}

bool u8_starts_with_ci(const char *s, const char *prefix) {
    wchar_t ws[512], wp[512];
    int pn = w_from_u8(wp, countof(wp), prefix, -1);
    int sn = w_from_u8(ws, countof(ws), s, -1);
    if (pn > sn) return false;
    return fold_cmp(ws, pn, wp, pn) == CSTR_EQUAL;
}

bool u8_contains_ci(const char *s, int s_len, const char *needle, int needle_len) {
    if (needle_len <= 0) return true;
    /* ASCII fast path: most names and queries are ASCII */
    bool ascii = true;
    for (int i = 0; i < needle_len && ascii; i++) ascii = (unsigned char)needle[i] < 128;
    for (int i = 0; i < s_len && ascii; i++) ascii = (unsigned char)s[i] < 128;
    if (ascii) {
        for (int i = 0; i + needle_len <= s_len; i++) {
            int k = 0;
            while (k < needle_len) {
                char a = s[i + k], b = needle[k];
                if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
                if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
                if (a != b) break;
                k++;
            }
            if (k == needle_len) return true;
        }
        return false;
    }
    wchar_t ws[512], wn[256];
    int sn = w_from_u8(ws, countof(ws), s, s_len);
    int nn = w_from_u8(wn, countof(wn), needle, needle_len);
    for (int i = 0; i + nn <= sn; i++)
        if (fold_cmp(ws + i, nn, wn, nn) == CSTR_EQUAL) return true;
    return false;
}

bool path_is_unc(const wchar_t *p) {
    return p && p[0] == L'\\' && p[1] == L'\\' && p[2] != L'?' && p[2] != L'.';
}

/* Length of the root: "C:\" = 3, "\\server\share\" up to and including the share's backslash. */
static int root_len(const wchar_t *p) {
    if (!p || !p[0]) return 0;
    if (iswalpha(p[0]) && p[1] == L':') return p[2] == L'\\' ? 3 : 2;
    if (path_is_unc(p)) {
        const wchar_t *s = p + 2;
        const wchar_t *a = wcschr(s, L'\\');
        if (!a) return (int)wcslen(p);
        const wchar_t *b = wcschr(a + 1, L'\\');
        if (!b) return (int)wcslen(p);
        return (int)(b - p) + 1;
    }
    return 0;
}

bool path_is_root(const wchar_t *p) {
    int r = root_len(p);
    int n = (int)wcslen(p);
    return r > 0 && n <= r;
}

bool path_parent(const wchar_t *p, wchar_t *out, int cap) {
    int r = root_len(p);
    int n = (int)wcslen(p);
    if (r == 0 || n <= r) return false;
    int i = n - 1;
    while (i >= r && p[i] != L'\\') i--;
    int keep = i < r ? r : i;
    if (keep >= cap) return false;
    memcpy(out, p, (size_t)keep * sizeof(wchar_t));
    out[keep] = 0;
    return true;
}

const wchar_t *path_leaf(const wchar_t *p) {
    int n = (int)wcslen(p);
    int r = root_len(p);
    if (n <= r) return p;
    const wchar_t *s = wcsrchr(p, L'\\');
    return s ? s + 1 : p;
}

bool path_join(wchar_t *out, int cap, const wchar_t *dir, const wchar_t *name) {
    size_t a = wcslen(dir), b = wcslen(name);
    bool sep = a > 0 && dir[a - 1] != L'\\';
    if (a + b + (sep ? 1 : 0) + 1 > (size_t)cap) return false;
    memcpy(out, dir, a * sizeof(wchar_t));
    if (sep) out[a++] = L'\\';
    memcpy(out + a, name, b * sizeof(wchar_t));
    out[a + b] = 0;
    return true;
}

bool path_normalize(wchar_t *out, int cap, const wchar_t *p) {
    wchar_t tmp[32768];
    int n = 0;
    for (const wchar_t *s = p; *s && n < countof(tmp) - 1; s++) tmp[n++] = *s == L'/' ? L'\\' : *s;
    tmp[n] = 0;
    if (n == 2 && iswalpha(tmp[0]) && tmp[1] == L':') { tmp[2] = L'\\'; tmp[3] = 0; }   /* "C:" means the root here */
    DWORD k = GetFullPathNameW(tmp, (DWORD)cap, out, NULL);
    if (k == 0 || k >= (DWORD)cap) return false;
    int len = (int)k;
    int r = root_len(out);
    while (len > r && out[len - 1] == L'\\') out[--len] = 0;
    if (r == 2 && len == 2) { if (cap < 4) return false; out[2] = L'\\'; out[3] = 0; }
    if (iswlower(out[0]) && out[1] == L':') out[0] = (wchar_t)towupper(out[0]);
    return true;
}

void path_disk_case(wchar_t *p, int cap) {
    int r = root_len(p);
    if (!r) return;
    wchar_t *out = malloc(sizeof(wchar_t) * (size_t)cap), *api = malloc(sizeof(wchar_t) * 32768);
    if (!out || !api) { free(out); free(api); return; }
    int n = r;
    wmemcpy(out, p, (size_t)r);
    out[n] = 0;
    if (out[1] == L':') out[0] = towupper(out[0]);

    const wchar_t *s = p + r;
    bool ok = true;
    while (*s && ok) {
        const wchar_t *e = wcschr(s, L'\\');
        int len = e ? (int)(e - s) : (int)wcslen(s);
        if (n && out[n - 1] != L'\\') { if (n + 1 >= cap) { ok = false; break; } out[n++] = L'\\'; }
        if (n + len >= cap) { ok = false; break; }
        wmemcpy(out + n, s, (size_t)len);
        out[n + len] = 0;
        WIN32_FIND_DATAW fd;
        path_for_api(api, 32768, out);
        HANDLE f = len && !wcspbrk(out + n, L"*?") ? FindFirstFileW(api, &fd) : INVALID_HANDLE_VALUE;
        if (f != INVALID_HANDLE_VALUE) {
            FindClose(f);
            int fl = (int)wcslen(fd.cFileName);
            if (n + fl < cap) { wmemcpy(out + n, fd.cFileName, (size_t)fl); len = fl; }   /* its own spelling, long form */
        }
        n += len;
        out[n] = 0;
        s = e ? e + 1 : s + len;
    }
    if (ok) wcscpy(p, out);
    free(out);
    free(api);
}

void path_for_api(wchar_t *out, int cap, const wchar_t *p) {

    size_t n = wcslen(p);
    if (n < 240 || wcsncmp(p, L"\\\\?\\", 4) == 0) {
        wcsncpy(out, p, (size_t)cap - 1);
        out[cap - 1] = 0;
        return;
    }
    if (path_is_unc(p)) _snwprintf(out, (size_t)cap, L"\\\\?\\UNC\\%ls", p + 2);
    else _snwprintf(out, (size_t)cap, L"\\\\?\\%ls", p);
    out[cap - 1] = 0;
}

/* Append a distinct argument in the form read by the Windows C runtime and CommandLineToArgvW. */
bool win_arg_append(wchar_t *cmd, int cap, int *n, const wchar_t *arg) {
    int k = *n;
    bool quote = !*arg || wcspbrk(arg, L" \t\"") != NULL;
    if (k && k < cap) cmd[k++] = L' ';
    if (quote && k < cap) cmd[k++] = L'"';
    for (const wchar_t *p = arg;; p++) {
        int slashes = 0;
        while (*p == L'\\') { p++; slashes++; }
        int times = !*p ? (quote ? slashes * 2 : slashes) : *p == L'"' ? slashes * 2 + 1 : slashes;
        for (int i = 0; i < times && k < cap; i++) cmd[k++] = L'\\';
        if (!*p) break;
        if (k < cap) cmd[k++] = *p;
    }
    if (quote && k < cap) cmd[k++] = L'"';
    if (k >= cap) return false;
    cmd[k] = 0;
    *n = k;
    return true;
}

static bool size_binary;
void fmt_size_units(bool binary) { size_binary = binary; }
bool fmt_size_is_binary(void) { return size_binary; }

void fmt_size(char *out, int cap, uint64_t bytes) {
    /* Small sizes in whole KB, rounded up, as Explorer does. Decimal (the default): 1 KB is 1,000 bytes, so a
     * 2 TB drive reads 2 TB, with trailing zeros dropped (1.5 MB, 12.4 GB). Binary: Explorer's 1,024, exactly. */
    static const char *units[] = { "KB", "MB", "GB", "TB", "PB" };
    uint64_t base = size_binary ? 1024 : 1000;
    if (bytes < 1000ull * base) {
        uint64_t kb = (bytes + base - 1) / base;
        if (kb >= 1000) snprintf(out, (size_t)cap, "%llu,%03llu KB", (unsigned long long)(kb / 1000),
                                 (unsigned long long)(kb % 1000));
        else snprintf(out, (size_t)cap, "%llu KB", (unsigned long long)kb);
        return;
    }
    double v = (double)bytes / (double)base;
    int u = 0;
    /* three figures: move up a unit before rounding would show 1000 */
    while (v >= 999.5 && u < 4) { v /= (double)base; u++; }
    int places = v < 9.995 ? 2 : v < 99.95 ? 1 : 0;
    snprintf(out, (size_t)cap, "%.*f %s", places, v, units[u]);
    if (size_binary || !places) return;
    /* decimal: 2.00 TB -> 2 TB, 1.50 MB -> 1.5 MB */
    char *sp = strchr(out, ' '), *dot = strchr(out, '.');
    if (!sp || !dot || dot > sp) return;
    char *end = sp;
    while (end > dot + 1 && end[-1] == '0') end--;
    if (end == dot + 1) end = dot;
    memmove(end, sp, strlen(sp) + 1);
}

void fmt_time(char *out, int cap, uint64_t filetime) {
    FILETIME ft = { (DWORD)filetime, (DWORD)(filetime >> 32) }, local;
    SYSTEMTIME st;
    if (!filetime || !FileTimeToLocalFileTime(&ft, &local) || !FileTimeToSystemTime(&local, &st)) {
        out[0] = 0;
        return;
    }
    wchar_t d[64], t[64];
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &st, NULL, d, countof(d), NULL);
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &st, NULL, t, countof(t));
    wchar_t both[140];
    _snwprintf(both, countof(both), L"%ls %ls", d, t);
    both[countof(both) - 1] = 0;
    u8_from_w(out, cap, both, -1);
}

uint64_t now_ms(void) { return GetTickCount64(); }
