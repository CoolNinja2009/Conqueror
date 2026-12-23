/* cloud.c: the parts of the Cloud Files API that instant files and seeds share (cloud.h). */
#include "cloud.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

PlatErr cloud_err(HRESULT hr) {
    if (SUCCEEDED(hr)) return PLAT_ERR_SUCCESS;
    return HRESULT_FACILITY(hr) == FACILITY_WIN32 ? (PlatErr)HRESULT_CODE(hr) : (PlatErr)hr;
}

wchar_t *cloud_long_path(const wchar_t *path) {
    if (!wcsncmp(path, L"\\\\?\\", 4)) return _wcsdup(path);
    size_t n = wcslen(path);
    wchar_t *out = malloc((n + 9) * sizeof *out);
    if (!out) return NULL;
    if (path[0] == L'\\' && path[1] == L'\\') swprintf(out, n + 9, L"\\\\?\\UNC\\%ls", path + 2);
    else swprintf(out, n + 9, L"\\\\?\\%ls", path);
    return out;
}

bool cloud_in_root(const wchar_t *path) {
    BYTE info[sizeof(CF_SYNC_ROOT_BASIC_INFO) + 1024];
    DWORD got = 0;
    HRESULT hr = CfGetSyncRootInfoByPath(path, CF_SYNC_ROOT_INFO_BASIC, info, sizeof info, &got);
    return SUCCEEDED(hr) || hr == HRESULT_FROM_WIN32(ERROR_MORE_DATA);
}

/* True when a cloud folder of another program (OneDrive and others) is at dir or below it. Such a program registers its
 * folders in the registry. */
bool cloud_below(const wchar_t *dir) {
    static const wchar_t base[] = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\SyncRootManager";
    HKEY k;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, base, 0, KEY_READ, &k)) return false;
    size_t n = wcslen(dir);
    while (n && dir[n - 1] == L'\\') n--;
    bool found = false;
    wchar_t name[256];
    for (DWORD i = 0; !found; i++) {
        DWORD cap = 256;
        LSTATUS e = RegEnumKeyExW(k, i, name, &cap, NULL, NULL, NULL, NULL);
        if (e == ERROR_NO_MORE_ITEMS) break;
        if (e) continue;
        wchar_t sub[320];
        swprintf(sub, 320, L"%ls\\UserSyncRoots", name);
        HKEY u;
        if (RegOpenKeyExW(k, sub, 0, KEY_READ, &u)) continue;
        for (DWORD j = 0; !found; j++) {
            wchar_t value[256], data[1024];
            DWORD vn = 256, dn = sizeof data - sizeof(wchar_t), type = 0;
            LSTATUS ve = RegEnumValueW(u, j, value, &vn, NULL, &type, (BYTE *)data, &dn);
            if (ve == ERROR_NO_MORE_ITEMS) break;
            if (ve || type != REG_SZ) continue;
            data[dn / sizeof(wchar_t)] = 0;
            found = !_wcsnicmp(data, dir, n) && (data[n] == 0 || data[n] == L'\\');
        }
        RegCloseKey(u);
    }
    RegCloseKey(k);
    return found;
}

HRESULT cloud_transfer(const CF_CALLBACK_INFO *ci, const void *buf, LONGLONG off, LONGLONG n, bool failed) {
    CF_OPERATION_INFO oi = { 0 };
    CF_OPERATION_PARAMETERS op = { 0 };
    oi.StructSize = sizeof oi;
    oi.Type = CF_OPERATION_TYPE_TRANSFER_DATA;
    oi.ConnectionKey = ci->ConnectionKey;
    oi.TransferKey = ci->TransferKey;
    op.ParamSize = CF_SIZE_OF_OP_PARAM(TransferData);
    op.TransferData.CompletionStatus = failed ? (NTSTATUS)0xC000CF12L : 0;   /* STATUS_CLOUD_FILE_UNSUCCESSFUL */
    op.TransferData.Buffer = failed ? NULL : buf;
    op.TransferData.Offset.QuadPart = off;
    op.TransferData.Length.QuadPart = n;
    return CfExecute(&oi, &op);
}

/* CfDisconnectSyncRoot and a CfExecute at the same time can wait for each other in the kernel, and then each cloud file of the
 * computer waits until a restart. So the disconnect starts when no callback runs, and later callbacks do nothing. But Windows
 * does not end a fetch without an answer: its program waits for about a minute. So first each fetch gets an error, until no
 * new one comes for a short time. */
enum { STAYS, REFUSES, SILENT };         /* CloudLink.leaving */
bool cloud_enter(CloudLink *l) {
    InterlockedIncrement(&l->inside);
    if (InterlockedCompareExchange(&l->leaving, 0, 0) != SILENT) return true;
    InterlockedDecrement(&l->inside);
    return false;
}
void cloud_leave(CloudLink *l) { InterlockedDecrement(&l->inside); }
HRESULT cloud_disconnect(CloudLink *l) {
    const ULONGLONG start = GetTickCount64();
    InterlockedExchange64(&l->fetched, (LONG64)start);
    InterlockedExchange(&l->leaving, REFUSES);
    for (ULONGLONG now = start; now - start < 1000; now = GetTickCount64()) {
        if (!InterlockedCompareExchange(&l->inside, 0, 0) && (LONG64)now - InterlockedCompareExchange64(&l->fetched, 0, 0) > 50) break;
        Sleep(5);
    }
    InterlockedExchange(&l->leaving, SILENT);
    while (InterlockedCompareExchange(&l->inside, 0, 0) > 0) Sleep(1);
    const HRESULT hr = CfDisconnectSyncRoot(l->key);
    if (SUCCEEDED(hr)) l->connected = false;
    else InterlockedExchange(&l->leaving, STAYS);
    return hr;
}

HRESULT cloud_connect(CloudLink *l, const wchar_t *root, const CF_CALLBACK_REGISTRATION *cb, void *context) {
    InterlockedExchange(&l->leaving, STAYS);
    HRESULT hr = CfConnectSyncRoot(root, cb, context, CF_CONNECT_FLAG_REQUIRE_PROCESS_INFO | CF_CONNECT_FLAG_REQUIRE_FULL_FILE_PATH,
                                   &l->key);
    l->connected = SUCCEEDED(hr);
    return hr;
}
