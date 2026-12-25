/* disks_native.c: the disks for the elevated helper (disks_engine.h): identities from an open handle, and the writes that
 * partmove.exe cannot do: MBR tables, blank disks, a full erase, and the names and letters of all disks.
 *
 * The rules of each write in this file:
 *   1. The caller has the identity that the user confirmed. wd_prove reads the disk again on the open handle and compares all of it:
 *      the serial number, the model, the size, the device path, the GUID or signature and each partition. A difference stops the write.
 *   2. The handle stays open during the write. Windows gives the number of a disk with an open handle to no other disk, so also a call
 *      without our handle (FormatEx, WMI) works on the disk that we compared.
 *   3. A volume is found by its place on that disk, never by its letter, and it is examined again right before the call.
 *   4. Files that are open on the volume stop the write: the volume must accept a lock first.
 *
 * Why these calls: a table goes through the IOCTLs of the disk, so the write uses the handle that we compared. A format uses FormatEx of
 * fmifs.dll, as Disk Management and partmove.exe do. Only the size of an NTFS partition uses WMI (MSFT_Partition): Windows moves the
 * files out of the way there, and no IOCTL does that. */
#define COBJMACROS
#include "win.h"
#include <winioctl.h>
#include <cfgmgr32.h>
#include <wbemidl.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../plat_care.h"
#include "disks_engine.h"
#include "../plat_file.h"
#include "../plat_launch.h"
#include "../plat_proc.h"
#include "../plat_safety.h"
#include "../plat_sync.h"

#define MIB (1024ull * 1024ull)
#define MAX_VOLUMES 64

struct WdDisk { HANDLE h; int number; bool write, removable; };

/* ---- disks from a file, for the tests ------------------------------------------------------------------------------ */

static wchar_t fixture[1024];

void wd_fixture_init(void) {
    fixture[0] = 0;
#ifdef CONQUEROR_DEV_TOOLS
    if (plat_is_elevated()) return;       /* this process can write to a disk: only the real disks count */
    DWORD n = GetEnvironmentVariableW(L"CONQUEROR_DISKS_FIXTURE", fixture, 1000);
    if (!n || n >= 1000) fixture[0] = 0;
#endif
}

bool wd_fixture(void) { return fixture[0] != 0; }

static void fixture_note(const char *fmt, ...) {
    wchar_t path[1100];
    swprintf(path, 1100, L"%ls.log", fixture);
    FILE *f = _wfopen(path, L"ab");
    if (!f) return;
    va_list a;
    va_start(a, fmt);
    vfprintf(f, fmt, a);
    va_end(a);
    fputc('\n', f);
    fclose(f);
}

static JsonNode *fixture_read(void) {
    FILE *f = _wfopen(fixture, L"rb");
    if (!f) return NULL;
    char *b = malloc(1 << 20);
    size_t n = b ? fread(b, 1, 1 << 20, f) : 0;
    fclose(f);
    JsonNode *o = b ? json_parse(b, n) : NULL;
    free(b);
    return o;
}

static void text_of(const JsonNode *o, const char *key, char *out, size_t cap) {
    const char *s = json_get_str(o, key);
    snprintf(out, cap, "%s", s ? s : "");
}

static bool flag_of(const JsonNode *o, const char *key) {
    const JsonNode *n = json_get(o, key);
    return n && n->type == JSON_TRUE;
}

static DiskList *fixture_list(uint32_t *err) {
    static const char *const styles[] = { "blank", "mbr", "gpt", "other" };
    JsonNode *o = fixture_read();
    const JsonNode *disks = json_get(o, "disks");
    DiskList *l = calloc(1, sizeof *l);
    int n = disks ? disks->count : 0;
    if (l) l->disks = calloc((size_t)n + 1, sizeof *l->disks);
    if (!o || !disks || !l || !l->disks) {
        if (l) free(l->disks);
        free(l);
        json_free(o);
        *err = ERROR_INVALID_DATA;
        return NULL;
    }
    Sleep((DWORD)json_get_num(o, "delay", 0));             /* a slow examination, for the tests of a stop */
    for (const JsonNode *j = disks->child; j; j = j->next) {
        DiskInfo *d = &l->disks[l->count++];
        char style[8], bus[16];
        d->number = (int)json_get_num(j, "number", 0);
        snprintf(d->path, sizeof d->path, "\\\\.\\PhysicalDrive%d", d->number);
        d->size = (uint64_t)json_get_num(j, "size", 0);
        d->sector = d->physical_sector = (uint32_t)json_get_num(j, "sector", 512);
        text_of(j, "serial", d->serial, sizeof d->serial);
        text_of(j, "model", d->model, sizeof d->model);
        text_of(j, "guid", d->guid, sizeof d->guid);
        text_of(j, "style", style, sizeof style);
        text_of(j, "bus", bus, sizeof bus);
        d->bus = !strcmp(bus, "usb") ? DISK_BUS_USB : !strcmp(bus, "sata") ? DISK_BUS_SATA : DISK_BUS_VIRTUAL;
        d->style = DISK_OTHER;
        for (int k = 0; k < 4; k++) if (!strcmp(style, styles[k])) d->style = (DiskStyle)k;
        d->system = flag_of(j, "system");
        d->read_only = flag_of(j, "read_only");
        d->offline = flag_of(j, "offline");
        d->removable = flag_of(j, "removable");
        d->usable_start = MIB;
        d->usable_end = d->size - MIB;
        d->health.level = flag_of(j, "failing") ? DISK_HEALTH_FAILING : DISK_HEALTH_GOOD;
        d->health.celsius = 30;
        const JsonNode *parts = json_get(j, "parts");
        if (!parts || !parts->count) continue;
        d->parts = calloc((size_t)parts->count, sizeof *d->parts);
        for (const JsonNode *q = d->parts ? parts->child : NULL; q; q = q->next) {
            DiskPartInfo *p = &d->parts[d->n_parts++];
            p->number = (int)json_get_num(q, "number", 0);
            p->start = (uint64_t)json_get_num(q, "start", 0);
            p->length = (uint64_t)json_get_num(q, "length", 0);
            text_of(q, "guid", p->guid, sizeof p->guid);
            text_of(q, "type", p->type, sizeof p->type);
            text_of(q, "label", p->label, sizeof p->label);
            text_of(q, "fs", p->fs, sizeof p->fs);
            text_of(q, "mount", p->mount, sizeof p->mount);
            p->system = flag_of(q, "system");
            p->locked = flag_of(q, "locked");
            p->encrypted = p->locked || flag_of(q, "encrypted");
            char kind[12];
            text_of(q, "kind", kind, sizeof kind);
            p->kind = !strcmp(kind, "efi") ? DISK_PART_EFI : !strcmp(kind, "msr") ? DISK_PART_MSR : !strcmp(kind, "recovery") ? DISK_PART_RECOVERY : DISK_PART_DATA;
        }
    }
    json_free(o);
    return l;
}

static bool fixture_id(int number, WdId *out) {
    uint32_t err = 0;
    DiskList *l = fixture_list(&err);
    bool found = false;
    for (int i = 0; l && i < l->count && !found; i++) {
        const DiskInfo *d = &l->disks[i];
        if (d->number != number) continue;
        found = true;
        memset(out, 0, sizeof *out);
        out->number = number;
        out->size = d->size;
        out->sector = d->sector;
        out->style = out->table = d->style;
        memcpy(out->serial, d->serial, sizeof out->serial);
        memcpy(out->model, d->model, sizeof out->model);
        memcpy(out->guid, d->guid, sizeof out->guid);
        for (int k = 0; k < d->n_parts && k < WD_ENTRIES; k++) {
            const DiskPartInfo *p = &d->parts[k];
            WdEntry *w = &out->e[out->n++];
            w->number = (uint32_t)p->number;
            w->start = p->start;
            w->length = p->length;
            wchar_t text[48];
            CLSID g;
            swprintf(text, 48, L"{%hs}", p->guid);
            if (p->guid[0] && SUCCEEDED(CLSIDFromString(text, &g))) memcpy(w->id, &g, 16);
            swprintf(text, 48, L"{%hs}", p->type);
            if (!strncmp(p->type, "0x", 2)) w->type[0] = (uint8_t)strtoul(p->type, NULL, 16);
            else if (SUCCEEDED(CLSIDFromString(text, &g))) memcpy(w->type, &g, 16);
        }
    }
    if (l) plat_disks_free(l);
    JsonNode *o = found ? fixture_read() : NULL;             /* "place": "" is a disk whose place Windows does not tell */
    const JsonNode *disks = json_get(o, "disks");
    snprintf(out->path, sizeof out->path, "place-%d", number);
    for (const JsonNode *j = disks ? disks->child : NULL; j; j = j->next)
        if ((int)json_get_num(j, "number", 0) == number && json_get_str(j, "place")) text_of(j, "place", out->path, sizeof out->path);
    json_free(o);
    return found;
}

DiskList *wd_list(uint32_t *err) { return wd_fixture() ? fixture_list(err) : plat_disks_read(err); }

/* ---- errors and small calls ---------------------------------------------------------------------------------------- */

static bool fail_win(WdErr *e, const char *what, DWORD err) {
    const char *code = err == ERROR_ACCESS_DENIED || err == ERROR_PRIVILEGE_NOT_HELD ? "denied"
                     : err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION || err == ERROR_BUSY ? "locked"
                     : err == ERROR_FILE_NOT_FOUND || err == ERROR_DEVICE_NOT_CONNECTED || err == ERROR_NO_SUCH_DEVICE ? "identity"
                     : err == ERROR_CRC || err == ERROR_IO_DEVICE || err == ERROR_NOT_READY || err == ERROR_GEN_FAILURE ||
                       err == ERROR_DEVICE_HARDWARE_ERROR || err == ERROR_WRITE_PROTECT ? "io" : "engine";
    return wd_fail(e, code, "%s failed (Win32 error %lu)", what, err);
}

static bool ioctl(HANDLE h, DWORD code, const void *in, DWORD in_len, void *out, DWORD out_len, DWORD *got) {
    DWORD n = 0;
    if (!DeviceIoControl(h, code, (void *)in, in_len, out, out_len, &n, NULL)) return false;
    if (got) *got = n;
    return true;
}

/* The table as the bytes of a DRIVE_LAYOUT_INFORMATION_EX. A malloc block. */
static uint8_t *read_layout(HANDLE h, DWORD *len, WdErr *e) {
    for (DWORD cap = 32 * 1024; cap <= 1024 * 1024; cap *= 2) {
        uint8_t *b = calloc(1, cap);
        if (!b) { wd_fail(e, "engine", "Not enough memory."); return NULL; }
        if (ioctl(h, IOCTL_DISK_GET_DRIVE_LAYOUT_EX, NULL, 0, b, cap, len)) {
            *len = (DWORD)wd_mbr_places(b, *len, cap);
            return b;
        }
        DWORD err = GetLastError();
        free(b);
        if (err != ERROR_INSUFFICIENT_BUFFER && err != ERROR_MORE_DATA) { fail_win(e, "The read of the partition table", err); return NULL; }
    }
    wd_fail(e, "engine", "The partition table is too large.");
    return NULL;
}

/* The interface path of the disk with this number: it has the connector (for example the USB port) of a disk without a serial number. */
static void device_path(int number, char *out, size_t cap) {
    static const GUID disk_class = { 0x53f56307, 0xb6bf, 0x11d0, { 0x94, 0xf2, 0x00, 0xa0, 0xc9, 0x1e, 0xfb, 0x8b } };
    out[0] = 0;
    ULONG len = 0;
    if (CM_Get_Device_Interface_List_SizeW(&len, (GUID *)&disk_class, NULL, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS || !len)
        return;
    len += 1024;
    wchar_t *list = calloc(len + 1, sizeof *list);
    if (list && CM_Get_Device_Interface_ListW((GUID *)&disk_class, NULL, list, len, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) == CR_SUCCESS) {
        for (const wchar_t *p = list; *p; p += wcslen(p) + 1) {
            HANDLE h = CreateFileW(p, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
            if (h == INVALID_HANDLE_VALUE) continue;
            STORAGE_DEVICE_NUMBER n;
            bool same = ioctl(h, IOCTL_STORAGE_GET_DEVICE_NUMBER, NULL, 0, &n, sizeof n, NULL) && (int)n.DeviceNumber == number;
            CloseHandle(h);
            if (!same) continue;
            if (!WideCharToMultiByte(CP_UTF8, 0, p, -1, out, (int)cap, NULL, NULL)) out[0] = 0;
            break;
        }
    }
    free(list);
}

/* ---- a disk --------------------------------------------------------------------------------------------------------- */

WdDisk *wd_open(int number, bool write, WdErr *e) {
    WdDisk *d = calloc(1, sizeof *d);
    if (!d) { wd_fail(e, "engine", "Not enough memory."); return NULL; }
    d->number = number;
    d->write = write;
    d->h = INVALID_HANDLE_VALUE;
    if (wd_fixture()) {
        WdId *id = malloc(sizeof *id);
        bool there = id && fixture_id(number, id);
        free(id);
        if (there) return d;
        free(d);
        wd_fail(e, "identity", "The disk isn't connected any more.");
        return NULL;
    }
    wchar_t path[64];
    swprintf(path, 64, L"\\\\.\\PhysicalDrive%d", number);
    d->h = CreateFileW(path, GENERIC_READ | (write ? GENERIC_WRITE : 0), FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (d->h == INVALID_HANDLE_VALUE) {
        fail_win(e, "The open of the disk", GetLastError());
        free(d);
        return NULL;
    }
    return d;
}

void wd_close(WdDisk *d) {
    if (!d) return;
    if (d->h != INVALID_HANDLE_VALUE) CloseHandle(d->h);
    free(d);
}

static bool known(const WdId *id, WdErr *e) {
    return wd_id_known(id) || wd_fail(e, "identity", "The disk has no serial number and no GUID, and Windows doesn't tell where it is connected.");
}

bool wd_read_id(WdDisk *d, WdId *out, WdErr *e) {
    if (wd_fixture()) return fixture_id(d->number, out) ? known(out, e) : wd_fail(e, "identity", "The disk isn't connected any more.");
    STORAGE_DEVICE_NUMBER num;
    if (!ioctl(d->h, IOCTL_STORAGE_GET_DEVICE_NUMBER, NULL, 0, &num, sizeof num, NULL)) return fail_win(e, "The read of the disk number", GetLastError());
    if ((int)num.DeviceNumber != d->number) return wd_fail(e, "identity", "The number of the disk changed.");
    STORAGE_PROPERTY_QUERY q = { StorageDeviceProperty, PropertyStandardQuery, { 0 } };
    uint8_t desc[1024];
    DWORD got = 0;
    if (!ioctl(d->h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, desc, sizeof desc, &got)) return fail_win(e, "The read of the disk name", GetLastError());
    STORAGE_DEVICE_DESCRIPTOR sd;
    if (got >= offsetof(STORAGE_DEVICE_DESCRIPTOR, RawPropertiesLength)) {
        memcpy(&sd, desc, offsetof(STORAGE_DEVICE_DESCRIPTOR, RawPropertiesLength));
        d->removable = sd.RemovableMedia != 0;
    }
    union { DISK_GEOMETRY_EX g; uint8_t b[256]; } geo;       /* also a new card in the same reader has a new size here */
    if (!ioctl(d->h, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, NULL, 0, &geo, sizeof geo, NULL)) return fail_win(e, "The read of the disk size", GetLastError());
    DWORD len = 0;
    uint8_t *layout = read_layout(d->h, &len, e);
    if (!layout) return false;
    bool ok = wd_id_from(d->number, (uint64_t)geo.g.DiskSize.QuadPart, geo.g.Geometry.BytesPerSector, desc, got, layout, len, out);
    free(layout);
    if (!ok) return wd_fail(e, "engine", "The partition table of the disk isn't valid.");
    device_path(d->number, out->path, sizeof out->path);
    return known(out, e);
}

bool wd_prove(WdDisk *d, const WdId *want, WdErr *e) {
    WdId *now = malloc(sizeof *now);
    if (!now) return wd_fail(e, "engine", "Not enough memory.");
    bool ok = wd_read_id(d, now, e);
    const char *diff = ok ? wd_id_diff(want, now) : NULL;
    free(now);
    return ok && (!diff || wd_fail(e, "identity", "The disk isn't the disk of the plan: the %s is different. Nothing was written.", diff));
}

/* ---- volumes -------------------------------------------------------------------------------------------------------- */

typedef struct Vol { wchar_t name[64]; uint64_t start, length; bool spanned; } Vol;     /* name: "\\?\Volume{guid}\" */

static HANDLE open_volume(const wchar_t *name, DWORD access) {
    wchar_t dev[64];
    size_t n = wcslen(name);
    if (n < 2 || n >= 64) return INVALID_HANDLE_VALUE;
    wcscpy(dev, name);
    dev[n - 1] = 0;
    return CreateFileW(dev, access, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
}

/* The place of a volume on this disk. 1: v has it. 0: Windows says that the volume is not there. -1: not known, *err says why. */
static int place_of(const wchar_t *name, int disk, Vol *v, DWORD *err) {
    HANDLE h = open_volume(name, 0);
    union { VOLUME_DISK_EXTENTS x; uint8_t b[sizeof(VOLUME_DISK_EXTENTS) + 64 * sizeof(DISK_EXTENT)]; } u = { 0 };
    STORAGE_DEVICE_NUMBER num = { 0 };
    DWORD open_err = h == INVALID_HANDLE_VALUE ? GetLastError() : 0, extents_err = 0, number_err = 0;
    if (!open_err) {
        if (!ioctl(h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, NULL, 0, &u, sizeof u, NULL)) extents_err = GetLastError();
        if (extents_err && !ioctl(h, IOCTL_STORAGE_GET_DEVICE_NUMBER, NULL, 0, &num, sizeof num, NULL)) number_err = GetLastError();
        CloseHandle(h);
    }
    *err = open_err ? open_err : extents_err;
    WdVolume w = wd_volume_where(open_err, extents_err, number_err, num.DeviceType, num.DeviceNumber, disk);
    if (w != WD_VOLUME_PLACED) return w == WD_VOLUME_ELSEWHERE ? 0 : -1;
    for (DWORD i = 0; i < u.x.NumberOfDiskExtents && i < 64; i++) {
        if ((int)u.x.Extents[i].DiskNumber != disk) continue;
        wcscpy(v->name, name);
        v->start = (uint64_t)u.x.Extents[i].StartingOffset.QuadPart;
        v->length = (uint64_t)u.x.Extents[i].ExtentLength.QuadPart;
        v->spanned = u.x.NumberOfDiskExtents > 1;
        return 1;
    }
    return 0;
}

/* All volumes on this disk. -1: the list is not complete, so nobody may think that a partition has no volume. */
/* The names of all devices, as a list that ends with an empty text. */
static wchar_t *volume_devices(void) {
    wchar_t *all = malloc(65536 * sizeof *all);
    if (all && !QueryDosDeviceW(NULL, all, 65536)) { free(all); all = NULL; }
    return all;
}

/* "HarddiskVolume12" gives "\\.\HarddiskVolume12\". false: another device. */
static bool device_name(const wchar_t *p, wchar_t name[64]) {
    if (_wcsnicmp(p, L"HarddiskVolume", 14) || p[14] < L'0' || p[14] > L'9' || wcslen(p) > 30) return false;
    swprintf(name, 64, L"\\\\.\\%ls\\", p);
    return true;
}
static bool unnamed(const Vol *v) { return v->name[2] == L'.'; }

bool wd_volume_gone(const wchar_t *name) {
    wchar_t link[64], path[320] = L"\\\\?\\GLOBALROOT";
    size_t n = wcslen(name), at = wcslen(path);
    if (n < 6 || n >= 64 || wcsncmp(name, L"\\\\?\\", 4)) return false;
    wcscpy(link, name + 4);
    if (link[n - 5] == L'\\') link[n - 5] = 0;
    if (!QueryDosDeviceW(link, path + at, 300) || wcsncmp(path + at, L"\\Device\\", 8)) return false;
    HANDLE h = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    DWORD err = h == INVALID_HANDLE_VALUE ? GetLastError() : 0;
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    return err == ERROR_FILE_NOT_FOUND;
}

static int volumes_once(int disk, Vol *out, int cap, WdErr *e) {
    wchar_t name[64];
    int n = 0;
    DWORD err = 0;
    HANDLE f = FindFirstVolumeW(name, 64);
    if (f == INVALID_HANDLE_VALUE) {
        fail_win(e, "The list of the volumes", GetLastError());
        return -1;
    }
    do {
        Vol v;
        int k = place_of(name, disk, &v, &err);
        if (k < 0 && err == ERROR_FILE_NOT_FOUND && wd_volume_gone(name)) k = 0;
        if (k < 0) {
            wd_fail(e, "engine", "Windows doesn't tell on which disk the volume %.48ls is (Win32 error %lu). Disconnect it, then try again.", name, err);
            n = -1;
        } else if (k > 0 && n == cap) {
            wd_fail(e, "engine", "The disk has too many volumes.");
            n = -1;
        } else if (k > 0) out[n++] = v;
    } while (n >= 0 && FindNextVolumeW(f, name, 64));
    err = GetLastError();
    FindVolumeClose(f);
    if (n >= 0 && err != ERROR_NO_MORE_FILES) {
        fail_win(e, "The list of the volumes", err);
        n = -1;
    }
    if (n < 0) return n;
    /* volumes without a name of the mount manager */
    wchar_t *all = volume_devices();
    if (!all) { wd_fail(e, "engine", "Windows didn't list its devices."); return -1; }
    for (const wchar_t *p = all; n >= 0 && *p; p += wcslen(p) + 1) {
        Vol v;
        if (!device_name(p, name) || place_of(name, disk, &v, &err) <= 0) continue;     /* a device can go away at any time */
        bool known = false;
        for (int i = 0; i < n; i++) known = known || (out[i].start == v.start && out[i].length == v.length);
        if (known) continue;
        if (n == cap) { wd_fail(e, "engine", "The disk has too many volumes."); n = -1; }
        else out[n++] = v;
    }
    free(all);
    return n;
}

/* A volume that comes or goes during the list gives an error, so there is more than one try. */
static int volumes_of(int disk, Vol *out, int cap, WdErr *e) {
    for (int i = 0;; i++) {
        WdErr now = { 0 };
        int n = volumes_once(disk, out, cap, &now);
        if (n >= 0) return n;
        if (i == 4) { *e = now; return -1; }
        Sleep(200);
    }
}

int wd_volume_count(int disk, WdErr *e) {
    Vol *v = calloc(MAX_VOLUMES, sizeof *v);
    int n = v ? volumes_of(disk, v, MAX_VOLUMES, e) : -1;
    if (!v) wd_fail(e, "engine", "Not enough memory.");
    free(v);
    return n;
}

void wd_each_volume(int disk, void (*fn)(void *user, const wchar_t *name), void *user) {
    WdErr e = { 0 };
    Vol *v = calloc(MAX_VOLUMES, sizeof *v);
    int n = v ? volumes_of(disk, v, MAX_VOLUMES, &e) : 0;
    for (int i = 0; i < n; i++) if (!unnamed(&v[i])) fn(user, v[i].name);
    free(v);
}

/* The volume of a partition. wait_ms: for a partition that is new. */
static bool find_volume(int disk, uint64_t start, uint64_t length, DWORD wait_ms, wchar_t out[64], WdErr *e) {
    Vol *v = calloc(MAX_VOLUMES, sizeof *v);
    if (!v) return wd_fail(e, "engine", "Not enough memory.");
    bool found = false;
    WdErr why = { 0 };
    uint64_t end = GetTickCount64() + wait_ms;
    for (;;) {
        why.code = NULL;
        int n = volumes_of(disk, v, MAX_VOLUMES, &why);
        for (int i = 0; i < n && !found; i++)
            if (v[i].start == start && v[i].length <= length && !v[i].spanned && !unnamed(&v[i])) { wcscpy(out, v[i].name); found = true; }
        if (found || GetTickCount64() >= end) break;
        Sleep(200);
    }
    free(v);
    if (!found && why.code) { *e = why; return false; }
    return found || wd_fail(e, "engine", "Windows has no volume for the partition.");
}

/* Right before a call by name: the volume is still at its place. */
static bool same_volume(const wchar_t *name, int disk, uint64_t start, WdErr *e) {
    Vol v = { 0 };
    DWORD err = 0;
    return (place_of(name, disk, &v, &err) > 0 && v.start == start && !v.spanned) ||
           wd_fail(e, "identity", "The volume of the partition changed. Nothing was written.");
}

/* A program that uses the volume for a moment gets some time. Then a program that only watches it loses it (disks_users.c), and a
 * program with open files stops the job. Each try has its own handle: a dismount makes the old handles invalid. */
static HANDLE lock_volume(const wchar_t *name, int disk, WdErr *e) {
    WdErr why = { 0 };
    for (int i = 0;; i++) {
        HANDLE h = open_volume(name, GENERIC_READ | GENERIC_WRITE);
        if (h == INVALID_HANDLE_VALUE) {
            DWORD open_err = GetLastError();
            if (open_err == ERROR_NOT_READY && i < 45) { Sleep(100); continue; }     /* for a moment after a dismount */
            fail_win(e, "The open of the volume", open_err);
            return h;
        }
        if (ioctl(h, FSCTL_LOCK_VOLUME, NULL, 0, NULL, 0, NULL)) return h;
        DWORD err = GetLastError();
        CloseHandle(h);
        if (i >= 45 || (err != ERROR_ACCESS_DENIED && err != ERROR_SHARING_VIOLATION)) {
            if (why.code) *e = why;
            else wd_fail(e, "locked", "A program uses files on the partition (Win32 error %lu). Close it, then try again.", err);
            return INVALID_HANDLE_VALUE;
        }
        if (i % 15 == 9) {                                   /* after 1, 2.5 and 4 seconds */
            why.code = NULL;
            if (wd_release_volume(wd_volume_number(name), disk, &why)) continue;
        }
        Sleep(100);
    }
}

/* Locks and dismounts each volume in the range. The handles stay open until unlock_all. */
typedef struct Locks { HANDLE h[MAX_VOLUMES]; int n; } Locks;

static void unlock_all(Locks *l) {
    for (int i = 0; i < l->n; i++) CloseHandle(l->h[i]);
    l->n = 0;
}

static bool lock_range(int disk, uint64_t start, uint64_t length, Locks *l, WdErr *e) {
    l->n = 0;
    Vol *v = calloc(MAX_VOLUMES, sizeof *v);
    if (!v) return wd_fail(e, "engine", "Not enough memory.");
    int n = volumes_of(disk, v, MAX_VOLUMES, e);
    bool ok = n >= 0;
    for (int i = 0; ok && i < n; i++) {
        if (v[i].start >= start + length || start >= v[i].start + v[i].length) continue;
        if (v[i].spanned) { ok = wd_fail(e, "unsupported", "A volume uses more than one disk."); break; }
        HANDLE h = lock_volume(v[i].name, disk, e);
        if (h == INVALID_HANDLE_VALUE) { ok = false; break; }
        l->h[l->n++] = h;
        if (!ioctl(h, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL, 0, NULL)) ok = fail_win(e, "The dismount of the volume", GetLastError());
    }
    free(v);
    if (!ok) unlock_all(l);
    return ok;
}

static bool wide(const char *s, wchar_t *out, int cap) { return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, out, cap) > 0; }

/* ---- names and letters ---------------------------------------------------------------------------------------------- */

bool wd_label(WdDisk *d, const WdId *want, const WdPartRef *p, const char *label, WdErr *e) {
    if (!wd_prove(d, want, e)) return false;
    if (wd_fixture()) { fixture_note("label %d %d %s", d->number, p->number, label); return true; }
    wchar_t name[64], text[128];
    if (!wide(label, text, 128)) return wd_fail(e, "protocol", "The name isn't valid.");
    if (!find_volume(d->number, p->start, p->length, 0, name, e) || !wd_prove(d, want, e) || !same_volume(name, d->number, p->start, e)) return false;
    return SetVolumeLabelW(name, text) || fail_win(e, "The change of the name", GetLastError());
}

bool wd_letter_free(char letter) {
    wchar_t dev[3] = { (wchar_t)letter, L':', 0 }, target[1024];
    if (wd_fixture()) return letter != 'C';
    /* also a drive of the network or of SUBST, and a letter that a disconnected drive still has in this session */
    return !(GetLogicalDrives() >> (letter - 'A') & 1) && !QueryDosDeviceW(dev, target, 1024) && GetLastError() == ERROR_FILE_NOT_FOUND;
}

/* The letters of a volume, "" when none. */
static void letters_of(const wchar_t *volume, char out[27]) {
    wchar_t paths[2048];
    DWORD got = 0;
    int n = 0;
    if (GetVolumePathNamesForVolumeNameW(volume, paths, 2048, &got))
        for (const wchar_t *p = paths; *p; p += wcslen(p) + 1)
            if (wcslen(p) == 3 && p[1] == L':' && n < 26) out[n++] = (char)towupper(p[0]);
    out[n] = 0;
}

static bool set_letter(const wchar_t *volume, const char *letter, WdErr *e) {
    char have[27];
    letters_of(volume, have);
    char use = 0;
    if (!strcmp(letter, "auto")) {
        if (have[0]) return true;
        for (char c = 'D'; c <= 'Z' && !use; c++) if (wd_letter_free(c)) use = c;
        if (!use) return wd_fail(e, "check", "No drive letter is free.");
    } else if (strcmp(letter, "none")) {
        use = letter[0];
        if (!strchr(have, use) && !wd_letter_free(use)) return wd_fail(e, "check", "The drive letter %c: is in use.", use);
    }
    wchar_t root[4] = { (wchar_t)use, L':', L'\\', 0 };
    /* a volume has one letter at most, so the old one goes first (SetVolumeMountPointW fails with error 87 while it is there) */
    for (const char *p = have; *p; p++) {
        if (*p == use) continue;
        root[0] = (wchar_t)*p;
        wchar_t now[64];                 /* never remove a letter that another volume got in the meantime */
        if (!GetVolumeNameForVolumeMountPointW(root, now, 64) || _wcsicmp(now, volume)) continue;
        if (!DeleteVolumeMountPointW(root)) return fail_win(e, "The removal of the drive letter", GetLastError());
    }
    root[0] = (wchar_t)use;
    if (!use || strchr(have, use) || SetVolumeMountPointW(root, volume)) return true;
    DWORD err = GetLastError();
    root[0] = (wchar_t)have[0];
    if (have[0]) SetVolumeMountPointW(root, volume);         /* the old letter again */
    return fail_win(e, "The change of the drive letter", err);
}

bool wd_letter(WdDisk *d, const WdId *want, const WdPartRef *p, const char *letter, WdErr *e) {
    if (!wd_prove(d, want, e)) return false;
    if (wd_fixture()) { fixture_note("letter %d %d %s", d->number, p->number, letter); return true; }
    wchar_t name[64];
    return find_volume(d->number, p->start, p->length, 0, name, e) && wd_prove(d, want, e) && same_volume(name, d->number, p->start, e) &&
           set_letter(name, letter, e);
}

/* Windows permits no full NTFS format on a disk that gets its space when it needs it (IsThinlyProvisioned in ifsutil.dll, before untfs.dll writes).
 * False also when Windows does not tell. */
bool wd_thin(WdDisk *d) {
    if (wd_fixture()) {
        JsonNode *o = fixture_read();
        const JsonNode *disks = json_get(o, "disks");
        bool thin = false;
        for (const JsonNode *j = disks ? disks->child : NULL; j; j = j->next)
            if ((int)json_get_num(j, "number", 0) == d->number) thin = flag_of(j, "thin");
        json_free(o);
        return thin;
    }
    STORAGE_PROPERTY_QUERY q = { StorageDeviceLBProvisioningProperty, PropertyStandardQuery, { 0 } };
    DEVICE_LB_PROVISIONING_DESCRIPTOR lb;
    DWORD got = 0;
    memset(&lb, 0, sizeof lb);
    return ioctl(d->h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, &lb, sizeof lb, &got) && got > 8 && lb.ThinProvisioningEnabled;
}

/* ---- format --------------------------------------------------------------------------------------------------------- */

typedef void(WINAPI *FormatExFn)(PWSTR root, DWORD media, PWSTR fs, PWSTR label, BOOLEAN quick, DWORD cluster,
                                 BOOLEAN(WINAPI *callback)(DWORD, DWORD, void *));

/* The callback gets no pointer of the caller. One format runs at a time: the helper has one job, and one lock on the PC. */
static struct { WdProgress fn; void *user; bool ended, ok, wrote; DWORD last, error; const char *why; } fmt_state;

static BOOLEAN WINAPI on_format(DWORD command, DWORD modifier, void *info) {
    if (command && command != 11) fmt_state.last = command;
    switch (command) {
    case 0:                                                  /* PROGRESS: percent */
        if (info) {
            DWORD v = *(DWORD *)info;
            if (v) fmt_state.wrote = true;
            if (fmt_state.fn) fmt_state.fn(fmt_state.user, "format", v > 100 ? 100 : v, 100);
        }
        break;
    case 6: fmt_state.why = "The rights aren't enough."; break;
    case 3: fmt_state.why = "The partition can't have this file system."; break;
    case 7: fmt_state.why = "The disk is write-protected."; break;
    case 8: fmt_state.why = "Files are open on the partition."; break;
    case 16: fmt_state.why = "The cluster size is too small."; break;
    case 11:                                                 /* DONE: BOOLEAN */
        fmt_state.ended = true;
        fmt_state.ok = info && *(BOOLEAN *)info;
        if (info && modifier >= 8) fmt_state.error = ((DWORD *)info)[1];   /* BOOLEAN, DWORD: the error of Windows */
        break;
    default: break;
    }
    return TRUE;
}

static bool format_volume(WdDisk *d, const wchar_t *name, uint64_t start, const char *fs, const char *label, bool full, uint32_t cluster, WdProgress fn,
                          void *user, WdErr *e) {
    HMODULE m = LoadLibraryExW(L"fmifs.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    FormatExFn format = m ? (FormatExFn)(void *)GetProcAddress(m, "FormatEx") : NULL;
    wchar_t root[64], text[128];
    wchar_t *system = !strcmp(fs, "NTFS") ? L"NTFS" : !strcmp(fs, "exFAT") ? L"EXFAT" : !strcmp(fs, "FAT32") ? L"FAT32" : NULL;
    bool ok = true;
    if (!format) ok = wd_fail(e, "engine", "Windows has no format function.");
    else if (!system || !wide(label, text, 128)) ok = wd_fail(e, "protocol", "The name or the file system isn't valid.");
    else if (!same_volume(name, d->number, start, e)) ok = false;
    if (ok) {
        wcscpy(root, name);
        root[wcslen(root) - 1] = 0;                          /* the volume. With a backslash at its end, the name is its root folder */
        /* A format fails for a moment while another program looks at the volume, most of all when the volume is new. A full format
         * can take hours, so it runs again only when it did not start to write. */
        for (int i = 0; ok; i++) {
            memset(&fmt_state, 0, sizeof fmt_state);
            fmt_state.fn = fn;
            fmt_state.user = user;
            format(root, d->removable ? 11 : 12, system, text, !full, cluster, on_format);   /* FMIFS_REMOVABLE, FMIFS_HARDDISK */
            if ((fmt_state.ended && fmt_state.ok) || (full && fmt_state.wrote) || i == 5 || (fmt_state.why && fmt_state.last != 8)) break;
            Sleep(1000);
            ok = same_volume(name, d->number, start, e);     /* d is open, so its number is still this disk */
        }
        if (!ok) { FreeLibrary(m); return false; }
        if (!fmt_state.ended || !fmt_state.ok)
            ok = fmt_state.why ? wd_fail(e, "engine", "The format failed. %s", fmt_state.why)
                               : wd_fail(e, "engine", "The format failed (Windows error %lu).", fmt_state.error);
    }
    if (m) FreeLibrary(m);
    if (!ok) return false;
    wchar_t got[MAX_PATH + 1] = { 0 };
    for (int i = 0; i < 25; i++) {                           /* Windows mounts the new file system at the first question */
        got[0] = 0;
        if (GetVolumeInformationW(name, NULL, 0, NULL, NULL, NULL, got, MAX_PATH + 1) && !_wcsicmp(got, system)) return true;
        Sleep(200);
    }
    return wd_fail(e, "engine", "The new file system doesn't answer after the format.");
}

/* The type byte of an MBR partition follows its new file system. Windows does not need it, other systems do. */
static void set_mbr_type(const wchar_t *name, uint8_t type) {
    HANDLE h = open_volume(name, GENERIC_READ | GENERIC_WRITE);
    if (h == INVALID_HANDLE_VALUE) return;
    PARTITION_INFORMATION_EX now;
    SET_PARTITION_INFORMATION_EX set;
    memset(&set, 0, sizeof set);
    set.PartitionStyle = PARTITION_STYLE_MBR;
    set.Mbr.PartitionType = type;
    if (ioctl(h, IOCTL_DISK_GET_PARTITION_INFO_EX, NULL, 0, &now, sizeof now, NULL) && now.PartitionStyle == PARTITION_STYLE_MBR &&
        now.StartingOffset.QuadPart &&                       /* 0: the disk has no table, so there is no type to write */
        now.Mbr.PartitionType != type)
        ioctl(h, IOCTL_DISK_SET_PARTITION_INFO_EX, &set, sizeof set, NULL, 0, NULL);
    CloseHandle(h);
}

/* After a clone, the partition is larger than its NTFS. The new clusters come only from the empty end of the partition, so no file moves. */
bool wd_grow_ntfs(int disk, uint64_t start, uint64_t length, uint32_t sector, WdErr *e) {
    if (wd_fixture()) { fixture_note("grow %d %llu %llu", disk, start, length); return true; }
    wchar_t name[64], fs[16] = L"";
    if (!find_volume(disk, start, length, 10000, name, e)) return false;
    for (int i = 0; i < 40 && _wcsicmp(fs, L"NTFS"); i++) {       /* the file system comes a little later than the volume */
        if (i) Sleep(250);
        if (!GetVolumeInformationW(name, NULL, 0, NULL, NULL, NULL, fs, 16)) fs[0] = 0;
    }
    if (_wcsicmp(fs, L"NTFS")) return wd_fail(e, "engine", "Windows didn't open the file system of the copy.");
    HANDLE h = open_volume(name, GENERIC_READ | GENERIC_WRITE);
    if (h == INVALID_HANDLE_VALUE) return fail_win(e, "The volume of the copy", GetLastError());
    LONGLONG sectors = (LONGLONG)(length / (sector ? sector : 512));
    bool ok = ioctl(h, FSCTL_EXTEND_VOLUME, &sectors, sizeof sectors, NULL, 0, NULL);
    DWORD err = ok ? 0 : GetLastError();
    CloseHandle(h);
    return ok || fail_win(e, "The larger file system", err);
}

#define VOLUME_IS_OFFLINE CTL_CODE(IOCTL_VOLUME_BASE, 4, METHOD_BUFFERED, FILE_ANY_ACCESS)    /* ntddvol.h of the driver kit has it */

/* A volume can be there without a "\\?\Volume{guid}\" name: Windows gives a removable disk without a table one volume for the full disk, and
 * the mount manager sometimes misses it. Such a volume stays offline, and each write to its place fails with ERROR_NOT_READY, also through
 * the disk. This brings it online. The mount manager gets no message: a name that it makes so stays after the volume is gone. */
void wd_wake_volumes(int disk) {
    if (wd_fixture()) return;
    wchar_t *all = volume_devices();
    for (const wchar_t *p = all; p && *p; p += wcslen(p) + 1) {
        wchar_t name[64];
        Vol v;
        DWORD err;
        if (!device_name(p, name)) continue;
        if (place_of(name, disk, &v, &err) <= 0) continue;
        HANDLE q = open_volume(name, 0);
        bool offline = q != INVALID_HANDLE_VALUE && ioctl(q, VOLUME_IS_OFFLINE, NULL, 0, NULL, 0, NULL);
        if (q != INVALID_HANDLE_VALUE) CloseHandle(q);
        if (!offline) continue;
        q = open_volume(name, GENERIC_READ | GENERIC_WRITE);
        if (q == INVALID_HANDLE_VALUE) continue;
        ioctl(q, IOCTL_VOLUME_ONLINE, NULL, 0, NULL, 0, NULL);
        CloseHandle(q);
    }
    free(all);
}

bool wd_format(WdDisk *d, const WdId *want, const WdPartRef *p, const char *fs, const char *label, bool full, uint32_t cluster, WdProgress fn,
               void *user, WdErr *e) {
    if (!wd_prove(d, want, e)) return false;
    if (wd_fixture()) {
        if (cluster) fixture_note("format %d %d %s %s %u", d->number, p->number, fs, label, cluster);
        else fixture_note("format %d %d %s %s", d->number, p->number, fs, label);
        if (fn) fn(user, "format", 100, 100);
        return true;
    }
    wchar_t name[64];
    wd_wake_volumes(d->number);
    if (!find_volume(d->number, p->start, p->length, 0, name, e)) return false;
    HANDLE lock = lock_volume(name, d->number, e);
    if (lock == INVALID_HANDLE_VALUE) return false;
    CloseHandle(lock);                                       /* FormatEx takes its own lock */
    if (!wd_prove(d, want, e) || !format_volume(d, name, p->start, fs, label, full, cluster, fn, user, e)) return false;
    if (want->style == DISK_MBR) set_mbr_type(name, wd_mbr_type(fs));
    return true;
}

/* ---- the check of a file system, and folders ------------------------------------------------------------------------- */

bool wd_quiet(WdDisk *d, const WdId *want, const WdPartRef *p, WdErr *e) {
    if (!wd_prove(d, want, e)) return false;
    if (wd_fixture()) return true;
    wchar_t name[64];
    if (!find_volume(d->number, p->start, p->length, 0, name, e)) return false;
    HANDLE lock = lock_volume(name, d->number, e);
    if (lock == INVALID_HANDLE_VALUE) return false;
    CloseHandle(lock);
    return true;
}

bool wd_chkdsk(WdDisk *d, const WdId *want, const WdPartRef *p, bool repair, void *lock, const volatile bool *cancel, WdVerdict *verdict,
               WdErr *e) {
    *verdict = WD_NO_VERDICT;
    if (repair ? !wd_quiet(d, want, p, e) : !wd_prove(d, want, e)) return false;
    if (wd_fixture()) {
        JsonNode *o = fixture_read();
        *verdict = wd_verdict_of((uint32_t)json_get_num(o, repair ? "chkdsk_repair" : "chkdsk", 0));
        json_free(o);
        fixture_note("chkdsk %d %d%s", d->number, p->number, repair ? " repair" : "");
        return true;
    }
    wchar_t name[64], sys[MAX_PATH], exe[MAX_PATH + 16], cmd[64];
    char letters[27];
    if (!find_volume(d->number, p->start, p->length, 0, name, e)) return false;
    letters_of(name, letters);
    if (!letters[0]) return wd_fail(e, "check", "Windows can check a partition only when it has a drive letter.");
    if (!GetSystemDirectoryW(sys, MAX_PATH)) return fail_win(e, "The search for chkdsk", GetLastError());
    swprintf(exe, MAX_PATH + 16, L"%ls\\chkdsk.exe", sys);
    swprintf(cmd, 64, L"chkdsk.exe %lc:%ls", (wchar_t)letters[0], repair ? L" /f /x" : L"");      /* /x: no question, there is no console */
    PlatFile keep = { .h = lock };
    PlatFile *nul = plat_file_open(L"NUL", PLAT_OPEN_READ | PLAT_OPEN_WRITE | PLAT_SHARE_READ | PLAT_SHARE_WRITE | PLAT_OPEN_INHERIT);
    wchar_t *env = wd_engine_env();
    PlatProc *q = NULL;
    /* d is open, so its number is still this disk; the letter leads to the volume at the place that was compared */
    bool same = wd_prove(d, want, e) && same_volume(name, d->number, p->start, e);
    if (same && nul && env) {
        PlatProcSpec spec = { .exe = exe, .cmdline = cmd, .cwd = sys, .env = env, .keep = lock ? &keep : NULL,
                              .flags = PLAT_PROC_NO_WINDOW | PLAT_PROC_INHERIT | PLAT_PROC_UNICODE_ENV | (repair ? 0u : PLAT_PROC_KILL_ON_CLOSE),
                              .std_in = nul, .std_out = nul, .std_err = nul };
        bool create_failed = false;
        q = plat_launch_helper(&spec, &create_failed);
    }
    DWORD err = GetLastError();
    if (nul) plat_file_close(nul);
    free(env);
    if (!same) return false;
    if (!q) return fail_win(e, "The start of chkdsk", err);
    uint32_t code = 3;
    bool ended = false;
    while (!plat_wait(q, 200))
        if (!repair && !ended && cancel && *cancel) { plat_proc_kill(q, 3); ended = true; }        /* it only reads */
    if (!plat_proc_exit_code(q, &code)) code = 3;
    plat_proc_free(q);
    if (ended) return wd_fail(e, "busy", "A newer request ended this plan.");
    *verdict = wd_verdict_of(code);
    return true;
}

/* The fixture has "folders": [{"disk":907,"part":2,"path":"E:\\Stage","files":0}]. */
static bool fixture_folder(int disk, int part, const char *path, bool empty, WdErr *e) {
    JsonNode *o = fixture_read();
    const JsonNode *l = json_get(o, "folders");
    int there = 0;
    for (const JsonNode *j = l ? l->child : NULL; j; j = j->next) {
        const char *s = json_get_str(j, "path");
        if ((int)json_get_num(j, "disk", 0) == disk && (int)json_get_num(j, "part", 0) == part && s && !strcmp(s, path)) there = json_get_num(j, "files", 0) > 0 ? 2 : 1;
    }
    json_free(o);
    if (!there) return wd_fail(e, "check", "The folder %s isn't on the partition.", path);
    return !empty || there == 1 || wd_fail(e, "check", "The folder %s isn't empty.", path);
}

bool wd_folder(int disk, const WdPartRef *p, const char *path, bool empty, WdErr *e) {
    if (wd_fixture()) return fixture_folder(disk, p->number, path, empty, e);
    wchar_t name[64], text[1024], full[1100], real[1200];
    if (!find_volume(disk, p->start, p->length, 0, name, e)) return false;
    if (!wide(path, text, 1024)) return wd_fail(e, "protocol", "The path of the folder isn't valid.");
    if (path[1] == ':') swprintf(full, 1100, L"\\\\?\\%ls", text);
    else swprintf(full, 1100, L"%ls%ls", name, text);
    /* the last part must not be a link. A link above it shows in the real path, which has the name of the volume at its start. */
    HANDLE h = CreateFileW(full, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (h == INVALID_HANDLE_VALUE) return wd_fail(e, "check", "The folder %s can't be opened (Win32 error %lu).", path, GetLastError());
    FILE_ATTRIBUTE_TAG_INFO tag = { 0 };
    bool folder = GetFileInformationByHandleEx(h, FileAttributeTagInfo, &tag, sizeof tag) && (tag.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                  !(tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT);
    DWORD n = GetFinalPathNameByHandleW(h, real, 1200, FILE_NAME_NORMALIZED | VOLUME_NAME_GUID);
    CloseHandle(h);
    if (!folder) return wd_fail(e, "check", "%s isn't a folder, or it is a link.", path);
    if (!n || n >= 1200 || _wcsnicmp(real, name, wcslen(name))) return wd_fail(e, "check", "The folder %s isn't on the partition.", path);
    if (!empty) return true;
    size_t at = wcslen(full);
    if (at + 3 > 1100) return wd_fail(e, "check", "The path of the folder is too long.");
    wcscpy(full + at, L"\\*");
    WIN32_FIND_DATAW f;
    HANDLE s = FindFirstFileW(full, &f);
    bool more = s != INVALID_HANDLE_VALUE, none = more;
    while (more && none) {
        none = !wcscmp(f.cFileName, L".") || !wcscmp(f.cFileName, L"..");
        more = FindNextFileW(s, &f) != 0;
    }
    if (s != INVALID_HANDLE_VALUE) FindClose(s);
    return none || wd_fail(e, "check", "The folder %s isn't empty.", path);
}

/* ---- tables --------------------------------------------------------------------------------------------------------- */

static bool write_layout(WdDisk *d, uint8_t *layout, DWORD len, WdErr *e) {
    if (!ioctl(d->h, IOCTL_DISK_SET_DRIVE_LAYOUT_EX, layout, len, NULL, 0, NULL)) return fail_win(e, "The write of the partition table", GetLastError());
    ioctl(d->h, IOCTL_DISK_UPDATE_PROPERTIES, NULL, 0, NULL, 0, NULL);
    return true;
}

bool wd_delete(WdDisk *d, const WdId *want, const WdPartRef *p, WdErr *e) {
    if (want->style != DISK_MBR) return wd_fail(e, "unsupported", "Only an MBR partition is deleted here.");
    if (!wd_prove(d, want, e)) return false;
    if (wd_fixture()) { fixture_note("delete %d %d", d->number, p->number); return true; }
    Locks l;
    if (!lock_range(d->number, p->start, p->length, &l, e)) return false;
    DWORD len = 0;
    uint8_t *layout = NULL;
    bool ok = wd_prove(d, want, e) && (layout = read_layout(d->h, &len, e)) != NULL && wd_mbr_remove(layout, len, p, e) && write_layout(d, layout, len, e);
    free(layout);
    unlock_all(&l);
    if (!ok) return false;
    WdId *now = malloc(sizeof *now);
    ok = now && wd_read_id(d, now, e);
    if (ok && wd_id_part(now, p)) ok = wd_fail(e, "engine", "The partition is still in the table.");
    free(now);
    return ok;
}

/* Finds, formats and names the volume of a partition that this process made. */
static bool new_volume(WdDisk *d, const WdId *now, uint64_t start, const char *fs, const char *label, const char *letter, WdProgress fn, void *user,
                       WdErr *e) {
    const WdEntry *w = NULL;
    for (int i = 0; i < now->n; i++) if (now->e[i].start == start) w = &now->e[i];
    if (!w) return wd_fail(e, "engine", "The new partition isn't in the table.");
    wchar_t name[64];
    if (!find_volume(d->number, w->start, w->length, 20000, name, e)) return false;
    /* Windows can open the new volume for a moment to look at it */
    HANDLE lock = lock_volume(name, d->number, e);
    if (lock == INVALID_HANDLE_VALUE) return false;
    CloseHandle(lock);
    return wd_prove(d, now, e) && format_volume(d, name, start, fs, label, false, 0, fn, user, e) && set_letter(name, letter, e);
}

bool wd_create(WdDisk *d, const WdId *want, uint64_t start, uint64_t length, const char *fs, const char *label, const char *letter, WdProgress fn,
               void *user, WdErr *e) {
    if (want->style != DISK_MBR) return wd_fail(e, "unsupported", "Only an MBR partition is made here.");
    if (!wd_prove(d, want, e)) return false;
    if (wd_fixture()) { fixture_note("create %d %llu %llu %s %s %s", d->number, start, length, fs, label, letter); return true; }
    DWORD len = 0;
    uint8_t *layout = read_layout(d->h, &len, e);
    bool ok = layout && wd_mbr_add(layout, len, want->size, want->sector, start, length, wd_mbr_type(fs), e) && wd_prove(d, want, e) &&
              write_layout(d, layout, len, e);
    free(layout);
    if (!ok) return false;
    WdId *now = malloc(sizeof *now);
    ok = now && wd_read_id(d, now, e) && new_volume(d, now, start, fs, label, letter, fn, user, e);
    free(now);
    return ok;
}

/* ---- erase and set up ----------------------------------------------------------------------------------------------- */

/* false: GetLastError tells the reason too. */
static bool zero_at(HANDLE h, uint64_t at, WdErr *e) {
    void *b = VirtualAlloc(NULL, MIB, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!b) return wd_fail(e, "engine", "Not enough memory.");
    LARGE_INTEGER to;
    to.QuadPart = (LONGLONG)at;
    DWORD done = 0;
    bool ok = SetFilePointerEx(h, to, NULL, FILE_BEGIN) && WriteFile(h, b, (DWORD)MIB, &done, NULL) && done == MIB;
    DWORD err = GetLastError();
    VirtualFree(b, 0, MEM_RELEASE);
    if (ok) return true;
    fail_win(e, "The erase of the old partition table", err);
    SetLastError(err);
    return false;
}

/* The number that Windows raises for each new medium in the drive (a card in a reader). */
static bool media_count(HANDLE h, DWORD *out) { return ioctl(h, IOCTL_STORAGE_CHECK_VERIFY2, NULL, 0, out, sizeof *out, NULL); }

/* After a change of the table, a removable disk is not ready for a moment. True: try again, it is ready and still has the same medium. */
static bool ready_again(WdDisk *d, uint64_t size, DWORD count, int *tries) {
    while (GetLastError() == ERROR_NOT_READY && ++*tries <= 50) {
        DWORD now = 0;
        union { DISK_GEOMETRY_EX g; uint8_t b[256]; } geo;
        Sleep(100);
        if (media_count(d->h, &now) && ioctl(d->h, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, NULL, 0, &geo, sizeof geo, NULL))
            return now == count && (uint64_t)geo.g.DiskSize.QuadPart == size;
    }
    return false;
}

/* The new table in the place of the old one, without a moment in which the disk has no table. */
static bool new_table(WdDisk *d, CREATE_DISK *make, uint64_t size, bool counted, DWORD count, int *tries, WdErr *e) {
    while (!ioctl(d->h, IOCTL_DISK_CREATE_DISK, make, sizeof *make, NULL, 0, NULL)) {
        DWORD err = GetLastError();
        if (!counted || !ready_again(d, size, count, tries)) return fail_win(e, "The write of the new partition table", err);
    }
    return true;
}

bool wd_erase(WdDisk *d, const WdId *want, DiskStyle style, WdId *now, WdErr *e) {
    if (!wd_prove(d, want, e)) return false;
    if (style != DISK_GPT && style != DISK_MBR) return wd_fail(e, "protocol", "The style isn't valid.");
    if (want->size < 16 * MIB || want->size % want->sector) return wd_fail(e, "check", "The disk is too small.");
    if (wd_fixture()) {
        fixture_note("erase %d %s", d->number, style == DISK_GPT ? "gpt" : "mbr");
        if (now) *now = *want;
        return true;
    }
    CREATE_DISK make;
    memset(&make, 0, sizeof make);
    WdId *id = malloc(sizeof *id);
    if (!id) return wd_fail(e, "engine", "Not enough memory.");
    GUID guid;
    if (FAILED(CoCreateGuid(&guid))) { free(id); return wd_fail(e, "engine", "Windows made no new GUID."); }
    if (style == DISK_GPT) {
        make.PartitionStyle = PARTITION_STYLE_GPT;
        make.Gpt.DiskId = guid;
        make.Gpt.MaxPartitionCount = 128;
    } else {
        make.PartitionStyle = PARTITION_STYLE_MBR;
        make.Mbr.Signature = guid.Data1 ? guid.Data1 : 1;
    }
    Locks l;
    wd_wake_volumes(d->number);
    bool ok = lock_range(d->number, 0, want->size, &l, e);
    if (ok) {
        ok = wd_prove(d, want, e);
        if (ok) {
            /* the first and the last MB have both GPT tables and the marks of other systems, as "clean" of diskpart removes them */
            /* The zeros go first, while our locks keep all volumes: without a table, Windows mounts a removable disk as one volume. */
            uint64_t last = (want->size - MIB) / want->sector * want->sector;
            DWORD count = 0;
            int tries = 0;
            bool counted = media_count(d->h, &count);
            ok = zero_at(d->h, 0, e) && zero_at(d->h, last, e);
            if (!ok && GetLastError() == ERROR_NOT_READY && ioctl(d->h, IOCTL_DISK_CREATE_DISK, &make, sizeof make, NULL, 0, NULL)) {
                /* a volume that stays offline keeps the full disk. The new table removes it, then the zeros are possible. */
                DWORD now_count = 0;
                e->code = NULL;
                while (!(ok = media_count(d->h, &now_count) && (!counted || now_count == count) && zero_at(d->h, 0, e) && zero_at(d->h, last, e)) &&
                       counted && ready_again(d, want->size, count, &tries)) e->code = NULL;
                if (!ok && !e->code) wd_fail(e, "identity", "The disk changed during the erase.");
            }
            ok = ok && new_table(d, &make, want->size, counted, count, &tries, e);
            if (ok) {
                WdErr no = { 0 };
                ioctl(d->h, IOCTL_DISK_UPDATE_PROPERTIES, NULL, 0, NULL, 0, NULL);
                if (!wd_read_id(d, id, &no) || id->style != style || id->n) {        /* the old partitions are still there */
                    ioctl(d->h, IOCTL_DISK_DELETE_DRIVE_LAYOUT, NULL, 0, NULL, 0, NULL);
                    ok = new_table(d, &make, want->size, counted, count, &tries, e);
                }
            }
        }
        unlock_all(&l);
    }
    if (ok) {
        ioctl(d->h, IOCTL_DISK_UPDATE_PROPERTIES, NULL, 0, NULL, 0, NULL);
        ok = wd_read_id(d, id, e);
    }
    if (ok) {
        /* the same device, and the table that this process made */
        WdId *w = malloc(sizeof *w);
        if (!w) ok = wd_fail(e, "engine", "Not enough memory.");
        else {
            *w = *want;
            w->style = style;
            w->n = 0;
            w->signature = style == DISK_MBR ? make.Mbr.Signature : 0;
            w->guid[0] = 0;
            if (style == DISK_GPT)
                snprintf(w->guid, sizeof w->guid, "%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x", (unsigned long)guid.Data1, guid.Data2,
                         guid.Data3, guid.Data4[0], guid.Data4[1], guid.Data4[2], guid.Data4[3], guid.Data4[4], guid.Data4[5], guid.Data4[6],
                         guid.Data4[7]);
            const char *diff = wd_id_diff(w, id);
            if (diff) ok = wd_fail(e, "identity", "The disk changed during the erase: the %s is different.", diff);
        }
        free(w);
    }
    if (ok && now) *now = *id;
    free(id);
    return ok;
}

static bool one_partition(WdDisk *d, const WdId *empty, const char *fs, uint64_t *start, WdErr *e) {
    static const GUID basic_data = { 0xebd0a0a2, 0xb9e5, 0x4433, { 0x87, 0xc0, 0x68, 0xb6, 0xb7, 0x26, 0x99, 0xc7 } };
    DWORD len = 0;
    uint8_t *b = read_layout(d->h, &len, e);
    if (!b) return false;
    DRIVE_LAYOUT_INFORMATION_EX *l = (DRIVE_LAYOUT_INFORMATION_EX *)b;
    bool ok = true;
    *start = MIB;
    if (empty->style == DISK_GPT) {
        uint64_t lo = (uint64_t)l->Gpt.StartingUsableOffset.QuadPart, hi = lo + (uint64_t)l->Gpt.UsableLength.QuadPart;
        uint64_t end = (hi < empty->size ? hi : empty->size) / MIB * MIB;
        GUID id;
        if (l->PartitionStyle != PARTITION_STYLE_GPT || lo > MIB || end <= 2 * MIB || FAILED(CoCreateGuid(&id)))
            ok = wd_fail(e, "engine", "The new partition table isn't valid.");
        else {
            l->PartitionCount = 1;
            PARTITION_INFORMATION_EX *p = &l->PartitionEntry[0];
            memset(p, 0, sizeof *p);
            p->PartitionStyle = PARTITION_STYLE_GPT;
            p->StartingOffset.QuadPart = (LONGLONG)MIB;
            p->PartitionLength.QuadPart = (LONGLONG)(end - MIB);
            p->PartitionNumber = 1;
            p->RewritePartition = TRUE;
            p->Gpt.PartitionType = basic_data;
            p->Gpt.PartitionId = id;
            wcscpy(p->Gpt.Name, L"Basic data partition");
            len = sizeof *l;
        }
    } else {
        uint64_t max = 0xFFFFFFFFull * empty->sector, end = (empty->size < max ? empty->size : max) / MIB * MIB;
        ok = wd_mbr_add(b, len, empty->size, empty->sector, MIB, end - MIB, wd_mbr_type(fs), e);
    }
    ok = ok && wd_prove(d, empty, e) && write_layout(d, b, len, e);
    free(b);
    return ok;
}

bool wd_setup(WdDisk *d, const WdId *want, DiskStyle style, const char *fs, const char *label, WdProgress fn, void *user, WdErr *e) {
    WdId *now = malloc(sizeof *now);
    if (!now) return wd_fail(e, "engine", "Not enough memory.");
    uint64_t start = 0;
    bool ok = wd_erase(d, want, style, now, e);
    if (ok && wd_fixture()) fixture_note("setup %d %s %s", d->number, fs, label);
    else ok = ok && one_partition(d, now, fs, &start, e) && wd_read_id(d, now, e) && new_volume(d, now, start, fs, label, "auto", fn, user, e);
    free(now);
    return ok;
}

/* ---- the size of an NTFS partition (WMI) ---------------------------------------------------------------------------- */

typedef struct Wmi { IWbemLocator *loc; IWbemServices *svc; IWbemClassObject *part; BSTR path; bool com; } Wmi;

static void wmi_close(Wmi *w) {
    if (w->path) SysFreeString(w->path);
    if (w->part) IWbemClassObject_Release(w->part);
    if (w->svc) IWbemServices_Release(w->svc);
    if (w->loc) IWbemLocator_Release(w->loc);
    if (w->com) CoUninitialize();
    memset(w, 0, sizeof *w);
}

/* A number of WMI: 64-bit values are texts. */
static bool wmi_num(IWbemClassObject *o, const wchar_t *name, uint64_t *out) {
    VARIANT v;
    VariantInit(&v);
    bool ok = SUCCEEDED(IWbemClassObject_Get(o, name, 0, &v, NULL, NULL));
    if (ok && v.vt == VT_BSTR && v.bstrVal && v.bstrVal[0] >= L'0' && v.bstrVal[0] <= L'9') *out = _wcstoui64(v.bstrVal, NULL, 10);
    else if (ok && v.vt == VT_I4) *out = (uint32_t)v.lVal;
    else ok = false;
    VariantClear(&v);
    return ok;
}

/* The MSFT_Partition of the partition, at the place that the caller compared. */
static bool wmi_open(Wmi *w, int disk, const WdPartRef *p, WdErr *e) {
    memset(w, 0, sizeof *w);
    HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    w->com = SUCCEEDED(hr);
    wchar_t text[160];
    swprintf(text, 160, L"SELECT * FROM MSFT_Partition WHERE DiskNumber=%d AND PartitionNumber=%d", disk, p->number);
    BSTR ns = SysAllocString(L"ROOT\\Microsoft\\Windows\\Storage"), wql = SysAllocString(L"WQL"), query = SysAllocString(text);
    IEnumWbemClassObject *en = NULL;
    hr = ns && wql && query ? CoCreateInstance(&CLSID_WbemLocator, NULL, CLSCTX_INPROC_SERVER, &IID_IWbemLocator, (void **)&w->loc) : E_OUTOFMEMORY;
    if (SUCCEEDED(hr)) hr = IWbemLocator_ConnectServer(w->loc, ns, NULL, NULL, NULL, WBEM_FLAG_CONNECT_USE_MAX_WAIT, NULL, NULL, &w->svc);
    if (SUCCEEDED(hr)) hr = CoSetProxyBlanket((IUnknown *)w->svc, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, NULL, RPC_C_AUTHN_LEVEL_PKT_PRIVACY,
                                              RPC_C_IMP_LEVEL_IMPERSONATE, NULL, EOAC_NONE);
    if (SUCCEEDED(hr)) hr = IWbemServices_ExecQuery(w->svc, wql, query, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, NULL, &en);
    ULONG n = 0;
    if (SUCCEEDED(hr)) hr = IEnumWbemClassObject_Next(en, 60000, 1, &w->part, &n);
    if (en) IEnumWbemClassObject_Release(en);
    SysFreeString(ns);
    SysFreeString(wql);
    SysFreeString(query);
    if (FAILED(hr) || !n) {
        w->part = n ? w->part : NULL;
        wmi_close(w);
        return wd_fail(e, "engine", "Windows doesn't answer about the partition (0x%08lx).", (unsigned long)hr);
    }
    uint64_t start = 0, length = 0;
    VARIANT v;
    VariantInit(&v);
    bool same = wmi_num(w->part, L"Offset", &start) && wmi_num(w->part, L"Size", &length) && start == p->start && length == p->length;
    if (SUCCEEDED(IWbemClassObject_Get(w->part, L"__PATH", 0, &v, NULL, NULL)) && v.vt == VT_BSTR) w->path = SysAllocString(v.bstrVal);
    VariantClear(&v);
    if (same && w->path) return true;
    wmi_close(w);
    return wd_fail(e, "identity", "The partition isn't at its place any more.");
}

/* Calls a method of the partition. size 0: no arguments. out (can be NULL) gets the answer. */
static bool wmi_call(Wmi *w, const wchar_t *method, uint64_t size, IWbemClassObject **out, WdErr *e) {
    IWbemClassObject *cls = NULL, *sig = NULL, *in = NULL, *answer = NULL;
    BSTR name = SysAllocString(method), cname = SysAllocString(L"MSFT_Partition");
    HRESULT hr = S_OK;
    if (size) {
        hr = IWbemServices_GetObject(w->svc, cname, 0, NULL, &cls, NULL);
        if (SUCCEEDED(hr)) hr = IWbemClassObject_GetMethod(cls, method, 0, &sig, NULL);
        if (SUCCEEDED(hr)) hr = IWbemClassObject_SpawnInstance(sig, 0, &in);
        if (SUCCEEDED(hr)) {
            wchar_t num[32];
            swprintf(num, 32, L"%llu", (unsigned long long)size);
            VARIANT v;
            v.vt = VT_BSTR;
            v.bstrVal = SysAllocString(num);
            hr = IWbemClassObject_Put(in, L"Size", 0, &v, 0);
            VariantClear(&v);
        }
    }
    if (SUCCEEDED(hr)) hr = IWbemServices_ExecMethod(w->svc, w->path, name, 0, NULL, in, &answer, NULL);
    uint64_t code = 0;
    bool ok = SUCCEEDED(hr) && answer && wmi_num(answer, L"ReturnValue", &code) && code == 0;
    if (!ok) {
        const char *word = code == 40001 || hr == E_ACCESSDENIED || hr == (HRESULT)0x80041003 ? "denied"
                         : code == 42008 || code == 42002 ? "locked" : "engine";
        wd_fail(e, word, "Windows didn't change the size of the partition (0x%08lx, code %llu).", (unsigned long)hr, (unsigned long long)code);
    }
    if (ok && out) { *out = answer; answer = NULL; }
    if (answer) IWbemClassObject_Release(answer);
    if (in) IWbemClassObject_Release(in);
    if (sig) IWbemClassObject_Release(sig);
    if (cls) IWbemClassObject_Release(cls);
    SysFreeString(name);
    SysFreeString(cname);
    return ok;
}

bool wd_resize_range(WdDisk *d, const WdId *want, const WdPartRef *p, uint64_t *min, uint64_t *max, WdErr *e) {
    if (!wd_prove(d, want, e)) return false;
    if (wd_fixture()) { *min = p->length / 2; *max = p->length * 2; return true; }
    Wmi w;
    IWbemClassObject *a = NULL;
    if (!wmi_open(&w, d->number, p, e)) return false;
    bool ok = wmi_call(&w, L"GetSupportedSize", 0, &a, e);
    if (ok && (!wmi_num(a, L"SizeMin", min) || !wmi_num(a, L"SizeMax", max))) ok = wd_fail(e, "engine", "Windows gave no range for the partition.");
    if (a) IWbemClassObject_Release(a);
    wmi_close(&w);
    return ok;
}

bool wd_resize(WdDisk *d, const WdId *want, const WdPartRef *p, uint64_t size, WdErr *e) {
    uint64_t min = 0, max = 0;
    if (!wd_resize_range(d, want, p, &min, &max, e)) return false;
    if (size < min || size > max) return wd_fail(e, "check", "The size isn't in the range that the partition permits now.");
    if (wd_fixture()) { fixture_note("resize %d %d %llu", d->number, p->number, size); return true; }
    Wmi w;
    if (!wmi_open(&w, d->number, p, e)) return false;
    bool ok = wd_prove(d, want, e) && wmi_call(&w, L"Resize", size, NULL, e);
    wmi_close(&w);
    if (!ok) return false;
    WdId *now = malloc(sizeof *now);
    ok = now && wd_read_id(d, now, e);
    bool there = false;
    for (int i = 0; ok && i < now->n; i++) {
        /* Windows can round the size to a cluster */
        uint64_t len = now->e[i].length, off = len > size ? len - size : size - len;
        there = there || (now->e[i].start == p->start && off < MIB);
    }
    free(now);
    return ok && (there || wd_fail(e, "engine", "The partition doesn't have the new size."));
}

/* ---- the care of a disk (disks_care.c) ---------------------------------------------------------------------------------------- */

void wd_fixture_log(const char *text) {
    if (wd_fixture()) fixture_note("%s", text);
}

/* A test disk says "seek": true (a hard disk) or false (an SSD). Without the member, the kind is not known. */
int wd_disk_seek(int number) {
    if (!wd_fixture()) return plat_disk_seek(number);
    JsonNode *o = fixture_read();
    const JsonNode *disks = json_get(o, "disks");
    int out = -1;
    for (const JsonNode *j = disks ? disks->child : NULL; j; j = j->next) {
        const JsonNode *n = (int)json_get_num(j, "number", -1) == number ? json_get(j, "seek") : NULL;
        if (n) out = n->type == JSON_TRUE;
    }
    json_free(o);
    return out;
}

/* set: 0 or 1, or -1 to only read. *now: the state after it. */
bool wd_cache(WdDisk *d, const WdId *want, int set, int *now, WdErr *e) {
    if (!wd_prove(d, want, e)) return false;
    if (wd_fixture()) { fixture_note("cache %d %d", d->number, set); *now = set < 0 ? 1 : set; return true; }
    DISK_CACHE_INFORMATION c = { 0 };
    DWORD got = 0;
    if (!ioctl(d->h, IOCTL_DISK_GET_CACHE_INFORMATION, NULL, 0, &c, sizeof c, &got))
        return wd_fail(e, "unsupported", "The disk doesn't tell its write cache (Win32 error %lu).", GetLastError());
    if (set >= 0 && (c.WriteCacheEnabled != 0) != set) {
        c.WriteCacheEnabled = (BOOLEAN)set;
        if (!wd_prove(d, want, e)) return false;
        if (!ioctl(d->h, IOCTL_DISK_SET_CACHE_INFORMATION, &c, sizeof c, NULL, 0, NULL))
            return wd_fail(e, "unsupported", "The disk didn't take the setting (Win32 error %lu).", GetLastError());
        if (!ioctl(d->h, IOCTL_DISK_GET_CACHE_INFORMATION, NULL, 0, &c, sizeof c, &got)) return wd_fail(e, "io", "The setting can't be read again.");
        if ((c.WriteCacheEnabled != 0) != set) return wd_fail(e, "unsupported", "The disk kept its setting.");
    }
    *now = c.WriteCacheEnabled != 0;
    return true;
}

/* All that has to be true just before format.com formats the drive with this letter: it is still the partition of the plan on the disk of
 * the plan, and no program has a file open on it. The lock proves the last part; it ends here, because format.com takes its own. */
bool wd_format_ready(WdDisk *d, const WdId *want, const WdPartRef *p, char letter, WdErr *e) {
    if (!wd_prove(d, want, e)) return false;
    if (wd_fixture()) { fixture_note("ready %d %d %c", d->number, p->number, letter); return true; }
    wchar_t name[64], at[64], root[4] = { (wchar_t)letter, L':', L'\\', 0 };
    if (!find_volume(d->number, p->start, p->length, 0, name, e) || !same_volume(name, d->number, p->start, e)) return false;
    if (!GetVolumeNameForVolumeMountPointW(root, at, 64) || _wcsicmp(at, name)) return wd_fail(e, "identity", "The letter doesn't belong to the partition any more. Nothing was written.");
    Locks l = { 0 };
    if (!lock_range(d->number, p->start, p->length, &l, e)) return false;
    unlock_all(&l);
    return wd_prove(d, want, e);
}

/* ---- the state of a disk (disks_care.c) ---------------------------------------------------------------------------------------- */

bool wd_volume_at(WdDisk *d, const WdPartRef *p, wchar_t out[64], WdErr *e) {
    if (wd_fixture()) { out[0] = 0; fixture_note("volume %d %d", d->number, p->number); return true; }
    return find_volume(d->number, p->start, p->length, 0, out, e) && same_volume(out, d->number, p->start, e);
}

/* -1: as it is. A disk that goes offline or read-only gives its volumes back first, so no program loses a write. Windows keeps the state. */
bool wd_state(WdDisk *d, const WdId *want, int offline, int read_only, WdErr *e) {
    SET_DISK_ATTRIBUTES a = { sizeof a, TRUE, { 0 }, 0, 0, { 0 } };
    Locks l = { 0 };
    if (!wd_prove(d, want, e)) return false;
    if (wd_fixture()) { fixture_note("state %d %d %d", d->number, offline, read_only); return true; }
    if (offline >= 0) { a.AttributesMask |= DISK_ATTRIBUTE_OFFLINE; if (offline) a.Attributes |= DISK_ATTRIBUTE_OFFLINE; }
    if (read_only >= 0) { a.AttributesMask |= DISK_ATTRIBUTE_READ_ONLY; if (read_only) a.Attributes |= DISK_ATTRIBUTE_READ_ONLY; }
    if ((offline == 1 || read_only == 1) && !lock_range(d->number, 0, want->size, &l, e)) return false;
    bool ok = wd_prove(d, want, e);
    if (ok && !ioctl(d->h, IOCTL_DISK_SET_DISK_ATTRIBUTES, &a, sizeof a, NULL, 0, NULL)) ok = fail_win(e, "The change of the state", GetLastError());
    unlock_all(&l);
    if (ok) ioctl(d->h, IOCTL_DISK_UPDATE_PROPERTIES, NULL, 0, NULL, 0, NULL);
    return ok;
}
