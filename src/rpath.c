/* rpath.c: remote locations as paths (rpath.h). */
#include "rpath.h"

#include <string.h>
#include <wctype.h>

#include "util.h"

static const wchar_t *const schemes[] = { L"sftp", L"ftp", L"ftps", L"dav", L"davs", L"webdav", L"webdavs",
                                          L"s3", L"s3+http", L"smb", L"peer", L"adb", L"mtp", L"drive" };

static bool allow_test;

void rpath_allow_test(bool on) { allow_test = on; }

/* The length of the scheme before "://", or 0. */
static int scheme_len(const wchar_t *p) {
    if (!p) return 0;
    if (allow_test && _wcsnicmp(p, L"test://", 7) == 0) return 4;
    for (int i = 0; i < countof(schemes); i++) {
        int n = (int)wcslen(schemes[i]);
        if (_wcsnicmp(p, schemes[i], (size_t)n) == 0 && wcsncmp(p + n, L"://", 3) == 0) return n;
    }
    return 0;
}

/* Whether the location of this scheme has a first part (a bucket or a share) in its root. */
static bool has_first(const wchar_t *p, int sn) {
    return (sn == 2 && _wcsnicmp(p, L"s3", 2) == 0) || (sn == 7 && _wcsnicmp(p, L"s3+http", 7) == 0) ||
           (sn == 3 && _wcsnicmp(p, L"smb", 3) == 0);
}

static bool is_sep(wchar_t c) { return plat_is_sep(c); }

bool rpath_is_remote(const wchar_t *p) { return scheme_len(p) > 0; }
bool rpath_is_drive(const wchar_t *p) { return p && _wcsnicmp(p, L"drive://", 8) == 0; }

int rpath_root_len(const wchar_t *p) {
    int sn = scheme_len(p);
    if (!sn) return 0;
    int i = sn + 3;
    while (p[i] && !is_sep(p[i])) i++;   /* the server */
    if (has_first(p, sn) && p[i]) {
        i++;
        while (p[i] && !is_sep(p[i])) i++;   /* the bucket or the share */
    }
    return p[i] ? i + 1 : i;
}

bool rpath_normalize(const wchar_t *p, wchar_t *out, int cap) {
    int sn = scheme_len(p);
    if (!sn) return false;
    int n = 0;
#define PUT(c) do { if (n + 1 >= cap) return false; out[n++] = (c); } while (0)
    for (int i = 0; i < sn; i++) PUT((wchar_t)towlower(p[i]));
    PUT(L':'); PUT(L'/'); PUT(L'/');
    const wchar_t *s = p + sn + 3;
    /* the server: up to the first separator */
    int server = n;
    while (*s && !is_sep(*s)) PUT(*s++);
    if (n == server) return false;
    /* user info: remove ":password" of "user:password@host", so a password does not go to a tab, a list or a setting */
    {
        int at = -1, colon = -1;
        for (int i = server; i < n; i++) if (out[i] == L'@') at = i;
        for (int i = server; at >= 0 && i < at; i++) if (out[i] == L':') { colon = i; break; }
        if (colon >= 0) {
            memmove(out + colon, out + at, (size_t)(n - at) * sizeof *out);
            n -= at - colon;
        }
    }
    bool first = has_first(p, sn);
    int parts = 0;
    while (*s) {
        while (is_sep(*s)) s++;
        if (!*s) break;
        const wchar_t *e = s;
        while (*e && !is_sep(*e)) e++;
        int len = (int)(e - s);
        if (len == 1 && s[0] == L'.') { s = e; continue; }
        if (len == 2 && s[0] == L'.' && s[1] == L'.') return false;
        PUT(L'/');
        for (int i = 0; i < len; i++) PUT(s[i]);
        parts++;
        s = e;
    }
    if (first && parts == 0) return false;
    if (parts == (first ? 1 : 0)) PUT(L'/');   /* the root ends with "/" */
    out[n] = 0;
#undef PUT
    return true;
}

bool rpath_split(const wchar_t *p, char *loc, int loc_cap, char *inner, int inner_cap) {
    int r = rpath_root_len(p);
    if (!r) return false;
    int root = r > 0 && is_sep(p[r - 1]) ? r - 1 : r;   /* without its "/" */
    if (u8_from_w(loc, loc_cap, p, root) <= 0) return false;
    loc[loc_cap - 1] = 0;
    const wchar_t *rest = p + root;
    if (!*rest || (rest[0] == L'/' && !rest[1])) {
        if (inner_cap < 2) return false;
        strcpy(inner, "/");
        return true;
    }
    int n = u8_from_w(inner, inner_cap, rest, -1);
    if (n <= 0) return false;
    for (char *c = inner; *c; c++) if (*c == '\\') *c = '/';
    return true;
}

bool rpath_join(const char *loc, const char *inner, wchar_t *out, int cap) {
    int n = w_from_u8(out, cap, loc, -1);
    if (n <= 0) return false;
    if (!inner || !inner[0] || strcmp(inner, "/") == 0) {
        if (n + 2 > cap) return false;
        out[n++] = L'/';
        out[n] = 0;
        return true;
    }
    int m = w_from_u8(out + n, cap - n, inner, -1);
    return m > 0;
}
