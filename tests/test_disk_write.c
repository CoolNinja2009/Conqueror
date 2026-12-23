/* test-text: as it is
 * test_disk_write.c: the choice, the layout, the request and the texts of a clone and a restore (disk_write.h). It opens no disk. */
#include "test.h"

#include <stdlib.h>
#include <string.h>

#include "../src/disk_write.h"

#define CHECK_STR(is, want) do { const char *is_ = (is); bool ok_ = !strcmp(is_, want); if (!ok_) printf("  is: %s\n", is_); CHECK(ok_); } while (0)
#define MIB 1048576ull
#ifdef _WIN32
#define T_NUMBER "\"number\":3,"
#else
#define T_NUMBER "\"path\":\"disk3\","
#endif
#define GIB (1024 * MIB)

static DiskPartInfo parts[4];
static DiskInfo disk(int number, uint64_t size) {
    DiskInfo d = { 0 };
    d.number = number;
    d.size = size;
    d.sector = 512;
    d.style = DISK_GPT;
    d.usable_start = MIB;
    d.usable_end = size - MIB;
    snprintf(d.path, sizeof d.path, "disk%d", number);
    snprintf(d.model, sizeof d.model, "Model %d", number);
    snprintf(d.serial, sizeof d.serial, "SN%d", number);
    snprintf(d.guid, sizeof d.guid, "00000000-0000-0000-0000-00000000000%d", number);
    return d;
}
static DiskPartInfo part(int n, uint64_t start, uint64_t length, const char *fs, uint64_t used) {
    DiskPartInfo p = { 0 };
    p.number = n;
    p.start = start;
    p.length = length;
    p.kind = DISK_PART_DATA;
    p.used = used;
    p.has_space = used > 0;
    snprintf(p.fs, sizeof p.fs, "%s", fs);
    return p;
}
/* 100 GiB: a small FAT32 part, 60 GiB NTFS with 10 GiB used, a gap, 1 GiB unknown, 20 GiB exFAT. */
static DiskInfo source(void) {
    DiskInfo d = disk(1, 100 * GIB);
    parts[0] = part(1, MIB, 100 * MIB, "FAT32", 30 * MIB);
    parts[1] = part(2, 101 * MIB, 60 * GIB, "NTFS", 10 * GIB);
    parts[2] = part(3, 70 * GIB, GIB, "", 0);
    parts[3] = part(4, 71 * GIB, 20 * GIB, "exFAT", 5 * GIB);
    d.parts = parts;
    d.n_parts = 4;
    return d;
}
/* In order, aligned, without an overlap, and in the room. */
static bool sound(const WriteAsk *a) {
    uint64_t end = MIB;
    for (int i = 0; i < a->n; i++) {
        const WritePart *p = &a->part[i];
        if (!p->on) continue;
        if (p->to % MIB || p->to < end || p->size < p->min) return false;
        end = p->to + p->size;
    }
    return end <= write_room(a);
}

TEST(layout) {
    WriteAsk a;
    DiskInfo s = source(), same = disk(2, 100 * GIB), large = disk(3, 500 * GIB), small = disk(4, 60 * GIB), tiny = disk(5, 20 * GIB);
    write_ask_init(&a, WRITE_CLONE);
    write_ask_disk(&a, &s, 0);
    CHECK(a.n == 4);
#ifdef _WIN32
    CHECK(write_grower(&a) == 2);
#else
    CHECK(!write_grower(&a));                         /* the writer grows only ext on Linux */
    snprintf(a.part[2].fs, sizeof a.part[2].fs, "ext4");
    CHECK(write_grower(&a) == 3);
    a.part[2].fs[0] = 0;
#endif
    CHECK(a.part[1].min > 10 * GIB && a.part[1].min < 11 * GIB && a.part[3].min == 20 * GIB && a.part[2].min == GIB);

    write_target(&a, &same, true);                    /* as on the source, with its gaps */
    CHECK(write_layout(&a) && sound(&a) && a.part[2].to == 70 * GIB && a.part[1].size == 60 * GIB && !a.grow);
    write_target(&a, &same, false);
    CHECK(a.n_targets == 0);

    write_target(&a, &large, true);                   /* the NTFS part gets the rest */
#ifndef _WIN32
    a.grow = 2;
#endif
    CHECK(a.grow == 2 && write_layout(&a) && sound(&a) && a.part[1].size > 470 * GIB && a.part[0].size == 100 * MIB);
    CHECK(write_room(&a) - (a.part[3].to + a.part[3].size) < 2 * MIB);
    a.grow = 0;
    CHECK(write_layout(&a) && a.part[1].size == 60 * GIB && a.part[2].to == 70 * GIB);
    write_target(&a, &small, true);                   /* two targets: the smaller one decides */
    CHECK(a.n_targets == 2);
    CHECK(write_layout(&a) && sound(&a) && a.part[1].size < 60 * GIB && a.part[1].size > 35 * GIB && a.part[3].size == 20 * GIB);
    CHECK(write_target_no(&a, &tiny) != NULL);
    write_target(&a, &tiny, true);
    CHECK(a.n_targets == 2);
    /* without the exFAT part it fits on less */
    a.part[3].on = false;
    CHECK(!write_target_no(&a, &tiny) && write_least(&a) < 13 * GIB);
    write_target(&a, &tiny, true);
    CHECK(a.n_targets == 3 && write_layout(&a) && sound(&a));
    a.part[3].on = true;
    char why[300];
    CHECK(!write_layout(&a) && write_ask_wrong(&a, why, sizeof why) && strstr(why, "Too small"));
    write_ask_free(&a);
}

TEST(drag) {
    WriteAsk a;
    DiskInfo s = source(), large = disk(3, 500 * GIB);
    write_ask_init(&a, WRITE_CLONE);
    write_ask_disk(&a, &s, 0);
    write_target(&a, &large, true);
    CHECK(write_can_resize(&a, 1) && !write_can_resize(&a, 2) && !write_can_resize(&a, 4) && !write_can_resize(&a, -1));
    write_resize(&a, 1, 200 * GIB + 12345);
    CHECK(a.part[1].size == 200 * GIB && !a.grow && sound(&a) && write_layout(&a) && a.part[1].size == 200 * GIB);
    write_resize(&a, 1, 0);
    CHECK(a.part[1].size == a.part[1].min && sound(&a));
    write_resize(&a, 1, 4000 * GIB);
    CHECK(sound(&a) && write_room(&a) - (a.part[3].to + a.part[3].size) < 5 * MIB && a.part[1].size == write_most(&a, 1));
    write_resize(&a, 0, 10 * GIB);                    /* FAT can become smaller, not larger */
    CHECK(a.part[0].size == 100 * MIB);
    write_resize(&a, 0, 96 * MIB);
    CHECK(a.part[0].size == 96 * MIB && sound(&a));
    write_resize(&a, 3, GIB);
    CHECK(a.part[3].size == 20 * GIB);
    write_ask_free(&a);
}

TEST(one_partition) {
    WriteAsk a;
    char why[300];
    DiskInfo s = source(), t = disk(3, 500 * GIB), blank = disk(6, 500 * GIB);
    blank.style = DISK_BLANK;
    write_ask_init(&a, WRITE_CLONE_PART);
    write_ask_disk(&a, &s, 2);
    CHECK(!a.part[0].on && a.part[1].on && write_target_no(&a, &blank) != NULL);
    write_target(&a, &t, true);
    CHECK(write_ask_wrong(&a, why, sizeof why) && strstr(why, "place"));
    write_place(&a, 5 * GIB + 1000, 80 * GIB, 0);
    CHECK(a.part[1].to == 5 * GIB + MIB && a.part[1].size == 60 * GIB && !write_ask_wrong(&a, why, sizeof why));
    write_place(&a, 5 * GIB, 30 * GIB, 7);            /* into a smaller partition that is there */
    CHECK(a.part[1].to == 5 * GIB && a.part[1].size == 30 * GIB && !write_ask_wrong(&a, why, sizeof why));
    char *j = write_ask_json(&a);
    CHECK(j && strstr(j, "\"op\":\"clone_part\"") && strstr(j, "\"parts\":[{\"from\":2,\"start\":5368709120,\"length\":32212254720}],\"options\":{\"mode\":\"used\",\"check\":true}}"));
    free(j);
    DiskInfo *after = write_after(&a);
    CHECK(after && after->n_parts == 1 && after->parts[0].start == 5 * GIB && after->parts[0].number == 7);
    disk_info_free(after);
    write_place(&a, 5 * GIB, 5 * GIB, 7);
    CHECK(write_ask_wrong(&a, why, sizeof why) && strstr(why, "at least"));
    write_ask_free(&a);
}

TEST(saved_table) {
    WriteAsk a;
    char why[300];
    DiskInfo t = disk(3, 500 * GIB), blank = disk(6, 500 * GIB), windows = disk(7, 500 * GIB);
    blank.style = DISK_BLANK;
    windows.system = true;
    write_ask_init(&a, WRITE_TABLE);
    write_ask_table(&a, "C:\\t \"1\".json", &t);
    CHECK(a.op == WRITE_TABLE && a.n_targets == 1 && !write_ask_wrong(&a, why, sizeof why));
    char *s = write_ask_json(&a);
    CHECK(s && strstr(s, "{\"op\":\"table_write\",\"source\":{\"table\":\"C:\\\\t \\\"1\\\".json\"},\"targets\":[{") && !strstr(s, "\"parts\""));
    free(s);
    write_ask_table(&a, "C:\\t.json", &blank);           /* a disk that lost its table is the usual case */
    CHECK(a.n_targets == 1);
    write_ask_table(&a, "C:\\t.json", &windows);
    CHECK(!a.n_targets);
    write_ask_free(&a);
}

/* A stick with a file system and no table: Linux shows one partition from the start of the disk. */
TEST(no_table) {
    WriteAsk a;
    DiskInfo s = disk(1, 8 * GIB), t = disk(3, 16 * GIB);
    DiskPartInfo one = part(1, 0, 8 * GIB, "FAT32", GIB);
    s.style = DISK_MBR;
    s.parts = &one;
    s.n_parts = 1;
    write_ask_init(&a, WRITE_CLONE);
    write_ask_disk(&a, &s, 0);
    CHECK(!a.n && a.style == DISK_BLANK);
    write_target(&a, &t, true);
    char *j = write_ask_json(&a);
    CHECK(write_layout(&a) && j && !strstr(j, "\"parts\"") && !strstr(j, "\"grow\""));
    free(j);
    a.op = WRITE_CLONE_PART;
    s.number = 5;
    CHECK(write_target_no(&a, &s) != NULL);
    write_ask_free(&a);
}

TEST(targets) {
    WriteAsk a;
    DiskInfo s = source(), t = disk(3, 500 * GIB);
    write_ask_init(&a, WRITE_CLONE);
    write_ask_disk(&a, &s, 0);
    CHECK(!write_target_no(&a, &t) && write_target_no(&a, &s));
    t.system = true; CHECK(write_target_no(&a, &t)); t.system = false;
    t.read_only = true; CHECK(write_target_no(&a, &t)); t.read_only = false;
    t.sector = 4096; CHECK(write_target_no(&a, &t)); t.sector = 512;
    t.error = 5; CHECK(write_target_no(&a, &t)); t.error = 0;
    t.serial[0] = t.guid[0] = 0; CHECK(write_target_no(&a, &t));
    a.op = WRITE_COMPARE;                             /* a comparison only reads */
    CHECK(!write_target_no(&a, &t) && write_target_no(&a, &s));
    write_ask_free(&a);
    /* logical partitions: all go as they are */
    parts[3].logical = true;
    s.style = DISK_MBR;
    write_ask_init(&a, WRITE_CLONE);
    write_ask_disk(&a, &s, 0);
    DiskInfo small = disk(4, 60 * GIB), large = disk(3, 500 * GIB);
    CHECK(a.fixed && write_target_no(&a, &small) && !write_target_no(&a, &large));
    write_target(&a, &large, true);
    char *j = write_ask_json(&a);
    CHECK(write_layout(&a) && !write_can_resize(&a, 1) && j && !strstr(j, "\"parts\"") && !strstr(j, "\"grow\""));
    free(j);
    write_ask_free(&a);
}

TEST(images) {
    ImageInfo i = { 0 };
    WriteAsk a;
    snprintf(i.path, sizeof i.path, "C:\\a \"b\".cqimg");
    snprintf(i.style, sizeof i.style, "gpt");
    i.size = 100 * GIB;
    i.sector = 512;
    i.n_parts = 1;
    i.part[0] = (ImagePart){ .number = 3, .start = MIB, .length = 50 * GIB, .used = 5 * GIB, .fs = "NTFS", .label = "Data" };
    write_ask_init(&a, WRITE_RESTORE);
    CHECK(write_ask_image(&a, &i, "se\"cret", 0));
    DiskInfo t = disk(3, 40 * GIB);
    write_target(&a, &t, true);
    a.new_ids = a.all = a.no_check = true;
    char *j = write_ask_json(&a);
    CHECK(j && strstr(j, "\"source\":{\"image\":{\"path\":\"C:\\\\a \\\"b\\\".cqimg\",\"password\":\"se\\\"cret\"}},\"targets\":[{" T_NUMBER));
    CHECK(j && strstr(j, "\"from\":3,\"start\":1048576,") && strstr(j, "\"mode\":\"all\",\"check\":false,\"new_ids\":true}"));
    free(j);
    write_ask_free(&a);
    write_ask_init(&a, WRITE_TABLE);
    snprintf(a.file, sizeof a.file, "C:\\t.json");
    write_target(&a, &t, true);
    j = write_ask_json(&a);
    CHECK(j && strstr(j, "\"source\":{\"table\":\"C:\\\\t.json\"}") && !strstr(j, "\"parts\""));
    free(j);
    write_ask_free(&a);
}

TEST(plan_and_end) {
    WriteAsk a;
    WritePlan p;
    WriteEnd e;
    char t[600];
    DiskInfo s = source(), d = disk(3, 500 * GIB), d2 = disk(7, 500 * GIB);
    write_ask_init(&a, WRITE_CLONE);
    write_ask_disk(&a, &s, 0);
    write_target(&a, &d, true);
    write_target(&a, &d2, true);
    static const char plan[] = "{\"event\":\"done\",\"write\":4,\"can_apply\":true,\"battery\":-1,\"plan\":{\"loses_data\":true,\"min\":123,\"steps\":[{\"kind\":\"copy\",\"length\":5},{\"kind\":\"check\",\"length\":5}],"
                               "\"parts\":[{\"from\":2,\"start\":2097152,\"length\":3145728,\"min\":1048576}],\"checks\":[{\"id\":\"same_ids\",\"status\":\"warn\",\"detail\":\"x\"},{\"id\":\"new\",\"status\":\"warn\",\"detail\":\"A.\",\"fix\":\"B.\"}]}}";
    JsonNode *o = json_parse(plan, sizeof plan - 1);
    CHECK(write_plan_read(&p, &a, o) && p.number == 4 && p.can_apply && p.loses_data && p.bytes == 5 && p.n_checks == 2 && a.part[1].to == 2 * MIB && a.part[1].min == MIB);
    write_check_text(&p.check[0], t, sizeof t); CHECK(strstr(t, "New IDs"));
    write_check_text(&p.check[1], t, sizeof t); CHECK_STR(t, "A. B.");
    json_free(o);
    /* a failed check, a low battery, and an answer that is not a plan: no apply */
    static const char *const no[] = { "{\"write\":4,\"can_apply\":true,\"plan\":{\"checks\":[{\"id\":\"fit\",\"status\":\"fail\"}]}}", "{\"write\":4,\"can_apply\":true,\"plan\":{\"checks\":[{\"id\":\"fit\",\"status\":\"unknown\"}]}}",
                                      "{\"write\":4,\"can_apply\":false,\"battery\":20,\"plan\":{}}", "{\"can_apply\":true,\"plan\":{}}", "{\"write\":4}" };
    for (int i = 0; i < 5; i++) { o = json_parse(no[i], strlen(no[i])); write_plan_read(&p, &a, o); CHECK(!p.can_apply && p.loses_data); json_free(o); }

    static const char end[] = "{\"event\":\"done\",\"seconds\":9,\"result\":{\"written\":5000000000,\"checked\":true,\"bad\":[],\"targets\":[{\"path\":\"x\"},{\"path\":\"y\"}]}}";
    o = json_parse(end, sizeof end - 1);
    write_end_read(&e, &a, o);
    write_end_text(&e, &a, t, sizeof t);
    CHECK_STR(t, "Cloned to 2 disks and checked. 5 GB written.");
    json_free(o);
    static const char left[] = "{\"result\":{\"written\":5000000000,\"checked\":true,\"targets\":[{\"start_files\":{\"changed\":1,\"left\":[\"/boot/bcd\",\"partition 3\"]}},{\"start_files\":null}]}}";
    o = json_parse(left, sizeof left - 1);
    write_end_read(&e, &a, o);
    write_end_text(&e, &a, t, sizeof t);
    CHECK(e.start_left == 1 && e.good == 2 && strstr(t, "may not start"));
    json_free(o);
    static const char half[] = "{\"result\":{\"written\":5000000000,\"checked\":false,\"bad\":[{\"length\":1000000}],\"targets\":[{},{\"failed\":{\"code\":\"verify\",\"message\":\"m\"}}]}}";
    o = json_parse(half, sizeof half - 1);
    write_end_read(&e, &a, o);
    write_end_text(&e, &a, t, sizeof t);
    CHECK(e.good == 1 && e.failed == 1 && strstr(t, "Model 7 isn't complete") && strstr(t, "couldn't be read") && !strstr(t, "checked"));
    json_free(o);
    a.op = WRITE_COMPARE;
    static const char cmp[] = "{\"result\":{\"same\":false,\"different\":2000000}}";
    o = json_parse(cmp, sizeof cmp - 1);
    write_end_read(&e, &a, o);
    write_end_text(&e, &a, t, sizeof t);
    CHECK(strstr(t, "different in 2"));
    json_free(o);
    write_ask_free(&a);
}

int main(void) {
    RUN(layout);
    RUN(drag);
    RUN(one_partition);
    RUN(saved_table);
    RUN(no_table);
    RUN(targets);
    RUN(images);
    RUN(plan_and_end);
    return TEST_EXIT();
}
