/* test-text: as it is
 * test_disk_images.c: the model of images and virtual disks (src/disk_images.c). */
#include "test.h"

#include <stdlib.h>
#include <string.h>

#include "disk_images.h"

#define CHECK_STR(a, b) CHECK((a) && !strcmp((a), (b)))
#ifdef _WIN32
#define DIR "E:\\Images"
#define J_FILE "\"E:\\\\Images\\\\"
#else
#define DIR "/mnt/Images"
#define J_FILE "\"/mnt/Images/"
#endif

static DiskPartInfo parts[3];
static DiskInfo disk_of(void) {
    DiskInfo d = { .number = 2, .size = 4000000000ull, .sector = 512, .style = DISK_GPT, .parts = parts, .n_parts = 3 };
    strcpy(d.model, "Test Disk");
    strcpy(d.serial, "SN1");
    memset(parts, 0, sizeof parts);
    for (int i = 0; i < 3; i++) { parts[i].number = i + 1; parts[i].start = 1048576 + (uint64_t)i * 1000000000; parts[i].length = 1000000000; }
    strcpy(parts[1].label, "Data");
    strcpy(parts[1].mount, "D:\\");
    parts[1].used = 200000000;
    return d;
}
static JsonNode *read(const char *s) { return json_parse(s, strlen(s)); }

TEST(request) {
    DiskInfo d = disk_of();
    ImageAsk a;
    char t[600];
    image_ask_init(&a);
    CHECK(image_ask_wrong(&a, t, sizeof t) && strstr(t, "goes into"));
    image_ask_disk(&a, &d, NULL);
    CHECK_STR(a.name, "Test Disk");
    CHECK(image_ask_wrong(&a, t, sizeof t) && strstr(t, "folder"));
    strcpy(a.folder, DIR);
    CHECK(!image_ask_wrong(&a, t, sizeof t));
    CHECK(image_ask_size(&a) == 2200000000ull);
    a.all = true;
    CHECK(image_ask_size(&a) == 4000000000ull);
    a.all = false;
    char *j = image_ask_json(&a);
    JsonNode *o = j ? read(j) : NULL;
    CHECK(o != NULL);
    const JsonNode *src = json_get(o, "source"), *to = json_get(o, "target");
    CHECK_STR(json_get_str(json_get(src, "disk"), "serial"), "SN1");
    CHECK(!json_get(src, "parts") && !json_get(src, "lock"));
    CHECK_STR(json_get_str(to, "format"), "cqimg");
    CHECK(json_get_num(to, "level", -1) == 3 && !json_get(to, "password") && !json_get(to, "part_size") && !json_get(to, "kind"));
    CHECK(j && strstr(j, J_FILE "Test Disk.cqimg\""));
    CHECK_STR(json_get_str(o, "mode"), "used");
    CHECK(json_get(o, "check") && json_get(o, "check")->type == JSON_TRUE);
    json_free(o);
    free(j);

    image_ask_disk(&a, &d, &d.parts[1]);
    CHECK_STR(a.name, "Data");
    CHECK(image_ask_size(&a) == 200000000 && image_ask_uses(&a, 1) && !image_ask_uses(&a, 0));
    a.parts = IMAGE_FAT;
    a.level = IMAGE_SMALL;
    strcpy(a.password, "se\"cret12");
    CHECK(image_ask_wrong(&a, t, sizeof t) && strstr(t, "same"));
    strcpy(a.again, a.password);
    a.snap[0].number = 2;
    strcpy(a.snap[0].path, "\\\\?\\GLOBALROOT\\x");
    a.n_snap = 1;
    a.live = true;
    j = image_ask_json(&a);
    o = j ? read(j) : NULL;
    src = json_get(o, "source");
    to = json_get(o, "target");
    CHECK(json_get(src, "parts") && json_get(src, "parts")->count == 1 && json_num(json_at(json_get(src, "parts"), 0), 0) == 2);
    CHECK_STR(json_get_str(json_at(json_get(src, "volumes"), 0), "path"), "\\\\?\\GLOBALROOT\\x");
    CHECK(json_get(src, "lock") && json_get(src, "lock")->type == JSON_FALSE);
    CHECK_STR(json_get_str(to, "password"), "se\"cret12");
    CHECK(json_get_num(to, "part_size", 0) == 4000000000.0 && json_get_num(to, "level", 0) == 12);
    json_free(o);
    free(j);
    strcpy(a.password, "short");
    strcpy(a.again, "short");
    CHECK(image_ask_wrong(&a, t, sizeof t) && strstr(t, "8"));
    a.format = IMAGE_VHDX;                                    /* the password isn't for this format */
    CHECK(!image_ask_wrong(&a, t, sizeof t));
    j = image_ask_json(&a);
    CHECK(j && !strstr(j, "password") && strstr(j, "\"kind\":\"dynamic\"") && strstr(j, ".vhdx\""));
    free(j);
    image_ask_free(&a);
    CHECK(!a.disk && !a.password[0]);
}

TEST(refused) {
    DiskInfo d = disk_of();
    ImageAsk a;
    char t[600];
    image_ask_init(&a);
    image_ask_disk(&a, &d, NULL);
    strcpy(a.folder, DIR);
    strcpy(a.name, "a/b");
    CHECK(image_ask_wrong(&a, t, sizeof t) && !image_ask_json(&a));
    strcpy(a.name, "a");
#ifdef _WIN32
    strcpy(a.folder, "d:\\Backup");
    CHECK(image_ask_wrong(&a, t, sizeof t) && strstr(t, "another disk"));
    image_ask_disk(&a, &d, &d.parts[0]);                      /* D: isn't a part of it */
    CHECK(!image_ask_wrong(&a, t, sizeof t));
#endif
    image_ask_disk(&a, &d, NULL);
    strcpy(a.folder, DIR);
    a.format = IMAGE_VHD;
    a.disk->sector = 4096;
    CHECK(image_ask_wrong(&a, t, sizeof t) && strstr(t, "4 KB"));
    a.disk->sector = 512;
    a.disk->size = 3000000000000ull;
    CHECK(image_ask_wrong(&a, t, sizeof t) && strstr(t, "2 TB"));
    image_ask_free(&a);
}

TEST(files) {
    ImageAsk a;
    char t[600];
    image_ask_init(&a);
#ifdef _WIN32
    CHECK(image_ask_file(&a, "E:\\Old\\pc.disk.vmdk"));
    CHECK_STR(a.folder, "E:\\Old\\");
#else
    CHECK(image_ask_file(&a, "/old/pc.disk.vmdk"));
    CHECK_STR(a.folder, "/old/");
#endif
    CHECK_STR(a.name, "pc.disk");
    a.format = IMAGE_VHDX;
    a.fixed = true;
    CHECK(image_ask_target(&a, t, sizeof t) && strstr(t, "pc.disk.vhdx"));
    strcpy(a.file_password, "x");
    char *j = image_ask_json(&a);
    CHECK(j && strstr(j, "\"source\":{\"path\":") && strstr(j, "\"kind\":\"fixed\"") && strstr(j, "\"password\":\"x\"}"));
    free(j);
    image_ask_free(&a);
    CHECK(image_is("a.CQIMG") && image_is("b.vhdx") && image_is("c.dd") && !image_is("d.txt") && !image_is(".iso"));
    CHECK(image_format_of("qcow2") == IMAGE_QCOW2 && image_format_of("odd") == IMAGE_FORMATS && image_format_of(NULL) == IMAGE_FORMATS);
}

TEST(answers) {
    ImageInfo i = { 0 };
    JsonNode *o = read("{\"number\":2,\"start\":1048576,\"length\":1000,\"fs\":\"NTFS\",\"label\":\"Data\",\"used\":500}"), *bad = read("{\"start\":1}");
    CHECK(image_info_part(&i, o) && !image_info_part(&i, bad) && i.n_parts == 1);
    CHECK_STR(i.part[0].fs, "NTFS");
    for (int k = 0; k < 200; k++) image_info_part(&i, o);
    CHECK(i.n_parts == 128);
    json_free(o);
    json_free(bad);
    o = read("{\"format\":\"cqimg\",\"kind\":\"dynamic\",\"size\":4000000000,\"file_size\":1000000,\"parts\":2,\"encrypted\":true,\"time\":1798000000000,\"parent\":null,\"meta\":{\"disk\":{\"model\":\"Test Disk\"}}}");
    CHECK(image_info_read(&i, o) && i.format == IMAGE_CQ && i.dynamic && i.encrypted && !i.has_parent && i.files == 2 && i.size == 4000000000ull);
    CHECK_STR(i.from, "Test Disk");
    json_free(o);
    o = read("{\"format\":\"new\",\"size\":5}");
    CHECK(!image_info_read(&i, o));
    json_free(o);
    ImageEnd e;
    char t[300];
    o = read("{\"written\":true,\"checked\":true,\"file_size\":1000000,\"bad\":4096}");
    image_end_read(&e, o);
    image_end_text(&e, t, sizeof t);
    CHECK(e.checked && strstr(t, "checked") && strstr(t, "couldn't be read"));
    json_free(o);
    image_end_read(&e, NULL);
    image_end_text(&e, t, sizeof t);
    CHECK(!e.written && strstr(t, "isn't checked"));
    CHECK(strcmp(image_fail_text("password", "x"), "x") && !strcmp(image_fail_text("odd", "x"), "x") && image_fail_text(NULL, NULL)[0]);
}

TEST(recent_images) {
    char *a = image_recent_add(NULL, "one"), *b = image_recent_add(a, "two"), *c = image_recent_add(b, "ONE"), *d = image_recent_drop(c, "two"), *e = image_recent_drop(d, "one");
    CHECK_STR(a, "one");
    CHECK_STR(b, "two\none");
    CHECK_STR(c, "ONE\ntwo");
    CHECK_STR(d, "ONE");
    CHECK_STR(e, "");
    free(a); free(b); free(c); free(d); free(e);
    char *l = NULL;
    for (int i = 0; i < 40; i++) { char n[16]; snprintf(n, sizeof n, "f%d", i); char *m = image_recent_add(l, n); free(l); l = m; }
    int n = 1;
    for (const char *s = l; s && *s; s++) n += *s == '\n';
    CHECK(n == 30 && l && !strncmp(l, "f39\n", 4));
    free(l);
}

int main(void) {
    RUN(request);
    RUN(refused);
    RUN(files);
    RUN(answers);
    RUN(recent_images);
    return TEST_EXIT();
}
