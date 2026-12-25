/* test-text: as it is
 * test_disks_hist.c: the history of the disks (src/disks_hist.c): the key, the layout JSON and its difference, the decisions and
 * the saved rows. It reads and writes no disk; the database is in a folder under %TEMP%. */
#include "test.h"

#include <stdlib.h>

#include "db.h"
#include "disks_hist.h"
#include "json.h"

#define GB (1024ull * 1024ull * 1024ull)
#define DAY 86400000ll
#define COUNT(a) ((int)(sizeof(a) / sizeof *(a)))

static DiskPartInfo part_at(int number, uint64_t start, uint64_t length, const char *label, const char *fs) {
    DiskPartInfo p = { .number = number, .start = start, .length = length };
    snprintf(p.guid, sizeof p.guid, "00000000-0000-0000-0000-%012d", number);
    snprintf(p.label, sizeof p.label, "%s", label);
    snprintf(p.fs, sizeof p.fs, "%s", fs);
    return p;
}

static DiskInfo disk_of(const char *serial, DiskPartInfo *p, int n) {
    DiskInfo d = { .number = 1, .size = 1000 * GB, .sector = 512, .style = DISK_GPT, .parts = p, .n_parts = n };
    strcpy(d.path, "\\\\.\\PhysicalDrive9");
    strcpy(d.model, "Test disk");
    snprintf(d.serial, sizeof d.serial, "%s", serial);
    strcpy(d.guid, "11111111-2222-3333-4444-555555555555");
    return d;
}

static DiskHealthPoint point(int64_t time) {
    DiskHealthPoint p = { time, DISK_HEALTH_NONE, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1 };
    return p;
}

TEST(key) {
    char a[DISK_KEY_CAP], b[DISK_KEY_CAP];
    DiskInfo d = disk_of("ABC123", NULL, 0);
    CHECK(disk_key(&d, a, sizeof a));
    DiskPartInfo p = part_at(1, GB, GB, "x", "NTFS");
    d.parts = &p; d.n_parts = 1; d.style = DISK_MBR; d.guid[0] = 0;
    CHECK(disk_key(&d, b, sizeof b) && !strcmp(a, b));
    d.size++;
    CHECK(disk_key(&d, b, sizeof b) && strcmp(a, b));
    static const char *const none[] = { "", "123", "0000000", "        ", "  AB  " };
    for (int i = 0; i < COUNT(none); i++) {
        DiskInfo e = disk_of(none[i], NULL, 0);
        CHECK(disk_key(&e, b, sizeof b) && b[0] == 'g');
        e.guid[0] = 0;
        CHECK(!disk_key(&e, b, sizeof b) && !b[0]);
    }
    CHECK(!disk_key(&d, b, 8));
}

TEST(layout_json) {
    DiskPartInfo p = part_at(1, 9007199254740993ull, 18000000000000000001ull, "a \"b\" \\ \xc3\xa4\n", "NTFS");
    DiskInfo d = disk_of("ABC123", &p, 1);
    d.size = 18446744073709551615ull;
    char *s = disk_layout_json(&d);
    CHECK(s && strstr(s, "\"size\":18446744073709551615,"));
    CHECK(s && strstr(s, "\"start\":9007199254740993,") && strstr(s, "\"length\":18000000000000000001,"));
    JsonNode *r = s ? json_parse(s, strlen(s)) : NULL;
    const char *label = json_get_str(json_at(json_get(r, "partitions"), 0), "label");
    CHECK(label && !strcmp(label, p.label));
    json_free(r);
    free(s);

    memset(p.label, 'L', sizeof p.label);                 /* no end */
    memcpy(p.label + sizeof p.label - 1, "\xc3", 1);      /* and a cut character */
    s = disk_layout_json(&d);
    r = s ? json_parse(s, strlen(s)) : NULL;
    label = json_get_str(json_at(json_get(r, "partitions"), 0), "label");
    CHECK(label && strlen(label) == sizeof p.label - 1 + 3);
    json_free(r);
    free(s);

    d.n_parts = 0;
    s = disk_layout_json(&d);
    CHECK(s && strstr(s, "\"partitions\":[]"));
    free(s);
}

static int diff(const DiskInfo *a, const DiskInfo *b, DiskLayoutChange *out, int cap) {
    char *x = disk_layout_json(a), *y = disk_layout_json(b);
    int n = disks_layout_diff(x, y, out, cap);
    free(x);
    free(y);
    return n;
}

static const DiskLayoutChange *of_kind(const DiskLayoutChange *c, int n, DiskLayoutKind k) {
    for (int i = 0; i < n; i++)
        if (c[i].kind == k) return &c[i];
    return NULL;
}

TEST(layout_diff) {
    DiskLayoutChange c[32];
    DiskPartInfo a[3] = { part_at(1, GB, 10 * GB, "one", "NTFS"), part_at(2, 20 * GB, 10 * GB, "two", "NTFS"),
                          part_at(3, 40 * GB, 9007199254740993ull, "three", "NTFS") };
    DiskPartInfo b[3];
    memcpy(b, a, sizeof a);
    DiskInfo x = disk_of("ABC123", a, 3), y = disk_of("ABC123", b, 3);
    CHECK(diff(&x, &y, c, COUNT(c)) == 0);

    b[0].start = 2 * GB;                                   /* the same GUID: moved */
    b[0].length = 11 * GB;
    strcpy(b[1].label, "neu \"\xc3\xbc\"");
    strcpy(b[1].fs, "exFAT");
    strcpy(b[1].type, "0x07");
    b[2].length--;                                         /* one byte above 2^53 */
    int n = diff(&x, &y, c, COUNT(c));
    CHECK(n == 6);
    const DiskLayoutChange *m = of_kind(c, n, DISK_LAYOUT_MOVED);
    CHECK(m && m->number == 1 && m->old_start == GB && m->new_start == 2 * GB);
    CHECK(of_kind(c, n, DISK_LAYOUT_LARGER) && of_kind(c, n, DISK_LAYOUT_OTHER_TYPE));
    m = of_kind(c, n, DISK_LAYOUT_RENAMED);
    CHECK(m && !strcmp(m->old_label, "two") && !strcmp(m->new_label, b[1].label));
    m = of_kind(c, n, DISK_LAYOUT_OTHER_FS);
    CHECK(m && !strcmp(m->old_fs, "NTFS") && !strcmp(m->new_fs, "exFAT"));
    m = of_kind(c, n, DISK_LAYOUT_SMALLER);
    CHECK(m && m->old_length == 9007199254740993ull && m->new_length == 9007199254740992ull);
    CHECK(diff(&x, &y, c, 2) == 2);

    memcpy(b, a, sizeof a);
    strcpy(b[0].guid, "99999999-0000-0000-0000-000000000000");     /* another partition at the same start */
    y.n_parts = 1;
    n = diff(&x, &y, c, COUNT(c));
    CHECK(n == 4 && of_kind(c, n, DISK_LAYOUT_ADDED) && of_kind(c, n, DISK_LAYOUT_REMOVED));
    b[0].guid[0] = 0;                                      /* without a GUID: by start */
    CHECK(diff(&x, &y, c, COUNT(c)) == 2);

    y.style = DISK_MBR;
    n = diff(&x, &y, c, COUNT(c));
    CHECK(n == 1 && c[0].kind == DISK_LAYOUT_NEW_STYLE && !strcmp(c[0].old_fs, "gpt") && !strcmp(c[0].new_fs, "mbr"));
    x.n_parts = 0; y.n_parts = 0; y.style = DISK_GPT;
    CHECK(diff(&x, &y, c, COUNT(c)) == 0);
    CHECK(disks_layout_diff("{}", "not json", c, COUNT(c)) == -1);
    CHECK(disks_layout_diff("", "", c, COUNT(c)) == -1);
}

static bool worse_has(const DiskHealthPoint *a, const DiskHealthPoint *b, DiskWorseKind k) {
    DiskWorse w[DISK_WORSE_KINDS];
    int n = disk_health_worse(a, b, w, DISK_WORSE_KINDS);
    for (int i = 0; i < n; i++)
        if (w[i].kind == k) return true;
    return false;
}

TEST(worse) {
    DiskWorse w[DISK_WORSE_KINDS];
    DiskHealthPoint a = point(0), b = point(1);
    b.level = DISK_HEALTH_FAILING; b.bad_sectors = 8; b.media_errors = 1; b.cable_errors = 2; b.wear_percent = 100;
    b.life_left_percent = 0; b.celsius = 80;
    CHECK(disk_health_worse(&a, &b, w, DISK_WORSE_KINDS) == 0);       /* nothing was known before */
    a.level = DISK_HEALTH_GOOD; a.bad_sectors = a.media_errors = a.cable_errors = 0; a.wear_percent = 10;
    a.life_left_percent = 90; a.celsius = 40;
    CHECK(disk_health_worse(&a, &b, w, DISK_WORSE_KINDS) == DISK_WORSE_KINDS);
    CHECK(disk_health_worse(&a, &b, w, 2) == 2);
    CHECK(disk_health_worse(&b, &a, w, DISK_WORSE_KINDS) == 0);
    b = a; b.hours = 5000; b.unsafe_stops = 7; b.celsius = 69;
    CHECK(disk_health_worse(&a, &b, w, DISK_WORSE_KINDS) == 0);
    b.wear_percent = 80; a.wear_percent = 79;
    CHECK(worse_has(&a, &b, DISK_WORSE_WEAR));
    a.wear_percent = 80; b.wear_percent = 89;
    CHECK(!worse_has(&a, &b, DISK_WORSE_WEAR));
    b.wear_percent = 90;
    CHECK(worse_has(&a, &b, DISK_WORSE_WEAR));
}

TEST(life) {
    DiskLife l;
    DiskHealthPoint p[3] = { point(0), point(100 * DAY), point(101 * DAY) };
    CHECK(!disk_life(p, 0, &l) && !disk_life(p, 3, &l));
    p[0].wear_percent = 10; p[1].wear_percent = 20;
    CHECK(disk_life(p, 2, &l) && l.from_history && !l.over);
    CHECK(l.days == 800 && l.days_low == 658 && l.days_high == 1013);
    p[0].wear_percent = 18;                                /* a change of 2: the high end is open */
    CHECK(disk_life(p, 2, &l) && l.from_history && l.over && l.days == 4000 && l.days_high == DISK_LIFE_MAX_DAYS);
    p[0].wear_percent = 19; p[1].hours = 2400;             /* too small a change: since new */
    CHECK(disk_life(p, 2, &l) && !l.from_history && l.days == 400 && l.days_low < 400 && l.days_high > 400);
    p[1].hours = 499;
    CHECK(!disk_life(p, 2, &l));
    p[1].hours = 2400; p[1].wear_percent = -1; p[1].life_left_percent = 80;
    CHECK(disk_life(p, 2, &l) && l.days == 400);
    p[1].life_left_percent = 98;                           /* wear 2 */
    CHECK(!disk_life(p + 1, 1, &l));
    p[1].life_left_percent = 100;
    CHECK(!disk_life(p + 1, 1, &l));
    p[1].life_left_percent = 97; p[1].hours = 60000;
    CHECK(disk_life(p + 1, 1, &l) && l.over && l.days == DISK_LIFE_MAX_DAYS && l.days_low == DISK_LIFE_MAX_DAYS);
    p[1].life_left_percent = -1; p[1].wear_percent = 130;
    CHECK(disk_life(p + 1, 1, &l) && !l.days && !l.days_low && !l.days_high);
}

TEST(changes) {
    DiskChange c[8];
    DiskPartInfo a = part_at(1, GB, 500 * GB, "", "NTFS"), b;
    strcpy(a.mount, "D:");
    a.has_space = true; a.used = 400 * GB; a.free = 100 * GB;
    b = a;
    DiskInfo x = disk_of("ABC123", &a, 1), y = disk_of("ABC123", &b, 1);
    DiskList before = { &x, 1 }, now = { &y, 1 }, none = { NULL, 0 };
    CHECK(disks_changes(&before, &now, c, 8) == 0 && disks_changes(NULL, &now, c, 8) == 0);
    CHECK(disks_changes(&none, &now, c, 8) == 1 && c[0].kind == DISK_CHANGE_ARRIVED && c[0].disk == &y);
    CHECK(disks_changes(&before, &none, c, 8) == 1 && c[0].kind == DISK_CHANGE_GONE && c[0].disk == &x);

    b.free = 10 * GB; b.used = 490 * GB;
    CHECK(disks_changes(&before, &now, c, 8) == 1 && c[0].kind == DISK_CHANGE_FULL && c[0].part == &b);
    CHECK(disks_changes(&now, &now, c, 8) == 0);           /* one time only */
    b.free = 22 * GB; b.used = 478 * GB;                   /* under 5 percent, but not under 20 GB */
    CHECK(disks_changes(&before, &now, c, 8) == 0);
    b.free = 4 * GB; b.used = 496 * GB;
    b.kind = DISK_PART_RECOVERY;
    CHECK(disks_changes(&before, &now, c, 8) == 0);
    b.kind = DISK_PART_DATA; b.mount[0] = 0;
    CHECK(disks_changes(&before, &now, c, 8) == 0);
    strcpy(b.mount, "D:"); strcpy(b.fs, "UDF");
    CHECK(disks_changes(&before, &now, c, 8) == 0);
    strcpy(b.fs, "NTFS"); y.read_only = true;
    CHECK(disks_changes(&before, &now, c, 8) == 0);

    y = disk_of("XYZ999", &b, 1);                          /* another disk at the same path */
    b = a;
    CHECK(disks_changes(&before, &now, c, 8) == 2);
    x = disk_of("", &a, 1); y = disk_of("", &b, 1);
    strcpy(y.guid, "new");                                 /* no serial number, a new table: the same disk */
    CHECK(disks_changes(&before, &now, c, 8) == 0);
}

static int woken;
static void wake(void) { woken++; }

static const DiskHistData *read_all(DiskHist *h) {
    db_flush();
    const DiskHistData *d = disks_hist_take(h);
    CHECK(d != NULL);
    return d;
}

TEST(saved_rows) {
    wchar_t dir[MAX_PATH * 2];
    fx_dir(L"state");
    fx_path(dir, L"state");
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", dir);
    CHECK(db_open() == DB_OK);

    DiskPartInfo p = part_at(1, GB, 500 * GB, "Daten \"\xc3\xa4\"", "NTFS");
    DiskInfo d = disk_of("ABC123", &p, 1);
    DiskList l = { &d, 1 };
    char key[DISK_KEY_CAP];
    CHECK(disk_key(&d, key, sizeof key));
    disks_hist_seen(&l);
    p.free = 5; p.used = 7;                                /* free space does not count */
    disks_hist_seen(&l);
    strcpy(p.label, "Other");
    disks_hist_seen(&l);
    d.offline = true; p.label[0] = 0;
    disks_hist_seen(&l);
    d.offline = false;

    int64_t t = (db_now() / 600000 - 100) * 600000;
    DiskHealthPoint h = point(t);
    h.level = DISK_HEALTH_GOOD; h.celsius = 30; h.bad_sectors = 0; h.hours = 10;
    disks_hist_health(&d, &h);
    h.time = t + 1000; h.celsius = 31; h.hours = -1;       /* replaces, and keeps the hours */
    disks_hist_health(&d, &h);
    h.time = t + 2000; h.bad_sectors = 8;                  /* worse: its own row */
    disks_hist_health(&d, &h);
    h.time = t + 3000; h.celsius = 32;                     /* replaces the worse row, which keeps its value */
    disks_hist_health(&d, &h);
    h.time = t + 600000;
    disks_hist_health(&d, &h);
    h.time = t - 1200 * DAY;                               /* older than 3 years */
    disks_hist_health(&d, &h);

    DiskSpeedPoint s = { .kind = "seq-read-long-n", .block = 1u << 20, .depth = 8, .rate = 9007199254740993ull, .iops = 5,
                         .us_avg = 10, .us_99 = 20, .time = t };
    s.kind[sizeof s.kind - 1] = 'x';
    disks_hist_speed(&d, &s);
    DiskInfo other = disk_of("XYZ999", NULL, 0);
    strcpy(other.model, "Second");
    s.time = t + 1;
    disks_hist_speed(&other, &s);
    DiskInfo nameless = disk_of("", &p, 1);
    nameless.guid[0] = 0;
    disks_hist_speed(&nameless, &s);                       /* no key: nothing */
    disks_hist_health(&nameless, &h);

    disks_hist_free(disks_hist_ask(key, wake));            /* freed before or after the job: no crash */
    db_close();
    CHECK(db_open() == DB_OK);

    woken = 0;
    DiskHist *a = disks_hist_ask(key, wake), *only = disks_hist_ask(NULL, NULL);
    const DiskHistData *r = read_all(a);
    CHECK(woken == 1);
    CHECK(r && r->n_layouts == 2 && r->layouts[0].time > r->layouts[1].time);
    CHECK(r && r->n_layouts == 2 && strstr(r->layouts[0].json, "Other") && strstr(r->layouts[1].json, "Daten"));
    CHECK(r && r->n_health == 3);
    if (r && r->n_health == 3) {
        CHECK(r->health[0].time == t + 1000 && r->health[0].celsius == 31 && r->health[0].hours == 10);
        CHECK(r->health[1].time == t + 3000 && r->health[1].bad_sectors == 8 && r->health[1].celsius == 32);
        CHECK(r->health[2].time == t + 600000 && r->health[2].wear_percent == -1);
    }
    CHECK(r && r->n_speed == 2 && !strcmp(r->speed[0].model, "Second") && r->speed[1].rate == 9007199254740993ull);
    CHECK(r && r->n_speed == 2 && strlen(r->speed[0].kind) == 15);
    r = read_all(only);
    CHECK(r && !r->n_layouts && !r->n_health && r->n_speed == 2);
    disks_hist_free(a);
    disks_hist_free(only);

    /* 2,500 rows of 40 days: the old ones become one for each day, then the recent ones one for each hour. */
    int64_t start = db_now() - 40 * DAY;
    for (int i = 0; i < 2500; i++) {
        DiskHealthPoint q = point(start + i * (40 * DAY / 2500));
        disks_hist_health(&d, &q);
    }
    for (int i = 0; i < 510; i++) {
        s.time = t + 10 + i;
        disks_hist_speed(&d, &s);
    }
    a = disks_hist_ask(key, NULL);
    r = read_all(a);
    CHECK(r && r->n_health <= 2000 && r->n_health > 500);
    CHECK(r && r->n_speed == 500 && r->speed[0].time == t + 519);
    disks_hist_free(a);
    db_close();

    a = disks_hist_ask(key, wake);                         /* no database: ready and empty */
    r = disks_hist_take(a);
    CHECK(r && !r->n_health && !r->n_speed);
    disks_hist_free(a);
    disks_hist_free(NULL);
}

TEST(job_log) {
    CHECK(db_open() == DB_OK);
    int64_t a = disks_hist_job_begin("Test Disk", "Format Data (E:)", "Format Data (E:) as NTFS"), b = disks_hist_job_begin("Test Disk", "Clone Test Disk", "One\nTwo");
    CHECK(a && b > a);
    disks_hist_job_end(a, "done", "Finished.");
    disks_hist_job_end(a, "failed", "A second end changes nothing.");
    disks_hist_job_end(0, "failed", "");
    DiskHist *h = disks_hist_ask(NULL, NULL);
    const DiskHistData *r = read_all(h);
    CHECK(r && r->n_jobs == 2);
    if (r && r->n_jobs == 2) {
        CHECK(r->jobs[0].at == b && !r->jobs[0].ended && !r->jobs[0].result[0] && !strcmp(r->jobs[0].steps, "One\nTwo"));
        CHECK(r->jobs[1].at == a && r->jobs[1].ended && !strcmp(r->jobs[1].result, "done") && !strcmp(r->jobs[1].detail, "Finished."));
    }
    disks_hist_free(h);
    for (int i = 0; i < 505; i++) disks_hist_job_begin("d", "t", "");
    h = disks_hist_ask(NULL, NULL);
    r = read_all(h);
    CHECK(r && r->n_jobs == 500);
    disks_hist_free(h);
    db_close();
}

int main(void) {
    fx_begin(L"disks-hist");
    RUN(key);
    RUN(layout_json);
    RUN(layout_diff);
    RUN(worse);
    RUN(life);
    RUN(changes);
    RUN(saved_rows);
    RUN(job_log);
    fx_end();
    return TEST_EXIT();
}
