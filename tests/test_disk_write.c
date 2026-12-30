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

TEST(mbr_on_a_large_disk) {
    WriteAsk a;
    DiskInfo s = source(), large = disk(3, 4000 * GIB);
    s.style = DISK_MBR;
    write_ask_init(&a, WRITE_CLONE);
    write_ask_disk(&a, &s, 0);
    write_target(&a, &large, true);
    a.grow = 2;
    CHECK(write_layout(&a) && sound(&a) && a.part[1].size > 1900 * GIB);
    for (int i = 0; i < a.n; i++) CHECK(a.part[i].to + a.part[i].size <= (uint64_t)UINT32_MAX * 512);
    a.gpt = true;
    CHECK(write_can_gpt(&a) && write_room(&a) > 3990 * GIB);
    a.gpt = false;
    a.target[0]->sector = 4096;                       /* the same number of sectors reaches 16 TB */
    CHECK(write_room(&a) == 4000 * GIB - MIB);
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
    /* another program deleted partition 1 of the MBR disk: the number 2 is another partition now */
    DiskPartInfo old[2] = { { .number = 1, .start = MIB, .length = 90 * GIB }, { .number = 2, .start = 100 * GIB, .length = 90 * GIB } };
    a.target[0]->parts = old;
    a.target[0]->n_parts = 2;
    write_place(&a, 100 * GIB, 90 * GIB, 2);
    CHECK(write_place_here(&a));
    old[0].number = 2;
    old[1].number = 3;
    CHECK(!write_place_here(&a));
    a.target[0]->n_parts = 0;
    CHECK(!write_place_here(&a));
    write_place(&a, 100 * GIB, 90 * GIB, 0);           /* free space, and then not */
    CHECK(write_place_here(&a));
    a.target[0]->n_parts = 2;
    CHECK(!write_place_here(&a));
    a.target[0]->parts = NULL;
    a.target[0]->n_parts = 0;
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
    t.sector = 520; CHECK(write_target_no(&a, &t)); t.sector = 512;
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

/* More partitions than the model has places for: a clone without the last ones would be wrong in silence. */
TEST(too_many_partitions) {
    static DiskPartInfo many[WRITE_PARTS + 1];
    WriteAsk a;
    char why[300];
    DiskInfo s = disk(1, 200 * GIB), t = disk(3, 500 * GIB);
    for (int i = 0; i <= WRITE_PARTS; i++) many[i] = part(i + 1, MIB + (uint64_t)i * GIB, GIB, "NTFS", MIB);
    s.parts = many;
    for (int n = WRITE_PARTS; n <= WRITE_PARTS + 1; n++) {
        s.n_parts = n;
        write_ask_init(&a, WRITE_CLONE);
        write_ask_disk(&a, &s, 0);
        write_target(&a, &t, true);
        CHECK(write_ask_wrong(&a, why, sizeof why) == (n > WRITE_PARTS));
        CHECK(n <= WRITE_PARTS || strstr(why, "more than 128 partitions"));
        write_ask_free(&a);
    }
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

static void row(WriteAsk *a, const char *text) { JsonNode *o = json_parse(text, strlen(text)); CHECK(o != NULL); write_values_row(a, o); json_free(o); }
static bool json_has(const WriteAsk *a, const char *want) {
    char *s = write_ask_json(a);
    JsonNode *o = s ? json_parse(s, strlen(s)) : NULL;
    bool ok = o && strstr(s, want);
    if (!ok) printf("  is: %s\n  want: %s\n", s ? s : "NULL", want);
    json_free(o);
    free(s);
    return ok;
}
#define T_FILES "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7"

static bool info_of(WriteAsk *a, const char *text) {
    JsonNode *o = json_parse(text, strlen(text));
    bool ok = o && write_media_info(&a->media, o);
    json_free(o);
    return ok;
}

TEST(repairs) {
    static WriteAsk a;
    char why[300], out[300];
    DiskInfo disk3 = disk(3, 100 * GIB), *d = &disk3;
    disk3.parts = parts;
    disk3.n_parts = 1;
    parts[0] = part(1, MIB, 4 * GIB, "NTFS", GIB);
    write_ask_init(&a, WRITE_FIX);
    write_ask_fix(&a, FIX_GPT, d, 1);
    CHECK(a.n_targets == 1 && a.into == 0 && !write_one_part(&a));       /* it is for the full disk */
    CHECK(write_ask_wrong(&a, why, sizeof why) && strstr(why, "save the old sectors"));
    snprintf(a.fix.undo, sizeof a.fix.undo, "C:\\x\\r.json");
    CHECK(!write_ask_wrong(&a, why, sizeof why));
    CHECK(json_has(&a, "{\"op\":\"gpt_repair\",") && json_has(&a, "],\"undo\":\"C:\\\\x\\\\r.json\"}"));
    a.fix.keep = 2;
    CHECK(json_has(&a, ",\"keep\":\"backup\",\"undo\""));

    /* a dynamic disk: only when it is offline, and only its table */
    write_ask_fix(&a, FIX_BASIC, d, 0);
    CHECK(!a.n_targets && write_fix_no(FIX_BASIC, d, NULL));
    DiskInfo dyn = disk3;
    DiskPartInfo one = part(1, 63 * 512, 90 * GIB, "", 0);
    snprintf(one.type, sizeof one.type, "0x42");
    dyn.parts = &one;
    dyn.style = DISK_OTHER;
    CHECK(disk_is_dynamic(&dyn) && !disk_is_dynamic(d) && write_fix_no(FIX_BASIC, &dyn, NULL));
    dyn.offline = true;
    CHECK(!write_fix_no(FIX_BASIC, &dyn, NULL));
    write_ask_fix(&a, FIX_GPT, &dyn, 0);
    CHECK(!a.n_targets);
    write_ask_fix(&a, FIX_BASIC, &dyn, 0);
    CHECK(a.n_targets == 1);
    snprintf(a.fix.undo, sizeof a.fix.undo, "C:\\r.json");
    CHECK(json_has(&a, "\"op\":\"to_basic\"") && json_has(&a, "],\"undo\":\"C:\\\\r.json\"}"));
    a.fix.gpt = true;
    CHECK(json_has(&a, "],\"style\":\"gpt\",\"undo\"") && !write_ask_wrong(&a, why, sizeof why));
    write_ask_fix(&a, FIX_BACK, &dyn, 0);                                  /* a change to a GPT that stopped leaves a dynamic disk, and its file takes it back */
    CHECK(a.n_targets == 1);
    DiskInfo off = *d;                                                     /* the disk after the change: still offline, so the sheet must open on "Take back" */
    off.offline = true;
    CHECK(write_fix_no(FIX_GPT, &dyn, NULL) && write_fix_no(FIX_MBR_CODE, &off, NULL) && write_fix_no(FIX_GPT, &off, NULL) && !write_fix_no(FIX_BACK, &off, NULL) && !write_fix_no(FIX_BACK, &dyn, NULL));
    dyn.read_only = true;
    write_ask_fix(&a, FIX_BASIC, &dyn, 0);
    CHECK(!a.n_targets);
    snprintf(one.type, sizeof one.type, "e75caf8f-f680-4cee-afa3-b001e56efc2d");
    CHECK(!disk_is_dynamic(&dyn));                                        /* Storage Spaces is another thing */

    write_ask_fix(&a, FIX_BOOT, d, 1);
    CHECK(write_one_part(&a) && a.into == 1 && a.place == d->parts[0].start && !a.fix.undo[0] && !a.fix.keep);
    snprintf(a.fix.undo, sizeof a.fix.undo, "C:\\r.json");
    CHECK(json_has(&a, "\"op\":\"boot_repair\"") && json_has(&a, ",\"number\":1,\"start\":") && json_has(&a, "\"from\":\"backup\""));
    a.fix.what = FIX_BOOT_NEW;
    CHECK(json_has(&a, "\"from\":\"values\""));
    write_ask_fix(&a, FIX_BOOT, d, 0);
    CHECK(write_ask_wrong(&a, why, sizeof why) && strstr(why, "partition"));
    write_ask_fix(&a, FIX_BACK, d, 0);
    CHECK(write_ask_wrong(&a, why, sizeof why));
    snprintf(a.file, sizeof a.file, "C:\\r.json");
    CHECK(!write_ask_wrong(&a, why, sizeof why) && json_has(&a, "\"op\":\"undo\"") && json_has(&a, ",\"file\":\"C:"));

    write_ask_lost(&a, d, 5368709120ull, 1073741824ull, "NTFS", "Old");
    snprintf(a.fix.undo, sizeof a.fix.undo, "C:\\r.json");
    CHECK(!write_ask_wrong(&a, why, sizeof why));
    CHECK(json_has(&a, "\"op\":\"table_add\"") && json_has(&a, ",\"start\":5368709120,\"length\":1073741824,\"undo\""));
    WriteEnd e = (WriteEnd){ .good = 1 };
    write_end_text(&e, &a, out, sizeof out);
    CHECK(!strcmp(out, "The partition is back in the table."));

    DiskPartInfo p = { .number = 1 };
    snprintf(p.fs, sizeof p.fs, "NTFS");
    CHECK(!write_fix_no(FIX_MFT, d, &p) && write_fix_no(FIX_FAT, d, &p) && write_fix_no(FIX_EXT4, d, &p) && write_fix_no(FIX_BOOT, d, NULL));
    p.fs[0] = 0;                                                         /* RAW: each file system can be the one */
    for (int i = FIX_BOOT; i <= FIX_EXT4; i++) CHECK(!write_fix_no((WriteFix)i, d, &p));
    p.encrypted = true;
    CHECK(write_fix_no(FIX_BOOT, d, &p) != NULL);
    write_ask_free(&a);
}

TEST(erases) {
    static WriteAsk a;
    char why[200];
    DiskInfo d = disk(3, 100 * GIB), e = disk(4, 200 * GIB);
    d.parts = parts;
    d.n_parts = 1;
    parts[0] = part(1, MIB, 50 * GIB, "NTFS", GIB);
    write_ask_edit(&a, WRITE_ERASE, &d, 0);
    CHECK(a.erase.what == ERASE_DISK && !write_one_part(&a) && !write_ask_wrong(&a, why, sizeof why));
    CHECK(json_has(&a, "{\"op\":\"erase\",") && json_has(&a, ",\"what\":\"disk\",\"method\":\"zeros\",\"passes\":1,\"verify\":\"sample\"}"));
    write_target(&a, &e, true);
    CHECK(a.n_targets == 2);
    DiskInfo *after = write_after(&a);
    CHECK(after && after->n_parts == 0 && after->style == DISK_BLANK);
    disk_info_free(after);
    a.erase.how = ERASE_TEST;
    a.erase.passes = 3;
    CHECK(json_has(&a, "\"method\":\"test\",\"passes\":1,\"verify\":\"full\"}"));        /* the test reads all that it wrote */
    a.erase.how = ERASE_OWN;
    CHECK(json_has(&a, "{\"op\":\"purge\",") && json_has(&a, ",\"method\":\"auto\"}") && !json_has(&a, "\"what\""));

    write_ask_edit(&a, WRITE_ERASE, &d, 1);
    CHECK(a.erase.what == ERASE_PART && write_one_part(&a) && a.into == 1);
    a.erase.how = ERASE_RANDOM;
    a.erase.check = ERASE_ALL;
    a.erase.passes = 3;
    CHECK(json_has(&a, "\"what\":\"partition\",\"method\":\"random\",\"passes\":3,\"verify\":\"full\",\"number\":1,\"start\":1048576}"));
    write_target(&a, &e, true);
    CHECK(a.n_targets == 1);                                   /* one partition is on one disk */
    write_ask_edit(&a, WRITE_ERASE, &d, 0);
    static const struct { const char *json; bool good, purge; const char *has; } ends[] = {
        { "{\"result\":{\"checked\":true,\"targets\":[{\"result\":\"complete\",\"level\":\"clear\",\"bad_bytes\":0}]}}", true, false, "The disk is erased and checked." },
        { "{\"result\":{\"checked\":true,\"targets\":[{\"result\":\"complete\",\"level\":\"purge\"}]}}", true, true, "erased and checked" },
        { "{\"result\":{\"checked\":false,\"targets\":[{\"result\":\"stopped\",\"level\":null}]}}", false, false, "Only a part is erased" },
        { "{\"result\":{\"checked\":false,\"targets\":[{\"result\":\"not_complete\",\"level\":\"purge\",\"bad_bytes\":4096}]}}", false, false, "Old data can still be there" },
        { "{\"result\":{\"checked\":false,\"targets\":[{\"result\":\"not_complete\",\"failed\":{\"code\":\"io\",\"message\":\"m\"}}]}}", false, false, "stopped answering" },
    };
    for (int i = 0; i < 5; i++) {
        WriteEnd end;
        char text[900];
        JsonNode *o = json_parse(ends[i].json, strlen(ends[i].json));
        write_end_read(&end, &a, o);
        write_end_text(&end, &a, text, sizeof text);
        CHECK((end.good == 1) == ends[i].good && end.purge == ends[i].purge && strstr(text, ends[i].has));
        json_free(o);
    }
    a.erase.what = ERASE_PART;
    CHECK(write_ask_wrong(&a, why, sizeof why));               /* no partition is chosen */
    d.system = true;
    write_ask_edit(&a, WRITE_ERASE, &d, 0);
    CHECK(a.n_targets == 0 && write_ask_wrong(&a, why, sizeof why));
    write_ask_free(&a);
}

TEST(media) {
    static WriteAsk a;
    char why[200];
    DiskInfo d = disk(3, 32 * GIB), e = disk(4, 32 * GIB), small = disk(5, 4 * GIB);
    write_ask_media(&a, "C:\\i\\w.iso");
    CHECK(write_ask_wrong(&a, why, sizeof why));               /* the file is not read yet */
    CHECK(info_of(&a, "{\"kind\":\"windows\",\"name\":\"Windows 11\",\"label\":\"CCCOMA_X64FRE EN\",\"size\":5000000000,\"uefi\":false,\"needs_split\":true,\"sum\":null,\"pack\":\"none\",\"by_files\":{\"uefi\":true,\"bios\":false,\"secure\":true}}"));
    CHECK(a.media.info.uefi && !a.media.info.bios && a.media.info.secure);      /* the way by files, not the disc itself */
    CHECK_STR(a.media.label, "CCCOMA_X64F");
    CHECK(write_ask_wrong(&a, why, sizeof why) && strstr(why, "stick"));
    write_target(&a, &d, true);
    write_target(&a, &e, true);
    CHECK(a.n_targets == 2 && !write_ask_wrong(&a, why, sizeof why));
    CHECK(json_has(&a, "{\"op\":\"media_windows\"") && json_has(&a, ",\"file\":\"C:\\\\i\\\\w.iso\",\"label\":\"CCCOMA_X64F\",\"scheme\":\"gpt\"}"));
    write_target(&a, &small, true);
    CHECK(write_ask_wrong(&a, why, sizeof why) && strstr(why, "too small"));
    write_target(&a, &small, false);
    a.media.answers = true;                                                    /* a choice in the group, not the group itself, makes a file */
    CHECK(!write_answer_file(&a.media) && json_has(&a, "\"scheme\":\"gpt\"}"));
    a.media.any_pc = a.media.quiet = true;
    char *x = write_answer_file(&a.media);
    CHECK(x && strstr(x, "BypassTPMCheck") && strstr(x, "<ProtectYourPC>3<") && !strstr(x, "LocalAccount") && !strstr(x, "DiskConfiguration") && !strstr(x, "AcceptEula") && !strstr(x, "HideEULAPage"));
    free(x);
    a.media.local = true;
    CHECK(write_ask_wrong(&a, why, sizeof why) && strstr(why, "user name"));
    static const char *const no[] = { "Administrator", "a&b", "a\"b", "a<b", " a", "a.", "123456789012345678901", "a%b", "..." };
    for (int i = 0; i < (int)(sizeof no / sizeof *no); i++) { snprintf(a.media.user, sizeof a.media.user, "%s", no[i]); CHECK(write_ask_wrong(&a, why, sizeof why)); }
    snprintf(a.media.user, sizeof a.media.user, "Ann \xC3\xA9");
    snprintf(a.media.info.arch, sizeof a.media.info.arch, "arm64");
    CHECK(!write_ask_wrong(&a, why, sizeof why));
    x = write_answer_file(&a.media);
    CHECK(x && strstr(x, "<Name>Ann \xC3\xA9</Name>") && strstr(x, "net user &quot;Ann \xC3\xA9&quot; /logon") && strstr(x, "processorArchitecture=\"arm64\"") && !strstr(x, "amd64"));
    free(x);
    CHECK(json_has(&a, ",\"unattend\":\"<?xml version=\\\"1.0\\\""));
    a.media.answers = false;
    CHECK(!write_answer_file(&a.media));
    snprintf(a.media.sum, sizeof a.media.sum, "12");
    CHECK(write_ask_wrong(&a, why, sizeof why));

    write_ask_media(&a, "/i/u.iso");
    CHECK(info_of(&a, "{\"kind\":\"linux\",\"size\":3000000000,\"hybrid\":true,\"persist\":\"casper\",\"sum\":\"aa\"}") && !a.media.files);
    a.media.sum[0] = 0;
    write_target(&a, &d, true);
    CHECK(json_has(&a, "\"op\":\"media_raw\"") && json_has(&a, ",\"file\":\"/i/u.iso\"}"));
    a.media.keep_gb = 8;
    CHECK(!write_ask_wrong(&a, why, sizeof why) && json_has(&a, "\"op\":\"media_linux\"") && json_has(&a, ",\"persist\":8589934592,\"kind\":\"casper\"}"));
    a.media.keep_gb = 64;
    CHECK(write_ask_wrong(&a, why, sizeof why));
    CHECK(info_of(&a, "{\"kind\":\"linux\",\"size\":3000000000,\"hybrid\":false,\"by_files\":{\"uefi\":true}}") && a.media.files);
    a.media.keep_gb = 0;
    CHECK(json_has(&a, "\"op\":\"media_files\""));

    CHECK(info_of(&a, "{\"kind\":\"linux\",\"size\":3000000000,\"hybrid\":false,\"by_files\":{\"uefi\":false,\"reasons\":[\"No start file.\"]}}"));
    CHECK(write_ask_wrong(&a, why, sizeof why) && strstr(why, "can't start"));
    CHECK_STR(a.media.info.reason, "No start file.");
    CHECK(info_of(&a, "{\"kind\":\"linux\",\"size\":null,\"file_size\":900000000,\"pack\":\"xz\",\"hybrid\":true,\"persist\":\"casper\",\"by_files\":null}"));
    CHECK(!a.media.files && !a.media.info.persist[0] && !a.media.info.size && !write_ask_wrong(&a, why, sizeof why) && json_has(&a, "\"op\":\"media_raw\""));
    CHECK(info_of(&a, "{\"kind\":\"windows\",\"size\":null,\"pack\":\"zip\",\"hybrid\":false}") && write_ask_wrong(&a, why, sizeof why) && strstr(why, "packed"));

    write_ask_media(&a, "/i/p.img");
    CHECK(info_of(&a, "{\"kind\":\"pi\",\"size\":3000000000}"));
    write_target(&a, &d, true);
    CHECK(!write_ask_wrong(&a, why, sizeof why) && json_has(&a, ",\"host\":\"raspberrypi\",\"ssh\":false}"));
    snprintf(a.media.user, sizeof a.media.user, "ann");
    CHECK(write_ask_wrong(&a, why, sizeof why) && strstr(why, "password"));
    snprintf(a.media.password, sizeof a.media.password, "a\"b");
    CHECK(!write_ask_wrong(&a, why, sizeof why) && json_has(&a, "\"user\":\"ann\",\"password\":\"a\\\"b\",\"ssh\""));
    snprintf(a.media.user, sizeof a.media.user, "root");
    CHECK(write_ask_wrong(&a, why, sizeof why));
    snprintf(a.media.user, sizeof a.media.user, "ann");
    snprintf(a.media.ssid, sizeof a.media.ssid, "Home");
    snprintf(a.media.psk, sizeof a.media.psk, "12345678");
    CHECK(write_ask_wrong(&a, why, sizeof why) && strstr(why, "country"));
    snprintf(a.media.country, sizeof a.media.country, "IN");
    CHECK(!write_ask_wrong(&a, why, sizeof why) && json_has(&a, "\"ssid\":\"Home\",\"psk\":\"12345678\",\"country\":\"IN\",\"ssh\":false}"));
    static WritePlan p;
    const char *told = "{\"write\":3,\"can_apply\":true,\"plan\":{\"loses_data\":true,\"persist\":{\"label\":\"persistence\",\"word\":\"persistence\",\"added\":false}}}";
    JsonNode *o = json_parse(told, strlen(told));
    CHECK(write_plan_read(&p, &a, o));
    CHECK_STR(a.media.word, "persistence");
    json_free(o);
    char end[600];
    WriteEnd done = { .good = 1, .checked = true };
    write_end_text(&done, &a, end, sizeof end);
    CHECK(strstr(end, "add the word persistence") != NULL);
    write_ask_free(&a);
    CHECK(!a.media.password[0]);
}

TEST(logical) {
    static WriteAsk a;
    char why[200];
    WriteEnd e = { .good = 1 };
    DiskInfo d = disk(3, 100 * GIB);
    d.parts = parts;
    d.n_parts = 2;
    parts[0] = part(1, MIB, 50 * GIB, "NTFS", GIB);
    parts[1] = part(5, 60 * GIB, 10 * GIB, "NTFS", GIB);
    write_ask_edit(&a, WRITE_LOGICAL, &d, 1);
    CHECK(write_ask_wrong(&a, why, sizeof why) && strstr(why, "GPT"));
    d.style = DISK_MBR;
    parts[1].logical = true;
    write_ask_edit(&a, WRITE_LOGICAL, &d, 1);
    CHECK(write_one_part(&a) && !write_ask_wrong(&a, why, sizeof why) && json_has(&a, "\"op\":\"logical\"") && json_has(&a, "\"number\":1,\"start\":1048576,\"to\":\"logical\"}"));
    CHECK(!write_after(&a));
    write_end_text(&e, &a, why, sizeof why);
    CHECK_STR(why, "The partition is a logical one, with all its files.");
    write_ask_edit(&a, WRITE_LOGICAL, &d, 5);
    CHECK(!write_ask_wrong(&a, why, sizeof why) && json_has(&a, "\"number\":5,\"start\":64424509440,\"to\":\"primary\"}"));
    write_ask_free(&a);
}

TEST(copy_as_gpt) {
    static WriteAsk a;
    char why[400];
    DiskInfo d = source(), t = disk(2, 100 * GIB), big = disk(4, 200 * GIB);
    write_ask_init(&a, WRITE_CLONE);
    write_ask_disk(&a, &d, 0);
    CHECK(!write_can_gpt(&a));
    a.gpt = a.efi = true;
    write_target(&a, &t, true);
    CHECK(json_has(&a, "\"check\":true}}"));                        /* a GPT disk is one already */
    a.gpt = a.efi = false;

    d.style = DISK_MBR;
    parts[3].logical = true;
    write_ask_disk(&a, &d, 0);
    write_target(&a, &t, true);
    CHECK(write_can_gpt(&a) && write_fixed(&a) && !json_has(&a, "\"parts\"") && json_has(&a, "\"check\":true}}"));
    a.gpt = true;
    CHECK(!write_fixed(&a) && write_layout(&a) && sound(&a) && json_has(&a, "\"parts\"") && json_has(&a, "\"style\":\"gpt\"}") && !json_has(&a, "efi"));
    uint64_t room = write_room(&a);
    a.efi = true;
    CHECK(room - write_room(&a) == 260 * MIB && write_layout(&a) && sound(&a) && json_has(&a, "\"style\":\"gpt\",\"efi\":272629760}"));
    DiskInfo *after = write_after(&a);
    CHECK(after && after->style == DISK_GPT);
    /* the picture has the new partition too, in the first space that is large enough */
    const DiskPartInfo *efi = NULL;
    int on = 0;
    for (int i = 0; i < a.n; i++) on += a.part[i].on;
    for (int i = 0; after && i < after->n_parts; i++) if (after->parts[i].kind == DISK_PART_EFI) efi = &after->parts[i];
    CHECK(after && efi && after->n_parts == on + 1 && efi->length == 260 * MIB && efi->start % MIB == 0 && efi->start + efi->length <= after->size - MIB);
    for (int i = 0; efi && i < after->n_parts; i++) CHECK(&after->parts[i] == efi || after->parts[i].start + after->parts[i].length <= efi->start || efi->start + efi->length <= after->parts[i].start);
    disk_info_free(after);
    CHECK(!write_ask_wrong(&a, why, sizeof why));
    /* and the smallest disk has space for it */
    uint64_t least = write_least(&a);
    a.efi = false;
    CHECK(least == write_least(&a) + 260 * MIB);
    a.efi = true;
    DiskInfo tight = disk(5, least - 100 * MIB);
    CHECK(write_target_no(&a, &tight) != NULL);

    /* a source that has one already: the choice for the last source does not stay */
    parts[0].kind = DISK_PART_EFI;
    CHECK(write_can_efi(&a));
    write_ask_disk(&a, &d, 0);
    CHECK(!a.gpt && !a.efi && write_can_gpt(&a) && !write_can_efi(&a));
    write_target(&a, &t, true);
    a.gpt = a.efi = true;
    CHECK(json_has(&a, "\"style\":\"gpt\"}") && !json_has(&a, "efi"));
    a.part[0].on = false;                                       /* it does not go over */
    CHECK(write_can_efi(&a));
    parts[0].kind = DISK_PART_DATA;

    /* a target with sectors of 4096 bytes: not with logical partitions, and not for NTFS and exFAT */
    big.sector = 4096;
    write_ask_disk(&a, &d, 0);
    a.gpt = a.efi = false;
    CHECK(write_target_no(&a, &big) != NULL);
    a.gpt = true;
    CHECK(!write_target_no(&a, &big));
    write_target(&a, &big, true);
    CHECK(a.n_targets == 1 && write_other_sector(&a) && write_ask_wrong(&a, why, sizeof why) && strstr(why, "NTFS"));
    a.part[1].on = false;
    CHECK(write_ask_wrong(&a, why, sizeof why) && strstr(why, "exFAT"));
    a.part[3].on = false;
    CHECK(!write_ask_wrong(&a, why, sizeof why));
    CHECK(write_target_no(&a, &t) != NULL);                    /* one job has one sector size */
    big.sector = 520;
    CHECK(write_target_no(&a, &big) != NULL);
    write_ask_init(&a, WRITE_CLONE_PART);
    write_ask_disk(&a, &d, 1);
    big.sector = 4096;
    CHECK(write_target_no(&a, &big) != NULL);
    write_ask_free(&a);
}

TEST(edits) {
    static WriteAsk a;
    char why[200];
    DiskInfo d = disk(3, 100 * GIB);
    d.parts = parts;
    d.n_parts = 1;
    parts[0] = part(1, MIB, 50 * GIB, "NTFS", GIB);
    snprintf(parts[0].type, sizeof parts[0].type, T_FILES);
    write_ask_edit(&a, WRITE_EDIT, &d, 1);
    CHECK(a.n_targets == 1 && !a.edit.known && a.into == 1);
    row(&a, "{\"area\":\"entry\",\"n\":1,\"first\":4096,\"type\":\"x\",\"flags\":\"0x0\",\"name\":\"other\"}");
    CHECK(!a.edit.known);
    row(&a, "{\"area\":\"entry\",\"n\":3,\"first\":2048,\"type\":\"" T_FILES "\",\"flags\":\"0xd000000000000001\",\"name\":\"Data\"}");
    CHECK(a.edit.known && a.edit.was.hidden && a.edit.was.read_only && a.edit.was.required && !a.edit.was.active);
    CHECK_STR(a.edit.now.name, "Data");
    CHECK(write_ask_wrong(&a, why, sizeof why) && strstr(why, "different"));
    a.edit.now.read_only = a.edit.now.required = a.edit.now.hidden = false;
    CHECK(!write_ask_wrong(&a, why, sizeof why));
    CHECK(json_has(&a, "\"edits\":[{\"number\":1,\"start\":1048576,\"hidden\":false,\"attributes\":{\"set\":[],\"clear\":[\"read_only\",\"required\"]}}]}"));
    a.edit.now = a.edit.was;
    snprintf(a.edit.now.name, sizeof a.edit.now.name, "A \"b\"");
    a.edit.new_guid = true;
    snprintf(a.edit.now.type, sizeof a.edit.now.type, "DE94BBA4-06D1-4D40-A16A-BFD50179D6AC");
    CHECK(!write_ask_wrong(&a, why, sizeof why) && json_has(&a, "\"type\":\"DE94BBA4-06D1-4D40-A16A-BFD50179D6AC\",\"name\":\"A \\\"b\\\"\",\"guid\":\"new\"}]"));
    snprintf(a.edit.now.type, sizeof a.edit.now.type, "0x07");
    CHECK(write_ask_wrong(&a, why, sizeof why));
    CHECK(!strstr(why, "0x07"));

    d.style = DISK_MBR;
    d.guid[0] = 0;
    snprintf(parts[0].type, sizeof parts[0].type, "0x17");
    write_ask_edit(&a, WRITE_EDIT, &d, 1);
    row(&a, "{\"area\":\"entry\",\"n\":1,\"first\":2048,\"type\":\"0x17\",\"flags\":\"0x80\",\"name\":\"\"}");
    CHECK(a.edit.known && a.edit.mbr && a.edit.was.hidden && a.edit.was.active);
    a.edit.now.hidden = a.edit.now.active = false;
    CHECK(!write_ask_wrong(&a, why, sizeof why) && json_has(&a, "{\"number\":1,\"start\":1048576,\"active\":false,\"hidden\":false}"));
    snprintf(a.edit.now.type, sizeof a.edit.now.type, "0x07");
    CHECK(write_ask_wrong(&a, why, sizeof why) && strstr(why, "not both"));
    CHECK(!write_after(&a));

    write_ask_edit(&a, WRITE_SERIAL, &d, 1);
    CHECK(!write_ask_wrong(&a, why, sizeof why) && json_has(&a, "\"op\":\"serial\"") && json_has(&a, "\"number\":1,\"start\":1048576,\"serial\":\"new\"}"));
    snprintf(a.edit.serial, sizeof a.edit.serial, "1A2B-3C4D");
    CHECK(!write_ask_wrong(&a, why, sizeof why) && json_has(&a, "\"serial\":\"1A2B-3C4D\"}"));
    snprintf(a.edit.serial, sizeof a.edit.serial, "1A2B-3C4");
    CHECK(write_ask_wrong(&a, why, sizeof why));
    snprintf(a.edit.serial, sizeof a.edit.serial, "\"1234567");
    CHECK(write_ask_wrong(&a, why, sizeof why));

    write_ask_edit(&a, WRITE_FAT32, &d, 1);
    snprintf(a.edit.label, sizeof a.edit.label, "PHOTOS");
    a.edit.cluster = 32768;
    CHECK(!write_ask_wrong(&a, why, sizeof why) && json_has(&a, "\"op\":\"format_fat32\"") && json_has(&a, "\"number\":1,\"start\":1048576,\"cluster\":32768,\"full\":false,\"label\":\"PHOTOS\"}"));

    write_ask_edit(&a, WRITE_CLEAR, &d, 0);
    CHECK(json_has(&a, "\"op\":\"clear\"") && json_has(&a, "\"style\":\"gpt\"}"));
    a.edit.none = true;
    CHECK(json_has(&a, "\"style\":\"none\"}"));
    DiskInfo e = disk(4, 200 * GIB);
    write_target(&a, &e, true);
    CHECK(a.n_targets == 2);                                /* more than one disk in one job */
    DiskInfo *after = write_after(&a);
    CHECK(after && after->n_parts == 0);
    disk_info_free(after);

    write_ask_edit(&a, WRITE_LAYOUT, &d, 0);
    write_target(&a, &e, true);
    CHECK(a.n_targets == 2 && json_has(&a, "\"style\":\"gpt\",\"parts\":[{\"type\":\"data\",\"fs\":\"fat32\"}]}"));
    a.edit.layout = LAYOUT_EQUAL;
    a.edit.count = 3;
    a.edit.mbr = true;
    snprintf(a.edit.label, sizeof a.edit.label, "LONGLABEL12");
    CHECK(json_has(&a, "\"label\":\"LONGLABEL1\"},{\"type\":\"data\",\"fs\":\"fat32\",\"label\":\"LONGLABEL2\"},{\"type\":\"data\",\"fs\":\"fat32\",\"label\":\"LONGLABEL3\"}]}"));
    a.edit.count = 5;
    CHECK(write_ask_wrong(&a, why, sizeof why));
    a.edit.layout = LAYOUT_START;
    a.edit.plain = true;
    CHECK(json_has(&a, "\"parts\":[{\"size\":536870912,\"type\":\"efi\",\"fs\":\"fat32\"},{\"type\":\"data\"}]}"));
    static WritePlan p;
    static const char plan[] = "{\"write\":4,\"can_apply\":true,\"battery\":-1,\"plan\":{\"loses_data\":true,\"min\":0,\"steps\":[],\"checks\":[],\"parts\":["
        "{\"target\":0,\"from\":0,\"number\":1,\"start\":1048576,\"length\":536870912,\"min\":0},{\"target\":0,\"from\":0,\"number\":2,\"start\":537919488,\"length\":1073741824,\"min\":0},"
        "{\"target\":1,\"from\":0,\"number\":1,\"start\":1048576,\"length\":536870912,\"min\":0}]}}";
    JsonNode *o = json_parse(plan, sizeof plan - 1);
    CHECK(write_plan_read(&p, &a, o) && p.can_apply && p.loses_data && p.number == 4);
    json_free(o);
    after = write_after(&a);
    CHECK(after && after->n_parts == 2 && after->parts[1].start == 537919488);
    disk_info_free(after);
    a.edit.layout = LAYOUT_SAVED;
    CHECK(write_ask_wrong(&a, why, sizeof why));
    snprintf(a.file, sizeof a.file, "C:\\t.json");
    CHECK(!write_ask_wrong(&a, why, sizeof why) && json_has(&a, "],\"from_table\":\"C:\\\\t.json\"}"));
    WriteEnd end;
    static const char done[] = "{\"seconds\":3,\"result\":{\"written\":5,\"checked\":true,\"bad\":[],\"targets\":[{\"path\":\"x\"},{\"path\":\"y\"}]}}";
    o = json_parse(done, sizeof done - 1);
    write_end_read(&end, &a, o);
    write_end_text(&end, &a, why, sizeof why);
    CHECK_STR(why, "2 disks are ready.");
    json_free(o);
    int n = 0;
    const char *type, *name;
    while (write_type_at(n, true, &type, &name)) { CHECK(write_type_ok(type, true) && write_type_name(type)); n++; }
    CHECK(n == 7);
    for (n = 0; write_type_at(n, false, &type, &name); n++) CHECK(write_type_ok(type, false) && write_type_name(type));
    CHECK(n == 6 && !write_type_name("0x99"));
    write_ask_free(&a);
}

static JsonNode *json(const char *t) { JsonNode *o = json_parse(t, strlen(t)); CHECK(o != NULL); return o; }
#define ISO(kind, name, files, rest) "{\"kind\":\"" kind "\",\"name\":\"" name "\",\"version\":\"13\",\"size\":3000000000,\"pack\":\"none\",\"by_files\":" files rest "}"
#define STARTS "{\"uefi\":true,\"bios\":false,\"secure\":true,\"reasons\":[]}"

TEST(several_systems) {
    static WriteAsk a;
    char why[300], out[300];
    DiskInfo d = disk(3, 32 * GIB), e = disk(4, 32 * GIB), small = disk(5, 5 * GIB);
    write_ask_init(&a, WRITE_STICKS);
    WriteMulti *m = &a.multi;
    CHECK(write_ask_wrong(&a, why, sizeof why) && multi_next(m) < 0);
    CHECK(multi_add(m, "C:\\i\\w.iso") == 1 && multi_add(m, "/i/a \"b\".iso") == 1 && multi_add(m, "C:\\i\\w.iso") == 0 && multi_add(m, "/i/c.iso") == 1);
    CHECK(multi_next(m) == 0 && multi_next(m) < 0);                             /* one read at a time */
    CHECK(write_ask_wrong(&a, why, sizeof why) && strstr(why, "reads the files"));
    JsonNode *o = json(ISO("windows", "Windows 11", STARTS, ",\"persist\":null"));
    multi_info(m, o);
    json_free(o);
    CHECK(m->item[0].windows && !m->item[0].keeps && !multi_item_no(m, 0));
    CHECK_STR(m->item[0].name, "Windows 11 13");
    CHECK(multi_next(m) == 1);
    o = json(ISO("linux", "Debian 13", STARTS, ",\"persist\":\"live\""));
    multi_remove(m, 1);                                                          /* the answer comes for a file that is gone */
    multi_info(m, o);
    CHECK(m->n == 2 && !m->item[1].known && m->at == 0 && !strcmp(m->item[1].file, "/i/c.iso"));
    CHECK(multi_next(m) == 1);
    multi_remove(m, 0);                                                          /* the file that is read moves in the list */
    multi_info(m, o);
    json_free(o);
    CHECK(m->n == 1 && m->item[0].known && m->item[0].keeps && multi_next(m) < 0);
    CHECK_STR(m->item[0].name, "Debian 13");
    CHECK(write_ask_wrong(&a, why, sizeof why) && strstr(why, "stick"));
    write_target(&a, &d, true);
    write_target(&a, &e, true);
    CHECK(a.n_targets == 2 && !write_ask_wrong(&a, why, sizeof why));
    m->item[0].keep_gb = 4;
    CHECK(multi_add(m, "/i/a \"b\".iso") == 1 && multi_next(m) == 1);
    o = json(ISO("linux", "Tails", STARTS, ""));
    multi_info(m, o);
    json_free(o);
    CHECK(!write_ask_wrong(&a, why, sizeof why) && json_has(&a, "{\"op\":\"media_multi\",\"targets\":[{"));
    CHECK(json_has(&a, ",\"items\":[{\"file\":\"/i/c.iso\",\"persist\":4294967296},{\"file\":\"/i/a \\\"b\\\".iso\"}]}"));
    write_target(&a, &small, true);
    CHECK(write_ask_wrong(&a, why, sizeof why) && strstr(why, "too small"));
    write_target(&a, &small, false);

    static const struct { const char *text, *why; } bad[] = {
        { NULL, "can't read" }, { ISO("linux", "x", "null", ""), "isn't an ISO" }, { "{\"kind\":\"linux\",\"pack\":\"xz\",\"by_files\":" STARTS "}", "isn't an ISO" },
        { ISO("linux", "x", "{\"uefi\":false,\"reasons\":[]}", ""), "UEFI" }, { "{\"other\":1}", "can't read" },
    };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        CHECK(multi_add(m, "/i/bad.iso") == 1 && multi_next(m) == 2);
        o = bad[i].text ? json(bad[i].text) : NULL;
        multi_info(m, o);
        json_free(o);
        CHECK(write_ask_wrong(&a, why, sizeof why) && strstr(why, "bad.iso") && strstr(why, bad[i].why));
        multi_remove(m, 2);
    }
    o = json(ISO("windows", "Windows 11", STARTS, ""));
    for (int i = 0; i < 2; i++) { CHECK(multi_add(m, i ? "/w2" : "/w1") == 1 && multi_next(m) == 2 + i); multi_info(m, o); }
    json_free(o);
    CHECK(!multi_item_no(m, 2) && strstr(multi_item_no(m, 3), "only one Windows") && write_ask_wrong(&a, why, sizeof why));
    for (int i = m->n; i < MULTI_MOST; i++) { char f[20]; snprintf(f, sizeof f, "/n%d", i); CHECK(multi_add(m, f) == 1); }
    CHECK(multi_add(m, "/more") == -1);

    WriteEnd end = { .good = 1, .checked = true };
    write_end_text(&end, &a, out, sizeof out);
    CHECK(strstr(out, "choose a system"));
    end = (WriteEnd){ .failed = 1 };
    snprintf(end.why, sizeof end.why, "No.");
    write_end_text(&end, &a, out, sizeof out);
    CHECK_STR(out, "No.");
    write_ask_free(&a);
}

TEST(usb_windows) {
    static WriteAsk a;
    char why[300], out[300];
    DiskInfo d = disk(3, 64 * GIB), e = disk(4, 64 * GIB), small = disk(5, 16 * GIB);
    write_ask_init(&a, WRITE_STICKS);
    CHECK(write_can_pause(&a));
    write_ask_free(&a);
    write_ask_init(&a, WRITE_USB_WINDOWS);
    CHECK(!write_can_pause(&a));                       /* dism goes on during a pause */
    CHECK(write_ask_wrong(&a, why, sizeof why));
    snprintf(a.file, sizeof a.file, "C:\\i\\w.iso");
    CHECK(write_ask_wrong(&a, why, sizeof why) && strstr(why, "reads the file"));
    usbwin_info(&a.usb, NULL);
    CHECK(a.usb.known && write_ask_wrong(&a, why, sizeof why) && strstr(why, "no Windows"));
    JsonNode *o = json("{\"kind\":\"windows\",\"editions\":[{\"index\":1,\"name\":\"Windows 11 Home\",\"size\":1},{\"index\":0,\"name\":\"No\"},{\"index\":6,\"name\":\"Windows 11 Pro\",\"size\":18000000000},{\"index\":7,\"name\":\"Windows 11 Pro N\"}]}");
    usbwin_info(&a.usb, o);
    json_free(o);
    CHECK(a.usb.n == 3 && a.usb.windows && a.usb.edition[a.usb.on].index == 6);
    CHECK(write_ask_wrong(&a, why, sizeof why) && strstr(why, "USB disk"));
    write_target(&a, &small, true);
    CHECK(write_ask_wrong(&a, why, sizeof why) && strstr(why, "too small"));
    write_target(&a, &e, true);
    write_target(&a, &d, true);
    CHECK(a.n_targets == 1 && a.target[0]->number == 3 && !write_ask_wrong(&a, why, sizeof why));      /* only one disk */
    CHECK(json_has(&a, "{\"op\":\"win_usb\",\"targets\":[{") && json_has(&a, ",\"file\":\"C:\\\\i\\\\w.iso\",\"index\":6}"));
    WriteEnd end = { .good = 1 };
    write_end_text(&end, &a, out, sizeof out);
    CHECK(strstr(out, "Windows is on the disk"));
    write_ask_free(&a);
}

int main(void) {
    RUN(edits);
    RUN(several_systems);
    RUN(usb_windows);
    RUN(erases);
    RUN(repairs);
    RUN(media);
    RUN(layout);
    RUN(drag);
    RUN(one_partition);
    RUN(saved_table);
    RUN(no_table);
    RUN(targets);
    RUN(too_many_partitions);
    RUN(images);
    RUN(plan_and_end);
    RUN(logical);
    RUN(copy_as_gpt);
    return TEST_EXIT();
}
