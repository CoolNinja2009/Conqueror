/* pack.c: the compression of a folder of the user with the WOF driver, as CompactOS does it for the files of Windows (plat_care.h,
 * docs/plans/m24-disk-suite.md, feature 216). No administrator. A compressed file stays readable for each program, and Windows expands it
 * when a program writes to it. Each file is read before and after the change: the SHA-256 has to be the same. */
#include "win.h"

#include <winioctl.h>
#include <wofapi.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../plat_care.h"
#include "../plat_hash.h"
#include "../plat_sync.h"

#define SMALL 4096u               /* a smaller file takes one cluster either way */
#define CHUNK (1u << 20)
#define PATH_CAP 32768

typedef struct Files { wchar_t **path; size_t n, cap; } Files;

struct PlatPackJob {
    PlatThread *thread;
    PlatLock lock;
    PlatPackInfo info;
    volatile LONG stop;
    PlatPack how;
    void (*wake)(void);
    DWORD woke;
    wchar_t folder[PATH_CAP];
};

#ifdef CONQUEROR_DEV_TOOLS
static wchar_t fault[260];
void plat_pack_test_fault(const wchar_t *name) { swprintf(fault, 260, L"%ls", name ? name : L""); }
#endif

/* ---- which folder -------------------------------------------------------------------------------------------------------- */

/* The path without links, "\\?\C:\...", without a backslash at its end. */
static bool real_path(const wchar_t *folder, wchar_t *out) {
    HANDLE h = CreateFileW(folder, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD n = GetFinalPathNameByHandleW(h, out, PATH_CAP, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    CloseHandle(h);
    if (!n || n >= PATH_CAP) return false;
    while (n && out[n - 1] == L'\\') out[--n] = 0;
    return true;
}

static bool under(const wchar_t *path, const wchar_t *top) {
    size_t n = wcslen(top);
    return !_wcsnicmp(path, top, n) && (!path[n] || path[n] == L'\\');
}

/* real: the path without links, for the walk. PATH_CAP. */
static const char *refusal(const wchar_t *folder, wchar_t *real) {
    DWORD attr = folder && folder[0] ? GetFileAttributesW(folder) : INVALID_FILE_ATTRIBUTES;
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) return "Choose a folder that is there.";
    wchar_t *win = malloc(PATH_CAP * sizeof *win), dir[MAX_PATH], root[MAX_PATH + 2], fs[32] = L"";
    const char *why = NULL;
    if (!win || !real_path(folder, real) || !GetWindowsDirectoryW(dir, MAX_PATH) || !real_path(dir, win)) why = "Windows doesn't tell where this folder is.";
    else if (wcsncmp(real, L"\\\\?\\", 4) || real[5] != L':') why = "This folder isn't on a drive of this PC.";
    else {
        swprintf(root, 8, L"%c:\\", real[4]);
        UINT type = GetDriveTypeW(root);
        if (wcslen(real) <= 6) why = "A full drive isn't possible. Choose a folder of an app or a game.";
        else if (under(real, win) || under(win, real)) why = "The folder of Windows stays as it is.";
        else if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE) why = "This folder isn't on a drive of this PC.";
        else if (!GetVolumeInformationW(root, NULL, 0, NULL, NULL, NULL, fs, 32) || _wcsicmp(fs, L"NTFS")) why = "This works only on an NTFS drive.";
    }
    free(win);
    return why;
}

bool plat_pack_can(const wchar_t *folder, char *why, size_t cap) {
    wchar_t *real = malloc(PATH_CAP * sizeof *real);
    const char *s = real ? refusal(folder, real) : "Not enough memory.";
    free(real);
    if (why && cap) snprintf(why, cap, "%s", s ? s : "");
    return !s;
}

/* ---- the files ----------------------------------------------------------------------------------------------------------- */

static bool add(Files *f, const wchar_t *path) {
    if (f->n == f->cap) {
        size_t cap = f->cap ? f->cap * 2 : 256;
        wchar_t **p = realloc(f->path, cap * sizeof *p);
        if (!p) return false;
        f->path = p;
        f->cap = cap;
    }
    f->path[f->n] = _wcsdup(path);
    return f->path[f->n] ? (f->n++, true) : false;
}

/* path: a folder, in a buffer of PATH_CAP. A junction or a link is not followed. A folder that can't be listed is left out. */
static bool walk(PlatPackJob *j, wchar_t *path, Files *f, int depth) {
    size_t n = wcslen(path);
    if (depth > 200 || n + 4 >= PATH_CAP) return true;
    wcscpy(path + n, L"\\*");
    WIN32_FIND_DATAW d;
    HANDLE h = FindFirstFileExW(path, FindExInfoBasic, &d, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    path[n] = 0;
    if (h == INVALID_HANDLE_VALUE) return true;
    bool ok = true;
    do {
        if (!wcscmp(d.cFileName, L".") || !wcscmp(d.cFileName, L"..") || (d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        if (n + wcslen(d.cFileName) + 2 >= PATH_CAP) continue;
        swprintf(path + n, PATH_CAP - n, L"\\%ls", d.cFileName);
        if (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ok = walk(j, path, f, depth + 1);
        else ok = add(f, path);
        path[n] = 0;
    } while (ok && !j->stop && FindNextFileW(h, &d));
    FindClose(h);
    return ok;
}

static uint64_t on_disk(const wchar_t *path) {
    DWORD high = 0, low = GetCompressedFileSizeW(path, &high);
    return low == INVALID_FILE_SIZE && GetLastError() != NO_ERROR ? 0 : (uint64_t)high << 32 | low;
}

/* The SHA-256 of the content. flags: FILE_FLAG_NO_BUFFERING reads through the driver and not from the cache of the read before. */
static bool hash(const wchar_t *path, DWORD flags, uint8_t *buffer, uint8_t out[32]) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, flags | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    PlatHash *sum = plat_hash_new(PLAT_HASH_SHA256);
    bool ok = sum != NULL;
    for (DWORD got = 1; ok && got;) {
        ok = ReadFile(h, buffer, CHUNK, &got, NULL) && (!got || plat_hash_add(sum, buffer, got));
        if (ok && got < CHUNK) break;       /* without a cache, a read after the end at an odd place is an error */
    }
    ok = ok && plat_hash_finish(sum, out, 32) == 32;
    plat_hash_free(sum);
    CloseHandle(h);
    return ok;
}

static bool wof_state(const wchar_t *path, bool *packed) {
    BOOL external = FALSE;
    DWORD provider = 0;
    WOF_FILE_COMPRESSION_INFO_V1 info = { 0 };
    ULONG len = sizeof info;
    if (FAILED(WofIsExternalFile(path, &external, &provider, &info, &len))) return false;
    *packed = external && provider == WOF_PROVIDER_FILE;
    return !external || provider == WOF_PROVIDER_FILE;      /* a file of a Windows image stays as it is */
}

static bool expand(HANDLE h) {
    DWORD got = 0;
    return DeviceIoControl(h, FSCTL_DELETE_EXTERNAL_BACKING, NULL, 0, NULL, 0, &got, NULL) != 0;
}

typedef enum Did { DID_NOTHING, DID_CHANGE, DID_IN_USE, DID_LINKED, DID_FAIL } Did;

static DWORD algorithm(PlatPack how) {
    return how == PLAT_PACK_XPRESS4K ? FILE_PROVIDER_COMPRESSION_XPRESS4K : how == PLAT_PACK_XPRESS8K ? FILE_PROVIDER_COMPRESSION_XPRESS8K
         : how == PLAT_PACK_XPRESS16K ? FILE_PROVIDER_COMPRESSION_XPRESS16K : FILE_PROVIDER_COMPRESSION_LZX;
}

/* One file. error: for DID_FAIL. */
static Did one(PlatPackJob *j, const wchar_t *path, uint8_t *buffer, char error[900]) {
    /* The share mode refuses a file that a program has open for writing, and no program can open it for writing until the close. */
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_SHARING_VIOLATION || GetLastError() == ERROR_ACCESS_DENIED ? DID_IN_USE : DID_NOTHING;
    Did did = DID_NOTHING;
    BY_HANDLE_FILE_INFORMATION i;
    bool packed = false;
    uint8_t before[32], after[32];
    LARGE_INTEGER size;
    if (!GetFileInformationByHandle(h, &i) || !GetFileSizeEx(h, &size)) goto out;
    if (i.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_COMPRESSED | FILE_ATTRIBUTE_ENCRYPTED | FILE_ATTRIBUTE_SPARSE_FILE | FILE_ATTRIBUTE_OFFLINE)) goto out;
    if (i.nNumberOfLinks > 1) { did = DID_LINKED; goto out; }       /* the other name can be in a folder that the user did not choose */
    if (!wof_state(path, &packed)) goto out;
    if (j->how == PLAT_PACK_UNDO ? !packed : packed || size.QuadPart < SMALL) goto out;
    if (!hash(path, 0, buffer, before)) goto out;
    if (j->how == PLAT_PACK_UNDO) {
        if (!expand(h)) { if (GetLastError() == ERROR_DISK_FULL) { did = DID_FAIL; snprintf(error, 900, "The drive is full. The other files stay compressed."); } goto out; }
    } else {
        WOF_FILE_COMPRESSION_INFO_V1 info = { algorithm(j->how), 0 };
        HRESULT r = WofSetFileDataLocation(h, WOF_PROVIDER_FILE, &info, sizeof info);
        if (FAILED(r)) goto out;              /* also: the compression gains nothing for this file */
    }
    did = DID_CHANGE;
    bool read = hash(path, FILE_FLAG_NO_BUFFERING, buffer, after);
#ifdef CONQUEROR_DEV_TOOLS
    const wchar_t *name = wcsrchr(path, L'\\');
    if (read && fault[0] && name && !_wcsicmp(name + 1, fault)) after[0] ^= 1;
#endif
    if (!read || memcmp(before, after, 32)) {
        char file[600] = "";
        WideCharToMultiByte(CP_UTF8, 0, path + 4, -1, file, sizeof file - 1, NULL, NULL);
        bool back = j->how != PLAT_PACK_UNDO && expand(h);
        snprintf(error, 900, "A file didn't read the same after the change: %s. %s", file,
                 j->how == PLAT_PACK_UNDO ? "Check this file." : back ? "Conqueror expanded it again, and stopped." : "It couldn't be expanded again. Check this file.");
        did = DID_FAIL;
    }
out:
    CloseHandle(h);
    return did;
}

static void news(PlatPackJob *j, bool always) {
    DWORD now = GetTickCount();
    if (!j->wake || (!always && now - j->woke < 100)) return;
    j->woke = now;
    j->wake();
}

static unsigned run(void *arg) {
    PlatPackJob *j = arg;
    Files f = { 0 };
    wchar_t *path = malloc(PATH_CAP * sizeof *path);
    uint8_t *buffer = VirtualAlloc(NULL, CHUNK, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);     /* aligned, as a read without a cache needs */
    char error[900] = "";
    PlatPackState end = PLAT_PACK_DONE;
    bool ok = path && buffer;
    if (ok) { wcscpy(path, j->folder); ok = walk(j, path, &f, 0); }
    if (!ok) { end = PLAT_PACK_FAILED; snprintf(error, sizeof error, "Not enough memory."); }
    plat_lock(&j->lock);
    j->info.total = f.n;
    j->info.state = PLAT_PACK_RUNNING;
    plat_unlock(&j->lock);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (size_t k = 0; end == PLAT_PACK_DONE && k < f.n; k++) {
        if (j->stop) { end = PLAT_PACK_STOPPED; break; }
        plat_lock(&j->lock);
        WideCharToMultiByte(CP_UTF8, 0, f.path[k] + 4, -1, j->info.file, sizeof j->info.file - 1, NULL, NULL);
        plat_unlock(&j->lock);
        news(j, false);
        uint64_t was = on_disk(f.path[k]);
        Did did = one(j, f.path[k], buffer, error);
        uint64_t is = on_disk(f.path[k]);
        plat_lock(&j->lock);
        j->info.files++;
        j->info.before += was;
        j->info.after += is;
        j->info.changed += did == DID_CHANGE;
        j->info.in_use += did == DID_IN_USE;
        j->info.linked += did == DID_LINKED;
        plat_unlock(&j->lock);
        if (did == DID_FAIL) end = PLAT_PACK_FAILED;
    }
    for (size_t k = 0; k < f.n; k++) free(f.path[k]);
    free(f.path);
    free(path);
    if (buffer) VirtualFree(buffer, 0, MEM_RELEASE);
    plat_lock(&j->lock);
    snprintf(j->info.error, sizeof j->info.error, "%s", error);
    j->info.file[0] = 0;
    j->info.state = end;
    plat_unlock(&j->lock);
    news(j, true);
    return 0;
}

PlatPackJob *plat_pack_start(const wchar_t *folder, PlatPack how, void (*wake)(void)) {
    PlatPackJob *j = calloc(1, sizeof *j);
    if (!j || (unsigned)how > PLAT_PACK_LZX || refusal(folder, j->folder)) { free(j); return NULL; }
    plat_lock_init(&j->lock);
    j->how = how;
    j->wake = wake;
    j->thread = plat_thread_start(run, j);
    if (!j->thread) { free(j); return NULL; }
    return j;
}

void plat_pack_info(PlatPackJob *j, PlatPackInfo *out) {
    plat_lock(&j->lock);
    *out = j->info;
    plat_unlock(&j->lock);
}

void plat_pack_stop(PlatPackJob *j) { InterlockedExchange(&j->stop, 1); }

void plat_pack_free(PlatPackJob *j) {
    if (!j) return;
    plat_pack_stop(j);
    plat_thread_join(j->thread, PLAT_FOREVER);
    plat_thread_free(j->thread);
    free(j);
}
