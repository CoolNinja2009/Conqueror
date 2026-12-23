/* test_disk_tasks.c: saved backup jobs: the checks, the schedule, the requests, the saved list and an import. */
#include "test.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disk_tasks.h"
#include "plat/plat_time.h"

#define CHECK_INT(a, b) CHECK((long long)(a) == (long long)(b))
#define CHECK_STR(a, b) do { const char *a_ = (a), *b_ = (b); if (!a_ || !b_ || strcmp(a_, b_)) printf("  got  %s\n  want %s\n", a_ ? a_ : "NULL", b_ ? b_ : "NULL"); CHECK(a_ && b_ && !strcmp(a_, b_)); } while (0)
#define FT_1970 116444736000000000ull
static int64_t at(int y, int m, int d, int h, int min) {
    PlatDate p = { y, m, d, 0, h, min, 0, 0 };
    uint64_t ft = 0;
    plat_time_from_local(&p, &ft);
    return (int64_t)((ft - FT_1970) / 10000);
}
static void new_id(char out[17]) { static int n; snprintf(out, 17, "%016x", ++n + 100); }
static DiskTask files(const char *name) {
    DiskTask t;
    task_init(&t, TASK_FILES, "00000000000000aa", at(2026, 12, 23, 9, 0));
    snprintf(t.name, sizeof t.name, "%s", name);
    snprintf(t.to, sizeof t.to, "E:\\Backup");
    task_source(&t, "C:\\Photos");
    return t;
}

TEST(checks) {
    char why[200], folder[2300];
    DiskTask t = files("Photos");
    CHECK(!task_wrong(&t, NULL, why, sizeof why) && !why[0]);
    CHECK(task_folder(&t, folder, sizeof folder) && !strcmp(folder, "E:\\Backup\\Photos"));
    snprintf(t.to, sizeof t.to, "E:\\");
    CHECK(task_folder(&t, folder, sizeof folder) && !strcmp(folder, "E:\\Photos"));
    snprintf(t.to, sizeof t.to, "/mnt/usb");
    CHECK(task_folder(&t, folder, sizeof folder) && !strcmp(folder, "/mnt/usb/Photos"));
    CHECK(!task_source(&t, "C:\\Photos") && !task_source(&t, "") && task_source(&t, "D:\\Work") && t.n_sources == 2);
    /* a store that is the folder of the files, or is above them, would save itself or refuse the files */
    snprintf(t.to, sizeof t.to, "C:\\");
    CHECK(task_wrong(&t, NULL, why, sizeof why));
    snprintf(t.name, sizeof t.name, "Pho");
    CHECK(!task_wrong(&t, NULL, why, sizeof why));                     /* C:\Pho is not above C:\Photos */
    static const char *const bad[] = { "", "a/b", "a\\b", "..", "x.", " x", "x ", "a:b", "a\nb" };
    for (int i = 0; i < (int)(sizeof bad / sizeof *bad); i++) { snprintf(t.name, sizeof t.name, "%s", bad[i]); CHECK(task_wrong(&t, NULL, why, sizeof why)); }
    snprintf(t.name, sizeof t.name, "Photos 2");
    t.when = TASK_WEEKLY; t.days = 0;
    CHECK(task_wrong(&t, NULL, why, sizeof why));
    t.days = 2;
    snprintf(t.web, sizeof t.web, "http://example.com");
    CHECK(task_wrong(&t, NULL, why, sizeof why));
    snprintf(t.web, sizeof t.web, "https://example.com/x");
    DiskTask other = files("PHOTOS 2");
    snprintf(other.id, sizeof other.id, "00000000000000bb");
    DiskTasks l = { &other, 1 };
    CHECK(task_wrong(&t, &l, why, sizeof why));
    snprintf(other.id, sizeof other.id, "%s", t.id);                   /* the same job, in the list */
    CHECK(!task_wrong(&t, &l, why, sizeof why));
    task_free(&t);
    task_free(&other);
}

TEST(schedule) {
    DiskTask t = files("A");
    CHECK(task_next(&t) == 0 && !task_due(&t, at(2027, 1, 1, 0, 0)));
    t.when = TASK_DAILY;                                               /* made on Wednesday, 2026-12-23 at 9:00. The time is 20:00 */
    CHECK_INT(task_next(&t), at(2026, 12, 23, 20, 0));
    CHECK(!task_due(&t, at(2026, 12, 23, 19, 59)) && task_due(&t, at(2026, 12, 23, 20, 0)));
    t.last = at(2026, 12, 23, 20, 1);
    CHECK_INT(task_next(&t), at(2026, 12, 24, 20, 0));
    t.last = at(2026, 12, 20, 20, 1);                                  /* the PC was off for days: one run, not three */
    CHECK_INT(task_next(&t), at(2026, 12, 23, 20, 0));
    t.last = 0;
    t.when = TASK_WEEKLY; t.days = 1u << 1 | 1u << 3;                  /* Monday, Wednesday */
    CHECK_INT(task_next(&t), at(2026, 12, 23, 20, 0));
    t.hour = 8;
    CHECK_INT(task_next(&t), at(2026, 12, 28, 8, 0));
    t.when = TASK_MONTHLY; t.day = 28;
    CHECK_INT(task_next(&t), at(2026, 12, 28, 8, 0));
    t.last = at(2026, 12, 28, 8, 0);
    CHECK_INT(task_next(&t), at(2027, 1, 28, 8, 0));
    t.last = at(2030, 1, 1, 0, 0);                                     /* a wrong clock in the past: no run in a loop */
    CHECK(!task_due(&t, at(2026, 12, 29, 8, 0)));
    /* the days when the clock changes have one run each */
    t.when = TASK_DAILY; t.hour = 2; t.minute = 30;
    int64_t last = at(2026, 3, 1, 12, 0);
    for (int i = 0; i < 300; i++) {
        t.made = 0;
        t.last = last;
        int64_t n = task_next(&t);
        CHECK(n > last && n - last <= 26 * 3600000ll);
        last = n;
    }
    t.connect = true;
    t.last = at(2026, 12, 23, 9, 0);
    CHECK(!task_due_connect(&t, at(2026, 12, 23, 22, 0)) && task_due_connect(&t, at(2026, 12, 24, 1, 0)));
    t.last = 0;
    CHECK(task_due_connect(&t, at(2026, 12, 24, 1, 0)));
    t.connect = false;
    CHECK(!task_due_connect(&t, at(2026, 12, 24, 1, 0)));
    task_free(&t);
}

TEST(requests) {
    DiskTask t = files("Photos");
    snprintf(t.leave, sizeof t.leave, "*.tmp; cache");
    char *s = task_args(&t, NULL);
    CHECK_STR(s, "{\"store\":\"E:\\\\Backup\\\\Photos\",\"name\":\"Photos\",\"sources\":[\"C:\\\\Photos\"],\"filters\":{\"exclude\":[\"*.tmp\",\"cache\"]}}");
    free(s);
    snprintf(t.only, sizeof t.only, "*.jpg");
    s = task_args(&t, "a\"b");
    CHECK(s && strstr(s, "{\"include\":[\"*.jpg\"],\"exclude\":[") && strstr(s, "\"password\":\"a\\\"b\"}"));
    free(s);
    t.keep = (TaskKeep){ 5, 0, 8, 0, 1 };
    s = task_prune_args(&t, NULL, NULL, 330);
    CHECK_STR(s, "{\"store\":\"E:\\\\Backup\\\\Photos\",\"name\":\"Photos\",\"keep\":{\"last\":5,\"weeks\":8,\"years\":1}}");
    free(s);
    t.keep = (TaskKeep){ 0 };
    CHECK(!task_prune_args(&t, NULL, NULL, 0));                        /* without a rule, nothing goes away */
    t.kind = TASK_IMAGE;
    CHECK(!task_args(&t, NULL));
    t.keep.years = 3;
    CHECK(!task_prune_args(&t, NULL, NULL, 0));                        /* images have no rule for years, so an empty rule must not go out */
    t.keep.last = 3;
    for (int i = 0; i < TASK_CHECKED + 5; i++) { char u[37]; snprintf(u, sizeof u, "u%d", i); task_checked(&t, u); }
    CHECK(t.n_checked == TASK_CHECKED && !strcmp(t.checked[0], "u104") && !strcmp(t.checked[TASK_CHECKED - 1], "u5"));
    task_checked(&t, "u50");
    CHECK(t.n_checked == TASK_CHECKED && !strcmp(t.checked[0], "u50") && !strcmp(t.checked[1], "u104"));
    task_checked(&t, "");
    t.n_checked = 2;
    s = task_prune_args(&t, "p", "d1", -60);
    CHECK_STR(s, "{\"folder\":\"E:\\\\Backup\\\\Photos\",\"password\":\"p\",\"keep\":{\"last\":3},\"utc_offset\":-60,\"one_source\":true,\"joins\":true,\"verified\":[\"u50\",\"u104\"],\"plan\":\"d1\"}");
    free(s);
    char name[200];
    CHECK(task_image_name(&t, at(2026, 12, 24, 3, 5), name, sizeof name) && !strcmp(name, "Photos 2026-12-24 030500"));
    CHECK(task_image_full(&t));
    snprintf(t.base, sizeof t.base, "E:\\x.cqimg");
    t.small = 7;
    CHECK(!task_image_full(&t));
    t.small = 8;
    CHECK(task_image_full(&t));
    t.small = 0; t.full_every = 0;
    CHECK(task_image_full(&t));
    task_free(&t);
}

TEST(result) {
    DiskTask t = files("Photos");
    const char *g = "{\"files\":1200,\"new_bytes\":1500000,\"failed\":0,\"complete\":true}", *p = "{\"files\":1200,\"failed\":3,\"complete\":false}";
    JsonNode *o = json_parse(g, strlen(g));
    task_end(&t, o, 5000);
    CHECK(t.result == TASK_GOOD && t.last == 5000 && strstr(t.note, "1,200 files"));
    json_free(o);
    o = json_parse(p, strlen(p));
    task_end(&t, o, 6000);
    CHECK(t.result == TASK_PART && strstr(t.note, "3 couldn't be read"));
    json_free(o);
    task_end(&t, NULL, 7000);                                          /* a damaged answer is not a good backup */
    CHECK(t.result == TASK_PART);
    task_failed(&t, "The drive isn't connected.", 8000);
    CHECK(t.result == TASK_FAILED && t.last == 8000);
    char *w = task_web_text(&t, "PC \"1\"");
    JsonNode *j = json_parse(w, strlen(w));
    CHECK(j && !strcmp(json_get_str(j, "result"), "failed") && !strcmp(json_get_str(j, "computer"), "PC \"1\"") && !strcmp(json_get_str(j, "text"), "Photos: The drive isn't connected."));
    json_free(j);
    free(w);
    task_free(&t);
}

TEST(list) {
    DiskTasks l = { 0 }, r = { 0 };
    DiskTask v[2] = { files("Photos"), files("Windows") };
    l.v = v; l.n = 2;
    snprintf(v[1].id, sizeof v[1].id, "00000000000000bb");
    v[1].kind = TASK_IMAGE;
    v[1].disk.size = 1000204886016ull; v[1].disk.start[0] = 9007199254740993ull; v[1].disk.n = 1;      /* above 2^53 */
    snprintf(v[1].disk.serial, sizeof v[1].disk.serial, "S5GX");
    task_checked(&v[1], "a"); task_checked(&v[1], "b");
    v[0].when = TASK_WEEKLY; v[0].connect = v[0].off = v[0].locked = true;
    snprintf(v[0].program, sizeof v[0].program, "C:\\x.exe"); snprintf(v[0].program_mark, sizeof v[0].program_mark, "m");
    v[0].last = 77; v[0].result = TASK_GOOD;
    char *s = tasks_write(&l, false), *share = tasks_write(&l, true);
    CHECK(tasks_read(&r, s) && r.n == 2);
    CHECK(r.v[0].when == TASK_WEEKLY && r.v[0].connect && r.v[0].off && r.v[0].locked && r.v[0].last == 77 && r.v[0].days == 2 && !strcmp(r.v[0].program_mark, "m") && r.v[0].n_sources == 1);
    CHECK(r.v[0].keep.last == 5 && r.v[0].keep.months == 12);
    CHECK(r.v[1].disk.size == 1000204886016ull && r.v[1].disk.start[0] == 9007199254740993ull && r.v[1].disk.n == 1);
    char *again = tasks_write(&r, false);
    CHECK_STR(again, s);
    free(again);
    /* a file for another PC has no state and no confirmation, and its jobs wait for the user */
    CHECK(!strstr(share, "\"mark\"") && !strstr(share, "\"id\"") && !strstr(share, "\"last\""));
    CHECK(tasks_import(&r, share, new_id, 500) == 2 && r.n == 4);
    CHECK(!strcmp(r.v[2].name, "Photos 2") && r.v[2].when == TASK_BY_HAND && !r.v[2].connect && !r.v[2].program_mark[0] && r.v[2].made == 500 && strlen(r.v[2].id) == 16);
    CHECK(tasks_of(&r, "photos 2") == &r.v[2] && tasks_of(&r, "00000000000000bb") == &r.v[1] && !tasks_of(&r, "x"));
    tasks_drop(&r, 0);
    CHECK(r.n == 3 && !strcmp(r.v[0].name, "Windows"));
    free(s);
    free(share);
    CHECK(tasks_import(&r, "{}", new_id, 1) == -1 && tasks_import(&r, "[", new_id, 1) == -1 && !tasks_read(&r, NULL) && r.n == 0);
    /* damaged jobs are left out: a name that leaves the folder, no kind, a partition that isn't a number */
    static const char bad[] = "{\"conqueror_jobs\":1,\"jobs\":[{\"kind\":\"files\",\"name\":\"..\"},{\"name\":\"a\"},{\"kind\":\"image\",\"name\":\"b\",\"parts\":[\"x\"]},7,{\"kind\":\"files\",\"name\":\"ok\"}]}";
    CHECK(tasks_import(&r, bad, new_id, 1) == 1 && !strcmp(r.v[0].name, "ok"));
    CHECK(tasks_read(&r, bad) && r.n == 0);                            /* a saved job has an id */
    task_free(&v[0]);
    task_free(&v[1]);
    tasks_free(&r);
}

TEST(disks) {
    DiskPartInfo p[2] = { { .number = 1, .start = 1048576, .length = 100 }, { .number = 2, .start = 2097152, .length = 100 } };
    DiskInfo d[2] = { { .model = "Stick", .size = 1000 }, { .model = "SSD", .serial = "S1", .size = 5000, .parts = p, .n_parts = 2 } };
    DiskList l = { d, 2 };
    bool part[TASK_PARTS * 4];
    DiskTask t;
    task_init(&t, TASK_IMAGE, "00000000000000aa", 1);
    CHECK_INT(task_find(&t, &l, part), -1);
    task_disk(&t, &d[1], &p[1]);
    CHECK(task_find(&t, &l, part) == 1 && part[1] && !part[0]);
    p[1].start += 4096;
    CHECK_INT(task_find(&t, &l, part), -2);                            /* the partition is gone: not another one in its place */
    task_disk(&t, &d[0], NULL);
    CHECK_INT(task_find(&t, &l, part), 0);
    d[1] = d[0];                                                       /* two sticks that look the same */
    CHECK_INT(task_find(&t, &l, part), -1);
}

TEST(texts) {
    DiskTask t = files("A");
    char s[300];
    task_when_text(&t, s, sizeof s);
    CHECK_STR(s, "Only when you start it");
    t.connect = true;
    task_when_text(&t, s, sizeof s);
    CHECK_STR(s, "When its drive connects");
    t.connect = false; t.when = TASK_WEEKLY; t.days = 1u << 1 | 1u << 5 | 1;
    task_when_text(&t, s, sizeof s);
    CHECK(!strncmp(s, "Every Monday, Friday and Sunday at ", 35));
    t.days = 62;
    task_when_text(&t, s, sizeof s);
    CHECK(!strncmp(s, "Monday to Friday at ", 20));
    t.keep = (TaskKeep){ 5, 0, 1, 12, 0 };
    task_keep_text(&t, s, sizeof s);
    CHECK_STR(s, "Keeps the last 5, and one for each of 1 week, and one for each of 12 months");
    t.keep = (TaskKeep){ 0 };
    task_keep_text(&t, s, sizeof s);
    CHECK_STR(s, "Keeps all backups");
    task_source(&t, "D:\\b");
    task_what_text(&t, s, sizeof s);
    CHECK_STR(s, "C:\\Photos and 1 more");
    task_free(&t);
}

int main(void) {
    RUN(checks);
    RUN(schedule);
    RUN(requests);
    RUN(result);
    RUN(list);
    RUN(disks);
    RUN(texts);
    return TEST_EXIT();
}
