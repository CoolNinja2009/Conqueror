/* disks_users.c: who uses a volume, and its release (docs/plans/m23-disk-manager.md). ConquerorAdmin.exe only.
 *
 * A search program such as Everything keeps a handle to each NTFS volume. It reads the journal of the volume and has no
 * file open. FSCTL_LOCK_VOLUME then fails for all time. format.com /x and Disk Management dismount such a volume by
 * force, and all handles to it become invalid. This file does the same, but only when it finds no file in use:
 *   - no process has a file, a folder below the root or a mapped file of the volume,
 *   - no process has the volume itself open to write,
 *   - no computer in the network has a file of the volume open,
 *   - no attached virtual disk is a file of the volume.
 * Limit: no process can read the handles of protected processes (the system, a virus scanner). The two last rules find the
 * usual files of the system process. Windows itself refuses the dismount of a volume with a page file. */
#include <windows.h>
#include <initguid.h>
#include <winioctl.h>
#include <virtdisk.h>
#include <lm.h>

#include <psapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disks_engine.h"

typedef struct HandleRow { void *object; ULONG_PTR pid, handle; ULONG access; USHORT trace, type; ULONG attributes, reserved; } HandleRow;
typedef struct HandleTable { ULONG_PTR count, reserved; HandleRow row[1]; } HandleTable;
typedef struct NtName { USHORT length, max; wchar_t *text; } NtName;
typedef LONG(NTAPI *QuerySystemFn)(ULONG, void *, ULONG, ULONG *);
typedef LONG(NTAPI *QueryObjectFn)(HANDLE, ULONG, void *, ULONG, ULONG *);

#define TABLE_HANDLES 64                      /* SystemExtendedHandleInformation */
#define WRITES (FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_EA | FILE_DELETE_CHILD | DELETE | WRITE_DAC | WRITE_OWNER)

static void *nt(const char *name) {
    HMODULE m = GetModuleHandleW(L"ntdll.dll");
    return m ? (void *)GetProcAddress(m, name) : NULL;
}

/* 0: not on the volume. 1: the volume or its root folder. 2: a file or a folder of the volume. */
static int place(const wchar_t *name, const wchar_t *volume) {
    size_t n = wcslen(volume);
    if (_wcsnicmp(name, volume, n)) return 0;
    if (!name[n] || (name[n] == L'\\' && !name[n + 1])) return 1;
    return name[n] == L'\\' ? 2 : 0;          /* HarddiskVolume1 is not HarddiskVolume12 */
}

static void program_name(DWORD pid, char *out, int cap) {
    out[0] = 0;
    wchar_t path[1024];
    DWORD n = 1024;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (p && QueryFullProcessImageNameW(p, 0, path, &n)) {
        wchar_t *name = wcsrchr(path, L'\\');
        if (!WideCharToMultiByte(CP_UTF8, 0, name ? name + 1 : path, -1, out, cap, NULL, NULL)) out[0] = 0;
    }
    if (p) CloseHandle(p);
}

static void found(WdUsers *u, DWORD pid, int where, bool writes) {
    bool watches = where == 1 && !writes;
    int k = 0;
    while (k < u->n && u->program[k].pid != pid) k++;
    if (k == u->n && k < (int)(sizeof u->program / sizeof *u->program)) {
        u->program[k].pid = pid;
        program_name(pid, u->program[k].name, sizeof u->program[k].name);
        u->n++;
    }
    if (k < u->n) { if (watches) u->program[k].watchers++; else u->program[k].files++; }
    if (watches) { u->watchers++; return; }
    u->files++;
    if (!u->who[0]) program_name(pid, u->who, sizeof u->who);
}

/* ---- handles --------------------------------------------------------------------------------------------------------- */

typedef struct Attributes { ULONG length; HANDLE root; NtName *name; ULONG flags; void *security, *quality; } Attributes;
typedef LONG(NTAPI *OpenFileFn)(HANDLE *, ULONG, Attributes *, void *, ULONG, ULONG);

/* A second handle for the same file, folder or volume. The first one can have a call in work (a service that waits for changes of a
 * folder), and a question about its name then waits as long as that call. A new handle has no such call. */
static HANDLE again(OpenFileFn open, HANDLE h) {
    NtName none = { 0, 0, L"" };
    Attributes a = { sizeof a, h, &none, 0x40, NULL, NULL };                 /* OBJ_CASE_INSENSITIVE */
    ULONG_PTR status[2];
    HANDLE n = NULL;
    return open && open(&n, FILE_READ_ATTRIBUTES, &a, status, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0x4000) >= 0 ? n : NULL;
}

/* Without a second handle, the question can still wait for all time. A thread reads the names. When it does not go on, the caller
 * leaves it behind with its memory and starts another one after that handle. */
typedef struct Scan {
    HandleTable *table;
    wchar_t volume[300];
    USHORT type;                              /* of a file, in this version of Windows */
    volatile LONG64 at;
    volatile LONG left;                       /* 1: the caller does not wait for this thread any more */
    WdUsers users;
    bool complete;
} Scan;

static DWORD WINAPI scan_thread(void *arg) {
    Scan *s = arg;
    QueryObjectFn query = (QueryObjectFn)nt("NtQueryObject");
    OpenFileFn open = (OpenFileFn)nt("NtOpenFile");
    HANDLE process = NULL, self = GetCurrentProcess();
    ULONG_PTR pid = 0;
    static const size_t cap = 66000;
    uint8_t *text = malloc(cap);
    for (LONG64 i = s->at; query && text && (ULONG_PTR)i < s->table->count && !s->left; i++) {
        InterlockedExchange64(&s->at, i);
        const HandleRow *r = &s->table->row[i];
        if (r->type != s->type || r->pid == GetCurrentProcessId()) continue;
        if (r->pid != pid) {
            if (process) CloseHandle(process);
            process = OpenProcess(PROCESS_DUP_HANDLE, FALSE, (DWORD)r->pid);
            pid = r->pid;
        }
        HANDLE h = NULL;
        if (!process || !DuplicateHandle(process, (HANDLE)r->handle, self, &h, 0, FALSE, DUPLICATE_SAME_ACCESS)) continue;
        ULONG got = 0;
        bool disk = GetFileType(h) == FILE_TYPE_DISK;                        /* this question never waits */
        HANDLE second = disk ? again(open, h) : NULL;
        if (disk && query(second ? second : h, 1, text, (ULONG)cap - 2, &got) >= 0) {
            const NtName *n = (const NtName *)(void *)text;
            if (n->text && n->length) {
                n->text[n->length / 2] = 0;
                int where = place(n->text, s->volume);
                if (where && !s->left) found(&s->users, (DWORD)r->pid, where, (r->access & WRITES) != 0);
            }
        }
        if (second) CloseHandle(second);
        CloseHandle(h);
    }
    if (process) CloseHandle(process);
    s->complete = query && text;
    free(text);
    return 0;
}

static HandleTable *all_handles(void) {
    QuerySystemFn query = (QuerySystemFn)nt("NtQuerySystemInformation");
    ULONG cap = 16u << 20, got = 0;
    for (int i = 0; query && i < 6; i++, cap *= 2) {
        HandleTable *t = malloc(cap);
        if (!t) return NULL;
        LONG st = query(TABLE_HANDLES, t, cap, &got);
        if (st >= 0) return t;
        free(t);
        if ((ULONG)st != 0xC0000004u) return NULL;
    }
    return NULL;
}

static bool scan_handles(const wchar_t *volume, WdUsers *u) {
    HANDLE known = CreateFileW(L"NUL", 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    HandleTable *t = known != INVALID_HANDLE_VALUE ? all_handles() : NULL;
    USHORT type = 0;
    for (ULONG_PTR i = 0; t && i < t->count && !type; i++)
        if (t->row[i].pid == GetCurrentProcessId() && (HANDLE)t->row[i].handle == known) type = t->row[i].type;
    if (known != INVALID_HANDLE_VALUE) CloseHandle(known);
    LONG64 at = 0;
    bool ok = false, behind = false;
    for (int threads = 0; type && threads < 64 && !ok; threads++) {
        Scan *s = calloc(1, sizeof *s);
        if (!s) break;
        s->table = t;
        s->type = type;
        s->at = at;
        wcsncpy(s->volume, volume, 299);
        HANDLE h = CreateThread(NULL, 0, scan_thread, s, 0, NULL);
        if (!h) { free(s); break; }
        LONG64 last = -1;
        DWORD wait;
        while ((wait = WaitForSingleObject(h, 400)) == WAIT_TIMEOUT && s->at != last) last = s->at;
        u->files += s->users.files;
        u->watchers += s->users.watchers;
        for (int i = 0; i < s->users.n; i++) {
            const WdProgram *p = &s->users.program[i];
            int k = 0;
            while (k < u->n && u->program[k].pid != p->pid) k++;
            if (k == (int)(sizeof u->program / sizeof *u->program)) break;
            if (k == u->n) { u->program[k] = *p; u->n++; }
            else { u->program[k].files += p->files; u->program[k].watchers += p->watchers; }
        }
        if (!u->who[0]) memcpy(u->who, s->users.who, sizeof u->who);
        if (wait == WAIT_OBJECT_0) {
            ok = s->complete;
            free(s);
            CloseHandle(h);
            if (!ok) break;
        } else {
            InterlockedExchange(&s->left, 1);
            at = s->at + 1;
            behind = true;                    /* the thread keeps s and the table */
            CloseHandle(h);
        }
    }
    if (!behind) free(t);
    return ok;
}

/* ---- mapped files: programs that run from the volume, their libraries, and data without a handle ---------------------- */

static bool scan_maps(const wchar_t *volume, WdUsers *u) {
    static const DWORD cap = 16384;
    DWORD *pids = malloc(cap * sizeof *pids), got = 0;
    bool ok = pids && K32EnumProcesses(pids, cap * sizeof *pids, &got);
    for (DWORD i = 0; ok && i < got / sizeof *pids; i++) {
        if (!pids[i] || pids[i] == GetCurrentProcessId()) continue;
        HANDLE p = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pids[i]);
        wchar_t name[2048];
        if (!p) {                             /* a protected process still tells its own program */
            p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pids[i]);
            if (p && K32GetProcessImageFileNameW(p, name, 2048) && place(name, volume) == 2) found(u, pids[i], 2, false);
            if (p) CloseHandle(p);
            continue;
        }
        MEMORY_BASIC_INFORMATION m;
        void *base = NULL;
        for (uint8_t *a = NULL; VirtualQueryEx(p, a, &m, sizeof m); a = (uint8_t *)m.BaseAddress + m.RegionSize) {
            if ((m.Type == MEM_IMAGE || m.Type == MEM_MAPPED) && m.AllocationBase != base) {
                base = m.AllocationBase;
                if (K32GetMappedFileNameW(p, base, name, 2048) && place(name, volume) == 2) { found(u, pids[i], 2, false); break; }
            }
            if ((uint8_t *)m.BaseAddress + m.RegionSize <= a) break;
        }
        CloseHandle(p);
    }
    free(pids);
    return ok;
}

bool wd_volume_users(const wchar_t *volume, WdUsers *u) {
    memset(u, 0, sizeof *u);
    if (wcslen(volume) < 8 || wcslen(volume) > 290) return false;
    return scan_handles(volume, u) && (u->files || scan_maps(volume, u));
}

static void debug_right(bool on);
bool wd_volume_programs(const wchar_t *volume, WdUsers *u) {
    memset(u, 0, sizeof *u);
    if (wcslen(volume) < 8 || wcslen(volume) > 290) return false;
    debug_right(true);
    bool ok = scan_handles(volume, u);
    ok = scan_maps(volume, u) && ok;
    debug_right(false);
    return ok;
}

/* ---- files of the system process -------------------------------------------------------------------------------------- */

/* "\\?\Volume{...}\" to "\Device\HarddiskVolumeN". */
static bool device_of(const wchar_t *name, wchar_t *out, DWORD cap) {
    wchar_t dos[80];
    size_t n = wcslen(name);
    if (n < 6 || n > 70 || wcsncmp(name, L"\\\\?\\", 4)) return false;
    wcscpy(dos, name + 4);
    if (dos[n - 5] == L'\\') dos[n - 5] = 0;
    return QueryDosDeviceW(dos, out, cap) != 0;
}

static bool path_on(const wchar_t *path, const wchar_t *volume) {
    wchar_t root[1024], name[64], dev[300];
    return GetVolumePathNameW(path, root, 1024) && GetVolumeNameForVolumeMountPointW(root, name, 64) && device_of(name, dev, 300) &&
           !_wcsicmp(dev, volume);
}

/* True: a file of the volume is open from the network, or nobody can tell it. */
static bool network_files(const wchar_t *volume) {
    DWORD_PTR resume = 0;
    bool yes = false;
    NET_API_STATUS st;
    do {
        FILE_INFO_3 *f = NULL;
        DWORD n = 0, total = 0;
        st = NetFileEnum(NULL, NULL, NULL, 3, (BYTE **)&f, MAX_PREFERRED_LENGTH, &n, &total, &resume);
        for (DWORD i = 0; (st == NERR_Success || st == ERROR_MORE_DATA) && i < n && !yes; i++)
            yes = f[i].fi3_pathname && path_on(f[i].fi3_pathname, volume);
        if (f) NetApiBufferFree(f);
        if (!n) break;
    } while (st == ERROR_MORE_DATA && !yes);
    return yes || (st != NERR_Success && st != NERR_ServerNotStarted);
}

/* True: an attached virtual disk is a file of the volume, or nobody can tell it. */
static bool virtual_disks(const wchar_t *volume) {
    bool yes = false;
    for (int i = 0; i < 128 && !yes; i++) {
        wchar_t path[40];
        swprintf(path, 40, L"\\\\.\\PhysicalDrive%d", i);
        HANDLE h = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) continue;
        ULONG cap = 65536, used = 0;
        STORAGE_DEPENDENCY_INFO *d = calloc(1, cap);
        DWORD st = ERROR_OUTOFMEMORY;
        if (d) {
            d->Version = STORAGE_DEPENDENCY_INFO_VERSION_2;
            st = GetStorageDependencyInformation(h, GET_STORAGE_DEPENDENCY_FLAG_HOST_VOLUMES | GET_STORAGE_DEPENDENCY_FLAG_DISK_HANDLE, cap, d, &used);
        }
        for (ULONG k = 0; !st && k < d->NumberEntries && !yes; k++) {
            wchar_t dev[300];
            const wchar_t *host = d->Version2Entries[k].HostVolumeName;
            yes = host && device_of(host, dev, 300) && !_wcsicmp(dev, volume);
        }
        if (st && st != ERROR_VIRTDISK_NOT_VIRTUAL_DISK && st != ERROR_NOT_SUPPORTED && st != ERROR_INVALID_FUNCTION && st != ERROR_NOT_READY) yes = true;
        free(d);
        CloseHandle(h);
    }
    return yes;
}

/* ---- the release ----------------------------------------------------------------------------------------------------- */

/* Without this right, the handles of the services are not visible. */
static void debug_right(bool on) {
    HANDLE t;
    TOKEN_PRIVILEGES p = { .PrivilegeCount = 1 };
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &t)) return;
    p.Privileges[0].Attributes = on ? SE_PRIVILEGE_ENABLED : 0;
    if (LookupPrivilegeValueW(NULL, L"SeDebugPrivilege", &p.Privileges[0].Luid)) AdjustTokenPrivileges(t, FALSE, &p, 0, NULL, NULL);
    CloseHandle(t);
}

static bool on_disk(HANDLE h, int disk) {
    VOLUME_DISK_EXTENTS x;                    /* room for one: a volume on more disks fails here */
    DWORD got = 0;
    return DeviceIoControl(h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, NULL, 0, &x, sizeof x, &got, NULL) && x.NumberOfDiskExtents == 1 &&
           x.Extents[0].DiskNumber == (DWORD)disk;
}

bool wd_release_volume(int number, int disk, WdErr *e) {
    wchar_t dev[64], open[64];
    swprintf(dev, 64, L"\\Device\\HarddiskVolume%d", number);
    swprintf(open, 64, L"\\\\.\\HarddiskVolume%d", number);
    HANDLE h = CreateFileW(open, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    bool ours = h != INVALID_HANDLE_VALUE && on_disk(h, disk);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    if (!ours) return wd_fail(e, "locked", "The volume isn't on the disk of the job.");
    WdUsers u;
    debug_right(true);
    bool known = wd_volume_users(dev, &u);
    debug_right(false);
    if (!known) return wd_fail(e, "locked", "A program uses the partition, and Windows didn't tell which one. Close your programs, then try again.");
    if (u.files) return wd_fail(e, "locked", "%s uses files on the partition. Close it, then try again.", u.who[0] ? u.who : "A program");
    if (network_files(dev)) return wd_fail(e, "locked", "Another computer uses files on the partition. Stop the share, then try again.");
    if (virtual_disks(dev)) return wd_fail(e, "locked", "A virtual disk on the partition is attached. Eject it, then try again.");
    h = CreateFileW(open, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    DWORD got = 0;
    bool ok = h != INVALID_HANDLE_VALUE && on_disk(h, disk) && DeviceIoControl(h, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL, 0, &got, NULL);
    DWORD err = GetLastError();
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    return ok || wd_fail(e, "locked", "Windows didn't release the partition (Win32 error %lu). Close your programs, then try again.", err);
}

int wd_volume_number(const wchar_t *name) {
    static const wchar_t head[] = L"\\Device\\HarddiskVolume";
    wchar_t dev[300], *end;
    if (!device_of(name, dev, 300) || _wcsnicmp(dev, head, sizeof head / sizeof *head - 1)) return 0;
    long n = wcstol(dev + sizeof head / sizeof *head - 1, &end, 10);
    return *end || n < 1 || n > 1000000 ? 0 : (int)n;
}
