/* disks.c: the read side of the disk manager on Windows (plat_disks.h, docs/plans/m23-disk-manager.md, section 4).
 *
 * This file never writes. It opens each disk and volume with access 0 (no read, no write), so it needs no administrator
 * rights and it cannot change data. Keep it so.
 *
 * Each disk, each volume and the WMI query run on their own thread with one common time limit. A thread that does not
 * answer keeps its own memory until it ends. A later read waits for that thread and does not start a second one.
 *
 * The win_disks_* functions turn raw bytes into the model. tests/test_plat_disks.c includes this file and tests them. */
#define COBJMACROS
#include "win.h"
#include <winioctl.h>
#include <cfgmgr32.h>
#include <shobjidl.h>
#include <propsys.h>
#include <wbemidl.h>
#include "../plat_disks.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DISKS_WAIT_MS 10000u
#define MIB (1024ull * 1024ull)
#define TIB2 (2ull * 1024ull * 1024ull * MIB)
#define MAX_ENTRIES 4096u
#define MAX_EXTENTS 64

static const GUID IFACE_DISK = { 0x53f56307, 0xb6bf, 0x11d0, { 0x94, 0xf2, 0x00, 0xa0, 0xc9, 0x1e, 0xfb, 0x8b } };
static const GUID IFACE_VOLUME = { 0x53f5630d, 0xb6bf, 0x11d0, { 0x94, 0xf2, 0x00, 0xa0, 0xc9, 0x1e, 0xfb, 0x8b } };

typedef struct WinDiskExtent { int disk; uint64_t start, length; } WinDiskExtent;

/* ---- text ------------------------------------------------------------------------------------------------------ */

/* UTF-16 to UTF-8. A text that does not fit is cut at a character. */
static void utf8_of(const wchar_t *w, int len, char *out, int cap) {
    out[0] = 0;
    while (len > 0) {
        int n = WideCharToMultiByte(CP_UTF8, 0, w, len, out, cap - 1, NULL, NULL);
        if (n > 0) { out[n] = 0; return; }
        len--;
    }
}

static bool is_space(wchar_t c) {
    return c == L' ' || (c >= 9 && c <= 13) || c == 0x85 || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A)
        || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}

/* A string of a STORAGE_DEVICE_DESCRIPTOR. The engine disk-manage reads the same bytes in this way: up to the NUL,
 * as UTF-8 with replacement, without control characters, trimmed. Do not change it: the two texts must be equal. */
static void descriptor_text(const uint8_t *b, size_t len, uint32_t off, char *out, int cap) {
    out[0] = 0;
    if (off == 0 || off >= len) return;
    size_t n = 0;
    while (off + n < len && b[off + n]) n++;
    wchar_t w[256];
    if (n > 256) n = 256;
    int wn = n ? MultiByteToWideChar(CP_UTF8, 0, (const char *)b + off, (int)n, w, 256) : 0;
    int k = 0;
    for (int i = 0; i < wn; i++)
        if (!(w[i] < 0x20 || (w[i] >= 0x7F && w[i] <= 0x9F))) w[k++] = w[i];
    int s = 0;
    while (s < k && is_space(w[s])) s++;
    while (k > s && is_space(w[k - 1])) k--;
    utf8_of(w + s, k - s, out, cap);
}

static void guid_text(const GUID *g, char out[40]) {
    snprintf(out, 40, "%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x", (unsigned long)g->Data1, g->Data2, g->Data3,
             g->Data4[0], g->Data4[1], g->Data4[2], g->Data4[3], g->Data4[4], g->Data4[5], g->Data4[6], g->Data4[7]);
}

/* ---- pure parsers ---------------------------------------------------------------------------------------------- */

static void health_clear(DiskHealth *h) {
    memset(h, 0, sizeof *h);
    h->celsius = h->wear_percent = -1;
    h->hours = h->bad_sectors = h->media_errors = h->unsafe_stops = h->bytes_written = -1;
}

/* Model, serial number, bus and "removable" from a STORAGE_DEVICE_DESCRIPTOR. A Storage Space becomes DISK_OTHER. */
bool win_disks_parse_descriptor(const uint8_t *b, size_t len, DiskInfo *d, bool *spaces) {
    STORAGE_DEVICE_DESCRIPTOR h;
    size_t head = offsetof(STORAGE_DEVICE_DESCRIPTOR, RawPropertiesLength);
    if (len < head) return false;
    memcpy(&h, b, head);
    if (h.Size < head) return false;
    if (h.Size < len) len = h.Size;
    char vendor[64], product[128];
    descriptor_text(b, len, h.VendorIdOffset, vendor, sizeof vendor);
    descriptor_text(b, len, h.ProductIdOffset, product, sizeof product);
    if (vendor[0] || product[0])
        snprintf(d->model, sizeof d->model, "%s%s%s", vendor, vendor[0] && product[0] ? " " : "", product);
    descriptor_text(b, len, h.SerialNumberOffset, d->serial, sizeof d->serial);
    *spaces = false;
    switch ((int)h.BusType) {
    case 2: case 3: case 11: d->bus = DISK_BUS_SATA; break;       /* ATAPI, ATA, SATA */
    case 7: d->bus = DISK_BUS_USB; break;
    case 12: case 13: d->bus = DISK_BUS_SD; break;                /* SD, MMC */
    case 14: case 15: d->bus = DISK_BUS_VIRTUAL; break;
    case 17: d->bus = DISK_BUS_NVME; break;
    case 16: d->bus = DISK_BUS_OTHER; *spaces = true; break;
    default: d->bus = DISK_BUS_OTHER; break;
    }
    d->removable = h.RemovableMedia || d->bus == DISK_BUS_USB || d->bus == DISK_BUS_SD;
    return true;
}

static DiskPartKind gpt_kind(const char *type, bool *other_disk) {
    static const struct { const char *guid; DiskPartKind kind; bool other; } t[] = {
        { "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7", DISK_PART_DATA, false },       /* basic data */
        { "0fc63daf-8483-4772-8e79-3d69d8477de4", DISK_PART_DATA, false },       /* Linux data */
        { "e6d6d379-f507-44c2-a23c-238f2a3df928", DISK_PART_OTHER, false },      /* Linux LVM */
        { "7c3457ef-0000-11aa-aa11-00306543ecac", DISK_PART_DATA, false },       /* APFS */
        { "48465300-0000-11aa-aa11-00306543ecac", DISK_PART_DATA, false },       /* HFS+ */
        { "c12a7328-f81f-11d2-ba4b-00a0c93ec93b", DISK_PART_EFI, false },
        { "e3c9e316-0b5c-4db8-817d-f92df00215ae", DISK_PART_MSR, false },
        { "de94bba4-06d1-4d40-a16a-bfd50179d6ac", DISK_PART_RECOVERY, false },
        { "0657fd6d-a4ab-43c4-84e5-0933c84b4f4f", DISK_PART_SWAP, false },
        { "7061726d-6f76-4500-8000-6d6f76696e67", DISK_PART_MOVING, false },     /* disk-manage, during a move */
        { "5808c8aa-7e8f-42e0-85d2-e1e90434cfb3", DISK_PART_OTHER, true },       /* dynamic disk metadata */
        { "af9b60a0-1431-4f62-bc68-3311714a69ad", DISK_PART_OTHER, true },       /* dynamic disk data */
        { "e75caf8f-f680-4cee-afa3-b001e56efc2d", DISK_PART_OTHER, true },       /* Storage Spaces */
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
        if (!strcmp(type, t[i].guid)) { if (t[i].other) *other_disk = true; return t[i].kind; }
    return DISK_PART_OTHER;
}

static DiskPartKind mbr_kind(uint8_t type, bool *other_disk) {
    switch (type) {
    case 0x01: case 0x04: case 0x06: case 0x07: case 0x0B: case 0x0C: case 0x0E: case 0x83: return DISK_PART_DATA;
    case 0x27: return DISK_PART_RECOVERY;
    case 0x82: return DISK_PART_SWAP;
    case 0xEF: return DISK_PART_EFI;
    case 0x42: case 0xE7: case 0xEE: *other_disk = true; return DISK_PART_OTHER;   /* dynamic, Spaces, protective */
    default: return DISK_PART_OTHER;
    }
}

static int by_start(const void *a, const void *b) {
    uint64_t x = ((const DiskPartInfo *)a)->start, y = ((const DiskPartInfo *)b)->start;
    return x < y ? -1 : x > y;
}

/* Style, GUID, partitions and usable range from a DRIVE_LAYOUT_INFORMATION_EX. d->size must be set (0: not known).
 * active (can be NULL) gets one bit for each of the first 64 partitions that has the MBR active flag.
 * false: the bytes are not a layout that can be true. Then d has no partitions and its style is DISK_OTHER. */
bool win_disks_parse_layout(const uint8_t *b, size_t len, DiskInfo *d, uint64_t *active) {
    const size_t head = offsetof(DRIVE_LAYOUT_INFORMATION_EX, PartitionEntry);
    DRIVE_LAYOUT_INFORMATION_EX h;
    free(d->parts);
    d->parts = NULL;
    d->n_parts = 0;
    d->guid[0] = 0;
    d->usable_start = d->usable_end = 0;
    d->style = DISK_OTHER;
    if (active) *active = 0;
    if (len < head) return false;
    memcpy(&h, b, head);
    uint32_t count = h.PartitionCount;
    if (count > MAX_ENTRIES || count > (len - head) / sizeof(PARTITION_INFORMATION_EX)) return false;

    DiskStyle style;
    uint64_t lo = MIB, hi = d->size;
    if (h.PartitionStyle == PARTITION_STYLE_GPT) {
        style = DISK_GPT;
        guid_text(&h.Gpt.DiskId, d->guid);
        uint64_t first = (uint64_t)h.Gpt.StartingUsableOffset.QuadPart, span = (uint64_t)h.Gpt.UsableLength.QuadPart;
        if (span > UINT64_MAX - first) return false;
        lo = first;
        hi = first + span;
        if (d->size && hi > d->size) return false;
    } else if (h.PartitionStyle == PARTITION_STYLE_MBR && !count && !h.Mbr.Signature) {
        style = DISK_BLANK;                          /* Windows calls a disk without a table MBR here, and "RAW" in its other interfaces */
    } else if (h.PartitionStyle == PARTITION_STYLE_MBR) {
        style = DISK_MBR;
        if (hi > TIB2) hi = TIB2;
    } else if (h.PartitionStyle == PARTITION_STYLE_RAW) {
        style = DISK_BLANK;
        count = 0;
    } else {
        return false;
    }

    DiskPartInfo *p = count ? calloc(count, sizeof *p) : NULL;
    if (count && !p) return false;
    int n = 0;
    bool other = false;
    uint64_t ext_lo = 0, ext_hi = 0, act = 0;
    for (uint32_t i = 0; i < count; i++) {
        PARTITION_INFORMATION_EX e;
        memcpy(&e, b + head + i * sizeof e, sizeof e);
        uint64_t start = (uint64_t)e.StartingOffset.QuadPart, length = (uint64_t)e.PartitionLength.QuadPart;
        if (!length) continue;
        if (length > UINT64_MAX - start || (d->size && start + length > d->size)) { free(p); return false; }
        DiskPartInfo *q = &p[n];
        memset(q, 0, sizeof *q);
        q->number = (int)e.PartitionNumber;
        q->start = start;
        q->length = length;
        if (style == DISK_GPT) {
            static const GUID none = { 0 };
            if (!memcmp(&e.Gpt.PartitionType, &none, sizeof none)) continue;
            guid_text(&e.Gpt.PartitionType, q->type);
            guid_text(&e.Gpt.PartitionId, q->guid);
            q->kind = gpt_kind(q->type, &other);
            int nl = 0;
            while (nl < 36 && e.Gpt.Name[nl]) nl++;
            utf8_of(e.Gpt.Name, nl, q->name, sizeof q->name);
        } else {
            uint8_t t = e.Mbr.PartitionType;
            if (!t) continue;
            if (t == 0x05 || t == 0x0F || t == 0x85) {          /* a container, or a link inside it */
                if (i < 4 && !ext_hi) { ext_lo = start; ext_hi = start + length; }
                continue;
            }
            snprintf(q->type, sizeof q->type, "0x%02x", t);
            q->kind = mbr_kind(t, &other);
            /* start 0: a volume without a partition table, as on many USB sticks. Windows shows it as MBR with one partition, and so does Conqueror. */
            if (e.Mbr.BootIndicator && n < 64) act |= 1ull << n;
        }
        n++;
    }
    for (int i = 0; i < n; i++)
        if (style == DISK_MBR && ext_hi && p[i].start > ext_lo && p[i].start < ext_hi) p[i].logical = true;

    /* the bits of the active flag follow their partition through the sort: number is not a safe key, start is */
    uint64_t act_start[64];
    int n_act = 0;
    for (int i = 0; i < n && i < 64; i++) if (act & (1ull << i)) act_start[n_act++] = p[i].start;
    if (n) qsort(p, (size_t)n, sizeof *p, by_start);
    for (int i = 1; i < n; i++)
        if (p[i].start < p[i - 1].start + p[i - 1].length) { free(p); return false; }
    if (active)
        for (int i = 0; i < n && i < 64; i++)
            for (int k = 0; k < n_act; k++) if (p[i].start == act_start[k]) *active |= 1ull << i;

    if (lo > hi) lo = hi;
    d->style = other ? DISK_OTHER : style;
    d->usable_start = lo;
    d->usable_end = hi;
    d->parts = p;
    d->n_parts = n;
    return true;
}

static int64_t le128(const uint8_t *p) {   /* clamps to INT64_MAX */
    for (int i = 8; i < 16; i++) if (p[i]) return INT64_MAX;
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = v << 8 | p[i];
    return v > INT64_MAX ? INT64_MAX : (int64_t)v;
}

/* The NVMe SMART / health log (log page 2, 512 bytes). false: the bytes are not a log. */
bool win_disks_parse_nvme(const uint8_t *log, size_t len, DiskHealth *h) {
    if (len < 512) return false;
    bool any = false;
    for (int i = 0; i < 512 && !any; i++) any = log[i] != 0;
    if (!any) return false;
    health_clear(h);
    h->detailed = true;
    uint8_t warn = log[0], spare = log[3], threshold = log[4], used = log[5];
    int kelvin = log[1] | log[2] << 8;
    if (kelvin >= 200 && kelvin <= 500) h->celsius = kelvin - 273;
    h->wear_percent = used;
    h->hours = le128(log + 128);
    h->unsafe_stops = le128(log + 144);
    h->media_errors = le128(log + 160);
    int64_t units = le128(log + 48);
    h->bytes_written = units > INT64_MAX / 512000 ? INT64_MAX : units * 512000;

    h->level = DISK_HEALTH_GOOD;
    const char *why = NULL;
    if (warn & 0x08) why = "The disk changed to read only.";
    else if (warn & 0x04) why = "The disk reports that it is not reliable.";
    else if (warn & 0x10) why = "The backup of the disk cache failed.";
    else if ((warn & 0x01) || (threshold <= 100 && spare < threshold)) why = "The disk has too little spare space.";
    if (why) {
        h->level = DISK_HEALTH_FAILING;
    } else {
        if (warn & 0x02) why = "The temperature of the disk is out of its range.";
        else if (warn & 0x20) why = "A memory region of the disk changed to read only.";
        else if (h->media_errors > 0) why = "The disk had media errors.";
        else if (used >= 100) why = "The disk is past its planned life.";
        else if (used >= 90) why = "The disk is near the end of its planned life.";
        if (why) h->level = DISK_HEALTH_WATCH;
    }
    if (why) snprintf(h->reason, sizeof h->reason, "%s", why);
    return true;
}

/* Joins the level of Windows (-1: not known, else MSFT_PhysicalDisk.HealthStatus) with what the disk said. */
void win_disks_apply_status(DiskInfo *d, int status) {
    DiskHealth *h = &d->health;
    DiskLevel level = status == 0 ? DISK_HEALTH_GOOD : status == 1 ? DISK_HEALTH_WATCH
                    : status == 2 ? DISK_HEALTH_FAILING : DISK_HEALTH_NONE;
    if (level > h->level) {
        h->level = level;
        if (level == DISK_HEALTH_WATCH) snprintf(h->reason, sizeof h->reason, "Windows reports a warning for this disk.");
        if (level == DISK_HEALTH_FAILING) snprintf(h->reason, sizeof h->reason, "Windows reports that this disk is unhealthy.");
    }
    h->needs_admin = !h->detailed && d->bus != DISK_BUS_VIRTUAL;
}

static bool on_extent(const DiskInfo *d, const DiskPartInfo *p, const WinDiskExtent *e, int n) {
    for (int i = 0; i < n; i++)
        if (e[i].disk == d->number && e[i].start < p->start + p->length && p->start < e[i].start + e[i].length) return true;
    return false;
}

/* Sets "system" from the extents of the Windows volume and of the partition that Windows started from. A count below 0
 * means "not known": then this marks more, never less. active[i] has the MBR active bits of disks[i] (can be NULL). */
void win_disks_mark_system(DiskInfo *disks, int n, const uint64_t *active,
                           const WinDiskExtent *win, int n_win, const WinDiskExtent *boot, int n_boot) {
    for (int i = 0; i < n; i++) {
        DiskInfo *d = &disks[i];
        for (int k = 0; k < n_win; k++) if (win[k].disk == d->number) d->system = true;
        for (int k = 0; k < n_boot; k++) if (boot[k].disk == d->number) d->system = true;
        if (n_win < 0) d->system = true;
        for (int j = 0; j < d->n_parts; j++) {
            DiskPartInfo *p = &d->parts[j];
            if (n_win < 0 || on_extent(d, p, win, n_win) || on_extent(d, p, boot, n_boot)) p->system = true;
            if (n_boot < 0 && (p->kind == DISK_PART_EFI || (active && j < 64 && (active[i] >> j & 1)))) p->system = true;
            if (p->system) d->system = true;
        }
    }
}

/* ---- threads with a time limit --------------------------------------------------------------------------------- */

typedef struct DiskVolume {
    bool present;                  /* it has a place on a disk */
    int n_ext;
    WinDiskExtent ext[MAX_EXTENTS];
    char label[128], fs[24], mount[260];
    uint64_t used, free;
    bool has_space, encrypted, locked;
} DiskVolume;

typedef struct DiskTask DiskTask;
struct DiskTask {
    DiskTask *next;
    volatile LONG refs;
    HANDLE done;
    void (*run)(DiskTask *);
    wchar_t *key;                  /* the interface path, the volume name or "wmi" */
    volatile LONG number;          /* a disk: its number as soon as it is known, else -1 */
    DiskInfo disk;                 /* the result of the thread: read it only after "done" */
    uint64_t active;
    DiskVolume volume;
    int status[128];               /* WMI HealthStatus by disk number, -1: not known */
};

static SRWLOCK task_lock = SRWLOCK_INIT;
static DiskTask *task_list;        /* the threads that still run */

void win_disks_task_release(DiskTask *t) {
    if (InterlockedDecrement(&t->refs)) return;
    if (t->done) CloseHandle(t->done);
    free(t->disk.parts);
    free(t->key);
    free(t);
}

static DWORD WINAPI task_main(void *arg) {
    DiskTask *t = arg;
    SetThreadErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX, NULL);
    t->run(t);
    AcquireSRWLockExclusive(&task_lock);
    for (DiskTask **p = &task_list; *p; p = &(*p)->next)
        if (*p == t) { *p = t->next; break; }
    ReleaseSRWLockExclusive(&task_lock);
    SetEvent(t->done);
    win_disks_task_release(t);
    return 0;
}

/* The task for a key: the one that still runs, else a new thread. The caller releases it. NULL: no memory or no thread. */
DiskTask *win_disks_task_start(const wchar_t *key, void (*run)(DiskTask *)) {
    AcquireSRWLockExclusive(&task_lock);
    DiskTask *t;
    for (t = task_list; t; t = t->next)
        if (t->run == run && !wcscmp(t->key, key)) { InterlockedIncrement(&t->refs); break; }
    if (!t && (t = calloc(1, sizeof *t)) != NULL) {
        t->refs = 2;
        t->run = run;
        t->number = -1;
        t->key = _wcsdup(key);
        t->done = CreateEventW(NULL, TRUE, FALSE, NULL);
        HANDLE th = NULL;
        if (t->key && t->done) th = CreateThread(NULL, 0, task_main, t, 0, NULL);
        if (th) {
            CloseHandle(th);
            t->next = task_list;
            task_list = t;
        } else {
            t->refs = 1;
            win_disks_task_release(t);
            t = NULL;
        }
    }
    ReleaseSRWLockExclusive(&task_lock);
    return t;
}

bool win_disks_task_wait(DiskTask *t, uint64_t deadline) {
    uint64_t now = GetTickCount64();
    return WaitForSingleObject(t->done, now < deadline ? (DWORD)(deadline - now) : 0) == WAIT_OBJECT_0;
}

/* ---- one disk -------------------------------------------------------------------------------------------------- */

static HANDLE open_no_access(const wchar_t *path) {
    return CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
}

static bool query(HANDLE h, DWORD code, const void *in, DWORD in_len, void *out, DWORD out_len, DWORD *got) {
    DWORD n = 0;
    if (!DeviceIoControl(h, code, (void *)in, in_len, out, out_len, &n, NULL)) return false;
    if (got) *got = n;
    return true;
}

static void read_nvme(HANDLE h, DiskHealth *out) {
    const size_t head = offsetof(STORAGE_PROPERTY_QUERY, AdditionalParameters);
    union {
        uint64_t align;
        uint8_t b[offsetof(STORAGE_PROPERTY_QUERY, AdditionalParameters) + sizeof(STORAGE_PROTOCOL_SPECIFIC_DATA) + 512];
    } u;
    memset(&u, 0, sizeof u);
    STORAGE_PROPERTY_QUERY *q = (STORAGE_PROPERTY_QUERY *)u.b;
    q->PropertyId = StorageDeviceProtocolSpecificProperty;
    q->QueryType = PropertyStandardQuery;
    STORAGE_PROTOCOL_SPECIFIC_DATA *s = (STORAGE_PROTOCOL_SPECIFIC_DATA *)(u.b + head);
    s->ProtocolType = ProtocolTypeNvme;
    s->DataType = NVMeDataTypeLogPage;
    s->ProtocolDataRequestValue = 2;                  /* SMART / health information */
    s->ProtocolDataOffset = sizeof *s;
    s->ProtocolDataLength = 512;
    DWORD got = 0;
    if (!query(h, IOCTL_STORAGE_QUERY_PROPERTY, u.b, sizeof u.b, u.b, sizeof u.b, &got)) return;
    /* the answer is a STORAGE_PROTOCOL_DATA_DESCRIPTOR: two DWORDs, then the same structure */
    STORAGE_PROTOCOL_SPECIFIC_DATA r;
    if (got < 8 + sizeof r) return;
    memcpy(&r, u.b + 8, sizeof r);
    size_t at = 8 + (size_t)r.ProtocolDataOffset;
    if (r.ProtocolDataLength < 512 || at > got || got - at < 512) return;
    DiskHealth parsed;
    if (win_disks_parse_nvme(u.b + at, 512, &parsed)) *out = parsed;
}

static void disk_read(DiskTask *t) {
    DiskInfo *d = &t->disk;
    d->number = -1;
    health_clear(&d->health);
    HANDLE h = open_no_access(t->key);
    if (h == INVALID_HANDLE_VALUE) { d->error = GetLastError(); d->style = DISK_OTHER; return; }

    STORAGE_DEVICE_NUMBER num;
    if (query(h, IOCTL_STORAGE_GET_DEVICE_NUMBER, NULL, 0, &num, sizeof num, NULL)) {
        d->number = (int)num.DeviceNumber;
        InterlockedExchange(&t->number, d->number);
        snprintf(d->path, sizeof d->path, "\\\\.\\PhysicalDrive%d", d->number);
    } else {
        d->error = GetLastError();
    }

    STORAGE_PROPERTY_QUERY q = { StorageDeviceProperty, PropertyStandardQuery, { 0 } };
    uint8_t desc[1024];
    DWORD got = 0;
    bool spaces = false;
    if (query(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, desc, sizeof desc, &got))
        win_disks_parse_descriptor(desc, got, d, &spaces);

    q.PropertyId = StorageAccessAlignmentProperty;
    STORAGE_ACCESS_ALIGNMENT_DESCRIPTOR al = { 0 };
    if (query(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, &al, sizeof al, &got) && got >= sizeof al)
        d->physical_sector = al.BytesPerPhysicalSector;

    union { DISK_GEOMETRY_EX g; uint8_t b[256]; } geo;
    if (query(h, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, NULL, 0, &geo, sizeof geo, NULL)) {
        d->size = (uint64_t)geo.g.DiskSize.QuadPart;
        d->sector = geo.g.Geometry.BytesPerSector;
    } else if (!d->error) {
        d->error = GetLastError();                    /* a card reader without a card: not ready */
    }
    if (!d->physical_sector) d->physical_sector = d->sector;

    GET_DISK_ATTRIBUTES at = { 0 };
    if (query(h, IOCTL_DISK_GET_DISK_ATTRIBUTES, NULL, 0, &at, sizeof at, NULL)) {
        d->offline = (at.Attributes & DISK_ATTRIBUTE_OFFLINE) != 0;
        d->read_only = (at.Attributes & DISK_ATTRIBUTE_READ_ONLY) != 0;
    }
    if (!query(h, IOCTL_DISK_IS_WRITABLE, NULL, 0, NULL, 0, NULL) && GetLastError() == ERROR_WRITE_PROTECT)
        d->read_only = true;                          /* a lock switch on the media */

    if (!d->error) {
        DWORD cap = 16 * 1024;
        for (;;) {
            uint8_t *buf = malloc(cap);
            if (!buf) { d->error = ERROR_NOT_ENOUGH_MEMORY; break; }
            if (query(h, IOCTL_DISK_GET_DRIVE_LAYOUT_EX, NULL, 0, buf, cap, &got)) {
                if (!win_disks_parse_layout(buf, got, d, &t->active)) d->error = ERROR_INVALID_DATA;
                free(buf);
                break;
            }
            DWORD e = GetLastError();
            free(buf);
            if ((e != ERROR_INSUFFICIENT_BUFFER && e != ERROR_MORE_DATA) || cap >= 1024 * 1024) { d->error = e; break; }
            cap *= 2;
        }
    }
    if (spaces) d->style = DISK_OTHER;
    if (d->error) d->style = DISK_OTHER;              /* a disk that cannot be read must not look blank */
    if (d->bus == DISK_BUS_NVME || d->bus == DISK_BUS_OTHER) read_nvme(h, &d->health);
    CloseHandle(h);
}

/* ---- one volume ------------------------------------------------------------------------------------------------ */

/* System.Volume.BitLockerProtection needs no administrator rights: 1 on, 2 off, 3 and 4 in change, 5 suspended,
 * 6 locked. 0: not known. */
static int bitlocker_state(const wchar_t *root) {
    int state = 0;
    HRESULT co = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    PROPERTYKEY key;
    IShellItem2 *item = NULL;
    if (SUCCEEDED(PSGetPropertyKeyFromName(L"System.Volume.BitLockerProtection", &key))
        && SUCCEEDED(SHCreateItemFromParsingName(root, NULL, &IID_IShellItem2, (void **)&item))) {
        int v = 0;
        if (SUCCEEDED(IShellItem2_GetInt32(item, &key, &v))) state = v;
        IShellItem2_Release(item);
    }
    if (SUCCEEDED(co)) CoUninitialize();
    return state;
}

/* t->key is "\\?\Volume{guid}\". */
static void volume_read(DiskTask *t) {
    DiskVolume *v = &t->volume;
    wchar_t dev[64];
    size_t len = wcslen(t->key);
    if (len < 2 || len >= 64) return;
    wcscpy(dev, t->key);
    dev[len - 1] = 0;                                 /* the volume device has no separator at its end */
    HANDLE h = open_no_access(dev);
    if (h == INVALID_HANDLE_VALUE) return;
    union { VOLUME_DISK_EXTENTS x; uint8_t b[sizeof(VOLUME_DISK_EXTENTS) + MAX_EXTENTS * sizeof(DISK_EXTENT)]; } u;
    /* A CD drive or a card reader without a card has no extents. Then the volume is not touched again. */
    bool ok = query(h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, NULL, 0, &u, sizeof u, NULL);
    CloseHandle(h);
    if (!ok) return;
    for (DWORD i = 0; i < u.x.NumberOfDiskExtents && i < MAX_EXTENTS; i++) {
        v->ext[v->n_ext].disk = (int)u.x.Extents[i].DiskNumber;
        v->ext[v->n_ext].start = (uint64_t)u.x.Extents[i].StartingOffset.QuadPart;
        v->ext[v->n_ext].length = (uint64_t)u.x.Extents[i].ExtentLength.QuadPart;
        v->n_ext++;
    }
    v->present = v->n_ext > 0;
    if (!v->present) return;

    wchar_t paths[1024], root[4] = { 0 };
    DWORD got = 0;
    if (GetVolumePathNamesForVolumeNameW(t->key, paths, 1024, &got) && paths[0]) {
        const wchar_t *pick = paths;
        for (const wchar_t *p = paths; *p; p += wcslen(p) + 1)
            if (wcslen(p) == 3 && p[1] == L':') { pick = p; wcscpy(root, p); break; }
        int n = (int)wcslen(pick);
        if (n && pick[n - 1] == L'\\') n--;
        utf8_of(pick, n, v->mount, sizeof v->mount);
    }

    int bl = root[0] ? bitlocker_state(root) : 0;
    v->encrypted = bl == 1 || bl == 3 || bl == 4 || bl == 5 || bl == 6;
    v->locked = bl == 6;

    wchar_t label[MAX_PATH + 1] = { 0 }, fs[MAX_PATH + 1] = { 0 };
    if (GetVolumeInformationW(t->key, label, MAX_PATH + 1, NULL, NULL, NULL, fs, MAX_PATH + 1)) {
        utf8_of(label, (int)wcslen(label), v->label, sizeof v->label);
        utf8_of(fs, (int)wcslen(fs), v->fs, sizeof v->fs);
    } else if (GetLastError() == (DWORD)0x80310000) { /* FVE_E_LOCKED_VOLUME */
        v->encrypted = v->locked = true;
    }
    ULARGE_INTEGER avail, total, unused;
    if (!v->locked) {
        if (GetDiskFreeSpaceExW(t->key, &avail, &total, &unused) && unused.QuadPart <= total.QuadPart) {
            v->used = total.QuadPart - unused.QuadPart;
            v->free = unused.QuadPart;
            v->has_space = true;
        } else if (GetLastError() == (DWORD)0x80310000) {
            v->encrypted = v->locked = true;
        }
    }
}

/* ---- the health status of Windows ------------------------------------------------------------------------------ */

static void wmi_read(DiskTask *t) {
    for (int i = 0; i < 128; i++) t->status[i] = -1;
    HRESULT co = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    IWbemLocator *loc = NULL;
    IWbemServices *svc = NULL;
    IEnumWbemClassObject *en = NULL;
    BSTR ns = SysAllocString(L"ROOT\\Microsoft\\Windows\\Storage");
    BSTR wql = SysAllocString(L"WQL");
    BSTR text = SysAllocString(L"SELECT DeviceId, HealthStatus FROM MSFT_PhysicalDisk");
    if (ns && wql && text
        && SUCCEEDED(CoCreateInstance(&CLSID_WbemLocator, NULL, CLSCTX_INPROC_SERVER, &IID_IWbemLocator, (void **)&loc))
        && SUCCEEDED(IWbemLocator_ConnectServer(loc, ns, NULL, NULL, NULL, WBEM_FLAG_CONNECT_USE_MAX_WAIT, NULL, NULL,
                                                &svc))
        && SUCCEEDED(CoSetProxyBlanket((IUnknown *)svc, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, NULL,
                                       RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, NULL, EOAC_NONE))
        && SUCCEEDED(IWbemServices_ExecQuery(svc, wql, text, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY,
                                             NULL, &en))) {
        for (;;) {
            IWbemClassObject *o = NULL;
            ULONG n = 0;
            if (FAILED(IEnumWbemClassObject_Next(en, (long)DISKS_WAIT_MS, 1, &o, &n)) || !n) break;
            VARIANT id, hs;
            VariantInit(&id);
            VariantInit(&hs);
            if (SUCCEEDED(IWbemClassObject_Get(o, L"DeviceId", 0, &id, NULL, NULL))
                && SUCCEEDED(IWbemClassObject_Get(o, L"HealthStatus", 0, &hs, NULL, NULL))
                && id.vt == VT_BSTR && id.bstrVal && id.bstrVal[0] >= L'0' && id.bstrVal[0] <= L'9'
                && SUCCEEDED(VariantChangeType(&hs, &hs, 0, VT_I4))) {
                long num = wcstol(id.bstrVal, NULL, 10);
                if (num >= 0 && num < 128) t->status[num] = hs.lVal;
            }
            VariantClear(&id);
            VariantClear(&hs);
            IWbemClassObject_Release(o);
        }
    }
    if (en) IEnumWbemClassObject_Release(en);
    if (svc) IWbemServices_Release(svc);
    if (loc) IWbemLocator_Release(loc);
    SysFreeString(ns);
    SysFreeString(wql);
    SysFreeString(text);
    if (SUCCEEDED(co)) CoUninitialize();
}

/* ---- the list -------------------------------------------------------------------------------------------------- */

/* The interface paths of the disks, as a list of texts that ends with an empty text. */
static wchar_t *disk_interfaces(void) {
    for (int tries = 0; tries < 4; tries++) {
        ULONG len = 0;
        if (CM_Get_Device_Interface_List_SizeW(&len, (GUID *)&IFACE_DISK, NULL, CM_GET_DEVICE_INTERFACE_LIST_PRESENT)
            != CR_SUCCESS || !len) return NULL;
        wchar_t *list = calloc(len + 1, sizeof *list);
        if (!list) return NULL;
        CONFIGRET r = CM_Get_Device_Interface_ListW((GUID *)&IFACE_DISK, NULL, list, len,
                                                    CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
        if (r == CR_SUCCESS) return list;
        free(list);
        if (r != CR_BUFFER_SMALL) return NULL;
    }
    return NULL;
}

/* The name that Windows keeps for the device. It does not ask the disk, so a disk that hangs still has a name. */
static void device_name(const wchar_t *iface, char *out, int cap) {
    static const DEVPROPKEY instance_id = {
        { 0x78c34fc8, 0x104a, 0x4aca, { 0x9e, 0xa4, 0x52, 0x4d, 0x52, 0x99, 0x6e, 0x57 } }, 256 };
    wchar_t id[MAX_DEVICE_ID_LEN + 1] = { 0 }, name[256] = { 0 };
    ULONG size = sizeof id - sizeof id[0];
    DEVPROPTYPE type;
    DEVINST dev;
    if (CM_Get_Device_Interface_PropertyW(iface, &instance_id, &type, (PBYTE)id, &size, 0) != CR_SUCCESS) return;
    if (CM_Locate_DevNodeW(&dev, id, CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS) return;
    size = sizeof name - sizeof name[0];
    if (CM_Get_DevNode_Registry_PropertyW(dev, CM_DRP_FRIENDLYNAME, NULL, name, &size, 0) != CR_SUCCESS) return;
    utf8_of(name, (int)wcslen(name), out, cap);
}

/* The volume names of Windows and of the partition that it started from. An empty text: not known. */
static void system_volumes(wchar_t win[64], wchar_t boot_device[260]) {
    wchar_t dir[MAX_PATH], mount[MAX_PATH];
    win[0] = boot_device[0] = 0;
    if (GetSystemWindowsDirectoryW(dir, MAX_PATH) && GetVolumePathNameW(dir, mount, MAX_PATH)
        && !GetVolumeNameForVolumeMountPointW(mount, win, 64)) win[0] = 0;
    DWORD size = 259 * sizeof(wchar_t);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\Setup", L"SystemPartition", RRF_RT_REG_SZ, NULL, boot_device, &size)
        != ERROR_SUCCESS) boot_device[0] = 0;
}

/* "\\?\Volume{guid}\" is the device "\Device\HarddiskVolumeN". */
static bool is_device(const wchar_t *volume, const wchar_t *device) {
    wchar_t name[64], target[260];
    size_t len = wcslen(volume);
    if (!device[0] || len < 6 || len >= 64) return false;
    wcscpy(name, volume + 4);
    name[len - 5] = 0;
    return QueryDosDeviceW(name, target, 260) && !_wcsicmp(target, device);
}

typedef struct VolumeTask { DiskTask *task; bool is_windows, is_boot; } VolumeTask;

static void fill_volumes(DiskInfo *disks, int n, const DiskVolume *v) {
    for (int i = 0; i < n; i++) {
        DiskInfo *d = &disks[i];
        for (int k = 0; k < v->n_ext; k++) {
            if (v->ext[k].disk != d->number) continue;
            if (d->style == DISK_BLANK) {    /* a volume on a disk "without" partitions */
                d->style = DISK_OTHER;
                d->raw_volume = v->n_ext == 1 && !v->ext[k].start && !v->locked && !v->encrypted && (!v->fs[0] || !strcmp(v->fs, "RAW"));
            }
            if (v->n_ext != 1) continue;                         /* spanned: its numbers are not for one partition */
            for (int j = 0; j < d->n_parts; j++) {
                DiskPartInfo *p = &d->parts[j];
                if (p->start != v->ext[k].start) continue;
                memcpy(p->label, v->label, sizeof p->label);
                memcpy(p->fs, v->fs, sizeof p->fs);
                memcpy(p->mount, v->mount, sizeof p->mount);
                p->used = v->used;
                p->free = v->free;
                p->has_space = v->has_space;
                p->encrypted = v->encrypted;
                p->locked = v->locked;
            }
        }
    }
}

static int by_number(const void *a, const void *b) {
    unsigned x = (unsigned)((const DiskInfo *)a)->number, y = (unsigned)((const DiskInfo *)b)->number;
    return x < y ? -1 : x > y;                                   /* -1 (not known) is last */
}

static void watch_start(void);

DiskList *plat_disks_read(uint32_t *err) {
    watch_start();
    if (err) *err = 0;
    wchar_t *ifaces = disk_interfaces();
    int n = 0;
    for (const wchar_t *p = ifaces; p && *p; p += wcslen(p) + 1) n++;
    DiskList *list = n ? calloc(1, sizeof *list) : NULL;
    DiskInfo *disks = list ? calloc((size_t)n, sizeof *disks) : NULL;
    DiskTask **tasks = disks ? calloc((size_t)n, sizeof *tasks) : NULL;
    uint64_t *active = tasks ? calloc((size_t)n, sizeof *active) : NULL;
    if (!active) {
        if (err) *err = n ? ERROR_NOT_ENOUGH_MEMORY : ERROR_FILE_NOT_FOUND;
        free(tasks);
        free(disks);
        free(list);
        free(ifaces);
        return NULL;
    }
    uint64_t deadline = GetTickCount64() + DISKS_WAIT_MS;

    int i = 0;
    for (const wchar_t *p = ifaces; *p && i < n; p += wcslen(p) + 1) tasks[i++] = win_disks_task_start(p, disk_read);
    DiskTask *wmi = win_disks_task_start(L"wmi", wmi_read);

    wchar_t win_volume[64], boot_device[260];
    system_volumes(win_volume, boot_device);
    VolumeTask *vols = NULL;
    int n_vols = 0, cap = 0;
    wchar_t name[64];
    HANDLE find = FindFirstVolumeW(name, 64);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (n_vols == cap) {
                VolumeTask *more = realloc(vols, (size_t)(cap + 32) * sizeof *vols);
                if (!more) break;
                vols = more;
                cap += 32;
            }
            vols[n_vols].task = win_disks_task_start(name, volume_read);
            vols[n_vols].is_windows = win_volume[0] && !_wcsicmp(name, win_volume);
            vols[n_vols].is_boot = is_device(name, boot_device);
            n_vols++;
        } while (FindNextVolumeW(find, name, 64));
        FindVolumeClose(find);
    }

    i = 0;
    for (const wchar_t *p = ifaces; *p && i < n; p += wcslen(p) + 1, i++) {
        DiskInfo *d = &disks[i];
        DiskTask *t = tasks[i];
        bool done = t && win_disks_task_wait(t, deadline);
        if (done) {
            *d = t->disk;
            d->parts = NULL;
            if (t->disk.n_parts) {
                d->parts = malloc((size_t)t->disk.n_parts * sizeof *d->parts);
                if (d->parts) memcpy(d->parts, t->disk.parts, (size_t)t->disk.n_parts * sizeof *d->parts);
                else { d->n_parts = 0; d->error = ERROR_NOT_ENOUGH_MEMORY; }
            }
            active[i] = t->active;
        } else {
            d->number = t ? (int)InterlockedCompareExchange(&t->number, 0, 0) : -1;
            if (d->number >= 0) snprintf(d->path, sizeof d->path, "\\\\.\\PhysicalDrive%d", d->number);
            d->error = t ? ERROR_TIMEOUT : ERROR_NOT_ENOUGH_MEMORY;
            d->style = DISK_OTHER;
            health_clear(&d->health);
        }
        if (!d->model[0]) device_name(p, d->model, sizeof d->model);
        if (t) win_disks_task_release(t);
    }

    bool have_status = wmi && win_disks_task_wait(wmi, deadline);
    for (i = 0; i < n; i++) {
        int num = disks[i].number;
        win_disks_apply_status(&disks[i], have_status && num >= 0 && num < 128 ? wmi->status[num] : -1);
    }
    if (wmi) win_disks_task_release(wmi);

    WinDiskExtent win_ext[MAX_EXTENTS], boot_ext[MAX_EXTENTS];
    int n_win = -1, n_boot = -1;
    for (int k = 0; k < n_vols; k++) {
        DiskTask *t = vols[k].task;
        if (!t) continue;
        if (win_disks_task_wait(t, deadline) && t->volume.present) {
            const DiskVolume *v = &t->volume;
            fill_volumes(disks, n, v);
            if (vols[k].is_windows) { n_win = v->n_ext; memcpy(win_ext, v->ext, (size_t)v->n_ext * sizeof *v->ext); }
            if (vols[k].is_boot) { n_boot = v->n_ext; memcpy(boot_ext, v->ext, (size_t)v->n_ext * sizeof *v->ext); }
        }
        win_disks_task_release(t);
    }
    win_disks_mark_system(disks, n, active, win_ext, n_win, boot_ext, n_boot);

    qsort(disks, (size_t)n, sizeof *disks, by_number);
    list->disks = disks;
    list->count = n;
    free(vols);
    free(tasks);
    free(active);
    free(ifaces);
    return list;
}

void plat_disks_free(DiskList *list) {
    if (!list) return;
    for (int i = 0; i < list->count; i++) free(list->disks[i].parts);
    free(list->disks);
    free(list);
}

/* ---- arrival and removal --------------------------------------------------------------------------------------- */

static volatile LONG revision = 1;
static INIT_ONCE watch_once = INIT_ONCE_STATIC_INIT;

static DWORD CALLBACK on_device(HCMNOTIFICATION n, PVOID context, CM_NOTIFY_ACTION action, PCM_NOTIFY_EVENT_DATA data,
                                DWORD size) {
    (void)n; (void)context; (void)data; (void)size;
    if (action == CM_NOTIFY_ACTION_DEVICEINTERFACEARRIVAL || action == CM_NOTIFY_ACTION_DEVICEINTERFACEREMOVAL)
        InterlockedIncrement(&revision);
    return ERROR_SUCCESS;
}

/* The registrations live as long as the process. */
static BOOL CALLBACK watch_register(PINIT_ONCE once, PVOID param, PVOID *context) {
    (void)once; (void)param; (void)context;
    const GUID *classes[2] = { &IFACE_DISK, &IFACE_VOLUME };
    for (int i = 0; i < 2; i++) {
        CM_NOTIFY_FILTER f = { 0 };
        f.cbSize = sizeof f;
        f.FilterType = CM_NOTIFY_FILTER_TYPE_DEVICEINTERFACE;
        f.u.DeviceInterface.ClassGuid = *classes[i];
        HCMNOTIFICATION handle;
        CM_Register_Notification(&f, NULL, on_device, &handle);
    }
    return TRUE;
}

static void watch_start(void) { InitOnceExecuteOnce(&watch_once, watch_register, NULL, NULL); }

uint32_t plat_disks_revision(void) {
    watch_start();
    return (uint32_t)InterlockedCompareExchange(&revision, 0, 0);
}
