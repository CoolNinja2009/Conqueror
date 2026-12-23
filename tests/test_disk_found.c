/* test_disk_found.c: the list of the files that a recovery found. */
#include "test.h"

#include <stdlib.h>
#include <string.h>

#include "disk_found.h"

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
    found_free(&f);
    CHECK(!f.file && !f.n_view);
    found_view(&f, NOW);
}

int main(void) {
    RUN(rows);
    RUN(filter);
    RUN(marks);
    RUN(many);
    return TEST_EXIT();
}
