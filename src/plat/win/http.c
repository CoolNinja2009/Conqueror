/* http.c: an HTTPS GET with WinHTTP (plat_http.h). One session and one connection for each call: the callers ask
 * for a few small answers for each song, so a kept connection gives nothing. */
#include "win.h"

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

bool plat_http_get(const char *url, const char *user_agent, uint32_t timeout_ms, size_t max_bytes,
                   PlatHttpResult *out) {
    memset(out, 0, sizeof *out);
    bool ok = false;
    DWORD err = ERROR_SUCCESS;
    HINTERNET session = NULL, connect = NULL, request = NULL;
    char *body = NULL;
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
    request = WinHttpOpenRequest(connect, L"GET", path, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                 uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    if (!request) { err = GetLastError(); goto done; }
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof redirect);
    if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request, NULL)) {
        err = GetLastError();
        goto done;
    }
    DWORD status = 0, ssize = sizeof status;
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                             &status, &ssize, WINHTTP_NO_HEADER_INDEX)) {
        err = GetLastError();
        goto done;
    }

    size_t size = 0, cap = 16384;
    body = malloc(cap + 1);
    if (!body) { err = ERROR_NOT_ENOUGH_MEMORY; goto done; }
    for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(request, &avail)) { err = GetLastError(); goto done; }
        if (!avail) break;
        if (size + avail > max_bytes) { err = ERROR_FILE_TOO_LARGE; goto done; }
        if (size + avail > cap) {
            while (size + avail > cap) cap *= 2;
            char *grown = realloc(body, cap + 1);
            if (!grown) { err = ERROR_NOT_ENOUGH_MEMORY; goto done; }
            body = grown;
        }
        DWORD got = 0;
        if (!WinHttpReadData(request, body + size, avail, &got)) { err = GetLastError(); goto done; }
        if (!got) break;
        size += got;
    }
    body[size] = 0;
    out->status = (int)status;
    out->body = body;
    out->size = size;
    body = NULL;
    ok = true;

done:
    free(body);
    if (request) WinHttpCloseHandle(request);
    if (connect) WinHttpCloseHandle(connect);
    if (session) WinHttpCloseHandle(session);
    free(path);
    free(wurl);
    free(wagent);
    if (!ok) SetLastError(err ? err : ERROR_GEN_FAILURE);
    return ok;
}
