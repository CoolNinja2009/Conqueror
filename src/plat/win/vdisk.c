/* vdisk.c: attach and detach of VHD, VHDX and ISO files through virtdisk.dll (plat_vdisk.h). Windows lets each user attach an ISO file, and only
 * an administrator a VHD, so ConquerorAdmin.exe uses this file too. */
#include "win.h"

#define INITGUID
#include <initguid.h>
#include <virtdisk.h>
#include <winioctl.h>

#include <stdio.h>
#include <string.h>

#include "../plat_vdisk.h"

enum { VOLUMES = 64 };

static const wchar_t *ending(const wchar_t *path) {
    const wchar_t *dot = wcsrchr(path, L'.'), *cut = wcsrchr(path, L'\\');
    return dot && (!cut || dot > cut) ? dot : L"";
}
static bool is_iso(const wchar_t *path) { return !_wcsicmp(ending(path), L".iso"); }

bool plat_vdisk_can(const wchar_t *path, bool *rights) {
    const wchar_t *e = ending(path);
    if (rights) *rights = !is_iso(path);
    return is_iso(path) || !_wcsicmp(e, L".vhd") || !_wcsicmp(e, L".vhdx");
}
const char *plat_vdisk_code(PlatVdiskEnd e) {
    static const char *const code[] = { NULL, "format", "denied", "in_use", "attached", "not_attached", "io" };
    return code[e];
}

/* A full path of a usual file on a drive or a share. The helper has more rights than the user, so a device or a pipe is no file here. */
static bool usual(const wchar_t *path) {
    bool drive = path[0] && path[1] == L':' && path[2] == L'\\';
    if (!drive && (wcsncmp(path, L"\\\\", 2) || path[2] == L'.' || path[2] == L'?')) return false;
    WIN32_FILE_ATTRIBUTE_DATA a;
    return GetFileAttributesExW(path, GetFileExInfoStandard, &a) && !(a.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_REPARSE_POINT));
}

static DWORD open_disk(const wchar_t *path, VIRTUAL_DISK_ACCESS_MASK mask, HANDLE *h) {
    VIRTUAL_STORAGE_TYPE t = { is_iso(path) ? VIRTUAL_STORAGE_TYPE_DEVICE_ISO : VIRTUAL_STORAGE_TYPE_DEVICE_UNKNOWN, is_iso(path) ? VIRTUAL_STORAGE_TYPE_VENDOR_MICROSOFT : VIRTUAL_STORAGE_TYPE_VENDOR_UNKNOWN };
    return OpenVirtualDisk(&t, path, mask, OPEN_VIRTUAL_DISK_FLAG_NONE, NULL, h);
}
static PlatVdiskEnd end_of(DWORD e, uint32_t *err) {
    if (err) *err = e;
    switch (e) {
    case ERROR_SUCCESS: return PLAT_VDISK_OK;
    case ERROR_ACCESS_DENIED: case ERROR_PRIVILEGE_NOT_HELD: return PLAT_VDISK_RIGHTS;
    case ERROR_SHARING_VIOLATION: case ERROR_LOCK_VIOLATION: return PLAT_VDISK_IN_USE;
    case ERROR_FILE_CORRUPT: case ERROR_INVALID_PARAMETER: case ERROR_VHD_DRIVE_FOOTER_MISSING: case ERROR_VHD_DRIVE_FOOTER_CORRUPT: case ERROR_VIRTDISK_PROVIDER_NOT_FOUND:
    case ERROR_VHD_FORMAT_UNKNOWN: case ERROR_VHD_FORMAT_UNSUPPORTED_VERSION: return PLAT_VDISK_BAD;
    default: return PLAT_VDISK_FAILED;
    }
}

static bool device_of(HANDLE h, STORAGE_DEVICE_NUMBER *n) {
    DWORD got = 0;
    return DeviceIoControl(h, IOCTL_STORAGE_GET_DEVICE_NUMBER, NULL, 0, n, sizeof *n, &got, NULL);
}
static HANDLE plain(const wchar_t *name, DWORD access) { return CreateFileW(name, access, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL); }

/* The volumes on the attached disk. name: 50 characters each, without the '\' at the end. */
static int volumes_of(HANDLE disk, wchar_t name[][60], int most) {
    wchar_t dev[MAX_PATH], v[MAX_PATH];
    ULONG n = sizeof dev;
    STORAGE_DEVICE_NUMBER want = { 0 }, is;
    int count = 0;
    if (GetVirtualDiskPhysicalPath(disk, &n, dev)) return -1;
    HANDLE h = plain(dev, 0);
    bool ok = h != INVALID_HANDLE_VALUE && device_of(h, &want);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    if (!ok) return -1;
    HANDLE f = FindFirstVolumeW(v, MAX_PATH);
    if (f == INVALID_HANDLE_VALUE) return 0;
    do {
        size_t k = wcslen(v);
        if (k < 5 || k > 59 || v[k - 1] != L'\\') continue;
        v[k - 1] = 0;                                 /* with the '\' it is the top folder, and not the volume */
        h = plain(v, 0);
        if (h == INVALID_HANDLE_VALUE) continue;
        if (device_of(h, &is) && is.DeviceType == want.DeviceType && is.DeviceNumber == want.DeviceNumber && count < most) wcscpy(name[count++], v);
        CloseHandle(h);
    } while (FindNextVolumeW(f, v, MAX_PATH));
    FindVolumeClose(f);
    return count;
}

PlatVdiskEnd plat_vdisk_attach(const wchar_t *path, char *mount, size_t cap, uint32_t *err) {
    HANDLE h = NULL;
    wchar_t dev[MAX_PATH];
    if (mount && cap) mount[0] = 0;
    if (err) *err = 0;
    if (!plat_vdisk_can(path, NULL) || !usual(path)) return PLAT_VDISK_BAD;
    bool iso = is_iso(path);
    DWORD e = open_disk(path, (iso ? VIRTUAL_DISK_ACCESS_ATTACH_RO : VIRTUAL_DISK_ACCESS_ATTACH_RW) | VIRTUAL_DISK_ACCESS_GET_INFO, &h);
    if (e) return end_of(e, err);
    ULONG n = sizeof dev;
    if (!GetVirtualDiskPhysicalPath(h, &n, dev)) { CloseHandle(h); return PLAT_VDISK_THERE; }
    ATTACH_VIRTUAL_DISK_PARAMETERS p = { .Version = ATTACH_VIRTUAL_DISK_VERSION_1 };
    e = AttachVirtualDisk(h, NULL, ATTACH_VIRTUAL_DISK_FLAG_PERMANENT_LIFETIME | (iso ? ATTACH_VIRTUAL_DISK_FLAG_READ_ONLY : 0), 0, &p, NULL);
    for (int i = 0; !e && mount && i < 25 && !mount[0]; i++) {        /* Windows gives the letters a moment later. A new disk has none */
        wchar_t name[VOLUMES][60], full[64], to[MAX_PATH * 2];
        int k = volumes_of(h, name, VOLUMES);
        for (int j = 0; j < k && !mount[0]; j++) {
            DWORD got = 0;
            swprintf(full, 64, L"%ls\\", name[j]);
            if (GetVolumePathNamesForVolumeNameW(full, to, MAX_PATH * 2, &got) && to[0]) {
                size_t c = wcslen(to);
                if (c == 3) to[2] = 0;
                WideCharToMultiByte(CP_UTF8, 0, to, -1, mount, (int)cap, NULL, NULL);
            }
        }
        if (!mount[0]) Sleep(120);
    }
    CloseHandle(h);
    return end_of(e, err);
}

PlatVdiskEnd plat_vdisk_detach(const wchar_t *path, uint32_t *err) {
    HANDLE h = NULL, held[VOLUMES];
    wchar_t name[VOLUMES][60];
    int n_held = 0;
    DWORD got = 0;
    if (err) *err = 0;
    if (!plat_vdisk_can(path, NULL) || !usual(path)) return PLAT_VDISK_BAD;
    DWORD e = open_disk(path, VIRTUAL_DISK_ACCESS_DETACH | VIRTUAL_DISK_ACCESS_GET_INFO, &h);
    if (e) return end_of(e, err);
    int k = volumes_of(h, name, VOLUMES);
    if (k < 0) { CloseHandle(h); return PLAT_VDISK_NOT_THERE; }
    PlatVdiskEnd r = PLAT_VDISK_OK;
    for (int i = 0; i < k && r == PLAT_VDISK_OK; i++) {               /* a lock works only when no program has a file open. It writes what waits */
        HANDLE v = plain(name[i], is_iso(path) ? GENERIC_READ : GENERIC_READ | GENERIC_WRITE);
        bool ok = false;
        if (v != INVALID_HANDLE_VALUE) for (int t = 0; !(ok = DeviceIoControl(v, FSCTL_LOCK_VOLUME, NULL, 0, NULL, 0, &got, NULL)) && t < 12; t++) Sleep(150);
        if (ok) { held[n_held++] = v; DeviceIoControl(v, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL, 0, &got, NULL); }
        else { r = PLAT_VDISK_IN_USE; if (v != INVALID_HANDLE_VALUE) CloseHandle(v); }
    }
    if (r == PLAT_VDISK_OK) r = end_of(DetachVirtualDisk(h, DETACH_VIRTUAL_DISK_FLAG_NONE, 0), err);
    for (int i = 0; i < n_held; i++) CloseHandle(held[i]);            /* this frees the lock when the detach failed */
    CloseHandle(h);
    return r;
}
