/* ops.c: name checks, New folder, Rename, and Delete, Copy and Move through the shell. See ops.h. */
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
    /* COM1-COM9 and LPT1-LPT9, and the superscript ¹ ² ³, which Windows reserves as well */
    wchar_t d = n == 4 ? name[3] : 0;
    bool digit = (d >= L'1' && d <= L'9') || d == 0x00B9 || d == 0x00B2 || d == 0x00B3;
    if (digit && (!_wcsnicmp(name, L"COM", 3) || !_wcsnicmp(name, L"LPT", 3))) return true;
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

uint32_t ops_new_data(const wchar_t *dir, const wchar_t *name, const void *data, uint32_t count) {
    if (ops_check_name(name) != OPS_NAME_OK) return ERROR_INVALID_NAME;
    wchar_t dest[32768], api[32768], temp[32768];
    if (!path_join(dest, countof(dest), dir, name)) return ERROR_FILENAME_EXCED_RANGE;
    GUID guid;
    wchar_t id[40], leaf[64];
    if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(&guid, id, countof(id))) return ERROR_GEN_FAILURE;
    swprintf(leaf, countof(leaf), L".Conqueror-%ls.tmp", id);
    if (!path_join(temp, countof(temp), dir, leaf)) return ERROR_FILENAME_EXCED_RANGE;
    path_for_api(api, countof(api), dest);
    size_t path_bytes = wcslen(api) * sizeof(wchar_t);
    FILE_RENAME_INFO *rename = calloc(1, sizeof *rename + path_bytes + sizeof(wchar_t));
    if (!rename) return ERROR_NOT_ENOUGH_MEMORY;
    rename->FileNameLength = (DWORD)path_bytes;
    memcpy(rename->FileName, api, path_bytes);
    path_for_api(api, countof(api), temp);
    HANDLE h = CreateFileW(api, GENERIC_WRITE | DELETE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD error = 0;
    if (h == INVALID_HANDLE_VALUE) error = GetLastError();
    else {
        DWORD written = 0;
        if (!WriteFile(h, data, count, &written, NULL)) error = GetLastError();
        else if (written != count) error = ERROR_WRITE_FAULT;
        else if (!FlushFileBuffers(h) || !SetFileInformationByHandle(h, FileRenameInfo, rename,
                                                                     (DWORD)(sizeof *rename + path_bytes)))
            error = GetLastError();
        if (error) {
            FILE_DISPOSITION_INFO disposition = { TRUE };
            SetFileInformationByHandle(h, FileDispositionInfo, &disposition, sizeof disposition);
        }
        CloseHandle(h);
    }
    free(rename);
    return error;
}

uint32_t ops_new_text(const wchar_t *dir, const wchar_t *name, const wchar_t *text) {
    int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1, NULL, 0, NULL, NULL);
    if (!count) return GetLastError();
    char *utf8 = malloc((size_t)count);
    if (!utf8) return ERROR_NOT_ENOUGH_MEMORY;
    int converted = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1, utf8, count, NULL, NULL);
    uint32_t error = converted ? ops_new_data(dir, name, utf8, (uint32_t)converted - 1) : GetLastError();
    free(utf8);
    return error;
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

/* ---- identity, and folders inside folders --------------------------------------------------------------------- */

static OpsId identity_of(const BY_HANDLE_FILE_INFORMATION *fi) {
    return (OpsId){ fi->dwVolumeSerialNumber, (uint64_t)fi->nFileIndexHigh << 32 | fi->nFileIndexLow };
}

bool ops_identity(const wchar_t *path, OpsId *id) {
    wchar_t api[32768];
    path_for_api(api, countof(api), path);
    HANDLE h = CreateFileW(api, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION fi;
    bool ok = GetFileInformationByHandle(h, &fi) != 0;
    CloseHandle(h);
    if (!ok) return false;
    *id = identity_of(&fi);
    return true;
}

bool ops_same(OpsId a, OpsId b) { return (a.volume || a.file) && a.volume == b.volume && a.file == b.file; }

bool ops_taken(const wchar_t *dir, const wchar_t *leaf) {
    wchar_t full[32768];
    return path_join(full, countof(full), dir, leaf) && exists(full);
}

bool ops_inside(const wchar_t *dir, const wchar_t *path) {
    size_t n = wcslen(path);
    while (n > 3 && (path[n - 1] == L'\\' || path[n - 1] == L'/')) n--;
    if (_wcsnicmp(dir, path, n)) return false;
    wchar_t next = dir[n];
    return next == 0 || next == L'\\' || next == L'/' || path[n - 1] == L'\\';
}

uint32_t ops_remove_new_folder(const wchar_t *path, OpsId id) {
    wchar_t api[32768];
    path_for_api(api, countof(api), path);
    HANDLE h = CreateFileW(api, DELETE | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (h == INVALID_HANDLE_VALUE) return GetLastError();
    BY_HANDLE_FILE_INFORMATION fi;
    uint32_t result;
    if (!GetFileInformationByHandle(h, &fi)) result = GetLastError();
    else if (!(fi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (fi.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
             !ops_same(identity_of(&fi), id)) result = ERROR_FILE_NOT_FOUND;
    else {
        FILE_DISPOSITION_INFO disposition = { TRUE };
        result = SetFileInformationByHandle(h, FileDispositionInfo, &disposition, sizeof disposition) ? 0 : GetLastError();
    }
    CloseHandle(h);
    return result;
}

/* ---- jobs: Delete, Copy and Move through the shell --------------------------------------------------------------- */

typedef enum JobKind { JOB_DELETE, JOB_COPY, JOB_MOVE } JobKind;

typedef struct JobItem {
    wchar_t *path, *dir, *name;   /* name NULL: it keeps its own */
    wchar_t *now;                 /* done: where it is now */
    OpsItemState state;
    uint32_t error;
    OpsId id, expected;
    bool queued, reported;        /* handed to the shell; the shell said how it went */
} JobItem;

struct OpsJob {
    JobKind kind;
    JobItem *items;
    int count;
    bool recycle;
    OpsConflict how;
    OpsId expected_destination;
    HWND owner;
    void (*wake)(void);
    HANDLE thread;
    volatile LONG finished, cancel, current, items_done, work_total, work_done;
    OpsResult result;
};

static uint32_t win32_of(HRESULT hr) {
    return HRESULT_FACILITY(hr) == FACILITY_WIN32 ? (uint32_t)HRESULT_CODE(hr) : (uint32_t)hr;
}

/* The progress sink: which top-level item is being worked on, how each one ended, and a way to stop. The shell
 * also reports the items inside a folder it copies; those aren't ours and are passed over. */
typedef struct Sink {
    IFileOperationProgressSink iface;
    LONG refs;
    OpsJob *job;
} Sink;

static int item_of(OpsJob *j, IShellItem *si) {
    if (!si) return -1;
    wchar_t *p = NULL;
    int found = -1;
    if (SUCCEEDED(IShellItem_GetDisplayName(si, SIGDN_FILESYSPATH, &p)) && p) {
        for (int i = 0; i < j->count && found < 0; i++)
            if (!_wcsicmp(p, j->items[i].path)) found = i;
        CoTaskMemFree(p);
    }
    return found;
}

static HRESULT keep_going(OpsJob *j) {
    return InterlockedCompareExchange(&j->cancel, 0, 0) ? HRESULT_FROM_WIN32(ERROR_CANCELLED) : S_OK;
}

static bool item_matches(const JobItem *it, OpsId destination) {
    OpsId id;
    if ((it->expected.volume || it->expected.file) &&
        (!ops_identity(it->path, &id) || !ops_same(id, it->expected))) return false;
    return !(destination.volume || destination.file) ||
           (ops_identity(it->dir, &id) && ops_same(id, destination));
}

static HRESULT before(Sink *s, IShellItem *si) {
    int i = item_of(s->job, si);
    if (i >= 0) {
        InterlockedExchange(&s->job->current, i);
        JobItem *it = &s->job->items[i];
        if (!item_matches(it, s->job->expected_destination)) return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    }
    return keep_going(s->job);
}

static HRESULT after(Sink *s, IShellItem *si, HRESULT hr, IShellItem *made) {
    OpsJob *j = s->job;
    int i = item_of(j, si);
    if (i < 0) return keep_going(j);
    JobItem *it = &j->items[i];
    it->reported = true;
    InterlockedIncrement(&j->items_done);
    if (hr == HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
        it->state = OPS_ITEM_PENDING;
    } else if (FAILED(hr)) {
        it->state = OPS_ITEM_FAILED;
        it->error = win32_of(hr);
    } else if (made) {
        wchar_t *p = NULL;
        if (SUCCEEDED(IShellItem_GetDisplayName(made, SIGDN_FILESYSPATH, &p)) && p) {
            free(it->now);
            it->now = w_dup(p);
            CoTaskMemFree(p);
        }
        it->state = OPS_ITEM_DONE;
    } else if (hr == S_OK && j->kind == JOB_DELETE) {
        it->state = OPS_ITEM_DONE;
    } else {
        it->state = OPS_ITEM_SKIPPED;   /* a success that made nothing: the shell passed over it */
    }
    return keep_going(j);
}

#define SINK(p) ((Sink *)(p))
static HRESULT STDMETHODCALLTYPE sk_query(IFileOperationProgressSink *p, REFIID riid, void **out) {
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IFileOperationProgressSink)) {
        *out = p;
        InterlockedIncrement(&SINK(p)->refs);
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE sk_addref(IFileOperationProgressSink *p) { return (ULONG)InterlockedIncrement(&SINK(p)->refs); }
static ULONG STDMETHODCALLTYPE sk_release(IFileOperationProgressSink *p) { return (ULONG)InterlockedDecrement(&SINK(p)->refs); }   /* on the worker's stack */
static HRESULT STDMETHODCALLTYPE sk_start(IFileOperationProgressSink *p) { (void)p; return S_OK; }
static HRESULT STDMETHODCALLTYPE sk_finish(IFileOperationProgressSink *p, HRESULT hr) { (void)p; (void)hr; return S_OK; }
static HRESULT STDMETHODCALLTYPE sk_pre_rename(IFileOperationProgressSink *p, DWORD f, IShellItem *si, LPCWSTR name) {
    (void)f; (void)name; return before(SINK(p), si);
}
static HRESULT STDMETHODCALLTYPE sk_post_rename(IFileOperationProgressSink *p, DWORD f, IShellItem *si, LPCWSTR name,
                                                HRESULT hr, IShellItem *made) {
    (void)f; (void)si; (void)name; (void)hr; (void)made; return keep_going(SINK(p)->job);
}
static HRESULT STDMETHODCALLTYPE sk_pre_move(IFileOperationProgressSink *p, DWORD f, IShellItem *si, IShellItem *dest, LPCWSTR name) {
    (void)f; (void)dest; (void)name; return before(SINK(p), si);
}
static HRESULT STDMETHODCALLTYPE sk_post_move(IFileOperationProgressSink *p, DWORD f, IShellItem *si, IShellItem *dest,
                                              LPCWSTR name, HRESULT hr, IShellItem *made) {
    (void)f; (void)dest; (void)name; return after(SINK(p), si, hr, made);
}
static HRESULT STDMETHODCALLTYPE sk_pre_copy(IFileOperationProgressSink *p, DWORD f, IShellItem *si, IShellItem *dest, LPCWSTR name) {
    (void)f; (void)dest; (void)name; return before(SINK(p), si);
}
static HRESULT STDMETHODCALLTYPE sk_post_copy(IFileOperationProgressSink *p, DWORD f, IShellItem *si, IShellItem *dest,
                                              LPCWSTR name, HRESULT hr, IShellItem *made) {
    (void)f; (void)dest; (void)name; return after(SINK(p), si, hr, made);
}
static HRESULT STDMETHODCALLTYPE sk_pre_delete(IFileOperationProgressSink *p, DWORD f, IShellItem *si) {
    (void)f; return before(SINK(p), si);
}
static HRESULT STDMETHODCALLTYPE sk_post_delete(IFileOperationProgressSink *p, DWORD f, IShellItem *si, HRESULT hr, IShellItem *made) {
    (void)f; (void)made; return after(SINK(p), si, hr, NULL);
}
static HRESULT STDMETHODCALLTYPE sk_pre_new(IFileOperationProgressSink *p, DWORD f, IShellItem *dest, LPCWSTR name) {
    (void)f; (void)dest; (void)name; return keep_going(SINK(p)->job);
}
static HRESULT STDMETHODCALLTYPE sk_post_new(IFileOperationProgressSink *p, DWORD f, IShellItem *dest, LPCWSTR name,
                                             LPCWSTR tmpl, DWORD attrs, HRESULT hr, IShellItem *made) {
    (void)f; (void)dest; (void)name; (void)tmpl; (void)attrs; (void)hr; (void)made; return keep_going(SINK(p)->job);
}
static HRESULT STDMETHODCALLTYPE sk_progress(IFileOperationProgressSink *p, UINT total, UINT so_far) {
    OpsJob *j = SINK(p)->job;
    InterlockedExchange(&j->work_total, (LONG)total);
    InterlockedExchange(&j->work_done, (LONG)so_far);
    if (j->wake) j->wake();
    return keep_going(j);
}
static HRESULT STDMETHODCALLTYPE sk_timer(IFileOperationProgressSink *p) { (void)p; return S_OK; }

static IFileOperationProgressSinkVtbl sink_vtbl = {
    sk_query, sk_addref, sk_release, sk_start, sk_finish, sk_pre_rename, sk_post_rename, sk_pre_move, sk_post_move,
    sk_pre_copy, sk_post_copy, sk_pre_delete, sk_post_delete, sk_pre_new, sk_post_new, sk_progress,
    sk_timer, sk_timer, sk_timer,
};

/* Copy and move: what can be settled before the shell starts. */
static void precheck(OpsJob *j, JobItem *it) {
    wchar_t target[32768], api[32768];
    const wchar_t *leaf = it->name ? it->name : path_leaf(it->path);
    if (path_is_root(it->path)) { it->state = OPS_ITEM_FAILED; it->error = ERROR_ACCESS_DENIED; return; }
    if (!item_matches(it, j->expected_destination)) {
        it->state = OPS_ITEM_FAILED;
        it->error = ERROR_FILE_NOT_FOUND;
        return;
    }
    if (!path_join(target, countof(target), it->dir, leaf)) {
        it->state = OPS_ITEM_FAILED;
        it->error = ERROR_FILENAME_EXCED_RANGE;
        return;
    }
    path_for_api(api, countof(api), it->path);
    DWORD a = GetFileAttributesW(api);
    if (a == INVALID_FILE_ATTRIBUTES) { it->state = OPS_ITEM_FAILED; it->error = GetLastError(); return; }
    if ((a & FILE_ATTRIBUTE_DIRECTORY) && ops_inside(it->dir, it->path)) { it->state = OPS_ITEM_INTO_ITSELF; return; }
    bool onto_itself = !_wcsicmp(target, it->path);
    if (onto_itself && (j->kind == JOB_MOVE || j->how != OPS_KEEP_BOTH)) { it->state = OPS_ITEM_SKIPPED; return; }
    if (j->how == OPS_SKIP && exists(target)) { it->state = OPS_ITEM_SKIPPED; return; }
}

static void tally(OpsJob *j) {
    OpsResult *r = &j->result;
    r->done = r->failed = r->skipped = 0;
    for (int i = 0; i < j->count; i++) {
        switch (j->items[i].state) {
        case OPS_ITEM_DONE: r->done++; break;
        case OPS_ITEM_FAILED: r->failed++; break;
        case OPS_ITEM_SKIPPED:
        case OPS_ITEM_INTO_ITSELF: r->skipped++; break;
        default: if (!r->aborted) r->failed++; break;
        }
    }
}

static DWORD WINAPI job_worker(void *arg) {
    OpsJob *j = arg;
    OpsResult *r = &j->result;
    HRESULT init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (j->kind != JOB_DELETE)
        for (int i = 0; i < j->count; i++) precheck(j, &j->items[i]);

    IFileOperation *op = NULL;
    HRESULT hr = CoCreateInstance(&CLSID_FileOperation, NULL, CLSCTX_ALL, &IID_IFileOperation, (void **)&op);
    Sink sink = { { &sink_vtbl }, 1, j };
    DWORD cookie = 0;
    bool advised = false;
    if (SUCCEEDED(hr)) {
        /* the UI confirmed and asks about conflicts itself, and shows its own progress; the shell's error dialogs
         * would block the worker, so what fails is reported per item instead */
        DWORD flags = FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_NOCONFIRMMKDIR;
        if (j->kind == JOB_DELETE) {
            /* but it still warns when an item can't go to the Recycle Bin and would be deleted for good */
            if (j->recycle) flags |= FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE | FOF_WANTNUKEWARNING | FOFX_ADDUNDORECORD;
        } else {
            flags |= FOF_SILENT;
            if (j->how == OPS_KEEP_BOTH) flags |= FOF_RENAMEONCOLLISION;
        }
        hr = IFileOperation_SetOperationFlags(op, flags);
        if (SUCCEEDED(hr) && j->owner) IFileOperation_SetOwnerWindow(op, j->owner);
        if (SUCCEEDED(hr)) advised = SUCCEEDED(IFileOperation_Advise(op, &sink.iface, &cookie));
        int queued = 0;
        for (int i = 0; SUCCEEDED(hr) && i < j->count; i++) {
            JobItem *it = &j->items[i];
            if (it->state != OPS_ITEM_PENDING) continue;
            IShellItem *item = NULL, *dest = NULL;
            HRESULT h = SHCreateItemFromParsingName(it->path, NULL, &IID_IShellItem, (void **)&item);
            if (SUCCEEDED(h) && j->kind != JOB_DELETE)
                h = SHCreateItemFromParsingName(it->dir, NULL, &IID_IShellItem, (void **)&dest);
            if (SUCCEEDED(h)) {
                if (j->kind == JOB_DELETE) h = IFileOperation_DeleteItem(op, item, NULL);
                else if (j->kind == JOB_MOVE) h = IFileOperation_MoveItem(op, item, dest, it->name, NULL);
                else h = IFileOperation_CopyItem(op, item, dest, it->name, NULL);
            }
            if (item) IShellItem_Release(item);
            if (dest) IShellItem_Release(dest);
            if (SUCCEEDED(h)) { it->queued = true; queued++; }
            else { it->state = OPS_ITEM_FAILED; it->error = win32_of(h); }
        }
        if (SUCCEEDED(hr) && queued && !InterlockedCompareExchange(&j->cancel, 0, 0))
            hr = IFileOperation_PerformOperations(op);
        BOOL aborted = FALSE;
        if (SUCCEEDED(IFileOperation_GetAnyOperationsAborted(op, &aborted))) r->aborted = aborted != FALSE;
        if (InterlockedCompareExchange(&j->cancel, 0, 0)) r->aborted = true;
        if (advised) IFileOperation_Unadvise(op, cookie);
        IFileOperation_Release(op);
    }
    if (SUCCEEDED(init)) CoUninitialize();

    /* what's on disk is what counts, whatever the shell reported */
    for (int i = 0; i < j->count; i++) {
        JobItem *it = &j->items[i];
        if (j->kind == JOB_DELETE) {
            if (!exists(it->path)) it->state = OPS_ITEM_DONE;
            else if (it->state == OPS_ITEM_DONE || (it->state == OPS_ITEM_PENDING && !r->aborted)) {
                it->state = OPS_ITEM_FAILED;
                if (!it->error) it->error = ERROR_ACCESS_DENIED;
            }
            continue;
        }
        if (it->state == OPS_ITEM_DONE) {
            if (!it->now || !exists(it->now)) { it->state = OPS_ITEM_FAILED; it->error = ERROR_FILE_NOT_FOUND; }
            else if (j->kind == JOB_MOVE && _wcsicmp(it->now, it->path) && exists(it->path)) {
                it->state = OPS_ITEM_FAILED;   /* a folder merged with one already there, with some of it left */
                it->error = ERROR_DIR_NOT_EMPTY;
            } else {
                ops_identity(it->now, &it->id);
            }
        } else if (it->state == OPS_ITEM_PENDING && it->queued && !r->aborted) {
            it->state = OPS_ITEM_FAILED;   /* queued, and the shell never said */
            it->error = FAILED(hr) ? win32_of(hr) : ERROR_GEN_FAILURE;
        }
    }
    tally(j);
    r->error = FAILED(hr) && hr != HRESULT_FROM_WIN32(ERROR_CANCELLED) ? (uint32_t)hr : 0;
    InterlockedExchange(&j->finished, 1);
    if (j->wake) j->wake();
    return 0;
}

static void job_free(OpsJob *j) {
    for (int i = 0; j->items && i < j->count; i++) {
        JobItem *it = &j->items[i];
        free(it->path);
        free(it->dir);
        free(it->name);
        free(it->now);
    }
    free(j->items);
    free(j);
}

static OpsJob *job_start(OpsJob *j) {
    j->thread = CreateThread(NULL, 0, job_worker, j, 0, NULL);
    if (!j->thread) { job_free(j); return NULL; }
    return j;
}

static OpsJob *job_new(JobKind kind, int count, void *owner, void (*wake)(void)) {
    OpsJob *j = calloc(1, sizeof *j);
    if (!j) return NULL;
    j->items = calloc((size_t)count, sizeof *j->items);
    if (!j->items) { free(j); return NULL; }
    j->kind = kind;
    j->count = count;
    j->owner = (HWND)owner;
    j->wake = wake;
    j->current = -1;
    j->result.count = count;
    return j;
}

OpsJob *ops_delete(const wchar_t *const *paths, int count, bool recycle, void *owner, void (*wake)(void)) {
    if (count <= 0) return NULL;
    for (int i = 0; i < count; i++)
        if (!paths[i] || !paths[i][0] || path_is_root(paths[i])) return NULL;   /* never a whole drive */
    OpsJob *j = job_new(JOB_DELETE, count, owner, wake);
    if (!j) return NULL;
    j->recycle = recycle;
    for (int i = 0; i < count; i++)
        if (!(j->items[i].path = w_dup(paths[i]))) { job_free(j); return NULL; }
    return job_start(j);
}

OpsJob *ops_transfer_checked(const wchar_t *const *paths, const wchar_t *const *dirs, const wchar_t *const *names,
                             int count, bool move, OpsConflict how, void *owner, void (*wake)(void),
                             const OpsId *expected, OpsId destination) {
    if (count <= 0 || !paths || !dirs) return NULL;
    for (int i = 0; i < count; i++)
        if (!paths[i] || !paths[i][0] || !dirs[i] || !dirs[i][0]) return NULL;
    OpsJob *j = job_new(move ? JOB_MOVE : JOB_COPY, count, owner, wake);
    if (!j) return NULL;
    j->how = how;
    j->expected_destination = destination;
    for (int i = 0; i < count; i++) {
        JobItem *it = &j->items[i];
        it->path = w_dup(paths[i]);
        it->dir = w_dup(dirs[i]);
        if (expected) it->expected = expected[i];
        if (names && names[i]) it->name = w_dup(names[i]);
        if (!it->path || !it->dir || (names && names[i] && !it->name)) { job_free(j); return NULL; }
    }
    return job_start(j);
}

OpsJob *ops_transfer(const wchar_t *const *paths, const wchar_t *const *dirs, const wchar_t *const *names, int count,
                     bool move, OpsConflict how, void *owner, void (*wake)(void)) {
    return ops_transfer_checked(paths, dirs, names, count, move, how, owner, wake, NULL, (OpsId){ 0 });
}

void ops_cancel(OpsJob *j) {
    if (j) InterlockedExchange(&j->cancel, 1);
}

void ops_progress(OpsJob *j, OpsProgress *p) {
    memset(p, 0, sizeof *p);
    if (!j) return;
    LONG total = InterlockedCompareExchange(&j->work_total, 0, 0), done = InterlockedCompareExchange(&j->work_done, 0, 0);
    p->items_done = (int)InterlockedCompareExchange(&j->items_done, 0, 0);
    p->current = (int)InterlockedCompareExchange(&j->current, 0, 0);
    if (total > 0) p->fraction = (double)done / (double)total;
    else p->fraction = j->count ? (double)p->items_done / (double)j->count : 0;
    if (p->fraction > 1) p->fraction = 1;
}

OpsItemState ops_item(OpsJob *j, int i, const wchar_t **now, uint32_t *error, OpsId *id) {
    if (!j || i < 0 || i >= j->count || !InterlockedCompareExchange(&j->finished, 0, 0)) return OPS_ITEM_PENDING;
    JobItem *it = &j->items[i];
    if (now) *now = it->state == OPS_ITEM_DONE ? it->now : NULL;
    if (error) *error = it->error;
    if (id) *id = it->id;
    return it->state;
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
