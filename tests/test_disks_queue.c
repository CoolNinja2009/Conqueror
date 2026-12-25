/* test-text: as it is
 * test_disks_queue.c: the list of planned changes (src/disks_queue.c): the states, the order, and the check of the real disk before
 * each change. It reads and writes no disk. */
#include "test.h"

#include <stdlib.h>

#include "disks_queue.h"

#define MB (1024ull * 1024ull)
#define GB (1024ull * MB)

static DiskPartInfo parts[4];
static DiskPartInfo part_at(int number, uint64_t start, uint64_t length, const char *label, const char *mount) {
    DiskPartInfo p = { .number = number, .start = start, .length = length, .kind = DISK_PART_DATA, .has_space = true, .used = 40 * GB, .free = length - 40 * GB };
    strcpy(p.fs, "NTFS");
    strcpy(p.label, label);
    strcpy(p.mount, mount);
    snprintf(p.guid, sizeof p.guid, "00000000-0000-0000-0000-%012d", number);
    return p;
}
/* F: 100 GB, G: 200 GB directly after it, then 100 GB free */
static DiskInfo disk(void) {
    parts[0] = part_at(1, MB, 100 * GB, "Games", "F:");
    parts[1] = part_at(2, MB + 100 * GB, 200 * GB, "Projects", "G:");
    DiskInfo d = { .number = 1, .size = 400 * GB, .sector = 512, .style = DISK_GPT, .parts = parts, .n_parts = 2, .usable_start = MB, .usable_end = 400 * GB - MB };
    strcpy(d.path, "/dev/sdb");
    strcpy(d.model, "Test disk");
    strcpy(d.serial, "ABC123456789");
    strcpy(d.guid, "11111111-2222-3333-4444-555555555555");
    return d;
}

static DiskRequest ask(DiskOp op, const DiskInfo *d, int part) {
    DiskRequest r = { .op = op, .disk = d, .part = part >= 0 ? &d->parts[part] : NULL };
    strcpy(r.fs, "NTFS");
    strcpy(r.style, "gpt");
    strcpy(r.letter, "none");
    return r;
}

static void states(void) {
    DiskInfo d = disk();
    DiskQueue q = { 0 };
    char s[300];
    int bad = -1;
    CHECK(!disk_queue_last(&q) && !disk_queue_is(&q, &d) && !disk_queue_loses(&q));

    /* shrink G:, then a partition in the space that this makes, then a name for it */
    DiskRequest r = ask(DISK_OP_RESIZE, &d, 1);
    r.size = 120 * GB;
    CHECK(disk_queue_add(&q, &r) && q.n == 1 && disk_queue_last(&q)->parts[1].length == 120 * GB);
    CHECK(d.parts[1].length == 200 * GB && disk_queue_is(&q, &d) && !disk_queue_loses(&q));
    disk_planned_text(&q.v[0], s, sizeof s);
    CHECK(strstr(s, "Resize ") && strstr(s, "Projects"));
    r = ask(DISK_OP_CREATE, disk_queue_last(&q), -1);
    r.offset = MB + 220 * GB;
    r.size = 150 * GB;
    CHECK(disk_queue_add(&q, &r) && q.n == 2 && disk_queue_last(&q)->n_parts == 3);
    r = ask(DISK_OP_LABEL, disk_queue_last(&q), 2);
    strcpy(r.label, "New");
    CHECK(disk_queue_add(&q, &r) && !strcmp(disk_queue_last(&q)->parts[2].label, "New"));
    CHECK(q.v[2].before->parts[2].label[0] == 0 && q.v[1].before->n_parts == 2);

    /* the second change needs the first, and the third needs the second */
    CHECK(!disk_queue_remove(&q, 0, &bad) && bad == 1 && q.n == 3);
    CHECK(!disk_queue_remove(&q, 1, &bad) && bad == 2 && q.n == 3);
    CHECK(!disk_queue_move(&q, 0, 2, &bad) && bad == 1 && q.n == 3 && q.v[0].r.op == DISK_OP_RESIZE);
    CHECK(disk_queue_remove(&q, 2, &bad) && q.n == 2);

    /* another change of F: can go anywhere */
    r = ask(DISK_OP_LABEL, disk_queue_last(&q), 0);
    strcpy(r.label, "Old");
    CHECK(disk_queue_add(&q, &r) && disk_queue_move(&q, 2, 0, &bad) && q.v[0].r.op == DISK_OP_LABEL && q.v[1].r.op == DISK_OP_RESIZE);
    CHECK(!strcmp(q.v[1].before->parts[0].label, "Old") && q.v[0].r.disk == q.v[0].before && q.v[1].r.part == &q.v[1].before->parts[1]);
    CHECK(!disk_queue_move(&q, 0, 3, &bad) && !disk_queue_move(&q, -1, 0, &bad) && !disk_queue_remove(&q, 7, &bad));

    /* what is not possible does not come in */
    r = ask(DISK_OP_CREATE, disk_queue_last(&q), -1);
    r.offset = MB;
    r.size = 10 * GB;
    CHECK(!disk_queue_add(&q, &r) && q.n == 3);
    r = ask(DISK_OP_RESIZE, disk_queue_last(&q), 1);      /* without a size: only the range */
    CHECK(!disk_queue_add(&q, &r));
    CHECK(!disk_queue_takes(DISK_OP_CLONE) && !disk_queue_takes(DISK_OP_BACKUP) && !disk_queue_takes(DISK_OP_RESTORE) && !disk_queue_takes(DISK_OP_RESUME));
    DiskInfo o = disk();
    strcpy(o.serial, "OTHER");
    r = ask(DISK_OP_LABEL, &o, 0);
    CHECK(!disk_queue_add(&q, &r) && !disk_queue_is(&q, &o));
    disk_queue_clear(&q);
    CHECK(!q.n && !q.v);
}

static void losses(void) {
    DiskInfo d = disk();
    DiskQueue q = { 0 };
    DiskRequest r = ask(DISK_OP_RESIZE, &d, 1);
    r.size = 120 * GB;
    CHECK(disk_queue_add(&q, &r));
    r = ask(DISK_OP_CREATE, disk_queue_last(&q), -1);
    r.offset = MB + 220 * GB;
    r.size = 50 * GB;
    CHECK(disk_queue_add(&q, &r));
    r = ask(DISK_OP_FORMAT, disk_queue_last(&q), 2);       /* the partition of the list has no files */
    CHECK(disk_queue_add(&q, &r) && !disk_queue_loses(&q));
    r = ask(DISK_OP_DELETE, disk_queue_last(&q), 0);
    CHECK(disk_queue_add(&q, &r) && disk_queue_loses(&q) && disk_queue_erases(&q, &d.parts[0]) && !disk_queue_erases(&q, &d.parts[1]));
    disk_queue_clear(&q);

    r = ask(DISK_OP_SETUP, &d, -1);
    CHECK(disk_queue_add(&q, &r) && disk_queue_erases(&q, &d.parts[0]) && disk_queue_erases(&q, &d.parts[1]) && disk_queue_last(&q)->n_parts == 1);
    r = ask(DISK_OP_LABEL, disk_queue_last(&q), 0);
    strcpy(r.label, "All");
    CHECK(disk_queue_add(&q, &r));
    /* after the set up the disk has another GUID, and its partition has one */
    DiskInfo real = disk();
    DiskPartInfo one = part_at(1, MB, 400 * GB - 3 * MB, "", "H:");
    strcpy(real.guid, "99999999-2222-3333-4444-555555555555");
    real.parts = &one;
    real.n_parts = 1;
    DiskRequest b;
    CHECK(disk_queue_is(&q, &real) && disk_queue_fits(&q, 1, &real) && !disk_queue_fits(&q, 0, &real));
    CHECK(disk_queue_bind(&q, 1, &real, &b) && b.part == &one && b.disk == &real && !strcmp(b.label, "All"));
    disk_queue_clear(&q);
}

static void real_disk(void) {
    DiskInfo d = disk();
    DiskQueue q = { 0 };
    DiskRequest r = ask(DISK_OP_RESIZE, &d, 1), b;
    r.size = 120 * GB;
    CHECK(disk_queue_add(&q, &r));
    r = ask(DISK_OP_CREATE, disk_queue_last(&q), -1);
    r.offset = MB + 220 * GB;
    r.size = 180 * GB - 2 * MB;                            /* all of the free space */
    CHECK(disk_queue_add(&q, &r));
    r = ask(DISK_OP_LABEL, disk_queue_last(&q), 2);
    strcpy(r.label, "New");
    CHECK(disk_queue_add(&q, &r));

    CHECK(disk_queue_bind(&q, 0, &d, &b) && b.disk == &d && b.part == &d.parts[1] && b.size == 120 * GB);
    CHECK(!disk_queue_fits(&q, 1, &d));                    /* the first change did not happen yet */
    /* the engine made G: 1 MiB larger than planned: the new partition starts after it */
    DiskInfo s1 = disk();
    s1.parts[1].length = 120 * GB + MB;
    CHECK(disk_queue_bind(&q, 1, &s1, &b) && b.offset == 220 * GB + 2 * MB && b.offset + b.size == 400 * GB - MB);
    /* another disk, another partition, a partition that moved, or one more */
    DiskInfo x = s1;
    strcpy(x.serial, "OTHER");
    CHECK(!disk_queue_fits(&q, 1, &x));
    x = s1;
    x.size += GB;
    CHECK(!disk_queue_fits(&q, 1, &x));
    x = s1;
    strcpy(x.guid, "99999999-2222-3333-4444-555555555555");
    CHECK(!disk_queue_fits(&q, 1, &x));
    x = s1;
    x.n_parts = 1;
    CHECK(!disk_queue_fits(&q, 1, &x));
    DiskPartInfo keep = s1.parts[1];
    s1.parts[1].start += 8 * MB;
    CHECK(!disk_queue_fits(&q, 1, &s1));
    s1.parts[1] = keep;
    strcpy(s1.parts[1].guid, "00000000-0000-0000-0000-000000000009");
    CHECK(!disk_queue_fits(&q, 1, &s1));
    s1.parts[1] = keep;
    s1.error = 5;
    CHECK(!disk_queue_fits(&q, 1, &s1));
    s1.error = 0;

    /* the first is done: the others start from the real disk */
    CHECK(disk_queue_done(&q, 1, &s1) && q.n == 2 && q.v[0].r.op == DISK_OP_CREATE && q.v[0].before->parts[1].length == 120 * GB + MB);
    CHECK(q.v[1].before->n_parts == 3);
    CHECK(!disk_queue_done(&q, 0, &x) && !q.n);            /* the disk is another one: nothing stays */
    r = ask(DISK_OP_LABEL, &d, 0);
    strcpy(r.label, "A");
    CHECK(disk_queue_add(&q, &r) && disk_queue_done(&q, 1, &d) && !q.n);
}

/* The BIOS partition of a Linux disk has 1 MiB. The next partition starts 1 MiB after it, so a place "within 2 MiB" is both of them. */
static void small_neighbours(void) {
    for (int style = 0; style < 2; style++) {
        DiskInfo d = disk();
        DiskQueue q = { 0 };
        DiskRequest b;
        d.parts[0] = part_at(1, MB, MB, "Small", "");
        d.parts[1] = part_at(2, 2 * MB, 100 * GB, "Files", "F:");
        d.parts[0].has_space = false;
        if (style) { d.style = DISK_MBR; d.guid[0] = d.parts[0].guid[0] = d.parts[1].guid[0] = 0; }
        DiskRequest r = ask(DISK_OP_LABEL, &d, 1);
        strcpy(r.label, "A");
        CHECK(disk_queue_add(&q, &r) && q.v[0].r.part == &q.v[0].before->parts[1] && !strcmp(q.v[0].after->parts[1].label, "A") && !strcmp(q.v[0].after->parts[0].label, "Small"));
        r = ask(DISK_OP_DELETE, disk_queue_last(&q), 1);
        CHECK(disk_queue_add(&q, &r) && q.v[1].after->n_parts == 1 && q.v[1].after->parts[0].start == MB);
        CHECK(!disk_queue_erases(&q, &d.parts[0]) && disk_queue_erases(&q, &d.parts[1]));
        CHECK(disk_queue_bind(&q, 0, &d, &b) && b.part == &d.parts[1]);
        CHECK(disk_queue_done(&q, 1, &d) && q.n == 1 && disk_queue_bind(&q, 0, &d, &b) && b.op == DISK_OP_DELETE && b.part == &d.parts[1]);
        /* the same for a partition that the list makes in this place */
        r = ask(DISK_OP_CREATE, disk_queue_last(&q), -1);
        r.offset = 2 * MB;
        r.size = 50 * GB;
        CHECK(disk_queue_add(&q, &r));
        r = ask(DISK_OP_FORMAT, disk_queue_last(&q), 1);
        CHECK(disk_queue_add(&q, &r) && q.v[2].r.part == &q.v[2].before->parts[1] && !disk_queue_erases(&q, &d.parts[0]));
        disk_queue_clear(&q);
    }
}

/* A change of a partition that the list makes must not go to the old partition in this place when its order changes. */
static void new_and_old_place(void) {
    DiskInfo d = disk();
    DiskQueue q = { 0 };
    int bad = -1;
    DiskRequest r = ask(DISK_OP_DELETE, &d, 0);
    CHECK(disk_queue_add(&q, &r));
    r = ask(DISK_OP_CREATE, disk_queue_last(&q), -1);
    r.offset = MB;
    r.size = 50 * GB;
    CHECK(disk_queue_add(&q, &r));
    r = ask(DISK_OP_LABEL, disk_queue_last(&q), 0);
    strcpy(r.label, "New");
    CHECK(disk_queue_add(&q, &r));
    CHECK(!disk_queue_move(&q, 2, 0, &bad) && bad == 2 && q.n == 3);
    /* a sheet that still has the real disk: its partition 0 is not the one of the list */
    r = ask(DISK_OP_FORMAT, &d, 0);
    CHECK(!disk_queue_add(&q, &r) && q.n == 3);
    disk_queue_clear(&q);
}

/* Set up asks for the word also when Windows sees no partition: the disk can have files that Windows does not know. */
static void set_up_of_an_empty_table(void) {
    DiskInfo d = disk();
    DiskQueue q = { 0 };
    d.n_parts = 0;
    d.guid[0] = 0;
    d.style = DISK_BLANK;
    DiskRequest r = ask(DISK_OP_SETUP, &d, -1);
    CHECK(disk_queue_add(&q, &r) && disk_queue_loses(&q));
    disk_queue_clear(&q);
}

/* Two sticks of one model, without serial numbers, at the same port: size and partitions are the same, the files are not. */
static void another_stick(void) {
    DiskInfo d = disk();
    DiskQueue q = { 0 };
    DiskRequest b;
    d.style = DISK_MBR;
    d.serial[0] = d.guid[0] = d.parts[0].guid[0] = 0;
    d.n_parts = 1;
    DiskRequest r = ask(DISK_OP_SETUP, &d, -1);
    CHECK(disk_queue_add(&q, &r) && disk_queue_bind(&q, 0, &d, &b));
    strcpy(d.parts[0].label, "Photos");
    CHECK(!disk_queue_fits(&q, 0, &d) && !disk_queue_bind(&q, 0, &d, &b));
    strcpy(d.parts[0].label, "Games");
    d.parts[0].used += GB;                                 /* a new file is no other disk */
    CHECK(disk_queue_fits(&q, 0, &d));
    strcpy(d.parts[0].fs, "exFAT");
    CHECK(!disk_queue_fits(&q, 0, &d));
    disk_queue_clear(&q);
}

static void many(void) {
    DiskInfo d = disk();
    DiskQueue q = { 0 };
    for (int i = 0; i < DISK_QUEUE_MAX + 3; i++) {
        DiskRequest r = ask(DISK_OP_LABEL, q.n ? disk_queue_last(&q) : &d, 0);
        snprintf(r.label, sizeof r.label, "N%d", i);
        CHECK(disk_queue_add(&q, &r) == (i < DISK_QUEUE_MAX));
    }
    int bad;
    CHECK(disk_queue_move(&q, 0, DISK_QUEUE_MAX - 1, &bad) && !strcmp(disk_queue_last(&q)->parts[0].label, "N0"));
    while (q.n) CHECK(disk_queue_remove(&q, q.n / 2, &bad));
    CHECK(!q.v);
}

int main(void) {
    RUN(states);
    RUN(losses);
    RUN(real_disk);
    RUN(small_neighbours);
    RUN(new_and_old_place);
    RUN(set_up_of_an_empty_table);
    RUN(another_stick);
    RUN(many);
    return TEST_EXIT();
}
