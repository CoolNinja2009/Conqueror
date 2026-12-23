/* instant.c: files that are in a folder before their bytes are there, with the Cloud Files API (plat_instant.h). The root
 * is a sync root of this process, and each item that is not complete is a placeholder. The API gives this process a
 * callback when a program opens or reads such an item.
 *
 * Facts that this file depends on (measured on Windows 11 build 26300, docs/notes/instant-files.md):
 * - CfUnregisterSyncRoot deletes each placeholder without its bytes. So settle looks through the folder first.
 * - Windows accepts a sync root above another one, and the inner root then stops. So plat_instant_can refuses it.
 * - A security scan asks for all bytes of a file when a program opens it. For a large video or sound file on_fetch
 *   refuses that one request: the open succeeds, and the program gets the ranges that it reads. The scan is not lost.
 *   Windows scans the source file when this process opens it, and the finished file at its next open. */
#define NTDDI_VERSION 0x0A00000B   /* cfapi.h needs Windows 10 version 1709 or later */
#include "win.h"

#include <winternl.h>   /* NTSTATUS, for cfapi.h */
#include <cfapi.h>
#include <shlwapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../plat_file.h"
#include "../plat_instant.h"

#ifndef CF_SIZE_OF_OP_PARAM
#define CF_SIZE_OF_OP_PARAM(f) (FIELD_OFFSET(CF_OPERATION_PARAMETERS, f) + RTL_FIELD_SIZE(CF_OPERATION_PARAMETERS, f))
#endif

#define PROVIDER L"Conqueror"
#define ID_MAGIC 0x31514E43u             /* "CNQ1" */
#define PATH_CAP 32768
#define CHUNK (1u << 20)
#define FIRST_CHUNK (256u << 10)         /* the first bytes for a program that waits */
#define SCAN_LIMIT (64ull << 20)         /* a video from this size on does not wait for a whole-file scan */
#define SHARE_ALL (FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE)
#define KEPT_ATTRS (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_ARCHIVE)
#define NO_BYTES_ATTRS (FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_OFFLINE)

/* What each placeholder carries, so that a rename or a move inside the root changes nothing. */
typedef struct ItemId { uint32_t magic, item; uint64_t root; } ItemId;

struct PlatInstant {
    PlatInstantHost host;
    const PlatInstantItem *items;
    uint32_t count;
    uint64_t id;
    HANDLE dir;                /* the root, so that its path is known after a rename */
    PlatLock path_lock;
    wchar_t *root;             /* "\\?\C:\x", without a separator at the end */
    CF_CONNECTION_KEY key;
    bool connected;
    bool streams;              /* the source can have named streams */
    volatile LONG *error;      /* for each item: the last error of host.read */
    volatile char *extras;     /* for each item: the named streams are copied */
    wchar_t **at;              /* for each item: its path below the root, when a program moved it (path_lock) */
};

static PlatErr err_of(HRESULT hr) {
    if (SUCCEEDED(hr)) return PLAT_ERR_SUCCESS;
    return HRESULT_FACILITY(hr) == FACILITY_WIN32 ? (PlatErr)HRESULT_CODE(hr) : (PlatErr)hr;
}

/* ---- paths --------------------------------------------------------------------------------------------------------- */

static wchar_t *long_form(const wchar_t *path) {
    if (!wcsncmp(path, L"\\\\?\\", 4)) return _wcsdup(path);
    size_t n = wcslen(path);
    wchar_t *out = malloc((n + 9) * sizeof *out);
    if (!out) return NULL;
    if (path[0] == L'\\' && path[1] == L'\\') swprintf(out, n + 9, L"\\\\?\\UNC\\%ls", path + 2);
    else swprintf(out, n + 9, L"\\\\?\\%ls", path);
    return out;
}

/* The path of the root now: the user can rename the folder while the copy runs. */
static void root_refresh(PlatInstant *p) {
    wchar_t *now = malloc(PATH_CAP * sizeof *now);
    DWORD n = now ? GetFinalPathNameByHandleW(p->dir, now, PATH_CAP, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS) : 0;
    if (n && n < PATH_CAP) {
        plat_lock(&p->path_lock);
        wchar_t *old = p->root;
        p->root = _wcsdup(now);
        if (p->root) free(old);
        else p->root = old;
        plat_unlock(&p->path_lock);
    }
    free(now);
}

static wchar_t *full_path(PlatInstant *p, const wchar_t *rel) {
    plat_lock_shared(&p->path_lock);
    size_t n = wcslen(p->root) + wcslen(rel) + 2;
    wchar_t *out = malloc(n * sizeof *out);
    if (out) swprintf(out, n, L"%ls\\%ls", p->root, rel);
    plat_unlock_shared(&p->path_lock);
    return out;
}

static wchar_t *item_path(PlatInstant *p, uint32_t item) {
    plat_lock_shared(&p->path_lock);
    wchar_t *rel = p->at[item] ? _wcsdup(p->at[item]) : NULL;
    plat_unlock_shared(&p->path_lock);
    wchar_t *out = full_path(p, rel ? rel : p->items[item].rel);
    free(rel);
    return out;
}

/* ---- where a root can be ----------------------------------------------------------------------------------------------- */

static bool in_sync_root(const wchar_t *path) {
    BYTE info[sizeof(CF_SYNC_ROOT_BASIC_INFO) + 1024];
    DWORD got = 0;
    HRESULT hr = CfGetSyncRootInfoByPath(path, CF_SYNC_ROOT_INFO_BASIC, info, sizeof info, &got);
    return SUCCEEDED(hr) || hr == HRESULT_FROM_WIN32(ERROR_MORE_DATA);
}

/* True when a cloud folder of another program (OneDrive and others) is at dir or below it. Such a program registers its
 * folders in the registry. */
static bool cloud_below(const wchar_t *dir) {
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

PlatErr plat_instant_can(const PlatChar *dir, bool new_root) {
    wchar_t volume[MAX_PATH + 1], fs[32] = L"";
    if (!dir || dir[0] == L'\\') return PLAT_ERR_NOT_SUPPORTED;        /* a share or a device path */
    if (!GetVolumePathNameW(dir, volume, MAX_PATH + 1)) return GetLastError();
    if (GetDriveTypeW(volume) != DRIVE_FIXED) return PLAT_ERR_NOT_SUPPORTED;
    if (!GetVolumeInformationW(volume, NULL, 0, NULL, NULL, NULL, fs, 32)) return GetLastError();
    if (_wcsicmp(fs, L"NTFS")) return PLAT_ERR_NOT_SUPPORTED;
    DWORD a = GetFileAttributesW(dir);
    if (a == INVALID_FILE_ATTRIBUTES) return GetLastError();
    if (!(a & FILE_ATTRIBUTE_DIRECTORY)) return PLAT_ERR_DIRECTORY;
    if (a & (FILE_ATTRIBUTE_ENCRYPTED | FILE_ATTRIBUTE_COMPRESSED)) return PLAT_ERR_NOT_SUPPORTED;
    if (!new_root) {
        size_t v = wcslen(volume), d = wcslen(dir);
        while (v && volume[v - 1] == L'\\') v--;
        while (d && dir[d - 1] == L'\\') d--;
        if (d <= v) return PLAT_ERR_NOT_SUPPORTED;                     /* the root of a volume cannot be a sync root */
        if (a & FILE_ATTRIBUTE_REPARSE_POINT) return PLAT_ERR_NOT_SUPPORTED;
        if (cloud_below(dir)) return PLAT_ERR_NOT_SUPPORTED;
    }
    return in_sync_root(dir) ? PLAT_ERR_NOT_SUPPORTED : PLAT_ERR_SUCCESS;
}

bool plat_instant_files_only(void) { return false; }               /* a root cannot be in another root */
void plat_instant_recover(const PlatChar *root, uint64_t id) { (void)root; (void)id; }   /* Windows reads the folder always */
bool plat_instant_covers(const PlatChar *dir) { (void)dir; return false; }       /* each item has its recall attribute */
bool plat_instant_no_file(const PlatChar *path) { (void)path; return false; }
bool plat_instant_in_use(void) { return false; }                   /* settle ends only when the files are ordinary files */
void plat_instant_watch_end(PlatAtomic *quit) { (void)quit; }      /* a stop at any time loses nothing */

bool plat_instant_waits(const PlatChar *path) {
    DWORD a = GetFileAttributesW(path);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY) && (a & NO_BYTES_ATTRS);
}

/* ---- the bytes ----------------------------------------------------------------------------------------------------------- */

/* Large files of these types can be used from a part of their bytes, and no program runs them. */
static bool plays_in_parts(const wchar_t *path) {
    static const wchar_t *const ext[] = { L".mp4", L".mkv", L".mov", L".avi", L".webm", L".m4v", L".mpg", L".mpeg",
                                          L".ts", L".m2ts", L".mts", L".wmv", L".flv", L".mxf", L".wav", L".flac",
                                          L".mp3", L".m4a", L".aac", L".ogg", L".opus", L".aiff" };
    const wchar_t *e = PathFindExtensionW(path);
    for (size_t i = 0; i < sizeof ext / sizeof *ext; i++)
        if (!_wcsicmp(e, ext[i])) return true;
    return false;
}

static HRESULT transfer(const CF_CALLBACK_INFO *ci, const void *buf, LONGLONG off, LONGLONG n, bool failed) {
    CF_OPERATION_INFO oi = { 0 };
    CF_OPERATION_PARAMETERS op = { 0 };
    oi.StructSize = sizeof oi;
    oi.Type = CF_OPERATION_TYPE_TRANSFER_DATA;
    oi.ConnectionKey = ci->ConnectionKey;
    oi.TransferKey = ci->TransferKey;
    op.ParamSize = CF_SIZE_OF_OP_PARAM(TransferData);
    op.TransferData.CompletionStatus = failed ? (NTSTATUS)0xC000CF0BL : 0;   /* STATUS_CLOUD_FILE_UNSUCCESSFUL */
    op.TransferData.Buffer = failed ? NULL : buf;
    op.TransferData.Offset.QuadPart = off;
    op.TransferData.Length.QuadPart = n;
    return CfExecute(&oi, &op);
}

static bool is_ours(const PlatInstant *p, const void *identity, DWORD n, uint32_t *item) {
    ItemId id;
    if (n != sizeof id) return false;
    memcpy(&id, identity, sizeof id);
    if (id.magic != ID_MAGIC || id.root != p->id || id.item >= p->count) return false;
    *item = id.item;
    return true;
}

static void CALLBACK on_fetch(const CF_CALLBACK_INFO *ci, const CF_CALLBACK_PARAMETERS *cp) {
    PlatInstant *p = ci->CallbackContext;
    LONGLONG off = cp->FetchData.RequiredFileOffset.QuadPart, left = cp->FetchData.RequiredLength.QuadPart;
    const LONGLONG size = ci->FileSize.QuadPart, begin = off, asked = left;
    uint32_t item = 0;
    if (!is_ours(p, ci->FileIdentity, ci->FileIdentityLength, &item) || (uint64_t)size != p->items[item].size) {
        transfer(ci, NULL, off, left, true);
        return;
    }
    bool urgent = !ci->ProcessInfo || ci->ProcessInfo->ProcessId != GetCurrentProcessId();
    if (urgent && asked == size && (uint64_t)size >= SCAN_LIMIT && plays_in_parts(ci->NormalizedPath)) {
        transfer(ci, NULL, off, left, true);
        return;
    }
    /* A program that reads in small steps gets a full chunk, when the system permits more than it needs. */
    LONGLONG opt_end = cp->FetchData.OptionalFileOffset.QuadPart + cp->FetchData.OptionalLength.QuadPart;
    if (urgent && left < CHUNK && cp->FetchData.OptionalFileOffset.QuadPart == off + left && opt_end > off + left)
        left = min((LONGLONG)CHUNK, opt_end - off);
    char *buf = VirtualAlloc(NULL, CHUNK, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!buf) { transfer(ci, NULL, off, left, true); return; }
    DWORD step = urgent ? FIRST_CHUNK : CHUNK;
    while (left > 0) {
        DWORD n = (DWORD)min(left, (LONGLONG)step);
        if (off + n < size) n &= ~4095u;             /* offsets and lengths are multiples of 4 KB, except at the end */
        if (!n) n = (DWORD)min(left, 4096);
        PlatErr e = p->host.read(p->host.user, item, (uint64_t)off, buf, n, urgent);
        if (e) {
            InterlockedExchange(&p->error[item], (LONG)e);
            /* the bytes after the required range are a gift: their failure is not an error of the program */
            if (off < begin + asked) transfer(ci, NULL, off, begin + asked - off, true);
            break;
        }
        if (FAILED(transfer(ci, buf, off, n, false))) break;   /* the program went away, or the disk is full */
        off += n;
        left -= n;
        step = CHUNK;
    }
    VirtualFree(buf, 0, MEM_RELEASE);
}

/* ---- the items ------------------------------------------------------------------------------------------------------------ */

/* The named streams of the source (the Mark of the Web is one). An ordinary copy has them too. */
static bool copy_streams(const wchar_t *from, const wchar_t *to) {
    WIN32_FIND_STREAM_DATA sd;
    HANDLE f = FindFirstStreamW(from, FindStreamInfoStandard, &sd, 0);
    if (f == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_HANDLE_EOF || GetLastError() == ERROR_INVALID_PARAMETER;
    bool ok = true;
    char *buf = NULL;
    do {
        if (!wcscmp(sd.cStreamName, L"::$DATA")) continue;
        size_t a = wcslen(from) + wcslen(sd.cStreamName) + 1, b = wcslen(to) + wcslen(sd.cStreamName) + 1;
        wchar_t *src = malloc(a * sizeof *src), *dst = malloc(b * sizeof *dst);
        if (!buf) buf = malloc(64 << 10);
        HANDLE r = INVALID_HANDLE_VALUE, w = INVALID_HANDLE_VALUE;
        if (src && dst && buf) {
            swprintf(src, a, L"%ls%ls", from, sd.cStreamName);
            swprintf(dst, b, L"%ls%ls", to, sd.cStreamName);
            r = CreateFileW(src, GENERIC_READ, SHARE_ALL, NULL, OPEN_EXISTING, 0, NULL);
            w = CreateFileW(dst, GENERIC_WRITE, SHARE_ALL, NULL, CREATE_ALWAYS, 0, NULL);
        }
        if (r != INVALID_HANDLE_VALUE && w != INVALID_HANDLE_VALUE) {
            DWORD n, put;
            while (ReadFile(r, buf, 64 << 10, &n, NULL) && n)
                if (!WriteFile(w, buf, n, &put, NULL) || put != n) { ok = false; break; }
        } else ok = false;
        if (r != INVALID_HANDLE_VALUE) CloseHandle(r);
        if (w != INVALID_HANDLE_VALUE) CloseHandle(w);
        free(src);
        free(dst);
    } while (FindNextStreamW(f, &sd));
    FindClose(f);
    free(buf);
    return ok;
}

static void copy_extras(PlatInstant *p, uint32_t item, const wchar_t *path) {
    if (!p->streams || InterlockedExchange8(&p->extras[item], 1)) return;
    wchar_t *from = malloc(PATH_CAP * sizeof *from);
    if (from && p->host.from && p->host.from(p->host.user, item, from, PATH_CAP)) {
        /* a write to a named stream changes the time of the file: keep the time that it has */
        HANDLE h = CreateFileW(path, FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES, SHARE_ALL, NULL, OPEN_EXISTING,
                               FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        FILE_BASIC_INFO b = { 0 }, set = { 0 };
        bool timed = h != INVALID_HANDLE_VALUE && GetFileInformationByHandleEx(h, FileBasicInfo, &b, sizeof b);
        copy_streams(from, path);
        if (timed) {
            set.LastWriteTime = b.LastWriteTime;
            SetFileInformationByHandle(h, FileBasicInfo, &set, sizeof set);
        }
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
    free(from);
}

/* Files that Windows or an app can run or trust: their Mark of the Web must be there before a user can open them. */
static bool wants_mark_first(const wchar_t *name) {
    static const wchar_t *const safe[] = { L".jpg", L".jpeg", L".png", L".gif", L".heic", L".bmp", L".tif", L".tiff",
                                           L".raw", L".cr2", L".cr3", L".nef", L".arw", L".dng", L".mp4", L".mkv", L".mov",
                                           L".avi", L".webm", L".m4v", L".mpg", L".mp3", L".flac", L".wav", L".m4a", L".ogg",
                                           L".txt", L".md", L".c", L".h", L".cpp", L".rs", L".go", L".json" };
    const wchar_t *e = PathFindExtensionW(name);
    for (size_t i = 0; i < sizeof safe / sizeof *safe; i++)
        if (!_wcsicmp(e, safe[i])) return false;
    return true;
}

static HRESULT make_placeholders(PlatInstant *p, const wchar_t *dir, const uint32_t *which, DWORD n, bool partial) {
    CF_PLACEHOLDER_CREATE_INFO *ci = calloc(n, sizeof *ci);
    ItemId *id = calloc(n, sizeof *id);
    HRESULT hr = ci && id ? S_OK : E_OUTOFMEMORY;
    for (DWORD i = 0; SUCCEEDED(hr) && i < n; i++) {
        const PlatInstantItem *it = &p->items[which[i]];
        const wchar_t *leaf = wcsrchr(it->rel, L'\\');
        id[i] = (ItemId){ ID_MAGIC, which[i], p->id };
        ci[i].RelativeFileName = leaf ? leaf + 1 : it->rel;
        ci[i].FsMetadata.FileSize.QuadPart = (LONGLONG)it->size;
        FILE_BASIC_INFO *b = &ci[i].FsMetadata.BasicInfo;
        b->CreationTime.QuadPart = (LONGLONG)it->created;
        b->LastWriteTime.QuadPart = b->ChangeTime.QuadPart = (LONGLONG)it->written;
        b->LastAccessTime.QuadPart = (LONGLONG)it->written;
        /* READONLY comes at the end: it would stop the copy of the named streams */
        DWORD a = it->attrs & KEPT_ATTRS & ~(DWORD)FILE_ATTRIBUTE_READONLY;
        b->FileAttributes = a ? a : FILE_ATTRIBUTE_NORMAL;
        ci[i].FileIdentity = &id[i];
        ci[i].FileIdentityLength = sizeof id[i];
        ci[i].Flags = CF_PLACEHOLDER_CREATE_FLAG_MARK_IN_SYNC;
    }
    if (SUCCEEDED(hr)) {
        DWORD made = 0;
        hr = CfCreatePlaceholders(dir, ci, n, CF_CREATE_FLAG_NONE, &made);
        HRESULT first = S_OK;
        bool each = false;                   /* the result of an item says more than the result of the call */
        for (DWORD i = 0; i < n; i++) {
            if (SUCCEEDED(ci[i].Result)) continue;
            each = true;
            if (partial && ci[i].Result == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS)) continue;
            if (SUCCEEDED(first)) first = ci[i].Result;
        }
        if (each) hr = first;
    }
    free(ci);
    free(id);
    return hr;
}

static bool make_empty(const wchar_t *path, const PlatInstantItem *it, bool partial) {
    HANDLE h = path ? CreateFileW(path, FILE_WRITE_DATA | FILE_WRITE_ATTRIBUTES, SHARE_ALL, NULL, CREATE_NEW, 0, NULL)
                    : INVALID_HANDLE_VALUE;
    DWORD e = GetLastError();
    if (h != INVALID_HANDLE_VALUE) {
        FILE_BASIC_INFO b = { 0 };
        b.CreationTime.QuadPart = (LONGLONG)it->created;
        b.LastWriteTime.QuadPart = (LONGLONG)it->written;
        b.FileAttributes = it->attrs & KEPT_ATTRS;
        SetFileInformationByHandle(h, FileBasicInfo, &b, sizeof b);
        CloseHandle(h);
    }
    SetLastError(e);
    return h != INVALID_HANDLE_VALUE || (partial && e == ERROR_FILE_EXISTS);
}

static size_t dir_len(const wchar_t *rel) {
    const wchar_t *s = wcsrchr(rel, L'\\');
    return s ? (size_t)(s - rel) : 0;
}

/* Folders first, then the files of each folder in one call. The engine gives the files of a folder one after the other. */
static HRESULT make_all(PlatInstant *p, bool partial) {
    enum { BATCH = 1024 };
    uint32_t *batch = malloc(BATCH * sizeof *batch);
    if (!batch) return E_OUTOFMEMORY;
    HRESULT hr = S_OK;
    for (uint32_t i = 0; i < p->count && SUCCEEDED(hr); i++) {
        const PlatInstantItem *it = &p->items[i];
        if (!(it->attrs & PLAT_ATTR_DIRECTORY)) continue;
        wchar_t *path = full_path(p, it->rel);
        if (!path) { hr = E_OUTOFMEMORY; break; }
        if (!CreateDirectoryW(path, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) hr = HRESULT_FROM_WIN32(GetLastError());
        else if (it->attrs & (KEPT_ATTRS & ~(DWORD)FILE_ATTRIBUTE_ARCHIVE)) SetFileAttributesW(path, it->attrs & KEPT_ATTRS);
        free(path);
    }
    uint32_t i = 0;
    while (i < p->count && SUCCEEDED(hr)) {
        DWORD n = 0;
        size_t d = 0;
        const wchar_t *first = NULL;
        for (; i < p->count && n < BATCH; i++) {
            const PlatInstantItem *it = &p->items[i];
            if ((it->attrs & PLAT_ATTR_DIRECTORY) || it->done) continue;
            if (!it->size) {
                wchar_t *path = full_path(p, it->rel);
                if (!make_empty(path, it, partial)) hr = HRESULT_FROM_WIN32(GetLastError());
                else if (p->streams && wants_mark_first(it->rel)) copy_extras(p, i, path);
                free(path);
                if (FAILED(hr)) break;
                continue;
            }
            size_t len = dir_len(it->rel);
            if (!n) { first = it->rel; d = len; }
            else if (len != d || wcsncmp(it->rel, first, d)) break;
            batch[n++] = i;
        }
        if (!n || FAILED(hr)) continue;
        wchar_t *part = malloc((d + 1) * sizeof *part);
        if (!part) { hr = E_OUTOFMEMORY; break; }
        wmemcpy(part, first, d);
        part[d] = 0;
        wchar_t *dir = d ? full_path(p, part) : full_path(p, L"");
        free(part);
        if (!dir) { hr = E_OUTOFMEMORY; break; }
        if (!d) dir[wcslen(dir) - 1] = 0;
        hr = make_placeholders(p, dir, batch, n, partial);
        for (DWORD k = 0; SUCCEEDED(hr) && p->streams && k < n; k++) {
            if (!wants_mark_first(p->items[batch[k]].rel)) continue;
            wchar_t *path = full_path(p, p->items[batch[k]].rel);
            if (path) copy_extras(p, batch[k], path);
            free(path);
        }
        free(dir);
    }
    free(batch);
    return hr;
}

static HRESULT root_register(PlatInstant *p) {
    CF_SYNC_REGISTRATION r = { 0 };
    CF_SYNC_POLICIES pol = { 0 };
    ItemId id = { ID_MAGIC, 0, p->id };
    r.StructSize = sizeof r;
    r.ProviderName = PROVIDER;
    r.ProviderVersion = L"1";
    r.SyncRootIdentity = &id;
    r.SyncRootIdentityLength = sizeof id;
    pol.StructSize = sizeof pol;
    pol.Hydration.Primary = CF_HYDRATION_POLICY_PROGRESSIVE;
    pol.Hydration.Modifier = CF_HYDRATION_POLICY_MODIFIER_NONE;
    pol.Population.Primary = CF_POPULATION_POLICY_ALWAYS_FULL;
    pol.InSync = CF_INSYNC_POLICY_NONE;
    pol.HardLink = CF_HARDLINK_POLICY_NONE;
    const CF_REGISTER_FLAGS f = CF_REGISTER_FLAG_DISABLE_ON_DEMAND_POPULATION_ON_ROOT | CF_REGISTER_FLAG_MARK_IN_SYNC_ON_ROOT;
    HRESULT hr = CfRegisterSyncRoot(p->root, &r, &pol, f);
    if (hr == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS)) hr = CfRegisterSyncRoot(p->root, &r, &pol, f | CF_REGISTER_FLAG_UPDATE);
    return hr;
}

static HRESULT root_connect(PlatInstant *p) {
    const CF_CALLBACK_REGISTRATION cb[] = { { CF_CALLBACK_TYPE_FETCH_DATA, on_fetch }, CF_CALLBACK_REGISTRATION_END };
    HRESULT hr = CfConnectSyncRoot(p->root, cb, p, CF_CONNECT_FLAG_REQUIRE_PROCESS_INFO | CF_CONNECT_FLAG_REQUIRE_FULL_FILE_PATH,
                                   &p->key);
    p->connected = SUCCEEDED(hr);
    return hr;
}

static bool source_has_streams(PlatInstant *p) {
    wchar_t *from = malloc(PATH_CAP * sizeof *from), *volume = malloc(PATH_CAP * sizeof *volume);
    bool yes = false;
    for (uint32_t i = 0; from && volume && i < p->count; i++) {
        if (p->items[i].attrs & PLAT_ATTR_DIRECTORY) continue;
        DWORD flags = 0;
        yes = p->host.from && p->host.from(p->host.user, i, from, PATH_CAP) && GetVolumePathNameW(from, volume, PATH_CAP) &&
              GetVolumeInformationW(volume, NULL, 0, NULL, NULL, &flags, NULL, 0) && (flags & FILE_NAMED_STREAMS);
        break;
    }
    free(from);
    free(volume);
    return yes;
}

PlatInstant *plat_instant_open(const PlatChar *root, uint64_t id, const PlatInstantItem *items, uint32_t count,
                               PlatInstantStart start, bool new_root, const PlatInstantHost *host) {
    (void)new_root;
    PlatInstant *p = calloc(1, sizeof *p);
    if (!p) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    p->host = *host;
    p->items = items;
    p->count = count;
    p->id = id;
    p->dir = INVALID_HANDLE_VALUE;
    p->root = long_form(root);
    p->error = calloc((size_t)count + 1, sizeof *p->error);
    p->extras = calloc((size_t)count + 1, 1);
    p->at = calloc((size_t)count + 1, sizeof *p->at);
    HRESULT hr = p->root && p->error && p->extras && p->at ? S_OK : E_OUTOFMEMORY;
    if (SUCCEEDED(hr)) {
        p->dir = CreateFileW(p->root, FILE_READ_ATTRIBUTES, SHARE_ALL, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
        if (p->dir == INVALID_HANDLE_VALUE) hr = HRESULT_FROM_WIN32(GetLastError());
    }
    bool registered = false;
    if (SUCCEEDED(hr)) {
        root_refresh(p);
        p->streams = source_has_streams(p);
        hr = root_register(p);
        registered = SUCCEEDED(hr);
    }
    if (SUCCEEDED(hr)) hr = root_connect(p);
    if (SUCCEEDED(hr) && start != PLAT_INSTANT_READY) hr = make_all(p, start == PLAT_INSTANT_PARTIAL);
    if (SUCCEEDED(hr)) return p;
    PlatErr e = err_of(hr);
    /* A new root goes back to what it was: the items that this call made have no bytes, and the end of the registration
     * deletes exactly these. A root that continues keeps its registration, so that nothing is lost. */
    if (p->connected) CfDisconnectSyncRoot(p->key);
    p->connected = false;
    if (registered && start == PLAT_INSTANT_NEW) CfUnregisterSyncRoot(p->root);
    plat_instant_close(p);
    SetLastError(e);
    return NULL;
}

/* Opens an item without a read of its data, and checks that it is the item of this root. PLAT_ERR_FILE_NOT_FOUND: the
 * item is gone, or an ordinary file is in its place (*ordinary). */
static PlatErr item_open(PlatInstant *p, uint32_t item, DWORD access, HANDLE *out, wchar_t **path, bool *ordinary) {
    *out = INVALID_HANDLE_VALUE;
    *ordinary = false;
    for (int round = 0; round < 2; round++) {
        *path = item_path(p, item);
        if (!*path) return PLAT_ERR_NOT_ENOUGH_MEMORY;
        HANDLE h = CreateFileW(*path, access | FILE_READ_ATTRIBUTES, SHARE_ALL, NULL, OPEN_EXISTING,
                               FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, NULL);
        DWORD e = GetLastError();
        if (h != INVALID_HANDLE_VALUE) {
            BYTE info[sizeof(CF_PLACEHOLDER_BASIC_INFO) + 64];
            DWORD got = 0;
            uint32_t which = 0;
            HRESULT hr = CfGetPlaceholderInfo(h, CF_PLACEHOLDER_INFO_BASIC, info, sizeof info, &got);
            const CF_PLACEHOLDER_BASIC_INFO *b = (const CF_PLACEHOLDER_BASIC_INFO *)info;
            if (SUCCEEDED(hr) && is_ours(p, b->FileIdentity, b->FileIdentityLength, &which) && which == item) {
                *out = h;
                return PLAT_ERR_SUCCESS;
            }
            CloseHandle(h);
            *ordinary = hr == HRESULT_FROM_WIN32(ERROR_NOT_A_CLOUD_FILE);
            free(*path);
            *path = NULL;
            return PLAT_ERR_FILE_NOT_FOUND;
        }
        free(*path);
        *path = NULL;
        if (e != ERROR_FILE_NOT_FOUND && e != ERROR_PATH_NOT_FOUND) return e;
        if (!round) root_refresh(p);
    }
    return PLAT_ERR_FILE_NOT_FOUND;
}

/* A program wrote to the item before it was complete. */
static bool changed(HANDLE h) {
    BYTE info[sizeof(CF_PLACEHOLDER_STANDARD_INFO) + 64];
    DWORD got = 0;
    return SUCCEEDED(CfGetPlaceholderInfo(h, CF_PLACEHOLDER_INFO_STANDARD, info, sizeof info, &got)) &&
           ((const CF_PLACEHOLDER_STANDARD_INFO *)info)->ModifiedDataSize.QuadPart > 0;
}

/* All bytes are on the disk. */
static bool complete(HANDLE h, uint64_t size) {
    BYTE info[sizeof(CF_PLACEHOLDER_STANDARD_INFO) + 64];
    DWORD got = 0;
    if (FAILED(CfGetPlaceholderInfo(h, CF_PLACEHOLDER_INFO_STANDARD, info, sizeof info, &got))) return false;
    const CF_PLACEHOLDER_STANDARD_INFO *s = (const CF_PLACEHOLDER_STANDARD_INFO *)info;
    LARGE_INTEGER now;
    if (GetFileSizeEx(h, &now)) size = (uint64_t)now.QuadPart;   /* a program can have written more */
    return (uint64_t)s->OnDiskDataSize.QuadPart >= size;
}

static PlatErr fill_open(PlatInstant *p, uint32_t item, HANDLE h, const wchar_t *path) {
    const LARGE_INTEGER zero = { 0 };
    LARGE_INTEGER all;
    all.QuadPart = CF_EOF;
    copy_extras(p, item, path);
    InterlockedExchange(&p->error[item], 0);
    HRESULT hr = CfHydratePlaceholder(h, zero, all, CF_HYDRATE_FLAG_NONE, NULL);
    PlatErr e = (PlatErr)InterlockedExchange(&p->error[item], 0);
    if (FAILED(hr)) return e ? e : err_of(hr);
    if (!complete(h, p->items[item].size)) return e ? e : PLAT_ERR_IO_INCOMPLETE;
    /* an ordinary file from now on. A program that has it open can stop this; settle does it then */
    CfRevertPlaceholder(h, CF_REVERT_FLAG_NONE, NULL);
    if (p->items[item].attrs & FILE_ATTRIBUTE_READONLY) {
        FILE_BASIC_INFO b;
        if (GetFileInformationByHandleEx(h, FileBasicInfo, &b, sizeof b) && !(b.FileAttributes & FILE_ATTRIBUTE_READONLY) &&
            (uint64_t)b.LastWriteTime.QuadPart == p->items[item].written) {
            FILE_BASIC_INFO set = { 0 };
            set.FileAttributes = b.FileAttributes | FILE_ATTRIBUTE_READONLY;
            SetFileInformationByHandle(h, FileBasicInfo, &set, sizeof set);
        }
    }
    return PLAT_ERR_SUCCESS;
}

PlatErr plat_instant_fill(PlatInstant *p, uint32_t item) {
    if (item >= p->count) return PLAT_ERR_INVALID_PARAMETER;
    HANDLE h;
    wchar_t *path;
    bool ordinary;
    PlatErr e = item_open(p, item, FILE_WRITE_ATTRIBUTES | WRITE_DAC, &h, &path, &ordinary);
    if (e) return ordinary ? PLAT_ERR_SUCCESS : e;
    e = fill_open(p, item, h, path);
    CloseHandle(h);
    free(path);
    return e;
}

/* ---- the walk ----------------------------------------------------------------------------------------------------------------- */

typedef struct Walk { PlatInstant *p; uint32_t *out; int cap, found; bool unread; size_t base; } Walk;

static void walk(Walk *w, const wchar_t *dir) {
    size_t n = wcslen(dir);
    wchar_t *pattern = malloc((n + 3) * sizeof *pattern);
    if (!pattern) { w->unread = true; return; }
    swprintf(pattern, n + 3, L"%ls\\*", dir);
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileExW(pattern, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    free(pattern);
    if (f == INVALID_HANDLE_VALUE) {
        /* a folder that this user cannot read got no item from this user */
        DWORD e = GetLastError();
        if (e != ERROR_ACCESS_DENIED && e != ERROR_FILE_NOT_FOUND && e != ERROR_PATH_NOT_FOUND) w->unread = true;
        return;
    }
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        bool sub = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (sub && (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(fd.dwReserved0)) continue;
        if (!sub && !(fd.dwFileAttributes & NO_BYTES_ATTRS)) continue;
        size_t m = n + wcslen(fd.cFileName) + 2;
        wchar_t *path = malloc(m * sizeof *path);
        if (!path) { w->unread = true; break; }
        swprintf(path, m, L"%ls\\%ls", dir, fd.cFileName);
        if (sub) walk(w, path);
        else {
            HANDLE h = CreateFileW(path, FILE_READ_ATTRIBUTES, SHARE_ALL, NULL, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
            if (h == INVALID_HANDLE_VALUE) {
                DWORD e = GetLastError();
                if (e != ERROR_FILE_NOT_FOUND && e != ERROR_PATH_NOT_FOUND) w->unread = true;
            } else {
                BYTE info[sizeof(CF_PLACEHOLDER_BASIC_INFO) + 64];
                DWORD got = 0;
                uint32_t item = 0;
                const CF_PLACEHOLDER_BASIC_INFO *b = (const CF_PLACEHOLDER_BASIC_INFO *)info;
                if (SUCCEEDED(CfGetPlaceholderInfo(h, CF_PLACEHOLDER_INFO_BASIC, info, sizeof info, &got)) &&
                    is_ours(w->p, b->FileIdentity, b->FileIdentityLength, &item)) {
                    const wchar_t *rel = path + w->base;
                    plat_lock(&w->p->path_lock);
                    free(w->p->at[item]);
                    w->p->at[item] = wcscmp(rel, w->p->items[item].rel) ? _wcsdup(rel) : NULL;
                    plat_unlock(&w->p->path_lock);
                    if (w->found < w->cap) w->out[w->found] = item;
                    w->found++;
                }
                if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
            }
        }
        free(path);
    } while (FindNextFileW(f, &fd));
    if (GetLastError() != ERROR_NO_MORE_FILES) w->unread = true;
    FindClose(f);
}

int plat_instant_left(PlatInstant *p, uint32_t *out, int cap) {
    root_refresh(p);
    plat_lock_shared(&p->path_lock);
    wchar_t *root = _wcsdup(p->root);
    plat_unlock_shared(&p->path_lock);
    if (!root) return -1;
    Walk w = { p, out, cap, 0, false, wcslen(root) + 1 };
    walk(&w, root);
    free(root);
    return w.unread ? -1 : w.found;
}

/* ---- the end ---------------------------------------------------------------------------------------------------------------------- */

static bool delete_open(HANDLE h) {
    FILE_DISPOSITION_INFO d = { TRUE };
    return SetFileInformationByHandle(h, FileDispositionInfo, &d, sizeof d) != 0;
}

void plat_instant_drop(PlatInstant *p, uint32_t item) {
    if (item >= p->count) return;
    HANDLE h;
    wchar_t *path;
    bool ordinary;
    if (item_open(p, item, DELETE, &h, &path, &ordinary)) return;
    if (!complete(h, p->items[item].size) && !changed(h)) delete_open(h);
    CloseHandle(h);
    free(path);
}

PlatErr plat_instant_renew(PlatInstant *p, uint32_t item, const PlatInstantItem *now) {
    if (item >= p->count) return PLAT_ERR_INVALID_PARAMETER;
    HANDLE h;
    wchar_t *path;
    bool ordinary;
    PlatErr e = item_open(p, item, DELETE, &h, &path, &ordinary);
    if (e) return e;
    if (!delete_open(h)) e = GetLastError();
    CloseHandle(h);
    if (!e && GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) e = PLAT_ERR_SHARING_VIOLATION;
    if (!e) {
        InterlockedExchange8(&p->extras[item], 0);
        if (!now->size) {
            if (!make_empty(path, now, false)) e = GetLastError();
        } else {
            /* the item goes back to the folder where it is now, with its first name */
            *wcsrchr(path, L'\\') = 0;
            e = err_of(make_placeholders(p, path, &item, 1, false));
        }
    }
    free(path);
    return e;
}

PlatErr plat_instant_settle(PlatInstant *p) {
    if (plat_instant_left(p, NULL, 0) != 0) return PLAT_ERR_BUSY;
    if (p->connected) {
        HRESULT hr = CfDisconnectSyncRoot(p->key);
        if (FAILED(hr)) return err_of(hr);
        p->connected = false;
    }
    /* no program can take bytes away again, so the walk above is still correct */
    HRESULT hr = CfUnregisterSyncRoot(p->root);
    if (FAILED(hr) && hr != HRESULT_FROM_WIN32(ERROR_CLOUD_FILE_NOT_UNDER_SYNC_ROOT) && hr != HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) &&
        hr != HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND)) {
        root_connect(p);
        return err_of(hr);
    }
    return PLAT_ERR_SUCCESS;
}

void plat_instant_close(PlatInstant *p) {
    if (!p) return;
    if (p->connected) CfDisconnectSyncRoot(p->key);
    if (p->dir != INVALID_HANDLE_VALUE) CloseHandle(p->dir);
    free(p->root);
    free((void *)p->error);
    free((void *)p->extras);
    for (uint32_t i = 0; p->at && i < p->count; i++) free(p->at[i]);
    free(p->at);
    free(p);
}

/* ---- the helper process ---------------------------------------------------------------------------------------------------------- */

bool plat_instant_at_sign_in(const PlatChar *exe, const PlatChar *args, bool on) {
    static const wchar_t run[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
    /* one value for each state folder: a portable Conqueror does not change the value of the installed one */
    uint32_t hash = 2166136261u;
    for (const wchar_t *c = args; *c; c++) hash = (hash ^ (uint32_t)towlower(*c)) * 16777619u;
    wchar_t name[64];
    swprintf(name, 64, L"Conqueror instant copy %08x", hash);
    if (!on) {
        LSTATUS e = RegDeleteKeyValueW(HKEY_CURRENT_USER, run, name);
        return !e || e == ERROR_FILE_NOT_FOUND;
    }
    size_t n = wcslen(exe) + wcslen(args) + 4;
    wchar_t *line = malloc(n * sizeof *line);
    if (!line) return false;
    swprintf(line, n, L"\"%ls\" %ls", exe, args);
    LSTATUS e = RegSetKeyValueW(HKEY_CURRENT_USER, run, name, REG_SZ, line, (DWORD)((wcslen(line) + 1) * sizeof *line));
    free(line);
    return !e;
}

void *plat_instant_lock(const PlatChar *lock_file) {
    HANDLE h = CreateFileW(lock_file, GENERIC_READ | GENERIC_WRITE | DELETE, 0, NULL, OPEN_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL);
    return h == INVALID_HANDLE_VALUE ? NULL : h;
}

void plat_instant_unlock(void *lock) { if (lock) CloseHandle(lock); }
