/* ops.c: name checks, New folder, Rename, and Delete through the shell. See ops.h. */
#define COBJMACROS
#include <windows.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <shlobj.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "ops.h"
#include "util.h"

/* ---- names ----------------------------------------------------------------------------------------------- */

static bool reserved_stem(const wchar_t *name) {
    static const wchar_t *const fixed[] = { L"CON", L"PRN", L"AUX", L"NUL" };
    size_t n = 0;
    while (name[n] && name[n] != L'.') n++;
    while (n && name[n - 1] == L' ') n--;   /* "CON .txt" is CON too */
    for (int i = 0; i < 4; i++)
        if (n == 3 && !_wcsnicmp(name, fixed[i], 3)) return true;
    if (n == 4 && (!_wcsnicmp(name, L"COM", 3) || !_wcsnicmp(name, L"LPT", 3)) && name[3] >= L'1' && name[3] <= L'9')
        return true;
    return false;
}

OpsName ops_check_name(const wchar_t *name) {
    if (!name) return OPS_NAME_EMPTY;
    size_t n = wcslen(name), spaces = 0;
    while (spaces < n && name[spaces] == L' ') spaces++;
    if (spaces == n) return OPS_NAME_EMPTY;
    for (size_t i = 0; i < n; i++)
        if (name[i] < 32 || wcschr(L"\\/:*?\"<>|", name[i])) return OPS_NAME_CHARS;
    if (!wcscmp(name, L".") || !wcscmp(name, L"..") || name[n - 1] == L' ' || name[n - 1] == L'.') return OPS_NAME_DOTS;
    if (reserved_stem(name)) return OPS_NAME_RESERVED;
    if (n > 255) return OPS_NAME_LONG;
    return OPS_NAME_OK;
}

static bool exists(const wchar_t *path) {
    wchar_t api[32768];
    path_for_api(api, countof(api), path);
    return GetFileAttributesW(api) != INVALID_FILE_ATTRIBUTES || GetLastError() == ERROR_SHARING_VIOLATION;
}

bool ops_free_name(const wchar_t *dir, const wchar_t *base, wchar_t *out, int cap) {
    wchar_t name[300], full[32768];
    for (int i = 1; i < 1000; i++) {
        if (i == 1) _snwprintf(name, countof(name), L"%ls", base);
        else _snwprintf(name, countof(name), L"%ls (%d)", base, i);
        name[countof(name) - 1] = 0;
        if (!path_join(full, countof(full), dir, name)) return false;
        if (!exists(full)) {
            if ((int)wcslen(name) >= cap) return false;
            wcscpy(out, name);
            return true;
        }
    }
    return false;
}

/* ---- New folder and Rename --------------------------------------------------------------------------------- */

uint32_t ops_new_folder(const wchar_t *dir, const wchar_t *name) {
    if (ops_check_name(name) != OPS_NAME_OK) return ERROR_INVALID_NAME;
    wchar_t full[32768], api[32768];
    if (!path_join(full, countof(full), dir, name)) return ERROR_FILENAME_EXCED_RANGE;
    path_for_api(api, countof(api), full);
    return CreateDirectoryW(api, NULL) ? 0 : GetLastError();
}

uint32_t ops_rename(const wchar_t *path, const wchar_t *new_name) {
    if (ops_check_name(new_name) != OPS_NAME_OK) return ERROR_INVALID_NAME;
    wchar_t parent[32768], to[32768], from_api[32768], to_api[32768];
    if (path_is_root(path) || !path_parent(path, parent, countof(parent))) return ERROR_ACCESS_DENIED;
    if (!path_join(to, countof(to), parent, new_name)) return ERROR_FILENAME_EXCED_RANGE;
    if (!wcscmp(path_leaf(path), new_name)) return 0;   /* unchanged */
    path_for_api(from_api, countof(from_api), path);
    path_for_api(to_api, countof(to_api), to);
    /* never replaces: MoveFileEx without MOVEFILE_REPLACE_EXISTING fails on a taken name, and a change of case
     * alone (the same item) goes through */
    return MoveFileExW(from_api, to_api, 0) ? 0 : GetLastError();
}

/* ---- Delete ------------------------------------------------------------------------------------------------- */

struct OpsJob {
    wchar_t **paths;
    int count;
    bool recycle;
    HWND owner;
    void (*wake)(void);
    HANDLE thread;
    volatile LONG finished;
    OpsResult result;
};

static DWORD WINAPI delete_worker(void *arg) {
    OpsJob *j = arg;
    OpsResult *r = &j->result;
    HRESULT init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    IFileOperation *op = NULL;
    HRESULT hr = CoCreateInstance(&CLSID_FileOperation, NULL, CLSCTX_ALL, &IID_IFileOperation, (void **)&op);
    if (SUCCEEDED(hr)) {
        /* we confirmed already, so no "are you sure"; but the shell still warns when an item can't go to the
         * Recycle Bin and would be deleted for good (FOF_WANTNUKEWARNING) */
        DWORD flags = FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_NOCONFIRMMKDIR;
        if (j->recycle) flags |= FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE | FOF_WANTNUKEWARNING | FOFX_ADDUNDORECORD;
        hr = IFileOperation_SetOperationFlags(op, flags);
        if (SUCCEEDED(hr) && j->owner) IFileOperation_SetOwnerWindow(op, j->owner);
        int queued = 0;
        for (int i = 0; SUCCEEDED(hr) && i < j->count; i++) {
            IShellItem *item = NULL;
            if (SUCCEEDED(SHCreateItemFromParsingName(j->paths[i], NULL, &IID_IShellItem, (void **)&item))) {
                if (SUCCEEDED(IFileOperation_DeleteItem(op, item, NULL))) queued++;
                IShellItem_Release(item);
            }
        }
        if (SUCCEEDED(hr) && queued) hr = IFileOperation_PerformOperations(op);
        BOOL aborted = FALSE;
        if (SUCCEEDED(IFileOperation_GetAnyOperationsAborted(op, &aborted))) r->aborted = aborted != FALSE;
        IFileOperation_Release(op);
    }
    if (SUCCEEDED(init)) CoUninitialize();
    /* what's gone is what counts, whatever the shell reported */
    for (int i = 0; i < j->count; i++) {
        if (exists(j->paths[i])) r->failed++;
        else r->done++;
    }
    r->error = FAILED(hr) ? (uint32_t)hr : 0;
    InterlockedExchange(&j->finished, 1);
    if (j->wake) j->wake();
    return 0;
}

static void job_free(OpsJob *j) {
    for (int i = 0; i < j->count; i++) free(j->paths[i]);
    free(j->paths);
    free(j);
}

OpsJob *ops_delete(const wchar_t *const *paths, int count, bool recycle, void *owner, void (*wake)(void)) {
    if (count <= 0) return NULL;
    for (int i = 0; i < count; i++)
        if (!paths[i] || !paths[i][0] || path_is_root(paths[i])) return NULL;   /* never a whole drive */
    OpsJob *j = calloc(1, sizeof *j);
    if (!j) return NULL;
    j->paths = calloc((size_t)count, sizeof *j->paths);
    j->recycle = recycle;
    j->owner = (HWND)owner;
    j->wake = wake;
    j->result.count = count;
    for (int i = 0; j->paths && i < count; i++) {
        j->paths[i] = w_dup(paths[i]);
        if (!j->paths[i]) break;
        j->count = i + 1;
    }
    if (!j->paths || j->count < count) { job_free(j); return NULL; }
    j->thread = CreateThread(NULL, 0, delete_worker, j, 0, NULL);
    if (!j->thread) { job_free(j); return NULL; }
    return j;
}

bool ops_finished(OpsJob *j, OpsResult *r) {
    if (!j || !InterlockedCompareExchange(&j->finished, 0, 0)) return false;
    if (r) *r = j->result;
    return true;
}

void ops_free(OpsJob *j) {
    if (!j) return;
    WaitForSingleObject(j->thread, INFINITE);
    CloseHandle(j->thread);
    job_free(j);
}
