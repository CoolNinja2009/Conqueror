/* test_disk_tasks.c: saved backup jobs: the checks, the schedule, the requests, the saved list and an import. */
#include "test.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disk_images.h"
#include "disk_tasks.h"
#include "disks_read.h"
#include "plat/plat_disks.h"
#include "plat/plat_sync.h"
#include "plat/plat_time.h"
#include "util.h"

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
    char *s = task_args(&t, NULL, true);
    CHECK_STR(s, "{\"store\":\"E:\\\\Backup\\\\Photos\",\"name\":\"Photos\",\"sources\":[\"C:\\\\Photos\"],\"filters\":{\"exclude\":[\"*.tmp\",\"cache\"]}}");
    free(s);
    snprintf(t.only, sizeof t.only, "*.jpg");
    s = task_args(&t, "a\"b", false);
    CHECK(s && strstr(s, "{\"include\":[\"*.jpg\"],\"exclude\":[") && strstr(s, "\"password\":\"a\\\"b\"}"));
    free(s);
    t.keep = (TaskKeep){ 5, 0, 8, 0, 1 };
    s = task_prune_args(&t, NULL, NULL, 330);
    CHECK_STR(s, "{\"store\":\"E:\\\\Backup\\\\Photos\",\"name\":\"Photos\",\"keep\":{\"last\":5,\"weeks\":8,\"years\":1}}");
    free(s);
    snprintf(t.store, sizeof t.store, "0a1b");                         /* a planned run goes only to the store that it knows */
    s = task_prune_args(&t, NULL, NULL, 330);
    CHECK(s && strstr(s, ",\"store_id\":\"0a1b\""));
    free(s);
    s = task_args(&t, NULL, true);
    CHECK(s && strstr(s, ",\"store_id\":\"0a1b\""));
    free(s);
    s = task_args(&t, NULL, false);
    CHECK(s && !strstr(s, "store_id"));
    free(s);
    t.keep = (TaskKeep){ 0 };
    CHECK(!task_prune_args(&t, NULL, NULL, 0));                        /* without a rule, nothing goes away */
    t.kind = TASK_IMAGE;
    CHECK(!task_args(&t, NULL, true));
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
    CHECK_STR(s, "Keeps the last 5, and one for each of 1 week and 12 months");
    t.keep = (TaskKeep){ 0, 7, 4, 3, 1 };
    task_keep_text(&t, s, sizeof s);
    CHECK_STR(s, "Keeps one for each of 7 days, 4 weeks, 3 months and 1 year");
    t.keep = (TaskKeep){ 0 };
    task_keep_text(&t, s, sizeof s);
    CHECK_STR(s, "Keeps all backups");
    task_source(&t, "D:\\b");
    task_what_text(&t, s, sizeof s);
    CHECK_STR(s, "C:\\Photos and 1 more");
    task_free(&t);
}

/* The real ConquerorDisk takes the requests of a job. */
static DiskReadInfo info;
static char rows[4000];
static DiskRead *go(const char *op, char *args) {
    DiskRead *r = args ? !strncmp(op, "backup_", 7) ? disk_copy_start(op, args, NULL) : disk_image_start(op, args, NULL) : NULL;
    CHECK(r != NULL);
    free(args);
    rows[0] = 0;
    for (int i = 0; r && i < 6000; i++) {
        for (JsonNode *o; (o = disk_read_row(r)) != NULL; json_free(o)) {
            const char *n = json_get_str(o, "name"), *v = json_get_str(o, "version");
            size_t k = strlen(rows);
            snprintf(rows + k, sizeof rows - k, "%s|%s;", n ? n : "", v ? v : "");
        }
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
    wchar_t p[MAX_PATH * 2];
    fx_dir(L"state");
    fx_path(p, L"state");
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", p);
    fx_dir(L"from"); fx_dir(L"to");
    fx_file(L"from" FX_SEP L"one.txt", "one");
    fx_file(L"from" FX_SEP L"two.tmp", "two");
    DiskTask t;
    task_init(&t, TASK_FILES, "00000000000000aa", 1);
    snprintf(t.name, sizeof t.name, "Fixture");
    snprintf(t.leave, sizeof t.leave, "*.tmp");
    fx_path(p, L"from");
    char *s = u8_dup_w(p);
    task_source(&t, s);
    free(s);
    fx_path(p, L"to");
    s = u8_dup_w(p);
    snprintf(t.to, sizeof t.to, "%s", s);
    free(s);
    char first[80] = "";
    for (int i = 0; i < 3; i++) {
        DiskRead *r = go("backup_run", task_args(&t, "pass \"1\"", i > 0));
        if (!r) return;
        task_end(&t, disk_read_result(r), 1000 + i);
        CHECK(t.result == TASK_GOOD && strlen(t.store) == 32);
        const char *v = json_get_str(disk_read_result(r), "version");
        if (!i) snprintf(first, sizeof first, "%s", v ? v : "");
        disk_read_free(r);
        fx_file(L"from" FX_SEP L"one.txt", i ? "three" : "changed");
    }
    char folder[2300], *q = task_folder(&t, folder, sizeof folder) ? image_quote(folder) : NULL, *a = malloc(strlen(q) + 200);
    sprintf(a, "{\"store\":%s,\"password\":\"pass \\\"1\\\"\"}", q);
    disk_read_free(go("backup_list", a));
    CHECK(strstr(rows, first) != NULL);
    t.keep = (TaskKeep){ 1, 0, 0, 0, 0 };
    disk_read_free(go("backup_prune", task_prune_args(&t, "pass \"1\"", NULL, 0)));
    a = malloc(strlen(q) + 200);
    sprintf(a, "{\"store\":%s,\"password\":\"pass \\\"1\\\"\"}", q);
    disk_read_free(go("backup_list", a));
    CHECK(rows[0] && !strstr(rows, first) && !strstr(strchr(rows, ';') + 1, ";"));      /* only the newest one is there */
    free(q);
    /* the rules for images, in a folder with one image of a file */
    fx_file(L"to" FX_SEP L"Fixture" FX_SEP L"disk.img", "0123456789");
    t.kind = TASK_IMAGE;
    t.keep = (TaskKeep){ 2, 0, 1, 0, 0 };
    task_checked(&t, "00000000-0000-0000-0000-000000000001");
    DiskRead *r = go("image_prune_plan", task_prune_args(&t, NULL, NULL, 60));
    const char *plan = r ? json_get_str(disk_read_result(r), "plan") : NULL;
    CHECK(plan && plan[0]);
    if (plan) disk_read_free(go("image_prune", task_prune_args(&t, NULL, plan, 60)));
    disk_read_free(r);
    task_free(&t);
    disks_session_end(5000);
}

/* The message that a paired device gets at the end of a job: the name of the job and its result, and nothing else. */
TEST(notice) {
    char s[TASK_NOTICE_MAX + 1];
    CHECK(task_notice_text(NOTICE_BACKUP, "Photos", TASK_GOOD, s, sizeof s));
    CHECK_STR(s, "Backup \"Photos\" is done");
    CHECK(task_notice_text(NOTICE_BACKUP, "Photos", TASK_PART, s, sizeof s));
    CHECK_STR(s, "Backup \"Photos\" isn't complete");
    CHECK(task_notice_text(NOTICE_BACKUP, "Photos", TASK_FAILED, s, sizeof s));
    CHECK_STR(s, "Backup \"Photos\" didn't finish");
    CHECK(task_notice_text(NOTICE_CLONE, NULL, TASK_GOOD, s, sizeof s));
    CHECK_STR(s, "The clone is done");
    CHECK(task_notice_text(NOTICE_RESTORE, NULL, TASK_PART, s, sizeof s));
    CHECK_STR(s, "The restore isn't complete");
    CHECK(task_notice_text(NOTICE_ERASE, NULL, TASK_FAILED, s, sizeof s));
    CHECK_STR(s, "The erase didn't finish");
    /* no result, no name */
    CHECK(!task_notice_text(NOTICE_BACKUP, "Photos", TASK_NEVER, s, sizeof s) && !s[0]);
    CHECK(!task_notice_text(NOTICE_BACKUP, "", TASK_GOOD, s, sizeof s) && !s[0]);
    /* The other side takes only one line without control characters. */
    CHECK(task_notice_text(NOTICE_BACKUP, "a\nb\tc\x7f" "d\xC2\x85" "e\xE2\x80\xAE" "f\xC3\xA4", TASK_GOOD, s, sizeof s));
    CHECK_STR(s, "Backup \"abcdef\xC3\xA4\" is done");
    /* the longest name of a job fits */
    DiskTask t = files("x");
    char name[sizeof t.name];
    memset(name, 'n', sizeof name - 1); name[sizeof name - 1] = 0;
    CHECK(task_notice_text(NOTICE_BACKUP, name, TASK_PART, s, sizeof s) && strlen(s) < TASK_NOTICE_MAX && strstr(s, name));
    task_free(&t);
}

int main(void) {
    fx_begin(L"disk-tasks");
    RUN(checks);
    RUN(schedule);
    RUN(requests);
    RUN(result);
    RUN(list);
    RUN(disks);
    RUN(texts);
    RUN(real_engine);
    RUN(notice);
    fx_end();
    return TEST_EXIT();
}
