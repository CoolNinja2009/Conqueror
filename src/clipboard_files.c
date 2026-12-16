#define COBJMACROS
#include <windows.h>
#include <ole2.h>
#include <shlobj.h>
#include <limits.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "clipboard_files.h"
#include "ops.h"
#include "util.h"

enum { STAGE_PATH = 1024 };

typedef struct StagedItem {
    wchar_t *file, *folder;
    OpsId file_id, folder_id;
} StagedItem;

struct ClipboardFiles {
    HANDLE worker;
    IStream *source;
    void (*wake)(void);
    wchar_t root[STAGE_PATH];
    OpsId root_id;
    StagedItem *items;
    const wchar_t **paths;
    int count;
    uint32_t error;
    volatile LONG cancelled;
};

static CLIPFORMAT descriptor_format(void) { return (CLIPFORMAT)RegisterClipboardFormatW(CFSTR_FILEDESCRIPTORW); }
bool clipboard_has_virtual_files(void) { return IsClipboardFormatAvailable(descriptor_format()) != 0; }

static bool cancelled(ClipboardFiles *job) { return InterlockedCompareExchange(&job->cancelled, 0, 0) != 0; }

static uint32_t hresult_code(HRESULT hr) {
    return HRESULT_FACILITY(hr) == FACILITY_WIN32 ? (uint32_t)HRESULT_CODE(hr) : (uint32_t)hr;
}

static void delete_file(const wchar_t *path, OpsId expected) {
    if (!path || !(expected.file || expected.volume)) return;
    wchar_t api[STAGE_PATH + 16];
    path_for_api(api, countof(api), path);
    HANDLE h = CreateFileW(api, DELETE | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    BY_HANDLE_FILE_INFORMATION fi;
    if (GetFileInformationByHandle(h, &fi)) {
        OpsId id = { fi.dwVolumeSerialNumber, (uint64_t)fi.nFileIndexHigh << 32 | fi.nFileIndexLow };
        if (ops_same(id, expected)) {
            FILE_DISPOSITION_INFO disposition = { TRUE };
            SetFileInformationByHandle(h, FileDispositionInfo, &disposition, sizeof disposition);
        }
    }
    CloseHandle(h);
}

static void clean_stage(ClipboardFiles *job) {
    for (int i = 0; job->items && i < job->count; i++) {
        StagedItem *item = &job->items[i];
        delete_file(item->file, item->file_id);
        if (item->folder) ops_remove_new_folder(item->folder, item->folder_id);
        free(item->file);
        free(item->folder);
    }
    if (job->root[0]) ops_remove_new_folder(job->root, job->root_id);
    free(job->items);
    free(job->paths);
}

static uint32_t write_chunk(HANDLE output, const void *data, DWORD n) {
    DWORD written;
    if (!WriteFile(output, data, n, &written, NULL)) return GetLastError();
    return written == n ? 0 : ERROR_WRITE_FAULT;
}

static uint32_t store_content(ClipboardFiles *job, IDataObject *source, int i, HANDLE output,
                              bool known_size, uint64_t expected, uint64_t *total) {
    FORMATETC fmt = { (CLIPFORMAT)RegisterClipboardFormatW(CFSTR_FILECONTENTS), NULL, DVASPECT_CONTENT, i,
                      TYMED_ISTREAM | TYMED_HGLOBAL };
    STGMEDIUM data = { 0 };
    HRESULT hr = IDataObject_GetData(source, &fmt, &data);
    if (FAILED(hr)) return hresult_code(hr);
    uint32_t error = 0;
    if (data.tymed == TYMED_ISTREAM && data.pstm) {
        char bytes[65536];
        for (;;) {
            if (cancelled(job)) { error = ERROR_CANCELLED; break; }
            ULONG n = 0;
            hr = IStream_Read(data.pstm, bytes, sizeof bytes, &n);
            if (FAILED(hr)) { error = hresult_code(hr); break; }
            if (n > sizeof bytes) { error = ERROR_INVALID_DATA; break; }
            if (!n) break;
            if (known_size && n > expected - *total) { error = ERROR_INVALID_DATA; break; }
            error = write_chunk(output, bytes, n);
            if (error) break;
            *total += n;
        }
    } else if (data.tymed == TYMED_HGLOBAL && data.hGlobal) {
        SIZE_T n = GlobalSize(data.hGlobal);
        if (known_size && expected <= n) n = (SIZE_T)expected;
        const unsigned char *p = n ? GlobalLock(data.hGlobal) : NULL;
        if (n && !p) error = ERROR_INVALID_DATA;
        for (SIZE_T at = 0; !error && at < n;) {
            if (cancelled(job)) { error = ERROR_CANCELLED; break; }
            DWORD chunk = (DWORD)(n - at < 65536 ? n - at : 65536);
            error = write_chunk(output, p + at, chunk);
            at += chunk;
        }
        if (p) GlobalUnlock(data.hGlobal);
        if (!error) *total = n;
    } else error = ERROR_INVALID_DATA;
    ReleaseStgMedium(&data);
    return error;
}

static uint32_t stage_item(ClipboardFiles *job, IDataObject *source, const FILEDESCRIPTORW *desc, int i) {
    if (!wmemchr(desc->cFileName, 0, countof(desc->cFileName)) || ops_check_name(desc->cFileName) != OPS_NAME_OK ||
        ((desc->dwFlags & FD_ATTRIBUTES) && (desc->dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))))
        return ERROR_INVALID_NAME;
    StagedItem *item = &job->items[i];
    wchar_t leaf[24], folder[STAGE_PATH], path[STAGE_PATH], api[STAGE_PATH + 16];
    swprintf(leaf, countof(leaf), L"%d", i);
    if (!path_join(folder, countof(folder), job->root, leaf) || !path_join(path, countof(path), folder, desc->cFileName))
        return ERROR_FILENAME_EXCED_RANGE;
    item->folder = w_dup(folder);
    item->file = w_dup(path);
    if (!item->folder || !item->file) return ERROR_NOT_ENOUGH_MEMORY;
    uint32_t error = ops_new_folder(job->root, leaf);
    if (error) return error;
    if (!ops_identity(folder, &item->folder_id)) return ERROR_ACCESS_DENIED;
    path_for_api(api, countof(api), path);
    HANDLE output = CreateFileW(api, GENERIC_WRITE | FILE_READ_ATTRIBUTES | DELETE, FILE_SHARE_READ, NULL, CREATE_NEW,
                                FILE_ATTRIBUTE_NORMAL, NULL);
    if (output == INVALID_HANDLE_VALUE) return GetLastError();
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle(output, &info)) {
        uint32_t failure = GetLastError();
        FILE_DISPOSITION_INFO disposition = { TRUE };
        SetFileInformationByHandle(output, FileDispositionInfo, &disposition, sizeof disposition);
        CloseHandle(output);
        return failure;
    }
    item->file_id = (OpsId){ info.dwVolumeSerialNumber, (uint64_t)info.nFileIndexHigh << 32 | info.nFileIndexLow };
    uint64_t written = 0;
    uint64_t expected = (uint64_t)desc->nFileSizeHigh << 32 | desc->nFileSizeLow;
    error = store_content(job, source, i, output, (desc->dwFlags & FD_FILESIZE) != 0, expected, &written);
    if (!error && (desc->dwFlags & FD_FILESIZE) && written != expected) error = ERROR_INVALID_DATA;
    if (!error && !FlushFileBuffers(output)) error = GetLastError();
    CloseHandle(output);
    if (!error) job->paths[i] = item->file;
    return error;
}

static uint32_t stage_all(ClipboardFiles *job, IDataObject *source) {
    FORMATETC fmt = { descriptor_format(), NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM medium = { 0 };
    HRESULT hr = IDataObject_GetData(source, &fmt, &medium);
    if (FAILED(hr)) return hresult_code(hr);
    SIZE_T bytes = medium.tymed == TYMED_HGLOBAL ? GlobalSize(medium.hGlobal) : 0;
    FILEGROUPDESCRIPTORW *group = bytes >= offsetof(FILEGROUPDESCRIPTORW, fgd) ? GlobalLock(medium.hGlobal) : NULL;
    uint32_t error = ERROR_INVALID_DATA;
    if (group && group->cItems && group->cItems <= INT_MAX &&
        group->cItems <= (bytes - offsetof(FILEGROUPDESCRIPTORW, fgd)) / sizeof group->fgd[0]) {
        job->count = (int)group->cItems;
        job->items = calloc((size_t)job->count, sizeof *job->items);
        job->paths = calloc((size_t)job->count, sizeof *job->paths);
        error = job->items && job->paths ? 0 : ERROR_NOT_ENOUGH_MEMORY;
        for (int i = 0; !error && i < job->count; i++)
            error = cancelled(job) ? ERROR_CANCELLED : stage_item(job, source, &group->fgd[i], i);
    }
    if (group) GlobalUnlock(medium.hGlobal);
    ReleaseStgMedium(&medium);
    return error;
}

static DWORD WINAPI stage_worker(void *arg) {
    ClipboardFiles *job = arg;
    HRESULT init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    IDataObject *source = NULL;
    HRESULT hr = CoGetInterfaceAndReleaseStream(job->source, &IID_IDataObject, (void **)&source);
    job->error = FAILED(hr) ? hresult_code(hr) : stage_all(job, source);
    if (source) IDataObject_Release(source);
    if (SUCCEEDED(init)) CoUninitialize();
    if (job->wake) job->wake();
    return 0;
}

ClipboardFiles *clipboard_stage_files(IDataObject *source, void (*wake)(void)) {
    if (!source) return NULL;
    FORMATETC fmt = { descriptor_format(), NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    if (FAILED(IDataObject_QueryGetData(source, &fmt))) return NULL;
    ClipboardFiles *job = calloc(1, sizeof *job);
    if (!job) return NULL;
    wchar_t temp[MAX_PATH], id[40], leaf[64];
    GUID guid;
    DWORD n = GetTempPathW(countof(temp), temp);
    bool root = n && n < countof(temp) && SUCCEEDED(CoCreateGuid(&guid)) && StringFromGUID2(&guid, id, countof(id));
    if (root) {
        swprintf(leaf, countof(leaf), L"Conqueror-attachments-%ls", id);
        root = path_join(job->root, countof(job->root), temp, leaf) && ops_new_folder(temp, leaf) == 0 &&
               ops_identity(job->root, &job->root_id);
    }
    job->wake = wake;
    if (root && SUCCEEDED(CoMarshalInterThreadInterfaceInStream(&IID_IDataObject, source, &job->source))) {
        job->worker = CreateThread(NULL, 0, stage_worker, job, 0, NULL);
        if (job->worker) return job;
        CoReleaseMarshalData(job->source);
        IStream_Release(job->source);
    }
    clean_stage(job);
    free(job);
    return NULL;
}

ClipboardFiles *clipboard_stage_paste(void (*wake)(void)) {
    IDataObject *source = NULL;
    if (FAILED(OleGetClipboard(&source))) return NULL;
    ClipboardFiles *job = clipboard_stage_files(source, wake);
    IDataObject_Release(source);
    return job;
}

bool clipboard_stage_done(ClipboardFiles *job, uint32_t *error) {
    if (!job || WaitForSingleObject(job->worker, 0) != WAIT_OBJECT_0) return false;
    if (error) *error = job->error;
    return true;
}

void clipboard_stage_cancel(ClipboardFiles *job) {
    if (job) InterlockedExchange(&job->cancelled, 1);
}

const wchar_t *const *clipboard_stage_paths(ClipboardFiles *job, int *count) {
    uint32_t error;
    *count = clipboard_stage_done(job, &error) && !error ? job->count : 0;
    return *count ? job->paths : NULL;
}

void clipboard_stage_free(ClipboardFiles *job) {
    if (!job) return;
    if (WaitForSingleObject(job->worker, 0) != WAIT_OBJECT_0) return;
    CloseHandle(job->worker);
    clean_stage(job);
    free(job);
}
