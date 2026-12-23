/* test_disk_found.c: the list of the files that a recovery found. */
#include "test.h"

#include <stdlib.h>
#include <string.h>

#include "disk_found.h"
#include "disks.h"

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
    CHECK(disk_holds(&d, "e:\\x\\y.img") && disk_holds(&d, "E:/x") && !disk_holds(&d, "F:\\x") && disk_holds(&d, "C:\\data\\disk\\a") && !disk_holds(&d, "C:\\Data\\Diskette\\a") && !disk_holds(&d, "C:\\a"));
    snprintf(p[0].mount, sizeof p[0].mount, "/");
    CHECK(!disk_holds(&d, "/media/usb/a"));               /* another disk can be below the root. The engine decides */
    snprintf(p[0].mount, sizeof p[0].mount, "/mnt/x");
    CHECK(disk_holds(&d, "/mnt/x/a") && !disk_holds(&d, "/mnt/xy"));
}

int main(void) {
    RUN(lost_partitions);
    RUN(rescue);
    RUN(where_a_file_is);
    RUN(rows);
    RUN(filter);
    RUN(marks);
    RUN(many);
    return TEST_EXIT();
}
