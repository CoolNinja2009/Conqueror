/* test-text: as it is
 * test_disks_doc.c: the documents of the Disks view and their saved forms. */
#include "test.h"

#include <stdlib.h>
#include <string.h>

#include "disks_doc.h"

static DiskPartInfo parts[3] = {
    { .number = 1, .start = 1048576, .length = 500u << 20, .kind = DISK_PART_EFI, .type = "c12a7328-f81f-11d2-ba4b-00a0c93ec93b", .fs = "FAT32" },
    { .number = 2, .start = 600ull << 20, .length = 100ull << 30, .type = "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7", .label = "A <b> & \"c\"", .fs = "NTFS", .mount = "D:",
      .has_space = true, .used = 60ull << 30, .free = 40ull << 30 },
    { .number = 3, .start = (110ull << 30) + 512, .length = 10ull << 30, .type = "e6d6d379-f507-44c2-a23c-238f2a3df928" },
};
static DiskInfo disk = { .number = 1, .model = "Stub SSD 128GB", .serial = "S1", .size = 128035676160ull, .sector = 512, .physical_sector = 4096, .bus = DISK_BUS_SATA,
                         .style = DISK_GPT, .usable_start = 1048576, .usable_end = 128034000000ull, .parts = parts, .n_parts = 3 };

static const DocLine *fact(const DiskDoc *d, const char *name) {
    for (int i = 0; i < d->n; i++) if (d->line[i].kind == DOC_FACT && !strcmp(d->line[i].cell[0], name)) return &d->line[i];
    return NULL;
}
static bool is(const DiskDoc *d, const char *name, const char *value, DocTone tone) {
    const DocLine *l = fact(d, name);
    if (l && l->tone == tone && !strcmp(l->cell[1], value)) return true;
    printf("  %s: %s (%d)\n", name, l ? l->cell[1] : "missing", l ? (int)l->tone : -1);
    return false;
}
static void answer(DiskDoc *d, const char *op, const char *const *rows, int n, const char *done) {
    JsonNode *prev = NULL;
    for (int i = 0; i < n; i++) {
        JsonNode *r = json_parse(rows[i], strlen(rows[i]));
        CHECK(r);
        doc_answer_row(d, op, &disk, r, prev);
        json_free(prev);
        prev = r;
    }
    json_free(prev);
    JsonNode *o = json_parse(done, strlen(done));
    CHECK(o);
    doc_answer_end(d, op, &disk, o);
    json_free(o);
}

TEST(capacity_in_the_name) {
    static const struct { const char *model; uint64_t size; } c[] = {
        { "Samsung SSD 990 PRO 2TB", 2000000000000ull }, { "KINGSTON SNV2S1000G", 0 }, { "WDC WD40EZRZ-00GXCB0", 0 }, { "Ultra 64 GB", 64000000000ull },
        { "CT1.92TB", 0 }, { "Disk 1.92TB", 1920000000000ull }, { "", 0 }, { "USB 3.0 Stick", 0 }, { "512GBX", 0 } };
    for (int i = 0; i < (int)(sizeof c / sizeof *c); i++) {
        if (disk_label_capacity(c[i].model) != c[i].size) printf("  %s: %llu\n", c[i].model, (unsigned long long)disk_label_capacity(c[i].model));
        CHECK(disk_label_capacity(c[i].model) == c[i].size);
    }
}

TEST(facts_of_a_disk) {
    DiskDoc d = { 0 };
    CHECK(disk_alignment(&disk, &parts[0]) == 0 && disk_alignment(&disk, &parts[2]) == 2);
    CHECK(!strcmp(disk_pool_name(&parts[2]), "Linux LVM") && !disk_pool_name(&parts[1])[0]);
    doc_disk(&d, &disk);
    CHECK(is(&d, "Size in the name", "128 GB, as reported", DOC_PLAIN));
    CHECK(is(&d, "Alignment", "1 partition isn't aligned, so writes are slower", DOC_WATCH));
    doc_clear(&d);
    DiskInfo small = disk;
    small.size /= 4;
    doc_disk(&d, &small);
    CHECK(is(&d, "Size in the name", "128 GB. The disk reports less", DOC_WATCH));
    doc_clear(&d);
    doc_part(&d, &disk, &parts[1]);
    CHECK(is(&d, "First sector", "1,228,800", DOC_PLAIN) && is(&d, "Last sector", "210,943,999", DOC_PLAIN));
    doc_clear(&d);
    doc_parts(&d, &disk);
    CHECK(d.n >= 5 && d.line[0].kind == DOC_COLS && !strcmp(d.line[1].cell[6], "EFI system"));
    doc_clear(&d);
}

TEST(tables_and_boot_sectors) {
    DiskDoc d = { 0 };
    static const char *const rows[] = {
        "{\"area\":\"gpt\",\"name\":\"Revision\",\"value\":\"1.0\",\"offset\":520,\"length\":4}",
        "{\"area\":\"gpt\",\"name\":\"Header size\",\"value\":\"92\",\"offset\":524,\"length\":4}",
        "{\"area\":\"entry\",\"n\":1,\"type\":\"x\",\"type_name\":\"\",\"guid\":\"g\",\"first\":2048,\"last\":1000000,\"flags\":\"0x0\",\"name\":\"EFI\"}" };
    answer(&d, "table", rows, 3, "{\"style\":\"gpt\",\"main\":\"ok\",\"copy\":\"bad\",\"differences\":[\"The copy has 1 partition more.\"]}");
    CHECK(d.line[0].kind == DOC_HEAD && !strcmp(d.line[0].cell[0], "Main GPT") && d.line[1].kind == DOC_COLS && !strcmp(d.line[2].cell[2], "1 + 8"));
    CHECK(d.line[4].kind == DOC_HEAD && !strcmp(d.line[6].cell[2], "x") && !strcmp(d.line[6].cell[4], "1,000,000"));
    CHECK(is(&d, "Main GPT", "Correct", DOC_GOOD) && is(&d, "Copy of the GPT", "Damaged", DOC_BAD));
    CHECK(d.line[d.n - 1].kind == DOC_NOTE && d.line[d.n - 1].tone == DOC_WATCH);
    doc_clear(&d);
}

TEST(health_and_scan) {
    DiskDoc d = { 0 };
    static const char *const rows[] = { "{\"n\":5,\"name\":\"Replaced sectors\",\"value\":100,\"worst\":100,\"limit\":10,\"raw\":3,\"raw_text\":\"3\",\"state\":\"watch\"}",
                                        "{\"n\":null,\"name\":\"Power\",\"value\":null,\"raw\":12345678901234,\"state\":\"ok\"}" };
    answer(&d, "smart", rows, 2, "{\"level\":\"watch\",\"reason\":\"3 bad sectors were replaced.\",\"celsius\":38,\"wear_percent\":null,\"life_left_percent\":80,\"hours\":18452,"
           "\"bad_sectors\":3,\"cable_errors\":2,\"starts\":null}");
    CHECK(d.line[1].tone == DOC_WATCH && !strcmp(d.line[1].cell[6], "Watch"));
    CHECK(!d.line[2].cell[2][0] && !strcmp(d.line[2].cell[5], "12,345,678,901,234"));
    CHECK(is(&d, "Health", "Watch this disk. 3 bad sectors were replaced.", DOC_WATCH) && is(&d, "Life left", "80%", DOC_PLAIN) && is(&d, "Errors of the cable", "2", DOC_WATCH));
    CHECK(is(&d, "Time in use", "18,452 hours", DOC_PLAIN) && !fact(&d, "Starts") && !fact(&d, "Life used"));
    doc_clear(&d);
    answer(&d, "smart", NULL, 0, "{\"level\":\"good\",\"reason\":\"A note.\",\"bad_sectors\":1}");
    CHECK(is(&d, "Health", "Healthy. A note.", DOC_GOOD) && is(&d, "Bad sectors", "1", DOC_PLAIN));
    doc_clear(&d);
    answer(&d, "scan", NULL, 0, "{\"read\":1000000,\"seconds\":65,\"counts\":[1,2,3,4,5,0],\"bad\":2,\"bad_bytes\":8192}");
    CHECK(is(&d, "Time", "1 min 05 s", DOC_PLAIN) && fact(&d, "Can't be read")->tone == DOC_BAD);
    CHECK(d.line[d.n - 2].tone == DOC_WATCH && d.line[d.n - 1].tone == DOC_PLAIN);
    doc_clear(&d);
    answer(&d, "facts", NULL, 0, "{\"firmware\":\"1.0\",\"rpm\":0,\"link\":{\"now\":\"USB 480 Mb/s\",\"max\":\"USB 5 Gb/s\",\"slow\":\"Use a blue port.\"},\"trim\":null,\"native_size\":138035676160,\"hpa\":true}");
    CHECK(is(&d, "Speed of the link", "USB 480 Mb/s. The disk can do USB 5 Gb/s", DOC_PLAIN) && is(&d, "Kind", "No moving parts", DOC_PLAIN) && !fact(&d, "TRIM"));
    CHECK(fact(&d, "Hidden area")->tone == DOC_WATCH);
    doc_clear(&d);
}

TEST(answers_without_members_are_safe) {   /* an answer of a newer or a damaged reader */
    static const char *const ops[] = { "facts", "identify", "table", "boot", "map", "who", "file", "scan", "speed", "smart", "selftest", "check", "events", "users", "media_check", "new" };
    static const char *const row[] = { "{}", "{}" };
    for (int i = 0; i < (int)(sizeof ops / sizeof *ops); i++) {
        DiskDoc d = { 0 };
        answer(&d, ops[i], row, 2, "{}");
        char *t = doc_export(&d, "x", NULL, DOC_TEXT);
        CHECK(t);
        free(t);
        doc_clear(&d);
    }
}

TEST(saved_forms) {
    DiskDoc d = { 0 }, all = { 0 };
    doc_head(&d, "First");
    doc_fact(&d, DOC_GOOD, "Name", "\xC3\xA9 \"q\" \\ <x>");
    doc_fact(&d, DOC_PLAIN, "Longer name", "2");
    doc_cols(&d, 2, "A", "B");
    doc_row(&d, DOC_BAD, 2, "1", NULL);
    doc_note(&d, DOC_FAINT, "line\nbreak");
    doc_add(&all, &d);
    doc_add(&all, &d);
    CHECK(all.n == 12);
    char *t = doc_export(&d, "Title", "Today", DOC_TEXT);
    CHECK(t && !strcmp(t, "Title\nToday\n\nFirst\n-----\nName         \xC3\xA9 \"q\" \\ <x>\nLonger name  2\nA  B\n1\nline break\n"));
    if (t) printf("%s", strstr(t, "First") ? "" : t);
    free(t);
    t = doc_export(&d, "T<", NULL, DOC_HTML);
    CHECK(t && strstr(t, "<title>T&lt;</title>") && strstr(t, "&quot;q&quot;") && strstr(t, "<tr class=\"bad\"><td>1</td><td></td></tr>") && !strstr(t, "<x>"));
    free(t);
    t = doc_export(&all, "T", "D", DOC_JSON);
    JsonNode *o = t ? json_parse(t, strlen(t)) : NULL;
    CHECK(o);
    const JsonNode *s = json_at(json_get(o, "sections"), 1);
    CHECK(s && !strcmp(json_get_str(s, "title"), "First"));
    CHECK(!strcmp(json_str(json_at(json_at(json_get(s, "facts"), 0), 1)), "\xC3\xA9 \"q\" \\ <x>"));
    CHECK(json_get(json_at(json_get(s, "tables"), 0), "rows")->count == 1 && json_get(s, "notes")->count == 1);
    json_free(o);
    free(t);
    doc_clear(&d);
    t = doc_export(&d, "Empty", NULL, DOC_JSON);
    o = t ? json_parse(t, strlen(t)) : NULL;
    CHECK(o && json_get(o, "sections")->count == 0);
    json_free(o);
    free(t);
    doc_clear(&all);
}

static char *certificate(const char *json) {
    DiskDoc d = { 0 };
    JsonNode *o = json_parse(json, strlen(json));
    CHECK(o != NULL);
    doc_erase(&d, o);
    char *t = doc_export(&d, "Certificate", NULL, DOC_TEXT);
    json_free(o);
    doc_clear(&d);
    return t;
}
TEST(erase_certificate) {
    char *t = certificate("{\"result\":\"complete\",\"program\":\"ConquerorDiskWrite 1\",\"targets\":[{\"model\":\"M1\",\"serial\":\"S1\",\"size\":1000000000,\"method\":\"zeros\",\"passes\":1,\"verify\":\"sample\",\"level\":\"clear\",\"note\":\"ssd\","
        "\"result\":\"complete\",\"bytes_written\":1000000000,\"bytes_read\":5000,\"samples\":2000,\"checked\":true,\"bad\":[],\"bad_bytes\":0,\"start\":\"2026-12-24T01:02:03Z\",\"end\":\"2026-12-24T02:02:03Z\"}]}");
    CHECK(t && strstr(t, "Erased completely") && strstr(t, "Clear") && !strstr(t, "Purge") && strstr(t, "2,000 samples have no old data") && strstr(t, "2026-12-24 01:02:03 UTC") && strstr(t, "This is an SSD"));
    free(t);
    t = certificate("{\"targets\":[{\"model\":\"M2\",\"serial\":\"\",\"size\":5,\"method\":\"ata_secure\",\"level\":\"purge\",\"result\":\"complete\",\"checked\":true,\"verify\":\"sample\",\"samples\":3}]}");
    CHECK(t && strstr(t, "Purge") && strstr(t, "ATA Secure Erase") && strstr(t, "The disk gives none"));
    free(t);
    /* nothing good about a run that did not end, whatever the level says */
    t = certificate("{\"targets\":[{\"model\":\"M3\",\"level\":\"purge\",\"result\":\"stopped\",\"checked\":false},{\"model\":\"M4\",\"level\":\"purge\",\"result\":\"complete\",\"failed\":{\"code\":\"io\",\"message\":\"Gone.\"}},"
        "{\"model\":\"M5\",\"result\":\"not_complete\",\"bad_bytes\":4096,\"bad\":[{\"offset\":8192,\"length\":4096}]}]}");
    CHECK(t && !strstr(t, "Purge") && !strstr(t, "Erased completely") && strstr(t, "Only a part is erased") && strstr(t, "Gone.") && strstr(t, "8,192") && strstr(t, "No complete check"));
    free(t);
    t = certificate("{\"targets\":7}");
    CHECK(t != NULL);
    free(t);
}

int main(void) {
    RUN(capacity_in_the_name);
    RUN(facts_of_a_disk);
    RUN(tables_and_boot_sectors);
    RUN(health_and_scan);
    RUN(answers_without_members_are_safe);
    RUN(saved_forms);
    RUN(erase_certificate);
    return TEST_EXIT();
}
