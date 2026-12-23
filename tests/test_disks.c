/* test-text: as it is
 * test_disks.c: the model of the Disks view (src/disks.c): the bar, what a user can do, the layout after a change and the request
 * JSON. It reads and writes no disk. */
#include "test.h"

#include <stdlib.h>

#include "disks.h"
#include "json.h"

#define MB (1024ull * 1024ull)
#define GB (1024ull * MB)
#define TB (1024ull * GB)

static DiskPartInfo parts[140];

static DiskPartInfo part_at(int number, uint64_t start, uint64_t length, DiskPartKind kind, const char *fs) {
    DiskPartInfo p = { .number = number, .start = start, .length = length, .kind = kind };
    snprintf(p.fs, sizeof p.fs, "%s", fs);
    snprintf(p.guid, sizeof p.guid, "00000000-0000-0000-0000-%012d", number);
    return p;
}

static DiskInfo disk_of(DiskStyle style, uint64_t size, DiskPartInfo *p, int n) {
    DiskInfo d = { .number = 1, .size = size, .sector = 512, .style = style, .parts = p, .n_parts = n };
    strcpy(d.path, "/dev/sdb");
    strcpy(d.model, "Test disk");
    strcpy(d.serial, "ABC123456789");
    if (style == DISK_GPT) strcpy(d.guid, "11111111-2222-3333-4444-555555555555");
    d.usable_start = MB;
    d.usable_end = size - MB;
    return d;
}

/* GPT: EFI, MSR, Windows, recovery, data, then free space. */
static DiskPartInfo win_parts[5];
static DiskInfo windows_disk(void) {
    win_parts[0] = part_at(1, MB, 100 * MB, DISK_PART_EFI, "FAT32");
    win_parts[1] = part_at(2, 101 * MB, 16 * MB, DISK_PART_MSR, "");
    win_parts[2] = part_at(3, 117 * MB, 500 * GB, DISK_PART_DATA, "NTFS");
    win_parts[3] = part_at(4, 117 * MB + 500 * GB, 800 * MB, DISK_PART_RECOVERY, "NTFS");
    win_parts[4] = part_at(5, 117 * MB + 500 * GB + 800 * MB, 200 * GB, DISK_PART_DATA, "NTFS");
    win_parts[2].system = true;
    win_parts[0].system = true;
    win_parts[2].has_space = true;
    win_parts[2].used = 100 * GB;
    win_parts[2].free = 400 * GB;
    DiskInfo d = disk_of(DISK_GPT, 1000 * GB, win_parts, 5);
    d.system = true;
    return d;
}

/* GPT data disk: two NTFS partitions with free space between and after. */
static DiskPartInfo data_parts[2];
static DiskInfo data_disk(void) {
    data_parts[0] = part_at(1, MB, 100 * GB, DISK_PART_DATA, "NTFS");
    data_parts[1] = part_at(2, MB + 110 * GB, 200 * GB, DISK_PART_DATA, "NTFS");
    data_parts[0].has_space = data_parts[1].has_space = true;
    data_parts[0].used = 40 * GB;
    data_parts[0].free = 60 * GB;
    data_parts[1].used = 50 * GB;
    data_parts[1].free = 150 * GB;
    strcpy(data_parts[0].mount, "D:");
    return disk_of(DISK_GPT, 500 * GB, data_parts, 2);
}

static DiskSeg seg_of(const DiskPartInfo *p) {
    DiskSeg s = { p, p->start, p->length, 0, 0 };
    return s;
}

static DiskSeg free_seg(uint64_t start, uint64_t length) {
    DiskSeg s = { NULL, start, length, 0, 0 };
    return s;
}

/* The widths stay in the bar and do not overlap; returns the number of segments. */
static int bar_ok(const DiskInfo *d, float width, float min_w, float gap) {
    int n = -1;
    DiskSeg *s = disk_segments(d, width, min_w, gap, &n);
    CHECK(s != NULL && n > 0);
    for (int i = 0; s && i < n; i++) {
        CHECK(s[i].w >= 0 && s[i].x >= 0);
        CHECK(s[i].x + s[i].w <= width + 0.001f);
        if (i) CHECK(s[i].x >= s[i - 1].x + s[i - 1].w - 0.001f && s[i].start >= s[i - 1].start);
    }
    free(s);
    return n;
}

TEST(segments_of_layouts) {
    DiskInfo d = windows_disk();
    CHECK(bar_ok(&d, 600, 24, 2) == 6);
    int n;
    DiskSeg *s = disk_segments(&d, 600, 24, 2, &n);
    for (int i = 0; s && i < n; i++) CHECK(s[i].w >= 24 - 0.01f);
    CHECK(s && !s[n - 1].part && s[2].part == &win_parts[2] && s[2].w > s[4].w && s[4].w > s[0].w);
    free(s);
    /* too narrow for the minimum: equal widths */
    s = disk_segments(&d, 100, 24, 2, &n);
    for (int i = 1; s && i < n; i++) CHECK(s[i].w > s[0].w - 0.01f && s[i].w < s[0].w + 0.01f);
    free(s);
    bar_ok(&d, 100, 24, 2);
    bar_ok(&d, 3, 24, 2);
    bar_ok(&d, 0, 24, 2);

    DiskInfo blank = disk_of(DISK_BLANK, 64 * GB, NULL, 0);
    blank.usable_start = blank.usable_end = 0;
    s = disk_segments(&blank, 300, 24, 2, &n);
    CHECK(s && n == 1 && !s[0].part && s[0].start == 0 && s[0].length == 64 * GB && s[0].w > 299.9f);
    free(s);

    DiskPartInfo mbr[4] = { part_at(1, MB, 10 * GB, DISK_PART_DATA, "NTFS"), part_at(2, MB + 10 * GB, 10 * GB, DISK_PART_DATA, "NTFS"),
                            part_at(5, 2 * MB + 20 * GB, 5 * GB, DISK_PART_DATA, "FAT32"),
                            part_at(6, 3 * MB + 25 * GB, 5 * GB, DISK_PART_SWAP, "") };
    mbr[2].logical = mbr[3].logical = true;
    DiskInfo m = disk_of(DISK_MBR, 40 * GB, mbr, 4);
    CHECK(bar_ok(&m, 500, 20, 1) == 7);         /* the gaps of 1 MB and the end show */

    DiskPartInfo dyn = part_at(1, MB, 10 * GB, DISK_PART_OTHER, "");
    DiskInfo other = disk_of(DISK_OTHER, 20 * GB, &dyn, 1);
    bar_ok(&other, 500, 20, 1);

    DiskPartInfo adv = part_at(1, MB, 3 * TB, DISK_PART_DATA, "NTFS");
    DiskInfo big = disk_of(DISK_GPT, 20 * TB, &adv, 1);
    big.sector = big.physical_sector = 4096;
    CHECK(bar_ok(&big, 800, 30, 2) == 2);

    for (int i = 0; i < 128; i++) parts[i] = part_at(i + 1, MB + (uint64_t)i * 4 * MB, 4 * MB, DISK_PART_DATA, "NTFS");
    DiskInfo many = disk_of(DISK_GPT, 1 * GB, parts, 128);
    CHECK(bar_ok(&many, 800, 24, 2) >= 128);
    bar_ok(&many, 100, 24, 2);
    bar_ok(&many, 4000, 24, 2);

    DiskPartInfo one = part_at(1, MB, 512 * MB, DISK_PART_DATA, "FAT32");
    DiskInfo small = disk_of(DISK_GPT, 1 * GB, &one, 1);
    CHECK(bar_ok(&small, 200, 24, 2) == 2);

    DiskInfo broken = disk_of(DISK_GPT, 1 * TB, NULL, 0);
    broken.error = 23;
    CHECK(!disk_segments(&broken, 300, 24, 2, &n) && n == 0);
}

TEST(what_a_user_can_do) {
    DiskInfo d = windows_disk();
    DiskSeg efi = seg_of(&win_parts[0]), sys = seg_of(&win_parts[2]), data = seg_of(&win_parts[4]), rec = seg_of(&win_parts[3]);
    CHECK(disk_can(&d, &sys, DISK_OP_FORMAT) == DISK_NOT_BOOT);
    CHECK(disk_can(&d, &sys, DISK_OP_DELETE) == DISK_NOT_BOOT);
    CHECK(disk_can(&d, &efi, DISK_OP_DELETE) == DISK_NOT_BOOT);
    CHECK(disk_can(&d, &data, DISK_OP_FORMAT) == DISK_NOT_SYSTEM);
    CHECK(disk_can(&d, &data, DISK_OP_DELETE) == DISK_NOT_SYSTEM);
    CHECK(disk_can(&d, &data, DISK_OP_LETTER) == DISK_NOT_SYSTEM);
    CHECK(disk_can(&d, &data, DISK_OP_RESIZE) == DISK_NOT_SYSTEM);
    CHECK(disk_can(&d, NULL, DISK_OP_SETUP) == DISK_NOT_SYSTEM);
    DiskSeg gap = free_seg(900 * GB, 10 * GB);
    CHECK(disk_can(&d, &gap, DISK_OP_CREATE) == DISK_NOT_SYSTEM);
    CHECK(disk_can(&d, &gap, DISK_OP_RESTORE) == DISK_NOT_SYSTEM);
    CHECK(disk_can(&d, &sys, DISK_OP_LABEL) == DISK_CAN);
    CHECK(disk_can(&d, &sys, DISK_OP_BACKUP) == DISK_CAN);
    CHECK(disk_can(&d, NULL, DISK_OP_CLONE) == DISK_CAN);
#ifdef _WIN32
    CHECK(disk_can(&d, &sys, DISK_OP_ALLOCATE) == DISK_CAN);
    CHECK(disk_can(&d, NULL, DISK_OP_RESUME) == DISK_CAN);
#else
    CHECK(disk_can(&d, &sys, DISK_OP_ALLOCATE) == DISK_NOT_ENGINE);
#endif
    CHECK(disk_can(&d, &rec, DISK_OP_ALLOCATE) != DISK_CAN);
    /* a system partition locks a disk that does not say so */
    d.system = false;
    CHECK(disk_can(&d, &data, DISK_OP_FORMAT) == DISK_NOT_SYSTEM);

    DiskInfo g = data_disk();
    DiskSeg a = seg_of(&data_parts[0]), b = seg_of(&data_parts[1]);
    DiskSeg hole = free_seg(MB + 100 * GB, 10 * GB);
    CHECK(disk_can(&g, &a, DISK_OP_FORMAT) == DISK_CAN);
    CHECK(disk_can(&g, &a, DISK_OP_DELETE) == DISK_CAN);
    CHECK(disk_can(&g, &a, DISK_OP_RESIZE) == DISK_CAN);
    CHECK(disk_can(&g, &hole, DISK_OP_CREATE) == DISK_CAN);
    CHECK(disk_can(&g, NULL, DISK_OP_SETUP) == DISK_CAN);
    CHECK(disk_can(&g, &hole, DISK_OP_FORMAT) == DISK_NOT_HERE);
    CHECK(disk_can(&g, &a, DISK_OP_CREATE) == DISK_NOT_HERE);
    CHECK(disk_can(&g, &a, DISK_OP_SETUP) == DISK_NOT_HERE);
    CHECK(disk_can(&g, NULL, DISK_OP_DELETE) == DISK_NOT_HERE);
    CHECK(disk_can(NULL, &a, DISK_OP_DELETE) == DISK_NOT_HERE);
    DiskPartInfo stale = data_parts[0];
    stale.length += MB;
    DiskSeg old = seg_of(&stale);
    CHECK(disk_can(&g, &old, DISK_OP_DELETE) == DISK_NOT_HERE);

    g.read_only = true;
    CHECK(disk_can(&g, &a, DISK_OP_FORMAT) == DISK_NOT_READONLY && disk_can(&g, &a, DISK_OP_LABEL) == DISK_NOT_READONLY);
    CHECK(disk_can(&g, &a, DISK_OP_BACKUP) == DISK_CAN);
    g.read_only = false;
    g.offline = true;
    CHECK(disk_can(&g, &a, DISK_OP_DELETE) == DISK_NOT_READONLY);
    g.offline = false;
    g.error = 5;
    CHECK(disk_can(&g, &a, DISK_OP_DELETE) == DISK_NOT_ENGINE);
    g.error = 0;
    g.style = DISK_OTHER;
    for (int op = 0; op < DISK_OPS; op++) CHECK(disk_can(&g, &a, (DiskOp)op) == DISK_NOT_STYLE);
    g.style = DISK_GPT;

    data_parts[0].locked = true;
    CHECK(disk_can(&g, &a, DISK_OP_FORMAT) == DISK_NOT_LOCKED && disk_can(&g, &a, DISK_OP_BACKUP) == DISK_NOT_LOCKED);
    CHECK(disk_can(&g, NULL, DISK_OP_SETUP) == DISK_NOT_LOCKED);
    CHECK(disk_can(&g, &b, DISK_OP_FORMAT) == DISK_CAN);
    data_parts[0].locked = false;

    data_parts[1].kind = DISK_PART_MOVING;       /* nothing but Continue */
    for (int op = 0; op < DISK_OP_RESUME; op++) CHECK(disk_can(&g, op == DISK_OP_SETUP || op == DISK_OP_CLONE ? NULL : &a, (DiskOp)op) != DISK_CAN);
    CHECK(disk_can(&g, &a, DISK_OP_DELETE) == DISK_NOT_MOVING);
#ifdef _WIN32
    CHECK(disk_can(&g, NULL, DISK_OP_RESUME) == DISK_CAN);
#endif
    data_parts[1].kind = DISK_PART_DATA;

    /* no serial number and no GUID: nothing that loses data, except setup */
    DiskPartInfo stick = part_at(1, MB, 30 * GB, DISK_PART_DATA, "FAT32");
    stick.guid[0] = 0;
    DiskInfo u = disk_of(DISK_MBR, 32 * GB, &stick, 1);
    u.serial[0] = 0;
    DiskSeg s = seg_of(&stick);
    CHECK(disk_can(&u, &s, DISK_OP_FORMAT) == DISK_NOT_IDENTITY);
    CHECK(disk_can(&u, &s, DISK_OP_DELETE) == DISK_NOT_IDENTITY);
    DiskInfo bad = g;                                        /* rule 17: a failing disk permits only what reads it */
    bad.health.level = DISK_HEALTH_FAILING;
    CHECK(disk_can(&bad, &a, DISK_OP_FORMAT) == DISK_NOT_HEALTH && disk_can(&bad, NULL, DISK_OP_SETUP) == DISK_NOT_HEALTH && disk_can(&bad, &a, DISK_OP_RESIZE) == DISK_NOT_HEALTH);
    CHECK(disk_can(&bad, &a, DISK_OP_BACKUP) != DISK_NOT_HEALTH && disk_can(&bad, NULL, DISK_OP_CLONE) != DISK_NOT_HEALTH);
    CHECK(disk_can(&u, NULL, DISK_OP_SETUP) == DISK_CAN);
    CHECK(disk_can(&u, &s, DISK_OP_LABEL) == DISK_CAN);
    CHECK(disk_can(&u, &s, DISK_OP_RESIZE) == DISK_NOT_FS);      /* NTFS only on Windows; FAT32 nowhere */
    stick.fs[0] = 0;
    CHECK(disk_can(&u, &s, DISK_OP_LABEL) == DISK_NOT_FS && disk_can(&u, &s, DISK_OP_LETTER) == DISK_NOT_FS);

    DiskInfo blank = disk_of(DISK_BLANK, 64 * GB, NULL, 0);
    DiskSeg whole = free_seg(0, 64 * GB);
    CHECK(disk_can(&blank, NULL, DISK_OP_SETUP) == DISK_CAN && disk_can(&blank, &whole, DISK_OP_SETUP) == DISK_CAN);
    CHECK(disk_can(&blank, &whole, DISK_OP_CREATE) == DISK_NOT_STYLE);

    DiskInfo full = disk_of(DISK_GPT, 1 * GB, parts, 128);
    for (int i = 0; i < 128; i++) parts[i] = part_at(i + 1, MB + (uint64_t)i * 4 * MB, 4 * MB, DISK_PART_DATA, "NTFS");
    DiskSeg tail = free_seg(600 * MB, 100 * MB);
    CHECK(disk_can(&full, &tail, DISK_OP_CREATE) == DISK_NOT_ROOM);
    DiskPartInfo four[4];
    for (int i = 0; i < 4; i++) four[i] = part_at(i + 1, MB + (uint64_t)i * 100 * MB, 100 * MB, DISK_PART_DATA, "NTFS");
    DiskInfo mbr = disk_of(DISK_MBR, 1 * GB, four, 4);
    CHECK(disk_can(&mbr, &tail, DISK_OP_CREATE) == DISK_NOT_ROOM);
    mbr.n_parts = 3;
    CHECK(disk_can(&mbr, &tail, DISK_OP_CREATE) == DISK_CAN);
    DiskSeg m0 = seg_of(&four[0]);
    CHECK(disk_can(&mbr, &m0, DISK_OP_ALLOCATE) != DISK_CAN);

    DiskPartInfo recovery = part_at(1, MB, 500 * MB, DISK_PART_RECOVERY, "NTFS");
    DiskInfo r = disk_of(DISK_GPT, 1 * GB, &recovery, 1);
    DiskSeg rs = seg_of(&recovery);
    CHECK(disk_can(&r, &rs, DISK_OP_DELETE) == DISK_NOT_KIND && disk_can(&r, &rs, DISK_OP_FORMAT) == DISK_NOT_KIND);

#ifdef _WIN32
    DiskPartInfo only = part_at(1, MB, 500 * MB, DISK_PART_DATA, "NTFS");
    DiskInfo one = disk_of(DISK_GPT, 1 * GB, &only, 1);
    DiskSeg os = seg_of(&only);
    CHECK(disk_can(&one, &os, DISK_OP_ALLOCATE) == DISK_NOT_ROOM);    /* no partition gives the space */
#endif
}

TEST(same_disk_and_confirm_word) {
    DiskInfo a = data_disk(), list[2];
    list[0] = a;
    list[0].number = 2;
    strcpy(list[0].serial, "OTHER");
    list[1] = a;
    list[1].number = 7;
    DiskList l = { list, 2 };
    CHECK(disk_find(&l, &a) == 1);
    CHECK(disk_same(&list[1], &a) && !disk_same(&list[0], &a));
    DiskPartInfo changed[2] = { data_parts[0], data_parts[1] };
    changed[1].length += MB;
    list[1].parts = changed;
    CHECK(disk_find(&l, &a) == 1 && !disk_same(&list[1], &a));
    list[1].size += 1;
    CHECK(disk_find(&l, &a) == -1);
    /* two disks with one identity, and neither at the old place: not sure */
    list[0] = a;
    list[1] = a;
    strcpy(list[0].path, "/dev/sdc");
    strcpy(list[1].path, "/dev/sdd");
    CHECK(disk_find(&l, &a) == -1);
    strcpy(list[1].path, a.path);
    CHECK(disk_find(&l, &a) == 1);

    char w[64];
    disk_confirm_word(&a, w, sizeof w);
    CHECK(!strcmp(w, "6789"));
    CHECK(disk_confirm_ok(&a, "6789") && disk_confirm_ok(&a, "  6789  "));
    CHECK(!disk_confirm_ok(&a, "678") && !disk_confirm_ok(&a, "67890") && !disk_confirm_ok(&a, "") && !disk_confirm_ok(&a, NULL));
    strcpy(a.serial, "  xy-abcD  ");
    disk_confirm_word(&a, w, sizeof w);
    CHECK(!strcmp(w, "abcD") && disk_confirm_ok(&a, "ABCD"));
    strcpy(a.serial, "7");
    disk_confirm_word(&a, w, sizeof w);
    CHECK(!strcmp(w, "7"));
    strcpy(a.serial, "ab\xc3\xa9\xc3\xa9\xc3\xa9");
    disk_confirm_word(&a, w, sizeof w);
    CHECK(!strcmp(w, "b\xc3\xa9\xc3\xa9\xc3\xa9"));
    a.serial[0] = 0;
    disk_confirm_word(&a, w, sizeof w);
    CHECK(!strcmp(w, "Test disk") && disk_confirm_ok(&a, "test DISK"));
    a.model[0] = 0;
    CHECK(!disk_confirm_ok(&a, ""));
}

TEST(labels_file_systems_and_words) {
    CHECK(disk_label_ok("NTFS", "") && disk_label_ok("NTFS", "Data \"1\" \\ here"));
    CHECK(disk_label_ok("NTFS", "12345678901234567890123456789012"));
    CHECK(!disk_label_ok("NTFS", "123456789012345678901234567890123"));
    CHECK(!disk_label_ok("NTFS", "a\nb") && !disk_label_ok("NTFS", "a\x7f") && !disk_label_ok("NTFS", "\xff"));
    CHECK(disk_label_ok("FAT32", "PHOTOS 2026") && !disk_label_ok("FAT32", "PHOTOS 20266"));
    CHECK(!disk_label_ok("FAT32", "a.b") && !disk_label_ok("fat32", "\xc3\xa9"));
    CHECK(disk_label_ok("exFAT", "\xc3\xa9t\xc3\xa9 2026") && !disk_label_ok("exFAT", "123456789012") && !disk_label_ok("exFAT", "a*b"));
    CHECK(disk_label_ok("ext4", "1234567890123456") && !disk_label_ok("ext4", "12345678901234567") && !disk_label_ok("ext4", "a/b"));
    CHECK(!disk_label_ok("xfs", "1234567890123") && disk_label_ok("btrfs", "root"));
    CHECK(!disk_label_ok("", "x") && !disk_label_ok("zfs", "x") && !disk_label_ok(NULL, "x"));
    CHECK(!disk_fs_fits("FAT32", 31 * MB) && disk_fs_fits("FAT32", 32 * MB) && disk_fs_fits("FAT32", 2 * TB));
    CHECK(!disk_fs_fits("FAT32", 2 * TB + MB) && disk_fs_fits("NTFS", 20 * TB) && !disk_fs_fits("zfs", GB));
    const char *fs[8];
    int n = disk_filesystems(fs, 8);
#ifdef _WIN32
    CHECK(n == 3 && !strcmp(fs[0], "NTFS"));
#else
    CHECK(n == 6 && !strcmp(fs[0], "ext4"));
#endif
    CHECK(disk_filesystems(fs, 1) == 1);
    for (int op = 0; op < DISK_OPS; op++) CHECK(disk_op_of(disk_op_word((DiskOp)op)) == op);
    CHECK(disk_op_of("wipe") == -1 && disk_op_of(NULL) == -1);
    char t[32];
    disk_size_text(2000000000000ull, t, sizeof t);
    CHECK(t[0] != 0);
}

static const DiskPartInfo *find(const DiskInfo *d, int number) {
    for (int i = 0; i < d->n_parts; i++)
        if (d->parts[i].number == number) return &d->parts[i];
    static const DiskPartInfo none = { 0 };                /* a missing partition fails the check, and the test goes on */
    return &none;
}

static bool sound(const DiskInfo *d) {
    for (int i = 0; i < d->n_parts; i++) {
        if (d->parts[i].start + d->parts[i].length > d->size) return false;
        if (i && d->parts[i].start < d->parts[i - 1].start + d->parts[i - 1].length) return false;
    }
    return true;
}

TEST(the_layout_after) {
    DiskInfo d = data_disk();
    DiskRequest r = { .op = DISK_OP_FORMAT, .disk = &d, .part = &data_parts[0] };
    strcpy(r.fs, "exFAT");
    strcpy(r.label, "New");
    DiskInfo *a = disk_after(&r);
    CHECK(a && !strcmp(find(a, 1)->fs, "exFAT") && !strcmp(find(a, 1)->label, "New") && !find(a, 1)->has_space);
    CHECK(!strcmp(data_parts[0].fs, "NTFS"));      /* a copy */
    disk_info_free(a);

    r.op = DISK_OP_LABEL;
    a = disk_after(&r);
    CHECK(a && !strcmp(find(a, 1)->label, "New") && !strcmp(find(a, 1)->fs, "NTFS"));
    disk_info_free(a);

    r.op = DISK_OP_LETTER;
    strcpy(r.letter, "q");
    a = disk_after(&r);
#ifdef _WIN32
    CHECK(a && !strcmp(find(a, 1)->mount, "Q:"));
#else
    CHECK(a && !find(a, 1)->mount[0]);
#endif
    disk_info_free(a);
    r.letter[0] = 0;
    r.mount = false;
    a = disk_after(&r);
    CHECK(a && !find(a, 1)->mount[0]);
    disk_info_free(a);

    DiskRequest c = { .op = DISK_OP_CREATE, .disk = &d, .offset = MB + 100 * GB, .size = 10 * GB };
    strcpy(c.fs, "NTFS");
    strcpy(c.letter, "auto");
    a = disk_after(&c);
    CHECK(a && a->n_parts == 3 && a->parts[1].number == 3 && a->parts[1].length == 10 * GB && sound(a));
    disk_info_free(a);
    c.size += MB;
    CHECK(!disk_after(&c));                        /* larger than the gap */
    c.offset = MB + 50 * GB;
    c.size = GB;
    CHECK(!disk_after(&c));                        /* inside a partition */

    r = (DiskRequest){ .op = DISK_OP_DELETE, .disk = &d, .part = &data_parts[0] };
    a = disk_after(&r);
    CHECK(a && a->n_parts == 1 && a->parts[0].number == 2);
    disk_info_free(a);

    r.op = DISK_OP_RESIZE;
    r.size = 105 * GB;
    a = disk_after(&r);
    CHECK(a && find(a, 1)->length == 105 * GB && find(a, 1)->free == 65 * GB);
    disk_info_free(a);
    r.size = 30 * GB;
    CHECK(!disk_after(&r));                        /* the files do not fit */
    r.size = 120 * GB;
    CHECK(!disk_after(&r));                        /* into the next partition */
    r.size = 0;
    CHECK(!disk_after(&r));                        /* only the range */

    DiskRequest s = { .op = DISK_OP_SETUP, .disk = &d };
    strcpy(s.style, "mbr");
    strcpy(s.fs, "NTFS");
    a = disk_after(&s);
    CHECK(a && a->style == DISK_MBR && a->n_parts == 1 && a->parts[0].start == MB && !a->guid[0] && sound(a));
    disk_info_free(a);
    DiskInfo huge = d;
    huge.size = 20 * TB;
    huge.usable_end = 20 * TB - MB;
    s.disk = &huge;
    CHECK(!disk_after(&s));                        /* MBR cannot */
    strcpy(s.style, "gpt");
    a = disk_after(&s);
    CHECK(a && a->style == DISK_GPT);
    disk_info_free(a);

#ifdef _WIN32
    DiskRequest al = { .op = DISK_OP_ALLOCATE, .disk = &d, .part = &data_parts[0], .from = 2, .size = 50 * GB };
    a = disk_after(&al);
    CHECK(a && find(a, 1)->length == 150 * GB && sound(a));
    if (a) {
        /* 10 GB of free space count first; the donor gives 40 GB and keeps its end */
        CHECK(find(a, 2)->start == MB + 150 * GB && find(a, 2)->length == 160 * GB && find(a, 2)->used == 50 * GB);
    }
    disk_info_free(a);
    al.size = 5 * GB;
    a = disk_after(&al);
    CHECK(a && find(a, 2)->start == data_parts[1].start && find(a, 2)->length == 200 * GB);
    disk_info_free(a);
    al.size = 400 * GB;
    CHECK(!disk_after(&al));
    al.part = &data_parts[1];                       /* the donor is before the target */
    al.from = 1;
    al.size = 30 * GB;
    a = disk_after(&al);
    CHECK(a && find(a, 2)->length == 230 * GB && sound(a));
    if (a) CHECK(find(a, 2)->start == MB + 80 * GB && find(a, 1)->length == 80 * GB);
    disk_info_free(a);
    al.from = 2;
    CHECK(!disk_after(&al));                        /* from itself */
    al.from = 9;
    CHECK(!disk_after(&al));
#endif

    DiskPartInfo empty_parts[1];
    DiskInfo t = disk_of(DISK_GPT, 1 * TB, empty_parts, 0);
    t.number = 3;
    strcpy(t.path, "/dev/sdc");
    strcpy(t.serial, "TARGET01");
    strcpy(t.guid, "99999999-2222-3333-4444-555555555555");
    DiskRequest cl = { .op = DISK_OP_CLONE, .disk = &d, .target = &t, .grow = true };
    a = disk_after(&cl);
    CHECK(a && a->n_parts == 2 && a->number == 3 && !strcmp(a->serial, "TARGET01") && sound(a));
    if (a) CHECK(a->parts[1].start + a->parts[1].length == 1 * TB - MB && !a->parts[0].mount[0]);
    disk_info_free(a);
    DiskInfo tiny = t;
    tiny.size = 50 * GB;
    tiny.usable_end = 50 * GB - MB;
    cl.target = &tiny;
    CHECK(!disk_after(&cl));                        /* no preview; the engine decides */
    char *json = disk_request_json(&cl, 3);
    CHECK(json != NULL);
    free(json);
    /* targets that must be refused */
    DiskInfo bad = t;
    cl.target = &d;
    CHECK(!disk_request_json(&cl, 3));
    cl.target = &bad;
    bad.system = true;
    CHECK(!disk_request_json(&cl, 3));
    bad = t;
    bad.read_only = true;
    CHECK(!disk_request_json(&cl, 3));
    bad = t;
    bad.serial[0] = bad.guid[0] = 0;
    CHECK(!disk_request_json(&cl, 3));
    bad = t;
    bad.number = d.number;
    strcpy(bad.path, d.path);
    CHECK(!disk_request_json(&cl, 3));
    bad = t;
    strcpy(bad.serial, d.serial);
    bad.size = d.size;
    CHECK(!disk_request_json(&cl, 3));
    bad = t;
    bad.style = DISK_OTHER;
    CHECK(!disk_request_json(&cl, 3));
    cl.target = NULL;
    CHECK(!disk_request_json(&cl, 3));

    DiskRequest b = { .op = DISK_OP_BACKUP, .disk = &d, .part = &data_parts[0] };
    strcpy(b.file, "image.pmi");
    CHECK(!disk_after(&b));
    DiskRequest rs = { .op = DISK_OP_RESTORE, .disk = &d, .offset = MB + 100 * GB, .size = 5 * GB };
    strcpy(rs.file, "image.pmi");
    a = disk_after(&rs);
    CHECK(a && a->n_parts == 3 && a->parts[1].length == 5 * GB && sound(a));
    disk_info_free(a);
    rs.size = 0;
    a = disk_after(&rs);
    CHECK(a && a->n_parts == 3 && a->parts[1].length == 10 * GB);
    disk_info_free(a);
    rs.part = &data_parts[0];
    a = disk_after(&rs);
    CHECK(a && a->n_parts == 2 && !find(a, 1)->fs[0]);
    disk_info_free(a);
    DiskRequest res = { .op = DISK_OP_RESUME, .disk = &d };
    CHECK(!disk_after(&res));
}

/* The request as a JSON tree; NULL when the request is refused. */
static JsonNode *parsed(const DiskRequest *r) {
    char *line = disk_request_json(r, 7);
    if (!line) return NULL;
    for (const char *p = line; *p; p++) CHECK((unsigned char)*p >= 0x20);
    JsonNode *n = json_parse(line, strlen(line));
    CHECK(n != NULL);
    free(line);
    return n;
}

TEST(request_json) {
    DiskInfo d = data_disk();
    strcpy(d.serial, "S\"N\\1\t\x01");
    strcpy(d.model, "Disk \xff \xc3\xa9");
    DiskRequest r = { .op = DISK_OP_FORMAT, .disk = &d, .part = &data_parts[0], .full = true };
    strcpy(r.fs, "NTFS");
    strcpy(r.label, "a\"b\\c \xc3\xa9\xf0\x9f\x92\xbe");
    JsonNode *n = parsed(&r);
    CHECK(n != NULL);
    const JsonNode *disk = json_get(n, "disk"), *part = json_get(n, "part"), *args = json_get(n, "args");
    CHECK(json_get_num(n, "v", 0) == 1 && json_get_num(n, "id", 0) == 7 && !strcmp(json_get_str(n, "req"), "plan"));
    CHECK(!strcmp(json_get_str(n, "op"), "format"));
    CHECK(json_get_str(disk, "serial") && !strcmp(json_get_str(disk, "serial"), d.serial));
    CHECK(json_get_str(disk, "model") && !strcmp(json_get_str(disk, "model"), "Disk \xef\xbf\xbd \xc3\xa9"));
    CHECK(json_get_num(disk, "size", 0) == (double)d.size && !strcmp(json_get_str(disk, "style"), "gpt"));
#ifdef _WIN32
    CHECK(json_get_num(disk, "number", -1) == 1 && !json_get(disk, "path"));
#else
    CHECK(!strcmp(json_get_str(disk, "path"), "/dev/sdb") && !json_get(disk, "number"));
#endif
    CHECK(json_get_num(part, "number", 0) == 1 && json_get_num(part, "start", 0) == (double)MB);
    CHECK(!strcmp(json_get_str(args, "label"), r.label) && json_get(args, "full")->type == JSON_TRUE);
    json_free(n);

    d = data_disk();
    d.guid[0] = 0;
    r = (DiskRequest){ .op = DISK_OP_DELETE, .disk = &d, .part = &data_parts[0] };
    n = parsed(&r);
    CHECK(n && json_get(json_get(n, "disk"), "guid")->type == JSON_NULL && json_get(n, "args")->count == 0);
    json_free(n);

    r.op = DISK_OP_LETTER;
    n = parsed(&r);
#ifdef _WIN32
    CHECK(n && json_get(json_get(n, "args"), "letter")->type == JSON_NULL);
#else
    CHECK(n && json_get(json_get(n, "args"), "mount")->type == JSON_FALSE);
#endif
    json_free(n);
    strcpy(r.letter, "e");
    n = parsed(&r);
#ifdef _WIN32
    CHECK(n && !strcmp(json_get_str(json_get(n, "args"), "letter"), "E"));
    json_free(n);
    strcpy(r.letter, "EF");
    CHECK(!parsed(&r));
    n = NULL;
#endif
    json_free(n);

    r.op = DISK_OP_RESIZE;
    r.letter[0] = 0;
    n = parsed(&r);
    CHECK(n && !json_get(json_get(n, "args"), "size"));
    json_free(n);

    DiskRequest c = { .op = DISK_OP_CREATE, .disk = &d, .offset = MB + 100 * GB, .size = GB };
    strcpy(c.fs, "FAT32");
    n = parsed(&c);
    CHECK(n && !json_get(n, "part") && json_get_num(json_get(n, "args"), "offset", 0) == (double)c.offset);
    CHECK(n && !strcmp(json_get_str(json_get(n, "args"), "letter"), "auto"));
    json_free(n);

    d = data_disk();
    DiskRequest b = { .op = DISK_OP_BACKUP, .disk = &d, .part = &data_parts[0] };
    CHECK(!parsed(&b));                             /* no file */
    strcpy(b.file, "C:\\Backups\\\"q\"\\image.pmi");
    n = parsed(&b);
    CHECK(n && !strcmp(json_get_str(json_get(n, "args"), "file"), b.file));
    json_free(n);
    strcpy(b.file, "bad\xff");
    CHECK(!parsed(&b));

    CHECK(!disk_request_json(&r, 0) && !disk_request_json(NULL, 1));
    d.system = true;
    r = (DiskRequest){ .op = DISK_OP_FORMAT, .disk = &d, .part = &data_parts[0] };
    strcpy(r.fs, "NTFS");
    CHECK(!disk_request_json(&r, 1));
    d.system = false;
    strcpy(r.fs, "zfs");
    CHECK(!disk_request_json(&r, 1));
    char *h = disk_health_json(&d, 4);
    CHECK(h && strstr(h, "\"req\":\"health\",\"disk\":{") != NULL);
    free(h);
}

int main(void) {
    RUN(segments_of_layouts);
    RUN(what_a_user_can_do);
    RUN(same_disk_and_confirm_word);
    RUN(labels_file_systems_and_words);
    RUN(the_layout_after);
    RUN(request_json);
    return TEST_EXIT();
}
