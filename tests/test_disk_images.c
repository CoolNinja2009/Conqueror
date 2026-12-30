/* test-text: as it is
 * test_disk_images.c: the model of images and virtual disks (src/disk_images.c). */
#include "test.h"

#include <stdlib.h>
#include <string.h>

#include "disk_images.h"
#include "disks_read.h"
#include "plat/plat_sync.h"
#include "plat/plat_time.h"
#include "util.h"

#define CHECK_STR(a, b) CHECK((a) && !strcmp((a), (b)))
#ifdef _WIN32
#define DIR "E:\\Images"
#define WSEP L"\\"
#define J_FILE "\"E:\\\\Images\\\\"
#else
#define DIR "/mnt/Images"
#define WSEP L"/"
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
static JsonNode *parse(const char *s) { return json_parse(s, strlen(s)); }

/* A partition that the model has no place for must not become an image of the full disk. */
TEST(partition_behind_the_last_place) {
    static DiskPartInfo many[IMAGE_ASK_PARTS + 1];
    DiskInfo d = disk_of();
    ImageAsk a;
    char t[600];
    for (int i = 0; i <= IMAGE_ASK_PARTS; i++) { many[i].number = i + 1; many[i].start = 1048576 + (uint64_t)i * 1048576; many[i].length = 1048576; }
    d.parts = many;
    d.n_parts = IMAGE_ASK_PARTS + 1;
    for (int i = IMAGE_ASK_PARTS - 1; i <= IMAGE_ASK_PARTS; i++) {
        image_ask_init(&a);
        image_ask_disk(&a, &d, &many[i]);
        strcpy(a.folder, DIR);
        CHECK(image_ask_wrong(&a, t, sizeof t) == (i == IMAGE_ASK_PARTS));
        char *j = image_ask_json(&a);
        CHECK((j != NULL) == (i < IMAGE_ASK_PARTS));
        free(j);
        image_ask_free(&a);
    }
}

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
    JsonNode *o = j ? parse(j) : NULL;
    CHECK(o != NULL);
    const JsonNode *src = json_get(o, "source"), *to = json_get(o, "target");
    CHECK_STR(json_get_str(json_get(src, "disk"), "serial"), "SN1");
    CHECK(!json_get(src, "parts") && !json_get(src, "lock"));
    /* where each number is: the engine counts in another way */
    const JsonNode *at = json_get(src, "numbers");
    CHECK(at && at->count == 3 && json_get_num(json_at(at, 1), "number", 0) == 2 && json_get_num(json_at(at, 1), "start", 0) == 1001048576.0);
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
    o = j ? parse(j) : NULL;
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
    CHECK(image_is("a.vdi") && image_is("a.E01") && image_is("sda-pt.sf") && image_is("sda1.ntfs-ptcl-img.gz.aa") && !image_is("sda1.txt"));
    CHECK(image_format_of("clonezilla") >= IMAGE_FOREIGN && image_format_of("iso") < IMAGE_FOREIGN);
    CHECK(image_format_of("qcow2") == IMAGE_QCOW2 && image_format_of("odd") == IMAGE_FORMATS && image_format_of(NULL) == IMAGE_FORMATS);
}

TEST(answers) {
    ImageInfo i = { 0 };
    JsonNode *o = parse("{\"number\":2,\"start\":1048576,\"length\":1000,\"fs\":\"NTFS\",\"label\":\"Data\",\"used\":500}"), *bad = parse("{\"start\":1}");
    CHECK(image_info_part(&i, o) && !image_info_part(&i, bad) && i.n_parts == 1);
    CHECK_STR(i.part[0].fs, "NTFS");
    for (int k = 0; k < 200; k++) image_info_part(&i, o);
    CHECK(i.n_parts == 128);
    json_free(o);
    json_free(bad);
    o = parse("{\"format\":\"cqimg\",\"kind\":\"dynamic\",\"size\":4000000000,\"file_size\":1000000,\"parts\":2,\"encrypted\":true,\"time\":1798000000000,\"parent\":null,\"meta\":{\"disk\":{\"model\":\"Test Disk\"}}}");
    CHECK(image_info_read(&i, o) && i.format == IMAGE_CQ && i.dynamic && i.encrypted && !i.has_parent && i.files == 2 && i.size == 4000000000ull);
    CHECK_STR(i.from, "Test Disk");
    json_free(o);
    o = parse("{\"format\":\"clonezilla\",\"size\":5,\"protected\":true,\"parent\":\"a.cqimg\",\"chain\":[{\"file\":\"b.cqimg\"},{\"file\":\"a.cqimg\"}],\"meta\":{\"without\":[{\"name\":\"sda2\"},{\"name\":\"sda3\"}]}}");
    CHECK(image_info_read(&i, o) && i.format == IMAGE_CLONEZILLA && i.is_protected && i.has_parent && i.chain == 2);
    CHECK_STR(i.before, "a.cqimg");
    CHECK_STR(i.without, "sda2, sda3");
    json_free(o);
    char *d = image_diff_json("a", "b", "p", 3);
    CHECK(d && strstr(d, "\"old\":{\"path\":\"a\"") && strstr(d, "\"new\":{\"path\":\"b\"") && strstr(d, "\"part\":3"));
    free(d);
    o = parse("{\"format\":\"new\",\"size\":5}");
    CHECK(!image_info_read(&i, o));
    json_free(o);
    ImageEnd e;
    char t[300];
    o = parse("{\"written\":true,\"checked\":true,\"file_size\":1000000,\"bad\":4096}");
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

/* ---- the real engine ------------------------------------------------------------------------------------------------------------- */

static DiskReadInfo end_info;
/* Runs one operation to its end. The rows go to `each`. The answer stays in the read. */
static DiskRead *go(const char *op, char *args, void (*each)(const JsonNode *, void *), void *u) {
    DiskRead *r = args ? disk_image_start(op, args, NULL) : NULL;
    uint64_t until = plat_ticks_ms() + 60000;
    free(args);
    memset(&end_info, 0, sizeof end_info);
    while (r && plat_ticks_ms() < until) {
        disk_read_info(r, &end_info);
        for (JsonNode *o; (o = disk_read_row(r)) != NULL; json_free(o)) if (each) each(o, u);
        if (end_info.state >= DISK_READ_DONE) break;
        plat_sleep(5);
    }
    if (end_info.state == DISK_READ_FAILED) printf("  %s: %s, %s\n", op, end_info.code, end_info.message);
    return r;
}
static char *here(const wchar_t *leaf) { wchar_t p[MAX_PATH * 2]; fx_path(p, leaf); return u8_dup_w(p); }
static void take_part(const JsonNode *o, void *u) { image_info_part(u, o); }
static void take_name(const JsonNode *o, void *u) { const char *n = json_get_str(o, "name"); size_t k = strlen(u); snprintf((char *)u + k, 200 - k, "%s;", n ? n : "?"); }
static bool same_file(const wchar_t *a, const wchar_t *b) {
    wchar_t pa[MAX_PATH * 2], pb[MAX_PATH * 2];
    fx_path(pa, a);
    fx_path(pb, b);
    FILE *f = _wfopen(pa, L"rb"), *g = _wfopen(pb, L"rb");
    bool same = f && g;
    for (int c = 0; same && c != EOF;) same = (c = fgetc(f)) == fgetc(g);
    if (f) fclose(f);
    if (g) fclose(g);
    return same;
}
static bool convert(const wchar_t *from, const char *from_password, const wchar_t *to, ImageFormat f, const char *password) {
    ImageAsk a;
    char *src = here(from), *dir = here(L""), *name = NULL;
    image_ask_init(&a);
    image_ask_file(&a, src);
    snprintf(a.file_password, sizeof a.file_password, "%s", from_password);
    snprintf(a.folder, sizeof a.folder, "%s", dir);
    name = u8_dup_w(to);
    snprintf(a.name, sizeof a.name, "%s", name);
    a.format = f;
    snprintf(a.password, sizeof a.password, "%s", password);
    snprintf(a.again, sizeof a.again, "%s", password);
    DiskRead *r = go("image_make", image_ask_json(&a), NULL, NULL);
    ImageEnd e = { 0 };
    if (end_info.state == DISK_READ_DONE) image_end_read(&e, disk_read_result(r));
    disk_read_free(r);
    image_ask_free(&a);
    free(src); free(dir); free(name);
    return end_info.state == DISK_READ_DONE && e.written && e.checked && !e.bad && e.size == 6 * 1048576;
}
static char *about(const wchar_t *leaf, const char *password, const char *fmt) {      /* fmt: one %s for the image */
    char *p = here(leaf), *r = image_ref_json(p, password, NULL), *a = r ? malloc(strlen(r) + strlen(fmt)) : NULL;
    if (a) sprintf(a, fmt, r);
    free(p); free(r);
    return a;
}

/* The full way of the page Images: convert with a password, look, check, convert back; an ISO file, its folders and one file of it. */
TEST(real_engine) {
    if (!disks_can_read(false)) { printf("  no ConquerorDisk\n"); return; }
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"disk.img");
    FILE *f = _wfopen(p, L"wb");
    CHECK(f != NULL);
    if (!f) return;
    uint32_t v = 1;
    for (int i = 0; i < 6 * 1048576; i++) { v = v * 1664525 + 1013904223; fputc(i / 1048576 == 2 ? 0 : v >> 24, f); }      /* one MiB is empty */
    fclose(f);
    CHECK(convert(L"disk.img", "", L"locked", IMAGE_CQ, "se\"cret \xC3\xA9"));
    CHECK(convert(L"locked.cqimg", "se\"cret \xC3\xA9", L"virtual", IMAGE_VHDX, ""));
    CHECK(convert(L"virtual.vhdx", "", L"back", IMAGE_RAW, ""));
    CHECK(same_file(L"disk.img", L"back.img"));

    ImageInfo i = { 0 };
    DiskRead *r = go("image_info", about(L"locked.cqimg", "wrong", "{\"image\":%s}"), NULL, NULL);
    CHECK(end_info.state == DISK_READ_FAILED && !strcmp(end_info.code, "password"));
    disk_read_free(r);
    r = go("image_info", about(L"locked.cqimg", "se\"cret \xC3\xA9", "{\"image\":%s}"), take_part, &i);
    CHECK(end_info.state == DISK_READ_DONE && image_info_read(&i, disk_read_result(r)) && i.format == IMAGE_CQ && i.encrypted && i.size == 6 * 1048576 && i.sector == 512);
    disk_read_free(r);
    r = go("image_verify", about(L"locked.cqimg", "se\"cret \xC3\xA9", "{\"image\":%s}"), NULL, NULL);
    CHECK(end_info.state == DISK_READ_DONE && !strcmp(json_get_str(disk_read_result(r), "result"), "ok"));
    disk_read_free(r);

    char *path = here(L"new.vhd"), *q = image_quote(path), *a = malloc(strlen(q) + 200);
    sprintf(a, "{\"path\":%s,\"format\":\"vhd\",\"kind\":\"dynamic\",\"size\":67108864}", q);
    disk_read_free(go("vdisk_new", a, NULL, NULL));
    CHECK(end_info.state == DISK_READ_DONE);
    disk_read_free(go("vdisk_resize", about(L"new.vhd", NULL, "{\"image\":%s,\"size\":134217728}"), NULL, NULL));
    CHECK(end_info.state == DISK_READ_DONE);
    free(path); free(q);

    fx_dir(L"tree"); fx_dir(L"tree" WSEP L"sub"); fx_dir(L"out");
    fx_file(L"tree" WSEP L"sub" WSEP L"one.txt", "hello");
    fx_file(L"tree" WSEP L"two.txt", "two");
    char *dir = here(L"tree"), *iso = here(L"tree.iso"), *out = here(L"out"), *qd = image_quote(dir), *qi = image_quote(iso), *qo = image_quote(out), names[200] = "";
    a = malloc(strlen(qd) + strlen(qi) + 60);
    sprintf(a, "{\"folder\":%s,\"path\":%s,\"label\":\"Tree\"}", qd, qi);
    disk_read_free(go("iso_make", a, NULL, NULL));
    CHECK(end_info.state == DISK_READ_DONE);
    memset(&i, 0, sizeof i);
    r = go("image_info", about(L"tree.iso", NULL, "{\"image\":%s}"), take_part, &i);
    CHECK(end_info.state == DISK_READ_DONE && image_info_read(&i, disk_read_result(r)) && i.format == IMAGE_ISO && i.n_parts == 1);
    disk_read_free(r);
    char fmt[600];
    snprintf(fmt, sizeof fmt, "{\"image\":%%s,\"part\":%d,\"folder\":\"sub\",\"from\":0,\"count\":500}", i.part[0].number);
    disk_read_free(go("image_list", about(L"tree.iso", NULL, fmt), take_name, names));
    CHECK_STR(names, "one.txt;");
    a = about(L"tree.iso", NULL, "{\"image\":%s");
    a = realloc(a, strlen(a) + strlen(qo) + 120);
    sprintf(a + strlen(a), ",\"part\":%d,\"conflict\":\"keep_both\",\"folder\":%s,\"items\":[\"sub/one.txt\"]}", i.part[0].number, qo);
    r = go("image_extract", a, NULL, NULL);
    CHECK(end_info.state == DISK_READ_DONE && json_get_num(disk_read_result(r), "files", 0) == 1);
    disk_read_free(r);
    CHECK(same_file(L"tree" WSEP L"sub" WSEP L"one.txt", L"out" WSEP L"one.txt"));
    free(dir); free(iso); free(out); free(qd); free(qi); free(qo);
    disks_session_end(5000);
}

/* A folder mount stops only its own folder, and a cut name ends with a whole character. */
TEST(mount_folder) {
    DiskInfo d = disk_of();
    ImageAsk a;
    char t[600], name[220];
    parts[1].label[0] = 0;
    strcpy(parts[1].mount, "C:\\mnt");
    image_ask_init(&a);
    image_ask_disk(&a, &d, NULL);
    strcpy(a.folder, "C:\\mnt2");
    CHECK(!image_ask_wrong(&a, t, sizeof t));
#ifdef _WIN32   /* on Linux, a backslash is a part of a name */
    strcpy(a.folder, "C:\\mnt\\x");
    CHECK(image_ask_wrong(&a, t, sizeof t));
#endif
    image_ask_disk(&a, &d, &d.parts[1]);
    CHECK_STR(a.name, "Drive C__mnt");
    memset(name, 'a', 198);
    strcpy(name + 198, "\xC3\xA9.vhdx");
    CHECK(image_ask_file(&a, name));
    CHECK(strlen(a.name) == 198);
    image_ask_free(&a);
}

int main(void) {
    fx_begin(L"disk-images");
    RUN(request);
    RUN(partition_behind_the_last_place);
    RUN(refused);
    RUN(mount_folder);
    RUN(files);
    RUN(answers);
    RUN(recent_images);
    RUN(real_engine);
    fx_end();
    return TEST_EXIT();
}
