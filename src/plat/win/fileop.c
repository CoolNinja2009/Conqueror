/* fileop.c: the shell's file operation engine (IFileOperation) and helpers for single items (plat_fileop.h). */
#define COBJMACROS
#include "win.h"
#include <shellapi.h>
#include <shobjidl.h>
#include <shlobj.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "../plat_fileop.h"

/* ---- single items ---------------------------------------------------------------------------------------------- */

bool plat_fileop_index(PlatFile *f, uint64_t *volume, uint64_t *index, uint32_t *attrs) {
    BY_HANDLE_FILE_INFORMATION fi;
    if (!f || !GetFileInformationByHandle(win_handle(f), &fi)) return false;
    if (volume) *volume = fi.dwVolumeSerialNumber;
    if (index) *index = (uint64_t)fi.nFileIndexHigh << 32 | fi.nFileIndexLow;
    if (attrs) *attrs = fi.dwFileAttributes;
    return true;
}

int plat_fileop_utf8_strict(const wchar_t *w, int len, char *out, int cap) {
    return WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w, len, out, out ? cap : 0, NULL, NULL);
}

/* ---- the Recycle Bin ------------------------------------------------------------------------------------------- */

/* Whether the n characters at a are the name b (the case is ignored). */
static bool name_is(const wchar_t *a, size_t n, const wchar_t *b) { return wcslen(b) == n && !_wcsnicmp(a, b, n); }

/* Checks that path is "<volume root>$Recycle.Bin\<SID>\$R<name>", and writes the path of the "$I" file of the
 * same item to info. A relative path, a ".." part, a short name and a path that is not at the root of its volume
 * are refused, because the full path must be equal to the path. */
static bool bin_item(const wchar_t *path, wchar_t *info, size_t cap) {
    wchar_t full[MAX_PATH], vol[MAX_PATH];
    if (!wcsncmp(path, L"\\\\?\\", 4) && path[4] && path[5] == L':') path += 4;   /* the long form of a drive path */
    DWORD n = GetFullPathNameW(path, MAX_PATH, full, NULL);
    if (!n || n >= MAX_PATH || wcscmp(full, path)) return false;
    if (!GetVolumePathNameW(full, vol, MAX_PATH)) return false;
    size_t vl = wcslen(vol);
    if (!vl || vol[vl - 1] != L'\\' || _wcsnicmp(full, vol, vl)) return false;
    const wchar_t *bin = full + vl, *s1 = wcschr(bin, L'\\');
    if (!s1 || !name_is(bin, (size_t)(s1 - bin), L"$Recycle.Bin")) return false;
    const wchar_t *sid = s1 + 1, *s2 = wcschr(sid, L'\\');
    if (!s2 || _wcsnicmp(sid, L"S-1-", 4) || s2 - sid < 5) return false;
    const wchar_t *leaf = s2 + 1;
    if (wcschr(leaf, L'\\') || _wcsnicmp(leaf, L"$R", 2) || !leaf[2]) return false;
    if (n >= cap) return false;
    memcpy(info, full, (n + 1) * sizeof *info);
    info[leaf - full + 1] = L'I';
    return true;
}

uint32_t plat_recycle_restore(const PlatChar *recycled, const PlatChar *to) {
    wchar_t info[MAX_PATH];
    if (!recycled || !to || !to[0] || !bin_item(recycled, info, MAX_PATH)) return ERROR_INVALID_PARAMETER;
    /* no MOVEFILE_REPLACE_EXISTING: a taken name stays as it is; no MOVEFILE_COPY_ALLOWED: the move is one rename
     * on one volume, so no half item can stay */
    if (!MoveFileExW(recycled, to, 0)) {
        DWORD e = GetLastError();
        return e == ERROR_FILE_EXISTS ? ERROR_ALREADY_EXISTS : e;
    }
    /* the item is back also when its record stays */
    DeleteFileW(info);
    DWORD a = GetFileAttributesW(to);
    bool dir = a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
    /* the shell takes the plain form of a drive path */
    const wchar_t *shown = !wcsncmp(to, L"\\\\?\\", 4) && to[4] && to[5] == L':' ? to + 4 : to;
    SHChangeNotify(dir ? SHCNE_RMDIR : SHCNE_DELETE, SHCNF_PATHW, recycled, NULL);
    SHChangeNotify(dir ? SHCNE_MKDIR : SHCNE_CREATE, SHCNF_PATHW, shown, NULL);
    return 0;
}

/* Deletes a tree with no dialog and no Recycle Bin. 0 or an error. */
static uint32_t delete_tree(const wchar_t *path) {
    DWORD a = GetFileAttributesW(path);
    if (a == INVALID_FILE_ATTRIBUTES) return GetLastError();
    if (!(a & FILE_ATTRIBUTE_DIRECTORY) || (a & FILE_ATTRIBUTE_REPARSE_POINT)) {
        if (a & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(path, a & ~(DWORD)FILE_ATTRIBUTE_READONLY);
        if ((a & FILE_ATTRIBUTE_DIRECTORY) ? RemoveDirectoryW(path) : DeleteFileW(path)) return 0;
        return GetLastError();
    }
    size_t n = wcslen(path);
    wchar_t *from = calloc(n + 2, sizeof *from);   /* SHFileOperation wants two NULs at the end */
    if (!from) return ERROR_NOT_ENOUGH_MEMORY;
    memcpy(from, path, n * sizeof *from);
    SHFILEOPSTRUCTW op = { 0 };
    op.wFunc = FO_DELETE;
    op.pFrom = from;
    op.fFlags = FOF_NO_UI;
    int r = SHFileOperationW(&op);
    free(from);
    if (r || op.fAnyOperationsAborted) return r ? (uint32_t)r : ERROR_CANCELLED;
    return GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES ? 0 : ERROR_DIR_NOT_EMPTY;
}

uint32_t plat_recycle_purge(const PlatChar *recycled) {
    wchar_t info[MAX_PATH];
    if (!recycled || !bin_item(recycled, info, MAX_PATH)) return ERROR_INVALID_PARAMETER;
    uint32_t e = delete_tree(recycled);
    if (e && e != ERROR_FILE_NOT_FOUND && e != ERROR_PATH_NOT_FOUND) return e;
    if (!DeleteFileW(info)) {
        DWORD ie = GetLastError();
        if (ie != ERROR_FILE_NOT_FOUND) return ie;
        if (e) return e;   /* neither part was there */
    }
    SHChangeNotify(SHCNE_DELETE, SHCNF_PATHW, recycled, NULL);
    return 0;
}

/* ---- the engine ------------------------------------------------------------------------------------------------ */

/* The progress sink. It passes each notification to the caller's PlatFileOpSink, with the item's path. */
typedef struct Sink {
    IFileOperationProgressSink iface;
    LONG refs;
    const PlatFileOpSink *cb;
} Sink;

static HRESULT keep_going(const PlatFileOpSink *cb) {
    return plat_atomic_get(cb->cancel) ? HRESULT_FROM_WIN32(ERROR_CANCELLED) : S_OK;
}

static wchar_t *path_of(IShellItem *si) {
    wchar_t *p = NULL;
    if (!si || FAILED(IShellItem_GetDisplayName(si, SIGDN_FILESYSPATH, &p))) return NULL;
    return p;
}

static HRESULT before(Sink *s, IShellItem *si) {
    wchar_t *p = path_of(si);
    HRESULT hr = s->cb->before(s->cb->user, p);
    CoTaskMemFree(p);
    return hr;
}

static HRESULT after(Sink *s, IShellItem *si, HRESULT hr, IShellItem *made) {
    wchar_t *p = path_of(si);
    HRESULT r = s->cb->after(s->cb->user, p, hr, (PlatFileOpMade *)made);
    CoTaskMemFree(p);
    return r;
}

PlatChar *plat_fileop_made_path(PlatFileOpMade *made) {
    wchar_t *p = path_of((IShellItem *)made), *copy = NULL;
    if (!p) return NULL;
    size_t n = wcslen(p) + 1;
    copy = malloc(n * sizeof *copy);
    if (copy) memcpy(copy, p, n * sizeof *copy);
    CoTaskMemFree(p);
    return copy;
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
static ULONG STDMETHODCALLTYPE sk_release(IFileOperationProgressSink *p) { return (ULONG)InterlockedDecrement(&SINK(p)->refs); }   /* on the caller's stack */
static HRESULT STDMETHODCALLTYPE sk_start(IFileOperationProgressSink *p) { (void)p; return S_OK; }
static HRESULT STDMETHODCALLTYPE sk_finish(IFileOperationProgressSink *p, HRESULT hr) { (void)p; (void)hr; return S_OK; }
static HRESULT STDMETHODCALLTYPE sk_pre_rename(IFileOperationProgressSink *p, DWORD f, IShellItem *si, LPCWSTR name) {
    (void)f; (void)name; return before(SINK(p), si);
}
static HRESULT STDMETHODCALLTYPE sk_post_rename(IFileOperationProgressSink *p, DWORD f, IShellItem *si, LPCWSTR name,
                                                HRESULT hr, IShellItem *made) {
    (void)f; (void)si; (void)name; (void)hr; (void)made; return keep_going(SINK(p)->cb);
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
    (void)f; return after(SINK(p), si, hr, made);   /* made: the item in the Recycle Bin, NULL for a permanent delete */
}
static HRESULT STDMETHODCALLTYPE sk_pre_new(IFileOperationProgressSink *p, DWORD f, IShellItem *dest, LPCWSTR name) {
    (void)f; (void)dest; (void)name; return keep_going(SINK(p)->cb);
}
static HRESULT STDMETHODCALLTYPE sk_post_new(IFileOperationProgressSink *p, DWORD f, IShellItem *dest, LPCWSTR name,
                                             LPCWSTR tmpl, DWORD attrs, HRESULT hr, IShellItem *made) {
    (void)f; (void)dest; (void)name; (void)tmpl; (void)attrs; (void)hr; (void)made; return keep_going(SINK(p)->cb);
}
static HRESULT STDMETHODCALLTYPE sk_progress(IFileOperationProgressSink *p, UINT total, UINT so_far) {
    const PlatFileOpSink *cb = SINK(p)->cb;
    cb->progress(cb->user, total, so_far);
    return keep_going(cb);
}
static HRESULT STDMETHODCALLTYPE sk_timer(IFileOperationProgressSink *p) { (void)p; return S_OK; }

static IFileOperationProgressSinkVtbl sink_vtbl = {
    sk_query, sk_addref, sk_release, sk_start, sk_finish, sk_pre_rename, sk_post_rename, sk_pre_move, sk_post_move,
    sk_pre_copy, sk_post_copy, sk_pre_delete, sk_post_delete, sk_pre_new, sk_post_new, sk_progress,
    sk_timer, sk_timer, sk_timer,
};

PlatResult plat_fileop_run(PlatFileOpKind kind, bool recycle, bool keep_both, void *owner, const PlatFileOpItem *items,
                           int count, const PlatFileOpSink *cb, bool *aborted) {
    IFileOperation *op = NULL;
    HRESULT hr = CoCreateInstance(&CLSID_FileOperation, NULL, CLSCTX_ALL, &IID_IFileOperation, (void **)&op);
    Sink sink = { { &sink_vtbl }, 1, cb };
    DWORD cookie = 0;
    bool advised = false;
    if (SUCCEEDED(hr)) {
        /* the UI confirmed and asks about conflicts itself, and shows its own progress; the shell's error dialogs
         * would block the worker, so what fails is reported per item instead */
        DWORD flags = FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_NOCONFIRMMKDIR;
        if (kind == PLAT_FILEOP_DELETE) {
            /* but it still warns when an item can't go to the Recycle Bin and would be deleted for good */
            if (recycle) flags |= FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE | FOF_WANTNUKEWARNING | FOFX_ADDUNDORECORD;
        } else {
            flags |= FOF_SILENT;
            if (keep_both) flags |= FOF_RENAMEONCOLLISION;
        }
        for (int i = 0; i < count; i++)
            if (!items[i].skip && items[i].alone) flags |= FOF_NO_CONNECTED_ELEMENTS;
        hr = IFileOperation_SetOperationFlags(op, flags);
        if (SUCCEEDED(hr) && owner) IFileOperation_SetOwnerWindow(op, (HWND)owner);
        if (SUCCEEDED(hr)) advised = SUCCEEDED(IFileOperation_Advise(op, &sink.iface, &cookie));
        int queued = 0;
        for (int i = 0; SUCCEEDED(hr) && i < count; i++) {
            const PlatFileOpItem *it = &items[i];
            if (it->skip) continue;
            IShellItem *item = NULL, *dest = NULL;
            HRESULT h = SHCreateItemFromParsingName(it->path, NULL, &IID_IShellItem, (void **)&item);
            if (SUCCEEDED(h) && kind != PLAT_FILEOP_DELETE)
                h = SHCreateItemFromParsingName(it->dir, NULL, &IID_IShellItem, (void **)&dest);
            if (SUCCEEDED(h)) {
                if (kind == PLAT_FILEOP_DELETE) h = IFileOperation_DeleteItem(op, item, NULL);
                else if (kind == PLAT_FILEOP_MOVE) h = IFileOperation_MoveItem(op, item, dest, it->name, NULL);
                else h = IFileOperation_CopyItem(op, item, dest, it->name, NULL);
            }
            if (item) IShellItem_Release(item);
            if (dest) IShellItem_Release(dest);
            if (SUCCEEDED(h)) queued++;
            cb->queued(cb->user, i, h);
        }
        if (SUCCEEDED(hr) && queued && !plat_atomic_get(cb->cancel))
            hr = IFileOperation_PerformOperations(op);
        BOOL any = FALSE;
        if (SUCCEEDED(IFileOperation_GetAnyOperationsAborted(op, &any))) *aborted = any != FALSE;
        if (plat_atomic_get(cb->cancel)) *aborted = true;
        if (advised) IFileOperation_Unadvise(op, cookie);
        IFileOperation_Release(op);
    }
    return hr;
}
