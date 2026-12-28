/* disks_smart.c: the health of SATA disks and of disks behind a USB bridge (SMART), for the request "health" of the elevated helper
 * (disks_engine.h). It only reads. wd_smart_parse is pure: tests/test_disks_admin.c gives it the bytes of disks.
 *
 * A SATA disk gets the commands through IOCTL_ATA_PASS_THROUGH. A USB bridge gets them as SCSI ATA PASS-THROUGH(16), the SAT standard.
 * A disk or bridge that does not answer has no details: the caller keeps the level of Windows. */
#include "win.h"
#include <winioctl.h>
#include <ntddscsi.h>

#include <stdio.h>
#include <string.h>

#include "disks_engine.h"

#define SMART_CMD 0xB0
#define SMART_DATA 0xD0
#define SMART_THRESHOLDS 0xD1
#define SMART_STATUS 0xDA
#define LBA_MID 0x4F              /* the signature that each SMART command must have */
#define LBA_HIGH 0xC2

/* ---- interpretation (pure) ---------------------------------------------------------------------------------------- */

typedef struct Attr { bool there, prefail; uint8_t value; uint64_t raw; } Attr;

static bool sum_ok(const uint8_t *b) {
    uint8_t s = 0;
    for (int i = 0; i < 512; i++) s = (uint8_t)(s + b[i]);
    return s == 0;
}

static void reason(DiskHealth *h, DiskLevel level, const char *text) {
    if (level <= h->level) return;               /* the first text of the highest level stays */
    h->level = level;
    snprintf(h->reason, sizeof h->reason, "%s", text);
}

bool wd_smart_parse(const uint8_t *data, const uint8_t *thresholds, int status, bool ssd, DiskHealth *out) {
    if (!data || !sum_ok(data)) return false;
    Attr a[256] = { 0 };
    bool any = false;
    for (int i = 0; i < 30; i++) {               /* 12 bytes: id, flags (2), value, worst, raw (6), reserved */
        const uint8_t *p = data + 2 + i * 12;
        if (!p[0]) continue;
        Attr *t = &a[p[0]];
        if (t->there) continue;
        t->there = any = true;
        t->prefail = (p[1] & 1) != 0;
        t->value = p[3];
        for (int k = 5; k >= 0; k--) t->raw = t->raw << 8 | p[5 + k];
    }
    if (!any) return false;

    DiskHealth h;
    memset(&h, 0, sizeof h);
    h.detailed = true;
    h.level = DISK_HEALTH_GOOD;
    h.celsius = h.wear_percent = -1;
    h.hours = h.bad_sectors = h.media_errors = h.unsafe_stops = h.bytes_written = -1;

    /* the low byte is the temperature now; the other bytes can have the lowest and the highest */
    const Attr *temp = a[194].there ? &a[194] : a[190].there ? &a[190] : NULL;
    if (temp && (temp->raw & 0xFF) > 0 && (temp->raw & 0xFF) < 120) h.celsius = (int)(temp->raw & 0xFF);
    if (a[9].there && (a[9].raw & 0xFFFFFFFF) < 1000000) h.hours = (int64_t)(a[9].raw & 0xFFFFFFFF);   /* some disks have minutes above */
    if (a[5].there || a[197].there)
        h.bad_sectors = (int64_t)((a[5].raw & 0xFFFFFFFF) + (a[197].raw & 0xFFFFFFFF));               /* moved, and waiting for it */
    if (a[187].there || a[198].there) {
        uint64_t reported = a[187].raw & 0xFFFFFFFF, offline = a[198].raw & 0xFFFFFFFF;
        h.media_errors = (int64_t)(reported > offline ? reported : offline);
    }
    if (a[174].there) h.unsafe_stops = (int64_t)(a[174].raw & 0xFFFFFFFF);
    else if (a[192].there) h.unsafe_stops = (int64_t)(a[192].raw & 0xFFFFFFFF);
    /* Attribute 241 counts sectors of 512 bytes on most disks and 32 MB or 1 GB on others. A small number is not clear. */
    if (a[241].there && a[241].raw >= 20000000 && a[241].raw < (1ull << 44)) h.bytes_written = (int64_t)(a[241].raw * 512);
    if (ssd) {
        /* the normalized value of these goes from 100 (new) down: life left, media wear, wear leveling, percent of life */
        static const uint8_t wear[] = { 231, 233, 202, 177, 173 };
        for (int i = 0; i < 5 && h.wear_percent < 0; i++)
            if (a[wear[i]].there && a[wear[i]].value >= 1 && a[wear[i]].value <= 100) h.wear_percent = 100 - a[wear[i]].value;
    }

    if (status == 1) reason(&h, DISK_HEALTH_FAILING, "The disk reports that it will fail soon.");
    if (thresholds && sum_ok(thresholds)) {
        for (int i = 0; i < 30; i++) {
            const uint8_t *p = thresholds + 2 + i * 12;
            const Attr *t = &a[p[0]];
            if (!p[0] || !t->there || !p[1] || p[1] == 0xFE || !t->value || t->value > p[1]) continue;
            char text[120];
            snprintf(text, sizeof text, "The value %d of the disk is below the limit of its maker.", p[0]);
            reason(&h, t->prefail ? DISK_HEALTH_FAILING : DISK_HEALTH_WATCH, text);
        }
    }
    char text[160];
    if (a[197].there && (a[197].raw & 0xFFFFFFFF)) {
        snprintf(text, sizeof text, "The disk can't read %llu of its sectors.", (unsigned long long)(a[197].raw & 0xFFFFFFFF));
        reason(&h, DISK_HEALTH_WATCH, text);
    }
    if (h.media_errors > 0) reason(&h, DISK_HEALTH_WATCH, "The disk had errors that it could not correct.");
    if (h.wear_percent >= 90) reason(&h, DISK_HEALTH_WATCH, "The disk is near the end of its planned life.");
    unsigned long long moved = a[5].there ? a[5].raw & 0xFFFFFFFF : 0;
    if (ssd && moved && moved <= 10 && h.level == DISK_HEALTH_GOOD)      /* a few weak blocks are normal: FEW_BLOCKS in disk/src/smart/health.rs */
        snprintf(h.reason, sizeof h.reason, "The disk replaced %llu weak block%s with spare memory. This is normal for an SSD.", moved, moved == 1 ? "" : "s");
    else if (moved) {
        snprintf(text, sizeof text, "The disk replaced %llu bad sector%s.", moved, moved == 1 ? "" : "s");
        reason(&h, DISK_HEALTH_WATCH, text);
    }
    *out = h;
    return true;
}

/* ---- the commands -------------------------------------------------------------------------------------------------- */

static bool ata_read(HANDLE h, uint8_t feature, uint8_t out[512]) {
    struct { ATA_PASS_THROUGH_EX p; DWORD align; uint8_t data[512]; } b;
    memset(&b, 0, sizeof b);
    b.p.Length = sizeof b.p;
    b.p.AtaFlags = ATA_FLAGS_DATA_IN | ATA_FLAGS_DRDY_REQUIRED;
    b.p.DataTransferLength = 512;
    b.p.TimeOutValue = 10;
    b.p.DataBufferOffset = (ULONG_PTR)((uint8_t *)b.data - (uint8_t *)&b);
    b.p.CurrentTaskFile[0] = feature;
    b.p.CurrentTaskFile[1] = 1;
    b.p.CurrentTaskFile[3] = LBA_MID;
    b.p.CurrentTaskFile[4] = LBA_HIGH;
    b.p.CurrentTaskFile[5] = 0xA0;
    b.p.CurrentTaskFile[6] = SMART_CMD;
    DWORD got = 0;
    if (!DeviceIoControl(h, IOCTL_ATA_PASS_THROUGH, &b, sizeof b, &b, sizeof b, &got, NULL)) return false;
    if (got < b.p.DataBufferOffset + 512 || (b.p.CurrentTaskFile[6] & 1)) return false;      /* the error bit of the status */
    memcpy(out, b.data, 512);
    return true;
}

static int ata_status(HANDLE h) {
    ATA_PASS_THROUGH_EX p;
    memset(&p, 0, sizeof p);
    p.Length = sizeof p;
    p.AtaFlags = ATA_FLAGS_DRDY_REQUIRED;
    p.TimeOutValue = 10;
    p.CurrentTaskFile[0] = SMART_STATUS;
    p.CurrentTaskFile[3] = LBA_MID;
    p.CurrentTaskFile[4] = LBA_HIGH;
    p.CurrentTaskFile[5] = 0xA0;
    p.CurrentTaskFile[6] = SMART_CMD;
    DWORD got = 0;
    if (!DeviceIoControl(h, IOCTL_ATA_PASS_THROUGH, &p, sizeof p, &p, sizeof p, &got, NULL) || (p.CurrentTaskFile[6] & 1)) return -1;
    if (p.CurrentTaskFile[3] == 0xF4 && p.CurrentTaskFile[4] == 0x2C) return 1;
    return p.CurrentTaskFile[3] == LBA_MID && p.CurrentTaskFile[4] == LBA_HIGH ? 0 : -1;
}

/* One SMART command through SAT. data NULL: a command without data, and the registers come back in the sense data. */
static bool sat(HANDLE h, uint8_t feature, uint8_t *data, int *status) {
    struct { SCSI_PASS_THROUGH p; DWORD align; uint8_t sense[32]; uint8_t data[512]; } b;
    memset(&b, 0, sizeof b);
    b.p.Length = sizeof b.p;
    b.p.CdbLength = 16;
    b.p.SenseInfoLength = sizeof b.sense;
    b.p.SenseInfoOffset = (ULONG)((uint8_t *)b.sense - (uint8_t *)&b);
    b.p.DataIn = data ? SCSI_IOCTL_DATA_IN : SCSI_IOCTL_DATA_UNSPECIFIED;
    b.p.DataTransferLength = data ? 512 : 0;
    b.p.DataBufferOffset = (ULONG_PTR)((uint8_t *)b.data - (uint8_t *)&b);
    b.p.TimeOutValue = 10;
    uint8_t *c = b.p.Cdb;
    c[0] = 0x85;                                 /* ATA PASS-THROUGH(16) */
    c[1] = data ? 4 << 1 : 3 << 1;               /* PIO data in, or no data */
    c[2] = data ? 0x0E : 0x20;                   /* one block from the device; or CK_COND */
    c[4] = feature;
    c[6] = data ? 1 : 0;
    c[10] = LBA_MID;
    c[12] = LBA_HIGH;
    c[13] = 0xA0;
    c[14] = SMART_CMD;
    DWORD got = 0;
    if (!DeviceIoControl(h, IOCTL_SCSI_PASS_THROUGH, &b, sizeof b, &b, sizeof b, &got, NULL)) return false;
    if (data) {
        if (b.p.ScsiStatus || b.p.DataTransferLength < 512) return false;
        memcpy(data, b.data, 512);
        return true;
    }
    /* sense data in the descriptor form, with the ATA status return descriptor (09h) */
    const uint8_t *s = b.sense;
    if ((s[0] & 0x7F) != 0x72 || s[8] != 0x09 || s[9] != 0x0C) return false;
    uint8_t mid = s[17], high = s[19];
    *status = mid == 0xF4 && high == 0x2C ? 1 : mid == LBA_MID && high == LBA_HIGH ? 0 : -1;
    return true;
}

static bool is_ssd(HANDLE h) {
    STORAGE_PROPERTY_QUERY q = { StorageDeviceSeekPenaltyProperty, PropertyStandardQuery, { 0 } };
    DEVICE_SEEK_PENALTY_DESCRIPTOR d = { 0 };
    DWORD got = 0;
    return DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, &d, sizeof d, &got, NULL) && got >= sizeof d &&
           !d.IncursSeekPenalty;
}

bool wd_smart_read(int disk, DiskBus bus, DiskHealth *out) {
    if (wd_fixture() || (bus != DISK_BUS_SATA && bus != DISK_BUS_USB && bus != DISK_BUS_OTHER)) return false;
    wchar_t path[64];
    swprintf(path, 64, L"\\\\.\\PhysicalDrive%d", disk);
    /* both IOCTLs need write access on the handle. Only the three SMART commands above go through it, and none of them writes. */
    HANDLE h = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    uint8_t data[512], thresholds[512];
    int status = -1;
    bool have = false, limits = false;
    if (bus != DISK_BUS_USB && ata_read(h, SMART_DATA, data)) {
        have = true;
        limits = ata_read(h, SMART_THRESHOLDS, thresholds);
        status = ata_status(h);
    } else if (sat(h, SMART_DATA, data, NULL)) {
        have = true;
        limits = sat(h, SMART_THRESHOLDS, thresholds, NULL);
        if (!sat(h, SMART_STATUS, NULL, &status)) status = -1;
    }
    bool ok = have && wd_smart_parse(data, limits ? thresholds : NULL, status, is_ssd(h), out);
    CloseHandle(h);
    return ok;
}
