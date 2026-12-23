/* test_plat_disks.c: the read side of the disk manager (src/plat/win/disks.c). The parsers get bytes that the test
 * makes. One read of this PC checks only invariants and prints no serial number. Nothing here writes to a disk.
 * The file includes disks.c, so it reaches its parsers and does not link the session functions. */
#include "../src/plat/win/disks.c"
#include "test.h"

#define HEAD offsetof(DRIVE_LAYOUT_INFORMATION_EX, PartitionEntry)
#define ENTRY sizeof(PARTITION_INFORMATION_EX)
#define GB (1024ull * MIB)

static union { uint64_t align; uint8_t b[64 * 1024]; } lay;

static GUID guid_of(uint32_t d1, uint16_t d2, uint16_t d3, const char *rest) {
    GUID g = { d1, d2, d3, { 0 } };
    memcpy(g.Data4, rest, 8);
    return g;
}
static GUID basic(void) { return guid_of(0xebd0a0a2, 0xb9e5, 0x4433, "\x87\xc0\x68\xb6\xb7\x26\x99\xc7"); }
static GUID efi(void) { return guid_of(0xc12a7328, 0xf81f, 0x11d2, "\xba\x4b\x00\xa0\xc9\x3e\xc9\x3b"); }
static GUID ldm(void) { return guid_of(0xaf9b60a0, 0x1431, 0x4f62, "\xbc\x68\x33\x11\x71\x4a\x69\xad"); }
static GUID moving(void) { return guid_of(0x7061726d, 0x6f76, 0x4500, "\x80\x00\x6d\x6f\x76\x69\x6e\x67"); }

static size_t lay_begin(PARTITION_STYLE style, uint32_t count, uint64_t first, uint64_t span) {
    DRIVE_LAYOUT_INFORMATION_EX h;
    memset(&lay, 0, sizeof lay);
    memset(&h, 0, sizeof h);
    h.PartitionStyle = style;
    h.PartitionCount = count;
    if (style == PARTITION_STYLE_GPT) {
        h.Gpt.DiskId = guid_of(0x11223344, 0x5566, 0x7788, "\x01\x02\x03\x04\x05\x06\x07\x08");
        h.Gpt.StartingUsableOffset.QuadPart = (LONGLONG)first;
        h.Gpt.UsableLength.QuadPart = (LONGLONG)span;
    }
    memcpy(lay.b, &h, HEAD);
    return HEAD + (count < 128 ? count : 128) * ENTRY;
}

static void lay_gpt(int i, int number, uint64_t start, uint64_t length, GUID type, const wchar_t *name) {
    PARTITION_INFORMATION_EX e;
    memset(&e, 0, sizeof e);
    e.PartitionStyle = PARTITION_STYLE_GPT;
    e.PartitionNumber = (DWORD)number;
    e.StartingOffset.QuadPart = (LONGLONG)start;
    e.PartitionLength.QuadPart = (LONGLONG)length;
    e.Gpt.PartitionType = type;
    e.Gpt.PartitionId = guid_of((uint32_t)number, 0, 0, "\0\0\0\0\0\0\0\0");
    for (int k = 0; k < 36 && name[k]; k++) e.Gpt.Name[k] = name[k];
    memcpy(lay.b + HEAD + (size_t)i * ENTRY, &e, ENTRY);
}

static void lay_mbr(int i, int number, uint64_t start, uint64_t length, uint8_t type, bool active) {
    PARTITION_INFORMATION_EX e;
    memset(&e, 0, sizeof e);
    e.PartitionStyle = PARTITION_STYLE_MBR;
    e.PartitionNumber = (DWORD)number;
    e.StartingOffset.QuadPart = (LONGLONG)start;
    e.PartitionLength.QuadPart = (LONGLONG)length;
    e.Mbr.PartitionType = type;
    e.Mbr.BootIndicator = active;
    memcpy(lay.b + HEAD + (size_t)i * ENTRY, &e, ENTRY);
}

TEST(layout_gpt) {
    DiskInfo d = { 0 };
    d.size = 1000 * GB;
    size_t n = lay_begin(PARTITION_STYLE_GPT, 4, 17408, 1000 * GB - 2 * 17408);
    lay_gpt(0, 3, 2 * GB, 100 * GB, basic(), L"Data");
    lay_gpt(1, 1, MIB, 200 * MIB, efi(), L"EFI system partition");
    lay_gpt(2, 4, 200 * GB, GB, moving(), L"abcdefghijklmnopqrstuvwxyz0123456789");   /* a name without a NUL */
    lay_gpt(3, 5, 300 * GB, GB, guid_of(1, 2, 3, "\1\2\3\4\5\6\7\x08"), L"");
    CHECK(win_disks_parse_layout(lay.b, n, &d, NULL));
    CHECK(d.style == DISK_GPT && d.n_parts == 4);
    CHECK(!strcmp(d.guid, "11223344-5566-7788-0102-030405060708"));
    CHECK(d.usable_start == 17408 && d.usable_end == 1000 * GB - 17408);
    if (d.n_parts == 4) {
        CHECK(d.parts[0].number == 1 && d.parts[0].kind == DISK_PART_EFI);
        CHECK(!strcmp(d.parts[0].type, "c12a7328-f81f-11d2-ba4b-00a0c93ec93b"));
        CHECK(!strcmp(d.parts[0].name, "EFI system partition"));
        CHECK(d.parts[1].number == 3 && d.parts[1].kind == DISK_PART_DATA && !d.parts[1].logical);
        CHECK(d.parts[2].kind == DISK_PART_MOVING && strlen(d.parts[2].name) == 36);
        CHECK(d.parts[3].kind == DISK_PART_OTHER);
    }
    n = lay_begin(PARTITION_STYLE_GPT, 1, MIB, 900 * GB);
    lay_gpt(0, 1, MIB, GB, ldm(), L"LDM data partition");
    CHECK(win_disks_parse_layout(lay.b, n, &d, NULL) && d.style == DISK_OTHER && d.n_parts == 1);
    free(d.parts);
}

TEST(layout_128) {
    DiskInfo d = { 0 };
    d.size = 20000 * GB;
    size_t n = lay_begin(PARTITION_STYLE_GPT, 128, MIB, 19000 * GB);
    for (int i = 0; i < 128; i++) lay_gpt(i, i + 1, MIB + (uint64_t)(127 - i) * GB, GB, basic(), L"p");
    CHECK(win_disks_parse_layout(lay.b, n, &d, NULL) && d.n_parts == 128);
    CHECK(d.n_parts == 128 && d.parts[0].number == 128 && d.parts[127].number == 1);
    free(d.parts);
}

TEST(layout_mbr) {
    DiskInfo d = { 0 };
    uint64_t active = 0;
    d.size = 4000 * GB;
    size_t n = lay_begin(PARTITION_STYLE_MBR, 8, 0, 0);
    lay_mbr(0, 1, MIB, 100 * GB, 0x07, true);
    lay_mbr(1, 0, 200 * GB, 300 * GB, 0x0F, false);          /* the extended container */
    lay_mbr(2, 2, 100 * GB + MIB, GB, 0x27, false);
    lay_mbr(4, 3, 200 * GB + MIB, 50 * GB, 0x0B, false);     /* logical */
    lay_mbr(5, 0, 260 * GB, 50 * GB, 0x05, false);           /* the link to the next one */
    lay_mbr(6, 4, 260 * GB + MIB, 40 * GB, 0x83, false);
    CHECK(win_disks_parse_layout(lay.b, n, &d, &active));
    CHECK(d.style == DISK_MBR && d.n_parts == 4 && d.guid[0] == 0);
    CHECK(d.usable_start == MIB && d.usable_end == TIB2);
    CHECK(active == 1);
    if (d.n_parts == 4) {
        CHECK(!strcmp(d.parts[0].type, "0x07") && !d.parts[0].logical);
        CHECK(d.parts[1].kind == DISK_PART_RECOVERY && !d.parts[1].logical);
        CHECK(d.parts[2].number == 3 && d.parts[2].logical && !strcmp(d.parts[2].type, "0x0b"));
        CHECK(d.parts[3].number == 4 && d.parts[3].logical);
    }
    d.size = GB;
    n = lay_begin(PARTITION_STYLE_MBR, 4, 0, 0);
    CHECK(win_disks_parse_layout(lay.b, n, &d, NULL) && d.style == DISK_MBR && d.n_parts == 0 && d.usable_end == GB);
    lay_mbr(0, 1, MIB, 100 * MIB, 0x42, false);              /* dynamic */
    CHECK(win_disks_parse_layout(lay.b, n, &d, NULL) && d.style == DISK_OTHER);
    n = lay_begin(PARTITION_STYLE_MBR, 4, 0, 0);
    lay_mbr(0, 1, 0, GB, 0x0C, false);                       /* a stick without a partition table */
    CHECK(win_disks_parse_layout(lay.b, n, &d, NULL) && d.style == DISK_MBR && d.n_parts == 1 && !d.parts[0].start);
    n = lay_begin(PARTITION_STYLE_MBR, 1, 0, 0);             /* the same from Windows 11, for a stick without a file system */
    lay_mbr(0, 1, 0, GB, 0x04, false);
    CHECK(win_disks_parse_layout(lay.b, n, &d, NULL) && d.style == DISK_MBR && d.n_parts == 1);
    n = lay_begin(PARTITION_STYLE_MBR, 0, 0, 0);          /* what Windows 11 answers for a disk without a table */
    CHECK(win_disks_parse_layout(lay.b, n, &d, NULL) && d.style == DISK_BLANK && d.n_parts == 0);
    n = lay_begin(PARTITION_STYLE_RAW, 0, 0, 0);
    CHECK(win_disks_parse_layout(lay.b, n, &d, NULL) && d.style == DISK_BLANK && d.n_parts == 0);
    free(d.parts);
}

static void rejects(size_t len, DiskInfo *d) {
    CHECK(!win_disks_parse_layout(lay.b, len, d, NULL));
    CHECK(d->n_parts == 0 && d->parts == NULL && d->style == DISK_OTHER);
}

TEST(layout_hostile) {
    DiskInfo d = { 0 };
    d.size = 100 * GB;
    size_t n = lay_begin(PARTITION_STYLE_GPT, 0xFFFFFFFFu, MIB, 99 * GB);
    rejects(n, &d);
    n = lay_begin(PARTITION_STYLE_GPT, 2, MIB, 99 * GB);
    rejects(n - 1, &d);                                      /* one byte short */
    rejects(HEAD - 1, &d);
    rejects(0, &d);
    lay_gpt(0, 1, MIB, 10 * GB, basic(), L"a");
    lay_gpt(1, 2, 5 * GB, 10 * GB, basic(), L"b");           /* overlap */
    rejects(n, &d);
    lay_gpt(1, 2, 50 * GB, 60 * GB, basic(), L"b");          /* past the end of the disk */
    rejects(n, &d);
    lay_gpt(1, 2, UINT64_MAX - MIB, GB, basic(), L"b");      /* the sum overflows */
    rejects(n, &d);
    n = lay_begin(PARTITION_STYLE_GPT, 0, 200 * GB, 99 * GB);
    rejects(n, &d);
    n = lay_begin((PARTITION_STYLE)7, 0, 0, 0);
    rejects(n, &d);
}

static size_t descriptor(uint8_t *b, size_t cap, int bus, const char *vendor, const char *product, const char *serial) {
    STORAGE_DEVICE_DESCRIPTOR h;
    size_t head = offsetof(STORAGE_DEVICE_DESCRIPTOR, RawDeviceProperties), at = head;
    memset(b, 0, cap);
    memset(&h, 0, sizeof h);
    h.BusType = (STORAGE_BUS_TYPE)bus;
    const char *t[3] = { vendor, product, serial };
    DWORD off[3];
    for (int i = 0; i < 3; i++) {
        off[i] = (DWORD)at;
        memcpy(b + at, t[i], strlen(t[i]) + 1);
        at += strlen(t[i]) + 1;
    }
    h.VendorIdOffset = off[0];
    h.ProductIdOffset = off[1];
    h.SerialNumberOffset = off[2];
    h.Size = h.Version = (DWORD)at;
    memcpy(b, &h, head);
    return at;
}

TEST(device_descriptor) {
    uint8_t b[512];
    DiskInfo d = { 0 };
    bool spaces;
    size_t n = descriptor(b, sizeof b, 7, "Acme  ", " Stick 3 ", "  AB\x01 12 3 \t ");
    CHECK(win_disks_parse_descriptor(b, n, &d, &spaces));
    CHECK(!strcmp(d.model, "Acme Stick 3") && !strcmp(d.serial, "AB 12 3"));
    CHECK(d.bus == DISK_BUS_USB && d.removable && !spaces);
    n = descriptor(b, sizeof b, 16, "", "Space", "x\xff");
    CHECK(win_disks_parse_descriptor(b, n, &d, &spaces) && spaces);
    CHECK(!strcmp(d.model, "Space") && !strcmp(d.serial, "x\xef\xbf\xbd"));
    CHECK(!win_disks_parse_descriptor(b, 8, &d, &spaces));
    CHECK(win_disks_parse_descriptor(b, n - 3, &d, &spaces));    /* the serial number has no NUL: it stops at the end */
    CHECK(!strcmp(d.serial, ""));
    memset(&d, 0, sizeof d);
    DWORD far_off = 0xFFFFFFF0u;
    memcpy(b + offsetof(STORAGE_DEVICE_DESCRIPTOR, SerialNumberOffset), &far_off, 4);
    CHECK(win_disks_parse_descriptor(b, n, &d, &spaces) && d.serial[0] == 0);
}

static void put64(uint8_t *p, uint64_t v) { for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i)); }

static void nvme_healthy(uint8_t *log) {
    memset(log, 0, 512);
    log[1] = 314 & 0xFF; log[2] = 314 >> 8;
    log[3] = 100; log[4] = 10; log[5] = 3;
    put64(log + 48, 1000);
    put64(log + 128, 5000);
    put64(log + 144, 7);
}

TEST(nvme_log) {
    uint8_t log[512];
    DiskHealth h;
    nvme_healthy(log);
    CHECK(win_disks_parse_nvme(log, sizeof log, &h));
    CHECK(h.level == DISK_HEALTH_GOOD && h.detailed && h.reason[0] == 0);
    CHECK(h.celsius == 41 && h.wear_percent == 3 && h.hours == 5000 && h.unsafe_stops == 7);
    CHECK(h.media_errors == 0 && h.bad_sectors == -1 && h.bytes_written == 512000000);
    log[5] = 95;
    CHECK(win_disks_parse_nvme(log, sizeof log, &h) && h.level == DISK_HEALTH_WATCH && h.reason[0]);
    log[5] = 130;
    CHECK(win_disks_parse_nvme(log, sizeof log, &h) && h.level == DISK_HEALTH_WATCH && h.wear_percent == 130);
    nvme_healthy(log);
    put64(log + 160, 2);
    CHECK(win_disks_parse_nvme(log, sizeof log, &h) && h.level == DISK_HEALTH_WATCH && h.media_errors == 2);
    log[0] = 0x04;
    CHECK(win_disks_parse_nvme(log, sizeof log, &h) && h.level == DISK_HEALTH_FAILING);
    nvme_healthy(log);
    log[3] = 5;                                              /* spare below the threshold */
    CHECK(win_disks_parse_nvme(log, sizeof log, &h) && h.level == DISK_HEALTH_FAILING);
    CHECK(!win_disks_parse_nvme(log, 511, &h));
    CHECK(!win_disks_parse_nvme(log, 0, &h));
    memset(log, 0, sizeof log);
    CHECK(!win_disks_parse_nvme(log, sizeof log, &h));
    memset(log, 0xFF, sizeof log);
    CHECK(win_disks_parse_nvme(log, sizeof log, &h) && h.level == DISK_HEALTH_FAILING && h.celsius == -1);
    CHECK(h.hours == INT64_MAX && h.bytes_written == INT64_MAX && h.media_errors == INT64_MAX);
}

TEST(windows_status) {
    DiskInfo d = { 0 };
    health_clear(&d.health);
    win_disks_apply_status(&d, 0);
    CHECK(d.health.level == DISK_HEALTH_GOOD && d.health.needs_admin && !d.health.detailed);
    health_clear(&d.health);
    win_disks_apply_status(&d, 5);
    CHECK(d.health.level == DISK_HEALTH_NONE);
    win_disks_apply_status(&d, 2);
    CHECK(d.health.level == DISK_HEALTH_FAILING && d.health.reason[0]);
    d.health.detailed = true;
    d.health.level = DISK_HEALTH_WATCH;
    win_disks_apply_status(&d, 0);
    CHECK(d.health.level == DISK_HEALTH_WATCH && !d.health.needs_admin);
}

static void two_disks(DiskInfo d[2], DiskPartInfo p[4]) {
    memset(d, 0, 2 * sizeof *d);
    memset(p, 0, 4 * sizeof *p);
    d[0].number = 0; d[0].parts = p; d[0].n_parts = 2;
    d[1].number = 1; d[1].parts = p + 2; d[1].n_parts = 2;
    p[0].start = MIB; p[0].length = GB; p[0].kind = DISK_PART_EFI;
    p[1].start = 2 * GB; p[1].length = 10 * GB;
    p[2].start = MIB; p[2].length = GB; p[2].kind = DISK_PART_EFI;
    p[3].start = 2 * GB; p[3].length = 10 * GB;
}

TEST(system_marks) {
    DiskInfo d[2];
    DiskPartInfo p[4];
    WinDiskExtent win = { 0, 2 * GB, 10 * GB }, boot = { 0, MIB, GB };
    two_disks(d, p);
    win_disks_mark_system(d, 2, NULL, &win, 1, &boot, 1);
    CHECK(d[0].system && !d[1].system && p[0].system && p[1].system && !p[2].system && !p[3].system);
    two_disks(d, p);                                         /* the start partition is not known */
    uint64_t active[2] = { 0, 2 };
    win_disks_mark_system(d, 2, active, &win, 1, NULL, -1);
    CHECK(p[0].system && p[1].system && p[2].system && p[3].system && d[1].system);
    two_disks(d, p);                                         /* the Windows volume is not known */
    d[1].n_parts = 0;
    win_disks_mark_system(d, 2, NULL, NULL, -1, &boot, 1);
    CHECK(d[0].system && d[1].system && p[0].system && p[1].system);
}

static void slow_run(DiskTask *t) {
    Sleep(400);
    t->volume.present = true;
}

TEST(time_limit) {
    DiskTask *a = win_disks_task_start(L"slow", slow_run);
    CHECK(a != NULL);
    if (!a) return;
    CHECK(!win_disks_task_wait(a, GetTickCount64() + 20));
    DiskTask *b = win_disks_task_start(L"slow", slow_run);   /* no second thread for the same thing */
    CHECK(b == a);
    win_disks_task_release(a);
    CHECK(b && win_disks_task_wait(b, GetTickCount64() + 5000) && b->volume.present);
    if (b) win_disks_task_release(b);
    a = win_disks_task_start(L"slow", slow_run);             /* a thread that nobody waits for */
    if (a) win_disks_task_release(a);
    Sleep(600);
    CHECK(task_list == NULL);
}

TEST(this_pc) {
    uint32_t before = plat_disks_revision(), err = 0;
    uint64_t t0 = GetTickCount64();
    DiskList *l = plat_disks_read(&err);
    uint64_t ms = GetTickCount64() - t0;
    CHECK(l != NULL && err == 0);
    if (!l) return;
    wchar_t dir[MAX_PATH];
    GetSystemWindowsDirectoryW(dir, MAX_PATH);
    char letter[3] = { (char)dir[0], ':', 0 };
    int parts = 0, windows = 0, system_disks = 0;
    for (int i = 0; i < l->count; i++) {
        const DiskInfo *d = &l->disks[i];
        if (d->system) system_disks++;
        CHECK(!d->error || d->style == DISK_OTHER);
        printf("  disk %d: bus %d, style %d, %llu GB, %d partitions, health %d%s, error %u%s\n", d->number, d->bus,
               d->style, (unsigned long long)(d->size / 1000000000), d->n_parts, d->health.level,
               d->health.detailed ? " (from the disk)" : "", d->error, d->system ? ", system" : "");
        CHECK(d->number >= 0 && (i == 0 || d->number > l->disks[i - 1].number));
        CHECK(d->model[0] != 0);
        if (d->error) continue;
        CHECK(d->size > 0 && d->sector >= 512 && d->physical_sector >= d->sector);
        CHECK(d->usable_start <= d->usable_end && d->usable_end <= d->size);
        for (int j = 0; j < d->n_parts; j++) {
            const DiskPartInfo *p = &d->parts[j];
            parts++;
            printf("    %d %s: at %llu, %llu MiB, kind %d, %s%s%s\n", p->number, p->mount,
                   (unsigned long long)p->start, (unsigned long long)(p->length / MIB), p->kind, p->fs,
                   p->encrypted ? ", encrypted" : "", p->system ? ", system" : "");
            CHECK(p->length > 0 && p->start + p->length <= d->size);
            if (j) CHECK(p->start >= d->parts[j - 1].start + d->parts[j - 1].length);
            if (p->has_space) CHECK(p->used + p->free <= p->length);
            if (!_stricmp(p->mount, letter)) { windows++; CHECK(p->system && d->system && p->has_space); }
        }
    }
    CHECK(windows == 1);
    wchar_t root[4] = { dir[0], L':', L'\\', 0 };
    printf("  BitLocker value of %ls %d\n", root, bitlocker_state(root));
    for (int i = 0; i < l->count; i++) {
        const DiskHealth *h = &l->disks[i].health;
        if (h->detailed) printf("  disk %d: %d C, wear %d%%, %lld hours\n", l->disks[i].number, h->celsius, h->wear_percent,
                                (long long)h->hours);
    }
    CHECK(system_disks >= 1);
    printf("  %d disks, %d partitions, %llu ms\n", l->count, parts, (unsigned long long)ms);
    plat_disks_free(l);
    t0 = GetTickCount64();
    l = plat_disks_read(&err);
    printf("  second read: %llu ms\n", (unsigned long long)(GetTickCount64() - t0));
    plat_disks_free(l);
    /* A read by itself changes nothing. A disk that another program connects now does, so there is more than one try. */
    bool same = plat_disks_revision() == before;
    for (int i = 0; i < 5 && !same; i++) {
        Sleep(1000);
        before = plat_disks_revision();
        plat_disks_free(plat_disks_read(&err));
        same = plat_disks_revision() == before;
    }
    CHECK(same);
}

int main(void) {
    RUN(layout_gpt);
    RUN(layout_128);
    RUN(layout_mbr);
    RUN(layout_hostile);
    RUN(device_descriptor);
    RUN(nvme_log);
    RUN(windows_status);
    RUN(system_marks);
    RUN(time_limit);
    RUN(this_pc);
    return TEST_EXIT();
}
