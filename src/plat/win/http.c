/* http.c: an HTTPS GET with WinHTTP (plat_http.h). One session and one connection for each call: the callers ask
 * for a few small answers for each song, so a kept connection gives nothing. */
#include "win.h"

#include <initguid.h>
#include <netlistmgr.h>
#include <stdlib.h>
#include <string.h>
#include <winhttp.h>

#include "../plat_http.h"

static wchar_t *wide(const char *s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t *w = malloc(sizeof(wchar_t) * (size_t)n);
    if (w && MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n) <= 0) { free(w); w = NULL; }
    return w;
}

typedef struct Http { HINTERNET session, connect, request; } Http;
static void http_close(Http *h) {
    if (h->request) WinHttpCloseHandle(h->request);
    if (h->connect) WinHttpCloseHandle(h->connect);
    if (h->session) WinHttpCloseHandle(h->session);
}

/* Sends a GET, or a POST of `post`, with more headers (can be NULL) and waits for the head of the answer. 0 or a Windows error. */
static DWORD http_open(Http *h, const char *url, const char *user_agent, uint32_t timeout_ms, const wchar_t *headers, const char *post, int *status) {
    memset(h, 0, sizeof *h);
    DWORD err = ERROR_SUCCESS;
    HINTERNET session = NULL, connect = NULL, request = NULL;
    wchar_t *wurl = wide(url), *wagent = wide(user_agent ? user_agent : "Conqueror");
    wchar_t host[256], *path = NULL;
    if (!wurl || !wagent) { err = ERROR_NOT_ENOUGH_MEMORY; goto done; }

    URL_COMPONENTS uc = { .dwStructSize = sizeof uc, .lpszHostName = host, .dwHostNameLength = 256,
                          .dwUrlPathLength = (DWORD)-1, .dwExtraInfoLength = (DWORD)-1 };
    if (!WinHttpCrackUrl(wurl, 0, 0, &uc)) { err = GetLastError(); goto done; }
    /* the path and the query are next to each other in wurl */
    size_t plen = uc.dwUrlPathLength + uc.dwExtraInfoLength;
    path = malloc(sizeof(wchar_t) * (plen + 2));
    if (!path) { err = ERROR_NOT_ENOUGH_MEMORY; goto done; }
    if (plen) memcpy(path, uc.lpszUrlPath, sizeof(wchar_t) * plen);
    else path[plen++] = L'/';
    path[plen] = 0;

    session = WinHttpOpen(wagent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) { err = GetLastError(); goto done; }
    WinHttpSetTimeouts(session, (int)timeout_ms, (int)timeout_ms, (int)timeout_ms, (int)timeout_ms);
    DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
    if (!WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof protocols)) {
        protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;   /* systems before TLS 1.3 */
        WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof protocols);
    }
    connect = WinHttpConnect(session, host, uc.nPort, 0);
    if (!connect) { err = GetLastError(); goto done; }
    request = WinHttpOpenRequest(connect, post ? L"POST" : L"GET", path, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                 uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    if (!request) { err = GetLastError(); goto done; }
    DWORD redirect = post ? WINHTTP_OPTION_REDIRECT_POLICY_NEVER : WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP, body = post ? (DWORD)strlen(post) : 0;
    WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof redirect);
    if (!WinHttpSendRequest(request, headers ? headers : WINHTTP_NO_ADDITIONAL_HEADERS, headers ? (DWORD)-1 : 0, post ? (LPVOID)post : WINHTTP_NO_REQUEST_DATA, body, body, 0) ||
        !WinHttpReceiveResponse(request, NULL)) {
        err = GetLastError();
        goto done;
    }
    DWORD code = 0, ssize = sizeof code;
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                             &code, &ssize, WINHTTP_NO_HEADER_INDEX)) {
        err = GetLastError();
        goto done;
    }
    *status = (int)code;
done:
    *h = (Http){ session, connect, request };
    free(path);
    free(wurl);
    free(wagent);
    return err;
}

static bool whole(const char *url, const char *user_agent, uint32_t timeout_ms, const wchar_t *headers, const char *post, size_t max_bytes, PlatHttpResult *out) {
    memset(out, 0, sizeof *out);
    bool ok = false;
    char *body = NULL;
    Http h;
    int status = 0;
    DWORD err = http_open(&h, url, user_agent, timeout_ms, headers, post, &status);
    if (err) goto done;

    size_t size = 0, cap = 16384;
    body = malloc(cap + 1);
    if (!body) { err = ERROR_NOT_ENOUGH_MEMORY; goto done; }
    for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(h.request, &avail)) { err = GetLastError(); goto done; }
        if (!avail) break;
        if (size + avail > max_bytes) { err = ERROR_FILE_TOO_LARGE; goto done; }
        if (size + avail > cap) {
            while (size + avail > cap) cap *= 2;
            char *grown = realloc(body, cap + 1);
            if (!grown) { err = ERROR_NOT_ENOUGH_MEMORY; goto done; }
            body = grown;
        }
        DWORD got = 0;
        if (!WinHttpReadData(h.request, body + size, avail, &got)) { err = GetLastError(); goto done; }
        if (!got) break;
        size += got;
    }
    body[size] = 0;
    out->status = status;
    out->body = body;
    out->size = size;
    body = NULL;
    ok = true;

done:
    free(body);
    http_close(&h);
    if (!ok) SetLastError(err ? err : ERROR_GEN_FAILURE);
    return ok;
}

bool plat_http_get(const char *url, const char *user_agent, uint32_t timeout_ms, size_t max_bytes, PlatHttpResult *out) {
    return whole(url, user_agent, timeout_ms, NULL, NULL, max_bytes, out);
}

bool plat_http_post_form(const char *url, const char *user_agent, const char *headers, const char *form, uint32_t timeout_ms, size_t max_bytes,
                         PlatHttpResult *out) {
    static const char type[] = "Content-Type: application/x-www-form-urlencoded\r\n";
    memset(out, 0, sizeof *out);
    if (strncmp(url, "https://", 8) && strncmp(url, "http://127.0.0.1:", 17)) { SetLastError(ERROR_INVALID_PARAMETER); return false; }
    size_t n = strlen(headers) + sizeof type;
    char *all = malloc(n);
    if (!all) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return false; }
    memcpy(all, type, sizeof type - 1);
    memcpy(all + sizeof type - 1, headers, strlen(headers) + 1);
    wchar_t *w = wide(all);
    free(all);
    bool ok = w && whole(url, user_agent, timeout_ms, w, form, max_bytes, out);
    free(w);
    return ok;
}

bool plat_http_post_json(const char *url, const char *user_agent, const char *json, uint32_t timeout_ms, int *status) {
    Http h = { 0 };
    *status = 0;
    if (strncmp(url, "https://", 8)) { SetLastError(ERROR_INVALID_PARAMETER); return false; }
    DWORD err = http_open(&h, url, user_agent, timeout_ms, L"Content-Type: application/json\r\n", json, status);
    http_close(&h);
    if (err) SetLastError(err);
    return !err && *status >= 200 && *status < 300;
}

static bool header(HINTERNET request, DWORD which, wchar_t *out, DWORD cap) {
    DWORD bytes = cap * sizeof *out;
    out[0] = 0;
    return WinHttpQueryHeaders(request, which, WINHTTP_HEADER_NAME_BY_INDEX, out, &bytes, WINHTTP_NO_HEADER_INDEX) != 0;
}

bool plat_http_stream(const char *url, const char *user_agent, uint32_t timeout_ms, uint64_t from, const char *etag,
                      bool (*take)(void *user, const void *bytes, uint32_t n), void *user, PlatAtomic *cancel, PlatHttpHead *head) {
    enum { PIECE = 256 << 10 };
    memset(head, 0, sizeof *head);
    wchar_t headers[512], text[300], *tag = etag && etag[0] ? wide(etag) : NULL;
    int n = swprintf(headers, 512, L"Accept-Encoding: identity\r\n");
    if (from) n += swprintf(headers + n, 512 - (size_t)n, L"Range: bytes=%llu-\r\n", (unsigned long long)from);
    if (from && tag && wcslen(tag) < 300) swprintf(headers + n, 512 - (size_t)n, L"If-Range: %ls\r\n", tag);
    free(tag);
    Http h = { 0 };
    char *buf = malloc(PIECE);
    DWORD err = buf ? http_open(&h, url, user_agent, timeout_ms, headers, NULL, &head->status) : ERROR_NOT_ENOUGH_MEMORY;
    if (!err && (head->status == 200 || head->status == 206)) {
        if (header(h.request, WINHTTP_QUERY_CONTENT_LENGTH, text, 300)) head->length = _wcstoui64(text, NULL, 10);
        const uint64_t left = head->length;
        if (head->status == 206) {
            /* bytes 100-199/200 */
            const wchar_t *slash = header(h.request, WINHTTP_QUERY_CONTENT_RANGE, text, 300) ? wcschr(text, L'/') : NULL;
            head->length = slash ? _wcstoui64(slash + 1, NULL, 10) : 0;
            if (_wcsnicmp(text, L"bytes ", 6) || _wcstoui64(text + 6, NULL, 10) != from) err = ERROR_INVALID_DATA;
            head->from = from;
        }
        if (header(h.request, WINHTTP_QUERY_ETAG, text, 256) && text[0] == L'"')
            WideCharToMultiByte(CP_UTF8, 0, text, -1, head->etag, sizeof head->etag, NULL, NULL);
        uint64_t got = 0;
        for (DWORD k = 1; !err && k; got += k) {
            if (cancel && plat_atomic_get(cancel)) { err = ERROR_CANCELLED; break; }
            if (!WinHttpReadData(h.request, buf, PIECE, &k)) { err = GetLastError(); break; }
            if (k && !take(user, buf, k)) { err = ERROR_CANCELLED; break; }
        }
        if (!err && left && got != left) err = ERROR_NETNAME_DELETED;       /* the connection ended before the last byte */
    }
    free(buf);
    http_close(&h);
    if (err) SetLastError(err);
    return !err;
}

bool plat_http_metered(void) {
    HRESULT com = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    INetworkCostManager *m = NULL;
    DWORD cost = 0;
    bool yes = SUCCEEDED(CoCreateInstance(&CLSID_NetworkListManager, NULL, CLSCTX_ALL, &IID_INetworkCostManager, (void **)&m)) &&
               SUCCEEDED(m->lpVtbl->GetCost(m, &cost, NULL)) &&
               (cost & (NLM_CONNECTION_COST_FIXED | NLM_CONNECTION_COST_VARIABLE | NLM_CONNECTION_COST_OVERDATALIMIT | NLM_CONNECTION_COST_ROAMING));
    if (m) m->lpVtbl->Release(m);
    if (SUCCEEDED(com)) CoUninitialize();
    return yes;
}
