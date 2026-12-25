/* test_disk_found.c: the list of the files that a recovery found. */
#include "test.h"

#include <stdlib.h>
#include <string.h>

#include "disk_found.h"
#include "disks.h"
#include "disks_doc.h"
#include "disks_read.h"
#include "disk_images.h"
#include "plat/plat_disks.h"
#include "plat/plat_sync.h"
#include "util.h"

#define CHECK_STR(is, want) do { const char *is_ = (is); bool ok_ = !strcmp(is_, want); if (!ok_) printf("  is: %s\n", is_); CHECK(ok_); } while (0)

static Found f;
#define NOW 134270000000000000ull               /* 2026-06-27 */

static bool row(const char *text) {
    JsonNode *o = json_parse(text, strlen(text));
    bool ok = o && found_row(&f, o);
    json_free(o);
    return ok;
}
static const char *name(int i) { return i < f.n_view ? found_str(&f, f.file[f.view[i]].name) : ""; }
static void look(const char *q) { snprintf(f.query, sizeof f.query, "%s", q); found_view(&f, NOW); }

static void fill(void) {
    found_free(&f);
    CHECK(row("{\"event\":\"row\",\"files\":[{\"id\":\"m10\",\"path\":\"Users/Ann/Pictures\",\"name\":\"IMG_10.JPG\",\"size\":4000000,\"modified\":1782000000000,\"state\":\"complete\"},"
              "{\"id\":\"m2\",\"path\":\"Users/Ann/Pictures\",\"name\":\"img_9.jpg\",\"size\":3000000,\"modified\":1700000000000,\"state\":\"partly\"},"
              "{\"id\":\"m3\",\"path\":\"\",\"name\":\"tax \\u00e4.pdf\",\"size\":90000,\"modified\":null,\"state\":\"gone\",\"lost\":true},"
              "{\"id\":\"m4\",\"path\":\"Users/Ann\",\"name\":\"song.flac\",\"size\":30000000,\"modified\":1650000000000,\"state\":\"odd\"}]}"));
    CHECK(f.n == 4);
}

TEST(rows) {
    fill();
    CHECK(!row("{\"event\":\"row\",\"path\":\"x\"}"));
    CHECK(row("{\"files\":[{\"id\":\"q\",\"size\":5},{\"name\":\"no id\"},{\"id\":\"q\",\"name\":\"\"}]}") && f.n == 4);      /* not complete */
    CHECK(f.file[0].kind == FOUND_PICTURES && f.file[2].kind == FOUND_DOCUMENTS && f.file[3].kind == FOUND_SOUNDS);
    CHECK(f.file[2].lost && f.file[2].modified == INT64_MIN && f.file[3].state == FOUND_UNKNOWN);
    CHECK(found_kind("a.tar.gz") == FOUND_ARCHIVES && found_kind("README") == FOUND_OTHER && found_kind("a.") == FOUND_OTHER && found_kind("x.averyverylongone") == FOUND_OTHER);
}

TEST(filter) {
    fill();
    look("");
    CHECK(f.n_view == 4 && !strcmp(name(0), "img_9.jpg") && !strcmp(name(1), "IMG_10.JPG"));     /* natural order */
    look("img");
    CHECK(f.n_view == 2);
    look("*.jpg size:>3500000");
    CHECK(f.n_view == 1 && !strcmp(name(0), "IMG_10.JPG"));
    look("\\pictures");
    CHECK(f.n_view == 2);
    look("ext:pdf");
    CHECK(f.n_view == 1);
    look("date:2026-06");
    look("date:>2026-01-01");
    CHECK(f.n_view == 1);
    look("size:>zz");
    CHECK(f.wrong[0]);
    look("");
    CHECK(!f.wrong[0]);
    f.kinds = 1u << FOUND_PICTURES;
    f.states = 1u << FOUND_COMPLETE;
    look("");
    CHECK(f.n_view == 1);
    f.kinds = f.states = 0;
    f.sort = FOUND_BY_SIZE;
    f.down = true;
    look("");
    CHECK(!strcmp(name(0), "song.flac") && !strcmp(name(3), "tax \xC3\xA4.pdf"));
    f.sort = FOUND_BY_DATE;
    look("");
    CHECK(!strcmp(name(0), "IMG_10.JPG") && !strcmp(name(3), "tax \xC3\xA4.pdf"));                  /* without a date: the last */
}

TEST(marks) {
    fill();
    look("img");
    CHECK(!found_view_marked(&f));
    found_mark_view(&f, true);
    CHECK(found_view_marked(&f) && f.marked == 2 && f.marked_bytes == 7000000);
    look("ext:pdf");
    CHECK(f.marked == 2 && !found_view_marked(&f));             /* a mark that does not show stays */
    found_mark(&f, 2, true);
    found_mark(&f, 2, true);
    CHECK(f.marked == 3 && f.marked_bytes == 7090000);
    found_mark(&f, 99, true);
    int next = 0;
    char *s = found_ask(&f, &next, 2, "\"to\":\"D:\"");
    CHECK(s && !strcmp(s, "{\"to\":\"D:\",\"items\":[\"m10\",\"m2\"]}"));
    free(s);
    s = found_ask(&f, &next, 2, "");
    CHECK(s && !strcmp(s, "{\"items\":[\"m3\"]}"));
    free(s);
    CHECK(!found_ask(&f, &next, 2, ""));
}

TEST(many) {
    found_free(&f);
    char text[200];
    for (int i = 0; i < 100000; i++) {
        snprintf(text, sizeof text, "{\"files\":[{\"id\":\"%d\",\"path\":\"a/b\",\"name\":\"f%d.txt\",\"size\":%d,\"state\":\"complete\"}]}", i, 99999 - i, i);
        row(text);
    }
    look("f1");
    CHECK(f.n == 100000 && f.n_view == 11111 && !strcmp(name(0), "f1.txt") && !strcmp(name(1), "f10.txt"));
    found_mark_view(&f, true);
    int next = 0, jobs = 0;
    for (char *s; (s = found_ask(&f, &next, 5000, "")) != NULL; jobs++) free(s);
    CHECK(jobs == 3);
    char head[60000];
    memset(head, 'x', sizeof head);
    head[sizeof head - 1] = 0;
    next = 0;
    CHECK(!found_ask(&f, &next, 5000, head) && next == 0);      /* no room for a file in the line */
    found_free(&f);
    CHECK(!f.file && !f.n_view);
    found_view(&f, NOW);
}

TEST(lost_partitions) {
    LostPart p;
    static const char a[] = "{\"start\":1048576,\"length\":500000,\"fs\":\"ntfs\",\"label\":\"Data\",\"score\":92,\"why\":[\"A.\",\"B.\"],\"overlaps\":[2]}";
    JsonNode *o = json_parse(a, sizeof a - 1);
    CHECK(lost_part_read(&p, o) && p.start == 1048576 && p.in_table && p.score == 92 && !strcmp(p.why, "A. B.") && !strcmp(p.fs, "ntfs"));
    json_free(o);
    o = json_parse("{\"start\":5}", 11);
    CHECK(!lost_part_read(&p, o));
    json_free(o);
}

TEST(report) {
    DiskDoc d = { 0 };
    char t[300];
    const char *one = "{\"area\":\"file\",\"kind\":\"file\",\"path\":\"/a.jpg\",\"size\":1000,\"missing\":1000,\"at\":0}";
    JsonNode *o = json_parse(one, strlen(one));
    CHECK(o != NULL);
    rescue_report_row(&d, o);
    json_free(o);
    const char *w = "{\"area\":\"warning\",\"code\":\"file_system\",\"part\":2,\"text\":\"No file system.\"}", *s = "{\"files\":1,\"missing\":1000,\"unread\":4096}", *none = "{\"files\":0,\"unread\":4096}";
    o = json_parse(w, strlen(w));
    rescue_report_row(&d, o);
    json_free(o);
    CHECK(d.n == 3 && d.line[0].kind == DOC_COLS && d.line[1].kind == DOC_ROW && !strcmp(d.line[1].cell[0], "/a.jpg") && !strcmp(d.line[1].cell[2], "All of it") && d.line[2].kind == DOC_NOTE);
    doc_clear(&d);
    o = json_parse(s, strlen(s));
    rescue_report_end(o, t, sizeof t);
    CHECK(strstr(t, "1 file has") != NULL);
    json_free(o);
    o = json_parse(none, strlen(none));
    rescue_report_end(o, t, sizeof t);
    CHECK(strstr(t, "No file") != NULL);
    json_free(o);
}

TEST(rescue_folders) {
    static RescueAsk a;
    static char big[1100];
    CHECK(rescue_first(&a, "") && a.n_first == 0);
    /* test-text: off */
    CHECK(rescue_first(&a, " \"D:\\Photos\\2026\\\" ; Users/Ann;;/ ; /x y/") && a.n_first == 3);
    /* test-text: on */
    CHECK_STR(a.first[0], "/Photos/2026");
    CHECK_STR(a.first[1], "/Users/Ann");
    CHECK_STR(a.first[2], "/x y");
    CHECK(!rescue_first(&a, "a;b;c;d"));
    memset(big, 'a', sizeof big - 1);
    CHECK(!rescue_first(&a, big));
}

TEST(rescue) {
    RescueAsk a = { .target = "D:\\a \"b\".img", .depth = RESCUE_ALL };
    char *s = rescue_args(&a), t[400];
    CHECK(s && !strcmp(s, "{\"target\":\"D:\\\\a \\\"b\\\".img\",\"phases\":\"all\",\"retries\":3,\"first\":\"used\",\"cells\":600}"));
    free(s);
    a.depth = RESCUE_QUICK;
    a.only_used = a.cool = a.reverse = true;
    a.n_first = 2;
    snprintf(a.first[0], sizeof a.first[0], "/Users/Ann");
    snprintf(a.first[1], sizeof a.first[1], "/x");
    s = rescue_args(&a);
    JsonNode *o = s ? json_parse(s, strlen(s)) : NULL;
    CHECK(o && json_get(o, "files") && json_get(o, "files")->count == 2 && json_get_num(o, "max_temp", 0) == 55 && json_get(o, "only_used") && !json_get(o, "first"));
    json_free(o);
    free(s);
    RescueEnd e = { .size = 1000000, .rescued = 1000000, .ended = "complete" };
    rescue_end_text(&e, t, sizeof t);
    CHECK(rescue_end_good(&e) && strstr(t, "All of the disk"));
    e.rescued = 990000; e.bad = 10000;
    rescue_end_text(&e, t, sizeof t);
    CHECK(!rescue_end_good(&e) && strstr(t, "couldn't be read") && !strstr(t, "tried"));
    e.untried = 5;
    rescue_end_text(&e, t, sizeof t);
    CHECK(strstr(t, "isn't tried"));
    snprintf(e.ended, sizeof e.ended, "gone");
    rescue_end_text(&e, t, sizeof t);
    CHECK(strstr(t, "doesn't answer"));
    CHECK(strstr(recover_fail_text("same_disk", "m"), "another disk") && !strcmp(recover_fail_text("odd", "m"), "m") && recover_fail_text(NULL, NULL)[0]);
}

TEST(where_a_file_is) {
    DiskPartInfo p[3] = { { .mount = "E:\\" }, { .mount = "" }, { .mount = "C:\\Data\\Disk" } };
    DiskInfo d = { .parts = p, .n_parts = 3 };
#ifdef _WIN32
    CHECK(disk_holds(&d, "e:\\x\\y.img") && disk_holds(&d, "E:/x") && !disk_holds(&d, "F:\\x") && disk_holds(&d, "C:\\data\\disk\\a") && !disk_holds(&d, "C:\\Data\\Diskette\\a") && !disk_holds(&d, "C:\\a"));
#endif
    snprintf(p[0].mount, sizeof p[0].mount, "/");
    CHECK(!disk_holds(&d, "/media/usb/a"));               /* another disk can be below the root. The engine decides */
    snprintf(p[0].mount, sizeof p[0].mount, "/mnt/x");
    CHECK(disk_holds(&d, "/mnt/x/a") && !disk_holds(&d, "/mnt/xy"));
}

/* A folder can be on a drive although its path has another letter: a drive in a folder, `subst`, a share of this PC. The drive tells its serial. */
TEST(on_the_same_drive) {
    wchar_t p[MAX_PATH * 2], full[MAX_PATH * 2 + 8] = L"\\\\?\\";
    fx_dir(L"mount");
    fx_dir(L"out");
    fx_path(p, L"mount");
    char *mount = u8_dup_w(p), root[4] = "";
    CHECK(disk_same_drive(mount, p));
    fx_path(p, L"out");
    CHECK(disk_same_drive(mount, p));                      /* the paths have nothing in common, and it is the same drive */
#ifdef _WIN32
    CHECK(p[1] == L':');
    snprintf(root, sizeof root, "%c:", (char)p[0]);
    wcscat(full, p);
    CHECK(disk_same_drive(root, p) && disk_same_drive(root, full));
    CHECK(disk_same_drive("Q:\\nowhere", L"q:\\nowhere\\a") && disk_same_drive("Q:", L"q:\\a") && !disk_same_drive("Q:\\nowhere", p) && !disk_same_drive("Q:\\no", L"Q:\\nowhere"));      /* a drive that doesn't answer: only the paths */
#else
    (void)root, (void)full;
    CHECK(disk_same_drive("/nowhere", L"/nowhere/a") && !disk_same_drive("/no", L"/nowhere"));
#endif
    CHECK(!disk_same_drive("", p) && !disk_same_drive(NULL, p));
    free(mount);
#ifdef _WIN32
    for (wchar_t r[4] = L"C:\\"; r[0] <= L'Z'; r[0]++) {      /* another drive of this PC, when it has one */
        DWORD a = 0, b = 0;
        wchar_t here[4] = { p[0], L':', L'\\', 0 };
        if (GetDriveTypeW(r) != DRIVE_FIXED || !GetVolumeInformationW(r, NULL, 0, &a, NULL, NULL, NULL, 0) || !GetVolumeInformationW(here, NULL, 0, &b, NULL, NULL, NULL, 0) || a == b) continue;
        CHECK(!disk_same_drive(root, r));
        printf("  another drive was there\n");
        break;
    }
#endif
}

/* The real ConquerorDisk finds a document in an image, and saves it. */
static DiskReadInfo info;
static DiskRead *go(const char *op, char *args, Found *into) {
    DiskRead *r = args ? disk_read_start(op, NULL, NULL, args, false, NULL, NULL) : NULL;
    free(args);
    for (int i = 0; r && i < 6000; i++) {
        for (JsonNode *o; (o = disk_read_row(r)) != NULL; json_free(o)) if (into) found_row(into, o);
        disk_read_info(r, &info);
        if (info.state >= DISK_READ_DONE) break;
        plat_sleep(10);
    }
    if (r && info.state != DISK_READ_DONE) printf("  %s: %s, %s\n", op, info.code, info.message);
    CHECK(r && info.state == DISK_READ_DONE);
    return r;
}
TEST(real_engine) {
    if (!disks_can_read(false)) { printf("  no ConquerorDisk\n"); return; }
    static const char pdf[] = "%PDF-1.4\n1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n2 0 obj\n<< /Type /Pages /Kids [] /Count 0 >>\nendobj\nxref\n0 3\n0000000000 65535 f \n0000000009 00000 n \n0000000058 00000 n \n"
                              "trailer\n<< /Size 3 /Root 1 0 R >>\nstartxref\n110\n%%EOF\n";
    wchar_t p[MAX_PATH * 2];
    fx_dir(L"out");
    fx_path(p, L"card.img");
    FILE *h = _wfopen(p, L"wb");
    char *all = calloc(1, 4 << 20);
    CHECK(h && all);
    if (!h || !all) return;
    memcpy(all + (2 << 20), pdf, sizeof pdf - 1);
    fwrite(all, 1, 4 << 20, h);
    fclose(h);
    free(all);
    char *path = u8_dup_w(p), *ref = image_ref_json(path, NULL, NULL), *to, head[2600], *a = malloc(3000);
    fx_path(p, L"out");
    free(path);
    path = u8_dup_w(p);
    to = image_quote(path);
    Found got = { 0 };
    char types[500];
    CHECK(!found_types(0, types, sizeof types) && found_types(31, types, sizeof types) && found_types(1u << FOUND_DOCUMENTS, types, sizeof types));
    snprintf(a, 3000, "{\"image\":%s,\"part\":{\"start\":0,\"length\":4194304},\"how\":\"types\",%s}", ref, types);
    disk_read_free(go("find_files", a, &got));
    found_view(&got, 0);
    CHECK(got.n == 1 && got.n_view == 1 && got.file[0].kind == FOUND_DOCUMENTS);
    found_mark_view(&got, true);
    snprintf(head, sizeof head, "\"image\":%s,\"part\":{\"start\":0,\"length\":4194304},\"to\":%s,\"keep_folders\":true", ref, to);
    int next = 0;
    DiskRead *r = go("recover_files", found_ask(&got, &next, 100, head), NULL);
    CHECK(r && json_get_num(disk_read_result(r), "files", 0) == 1);
    disk_read_free(r);
    disk_read_free(go("find_partitions", (a = malloc(3000)) ? (snprintf(a, 3000, "{\"image\":%s,\"deep\":true}", ref), a) : NULL, NULL));
    found_free(&got);
    free(path); free(ref); free(to);
    disks_session_end(5000);
}

int main(void) {
    fx_begin(L"disk-found");
    RUN(lost_partitions);
    RUN(rescue);
    RUN(report);
    RUN(where_a_file_is);
    RUN(on_the_same_drive);
    RUN(rows);
    RUN(filter);
    RUN(marks);
    RUN(rescue_folders);
    RUN(many);
    RUN(real_engine);
    fx_end();
    return TEST_EXIT();
}
