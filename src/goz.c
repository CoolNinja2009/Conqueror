/* goz.c: the goz pipe client. See goz.h and docs/notes/goz.md.
 *
 * Framing: every message is [length u32 LE][payload]. Requests are JSON. Replies start with a tag byte: 0 JSON,
 * 1 a binary page of results. All I/O is overlapped and waits on the connection's cancel event too, so
 * goz_cancel from another thread ends a read that's waiting on a slow query. */
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "goz.h"

#define GOZ_PIPE L"\\\\.\\pipe\\goz-v1"
#define MAX_REPLY (16u << 20)      /* goz's MAX_SERVER_FRAME */
#define CONNECT_WAIT_MS 300

struct GozConn {
    HANDLE pipe;
    HANDLE io_event, cancel;
    bool broken;
    GozHello hello;
    uint8_t *buf;                  /* the last reply */
    uint32_t buf_cap;
    GozItem *items;
    int items_cap;
};

static wchar_t pipe_name[256] = GOZ_PIPE;
static bool test_pipe;

bool goz_service_installed(void) {
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!scm) return false;
    SC_HANDLE svc = OpenServiceW(scm, L"goz", SERVICE_QUERY_STATUS);
    if (svc) CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return svc != NULL;
}

void goz_set_pipe(const wchar_t *name) {
    test_pipe = name != NULL;
    wcsncpy(pipe_name, name ? name : GOZ_PIPE, 255);
    pipe_name[255] = 0;
}

/* ---- the owner check ------------------------------------------------------------------------------------- */

static bool sid_is(PSID sid, WELL_KNOWN_SID_TYPE type) {
    BYTE buf[SECURITY_MAX_SID_SIZE];
    DWORD n = sizeof buf;
    return CreateWellKnownSid(type, NULL, buf, &n) && EqualSid(sid, buf);
}

static bool sid_is_me(PSID sid) {
    HANDLE tok;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return false;
    BYTE buf[256];
    DWORD n = 0;
    bool same = GetTokenInformation(tok, TokenUser, buf, sizeof buf, &n) && EqualSid(sid, ((TOKEN_USER *)buf)->User.Sid);
    CloseHandle(tok);
    return same;
}

/* SYSTEM or Administrators own goz's pipe; anything else may be squatting on the name. Fails closed. */
static bool trusted_owner(HANDLE pipe) {
    PSID owner = NULL;
    PSECURITY_DESCRIPTOR sd = NULL;
    if (GetSecurityInfo(pipe, SE_KERNEL_OBJECT, OWNER_SECURITY_INFORMATION, &owner, NULL, NULL, NULL, &sd) !=
        ERROR_SUCCESS)
        return false;
    bool ok = owner && (sid_is(owner, WinLocalSystemSid) || sid_is(owner, WinBuiltinAdministratorsSid) ||
                        (test_pipe && sid_is_me(owner)));
    LocalFree(sd);
    return ok;
}

/* ---- framed I/O ------------------------------------------------------------------------------------------ */

/* Reads or writes exactly n bytes, or fails (cancelled, closed, broken). */
static bool io(GozConn *c, void *data, uint32_t n, bool write) {
    uint8_t *p = data;
    while (n && !c->broken) {
        OVERLAPPED ov = { 0 };
        ov.hEvent = c->io_event;
        DWORD got = 0;
        BOOL ok = write ? WriteFile(c->pipe, p, n, NULL, &ov) : ReadFile(c->pipe, p, n, NULL, &ov);
        if (!ok && GetLastError() != ERROR_IO_PENDING && GetLastError() != ERROR_MORE_DATA) { c->broken = true; break; }
        HANDLE wait[2] = { c->io_event, c->cancel };
        if (WaitForMultipleObjects(2, wait, FALSE, INFINITE) != WAIT_OBJECT_0) {
            CancelIoEx(c->pipe, &ov);
            GetOverlappedResult(c->pipe, &ov, &got, TRUE);
            c->broken = true;
            break;
        }
        if (!GetOverlappedResult(c->pipe, &ov, &got, FALSE) && GetLastError() != ERROR_MORE_DATA) {
            c->broken = true;
            break;
        }
        if (!got) { c->broken = true; break; }
        p += got;
        n -= got;
    }
    return !c->broken;
}

static bool send_json(GozConn *c, const char *json) {
    uint32_t n = (uint32_t)strlen(json);
    uint8_t len[4] = { (uint8_t)n, (uint8_t)(n >> 8), (uint8_t)(n >> 16), (uint8_t)(n >> 24) };
    return io(c, len, 4, true) && io(c, (void *)json, n, true);
}

/* One reply into c->buf; returns its length, or -1. */
static int64_t read_reply(GozConn *c) {
    uint8_t len[4];
    if (!io(c, len, 4, false)) return -1;
    uint32_t n = (uint32_t)len[0] | (uint32_t)len[1] << 8 | (uint32_t)len[2] << 16 | (uint32_t)len[3] << 24;
    if (n == 0 || n > MAX_REPLY) { c->broken = true; return -1; }
    if (n + 1 > c->buf_cap) {
        uint8_t *b = realloc(c->buf, (size_t)n + 1);
        if (!b) { c->broken = true; return -1; }
        c->buf = b;
        c->buf_cap = n + 1;
    }
    if (!io(c, c->buf, n, false)) return -1;
    c->buf[n] = 0;   /* JSON replies read as strings */
    return n;
}

/* ---- JSON, the little needed ------------------------------------------------------------------------------ */

static void json_put(char *out, int cap, int *n, const char *s) {
    while (*s && *n < cap - 1) out[(*n)++] = *s++;
    out[*n] = 0;
}

/* A JSON string of UTF-8 text, quotes included. */
static void json_str(char *out, int cap, int *n, const char *s) {
    json_put(out, cap, n, "\"");
    for (; *s && *n < cap - 8; s++) {
        unsigned char ch = (unsigned char)*s;
        if (ch == '"' || ch == '\\') { out[(*n)++] = '\\'; out[(*n)++] = (char)ch; }
        else if (ch < 0x20) *n += snprintf(out + *n, (size_t)(cap - *n), "\\u%04x", ch);
        else out[(*n)++] = (char)ch;
    }
    out[*n] = 0;
    json_put(out, cap, n, "\"");
}

/* The value after "key": in a flat JSON object: a pointer to it, or NULL. */
static const char *json_find(const char *json, const char *key) {
    char pat[64];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return NULL;
    p += strlen(pat);
    while (*p == ' ' || *p == ':') p++;
    return p;
}

static void json_get_str(const char *json, const char *key, char *out, int cap) {
    out[0] = 0;
    const char *p = json_find(json, key);
    if (!p || *p != '"') return;
    int n = 0;
    for (p++; *p && *p != '"' && n < cap - 1; p++) {
        if (*p == '\\' && p[1]) p++;
        out[n++] = *p;
    }
    out[n] = 0;
}

static bool is_type(const char *json, const char *t) {
    char v[32];
    json_get_str(json, "t", v, sizeof v);
    return !strcmp(v, t);
}

/* ---- connecting ------------------------------------------------------------------------------------------ */

void goz_close(GozConn *c) {
    if (!c) return;
    if (c->pipe != INVALID_HANDLE_VALUE) CloseHandle(c->pipe);
    if (c->io_event) CloseHandle(c->io_event);
    if (c->cancel) CloseHandle(c->cancel);
    free(c->buf);
    free(c->items);
    free(c);
}

void goz_cancel(GozConn *c) {
    if (c) SetEvent(c->cancel);
}

const GozHello *goz_hello(const GozConn *c) { return c ? &c->hello : NULL; }

GozConn *goz_open(GozHello *hello, uint32_t *err) {
    if (err) *err = 0;
    HANDLE h = INVALID_HANDLE_VALUE;
    for (int tries = 0; tries < 2; tries++) {
        /* anonymous impersonation: a server that isn't goz learns nothing about us */
        h = CreateFileW(pipe_name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
                        FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_ANONYMOUS, NULL);
        if (h != INVALID_HANDLE_VALUE || GetLastError() != ERROR_PIPE_BUSY) break;
        if (!WaitNamedPipeW(pipe_name, CONNECT_WAIT_MS)) break;
    }
    if (h == INVALID_HANDLE_VALUE) { if (err) *err = GetLastError(); return NULL; }
    if (!trusted_owner(h)) { CloseHandle(h); if (err) *err = ERROR_ACCESS_DENIED; return NULL; }
    DWORD mode = PIPE_READMODE_BYTE;
    SetNamedPipeHandleState(h, &mode, NULL, NULL);
    GozConn *c = calloc(1, sizeof *c);
    if (!c) { CloseHandle(h); if (err) *err = ERROR_NOT_ENOUGH_MEMORY; return NULL; }
    c->pipe = h;
    c->io_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    c->cancel = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!c->io_event || !c->cancel) { goz_close(c); if (err) *err = ERROR_NOT_ENOUGH_MEMORY; return NULL; }
    if (!send_json(c, "{\"t\":\"Hello\",\"proto_min\":1,\"proto_max\":1,\"client\":\"Conqueror\"}") ||
        read_reply(c) < 2 || c->buf[0] != 0 || !is_type((char *)c->buf + 1, "Hello")) {
        goz_close(c);
        if (err) *err = ERROR_BAD_PIPE;
        return NULL;
    }
    const char *json = (char *)c->buf + 1;
    const char *ready = json_find(json, "ready");
    c->hello.ready = ready && !strncmp(ready, "true", 4);
    const char *f = json_find(json, "features");
    const char *fe = f ? strchr(f, ']') : NULL;
    const char *col = f ? strstr(f, "\"columns\"") : NULL;
    c->hello.columns = col && fe && col < fe;
    json_get_str(json, "server", c->hello.server, sizeof c->hello.server);
    if (hello) *hello = c->hello;
    return c;
}

/* ---- the pool ------------------------------------------------------------------------------------------ */

static SRWLOCK pool_lock = SRWLOCK_INIT;
static GozConn *pool;

GozConn *goz_take(uint32_t *err) {
    AcquireSRWLockExclusive(&pool_lock);
    GozConn *c = pool;
    pool = NULL;
    ReleaseSRWLockExclusive(&pool_lock);
    if (c) {
        /* goz drops a connection after 30 s without a request: one that idled is closed by now */
        DWORD avail = 0;
        if (PeekNamedPipe(c->pipe, NULL, 0, NULL, &avail, NULL) && !avail) { if (err) *err = 0; return c; }
        goz_close(c);
    }
    return goz_open(NULL, err);
}

void goz_give(GozConn *c, bool finished) {
    if (!c) return;
    if (!finished || c->broken || WaitForSingleObject(c->cancel, 0) == WAIT_OBJECT_0) { goz_close(c); return; }
    AcquireSRWLockExclusive(&pool_lock);
    GozConn *old = pool;
    pool = c;
    ReleaseSRWLockExclusive(&pool_lock);
    goz_close(old);
}

/* ---- queries --------------------------------------------------------------------------------------------- */

bool goz_query(GozConn *c, const char *text, const wchar_t *scope, uint32_t offset, uint32_t limit) {
    if (!c || c->broken) return false;
    int cap = (int)strlen(text) * 6 + 32768 * 6 + 512, n = 0;
    char *json = malloc((size_t)cap);
    if (!json) return false;
    json[0] = 0;
    json_put(json, cap, &n, "{\"t\":\"Query\",\"query\":");
    json_str(json, cap, &n, text);
    if (scope && scope[0]) {
        char s[32768 * 3];
        WideCharToMultiByte(CP_UTF8, 0, scope, -1, s, sizeof s, NULL, NULL);
        json_put(json, cap, &n, ",\"scope\":");
        json_str(json, cap, &n, s);
    }
    char tail[200];
    snprintf(tail, sizeof tail,
             ",\"sort\":{\"key\":\"Name\",\"dir\":\"Asc\"},\"offset\":%u,\"limit\":%s,\"want_size\":true,"
             "\"want_mtime\":true,\"match_case\":false,\"want_attrib\":%s}",
             offset, limit ? "" : "null", c->hello.columns ? "true" : "false");
    if (limit) {   /* the limit's number goes where %s left a gap */
        char num[16];
        snprintf(num, sizeof num, "%u", limit);
        char *gap = strstr(tail, "\"limit\":") + 8;
        memmove(gap + strlen(num), gap, strlen(gap) + 1);
        memcpy(gap, num, strlen(num));
    }
    json_put(json, cap, &n, tail);
    bool ok = n < cap - 1 && send_json(c, json);
    free(json);
    return ok;
}

static bool take(const uint8_t **p, const uint8_t *end, void *out, size_t n) {
    if ((size_t)(end - *p) < n) return false;
    memcpy(out, *p, n);
    *p += n;
    return true;
}

int goz_next(GozConn *c, GozPage *page, char *err, int err_cap) {
    memset(page, 0, sizeof *page);
    if (err && err_cap) err[0] = 0;
    int64_t n = read_reply(c);
    if (n < 1) {
        if (err) snprintf(err, (size_t)err_cap, WaitForSingleObject(c->cancel, 0) == WAIT_OBJECT_0 ? "cancelled" : "goz closed the connection");
        return 0;
    }
    if (c->buf[0] == 0) {   /* JSON: an error */
        if (err) {
            json_get_str((char *)c->buf + 1, "message", err, err_cap);
            if (!err[0]) snprintf(err, (size_t)err_cap, "goz replied %.60s", (char *)c->buf + 1);
        }
        return 0;
    }
    const uint8_t *p = c->buf + 1, *end = c->buf + n;
    uint64_t generation;
    uint8_t flags;
    uint32_t count;
    if (c->buf[0] != 1 || !take(&p, end, &page->total, 8) || !take(&p, end, &generation, 8) ||
        !take(&p, end, &flags, 1) || !take(&p, end, &count, 4))
        goto bad;
    if (flags & 0x08) { uint64_t ts; if (!take(&p, end, &ts, 8)) goto bad; }
    page->more = flags & 0x01;
    page->incomplete = flags & 0x02;
    if (count > (uint32_t)(end - p) / 5) goto bad;   /* every row is at least 5 bytes */
    if ((int)count > c->items_cap) {
        GozItem *it = realloc(c->items, sizeof *it * count);
        if (!it) goto bad;
        c->items = it;
        c->items_cap = (int)count;
    }
    for (uint32_t i = 0; i < count; i++) {
        GozItem *it = &c->items[i];
        memset(it, 0, sizeof *it);
        uint32_t len;
        uint8_t f;
        if (!take(&p, end, &len, 4) || len > (uint32_t)(end - p)) goto bad;
        it->path = (const char *)p;
        it->path_len = (int)len;
        p += len;
        if (!take(&p, end, &f, 1)) goto bad;
        it->is_dir = f & 0x01;
        int64_t skip;
        if ((f & 0x02) && !(it->has_size = take(&p, end, &it->size, 8))) goto bad;
        if ((f & 0x04) && !(it->has_mtime = take(&p, end, &it->mtime, 8))) goto bad;
        if ((f & 0x08) && !take(&p, end, &skip, 8)) goto bad;   /* ctime */
        if ((f & 0x10) && !take(&p, end, &skip, 8)) goto bad;   /* rtime */
        if ((f & 0x20) && !(it->has_attrib = take(&p, end, &it->attrib, 4))) goto bad;
        if ((f & 0x40) && !take(&p, end, &skip, 8)) goto bad;   /* atime */
    }
    page->count = (int)count;
    page->items = c->items;
    return 1;
bad:
    c->broken = true;
    if (err) snprintf(err, (size_t)err_cap, "goz sent a page that doesn't parse");
    memset(page, 0, sizeof *page);
    return 0;
}

int goz_path(const char *s, int n, wchar_t *out, int cap) {
    int o = 0;
    const unsigned char *p = (const unsigned char *)s, *e = p + n;
    while (p < e) {
        uint32_t c = *p++;
        int more = c < 0x80 ? 0 : (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : -1;
        if (more < 0 || e - p < more) return -1;
        if (more) c &= 0x3Fu >> more;
        for (int i = 0; i < more; i++) {
            if ((*p & 0xC0) != 0x80) return -1;
            c = c << 6 | (*p++ & 0x3F);
        }
        if (c >= 0x10000) {
            if (o + 2 >= cap) return -1;
            c -= 0x10000;
            out[o++] = (wchar_t)(0xD800 + (c >> 10));
            out[o++] = (wchar_t)(0xDC00 + (c & 0x3FF));
        } else {
            if (o + 1 >= cap) return -1;
            out[o++] = (wchar_t)c;   /* an unpaired surrogate (WTF-8) comes through as itself */
        }
    }
    out[o] = 0;
    return o;
}
