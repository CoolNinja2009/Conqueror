/* The scan and the saved state of the storage graph (src/storescan.c), with real files under %TEMP%. */
#include "test.h"
#include "db.h"
#include "sizes.h"
#include "storescan.h"
#include "util.h"
#include "plat/plat.h"
#include "plat/plat_file.h"
#include "plat/plat_fsinfo.h"
#include "plat/plat_watch.h"

#include <math.h>
#include <stdlib.h>

#define DAY 86400ll
static int64_t now_;

static void sized(const wchar_t *rel, uint32_t size, int64_t created) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    PlatFile *f = plat_file_open(p, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS | PLAT_SHARE_ALL);
    if (!f) { CHECK(!"open"); return; }
    char *z = calloc(1, size + 1);
    plat_file_write_all(f, z, size);
    free(z);
    uint64_t ft = PLAT_FILETIME_UNIX_EPOCH + (uint64_t)created * PLAT_FILETIME_PER_SECOND;
    plat_file_set_times(f, ft, 0, ft);
    plat_file_close(f);
}

/* The item of a size. Linux has no call that sets the date of creation, so there the items have no order in time. */
static const StItem *of_size(const StScan *s, uint64_t size) {
    static const StItem none = { 0 };
    for (int i = 0; i < s->n; i++) if (s->items[i].size == size) return &s->items[i];
    CHECK(!"no item of this size");
    return &none;
}

static const wchar_t *root(void) {
    static wchar_t p[MAX_PATH * 2];
    fx_path(p, L"place");
    return p;
}

static bool scans(const wchar_t *path, StoreInfo *in) {      /* shows the folder, and waits for its scan */
    store_show(0, STORE_FOLDER, path, true);
    for (int i = 0; i < 400; i++) {
        plat_sleep(25);
        if (store_get(STORE_FOLDER, path, in) && in->data && in->data->scan && !in->scanning && !in->queued) return true;
        store_data_free(in->data);
        in->data = NULL;
    }
    return false;
}

TEST(one_scan) {
    fx_dir(L"place");
    fx_dir(L"place\\old");
    fx_dir(L"place\\old\\deep");
    fx_dir(L"place\\empty");
    sized(L"place\\a.txt", 1000, now_ - 100 * DAY);
    sized(L"place\\old\\b.mp4", 3000000, now_ - 50 * DAY);
    sized(L"place\\old\\deep\\c.zip", 2000000, now_ - 10 * DAY);
    bool denied = true;
    StScan *s = store_scan(root(), true, NULL, NULL, NULL, &denied);
    CHECK(s && !denied);
    if (!s) return;
    CHECK(s->n == 3 && s->files == 3 && s->folders == 3 && s->bytes == 5001000 && s->skipped == 0);
    CHECK(s->part_n == 3);
    const StItem *text = of_size(s, 1000), *film = of_size(s, 3000000), *zip = of_size(s, 2000000);
#ifdef _WIN32
    CHECK(text == &s->items[0] && text->at == now_ - 100 * DAY && film == &s->items[1] && film->at == now_ - 50 * DAY && zip == &s->items[2]);
#endif
    CHECK(film->type == 1 && zip->type == 4);
    CHECK(film->part == zip->part && text->part == 0);
    CHECK_WSTR(s->names + s->parts[film->part].name, L"old");
    wchar_t p[600], want[600];
    CHECK(st_item_path(s, zip, p, 600));
    fx_path(want, L"place\\old\\deep\\c.zip");
    CHECK_WSTR(p, want);

    /* two scans as one */
    StScan *two[2] = { s, s }, *m = store_scan_merge(two, 2);
    CHECK(m && m->n == 6 && m->part_n == 3 && m->bytes == 2 * s->bytes);
    if (m) {
        CHECK(st_item_path(m, of_size(m, 2000000), p, 600));
        CHECK_WSTR(p, want);
        CHECK_WSTR(m->names + m->parts[2].name, root());
        st_scan_free(m);
    }
    st_scan_free(s);
    fx_path(p, L"not here");
    CHECK(!store_scan(p, true, NULL, NULL, NULL, &denied) && denied);
    PlatAtomic stop = 1;
    fx_dir(L"many");
    for (int i = 0; i < 700; i++) {
        wchar_t rel[60];
        swprintf(rel, 60, L"many\\f%d.txt", i);
        sized(rel, (uint32_t)(i + 1), now_ - i * 60);
    }
    fx_path(p, L"many");
    CHECK(!store_scan(p, true, &stop, NULL, NULL, &denied) && !denied);

    /* more files than names: the small ones become cells, and no byte goes away */
    store_scan_limit(100);
    s = store_scan(p, true, NULL, NULL, NULL, NULL);
    store_scan_limit(200000);
    CHECK(s && s->files == 700 && s->n < 200);
    if (s) {
        uint64_t sum = 0;
        uint32_t files = 0;
        for (int i = 0; i < s->n; i++) {
            sum += s->items[i].size;
            files += s->items[i].count;
            if (i) CHECK(s->items[i].at >= s->items[i - 1].at);
            if (s->items[i].name == ST_NONE) CHECK(st_item_path(s, &s->items[i], want, 600) && !wcscmp(want, p));
        }
        CHECK(sum == 700 * 701 / 2 && files == 700);
        st_scan_free(s);
    }
}

/* A sparse file uses less space than its size. The graph shows the used space. */
TEST(files_with_holes) {
    wchar_t p[MAX_PATH * 2];
    fx_dir(L"holes");
    fx_path(p, L"holes\\disk.img");
    HANDLE h = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    CHECK(h != INVALID_HANDLE_VALUE);
#ifdef _WIN32
    DWORD got;
    CHECK(DeviceIoControl(h, 0x000900C4 /* FSCTL_SET_SPARSE */, NULL, 0, NULL, 0, &got, NULL));
#endif
    LARGE_INTEGER end = { .QuadPart = 200 << 20 };
    CHECK(SetFilePointerEx(h, end, NULL, FILE_BEGIN) && SetEndOfFile(h));
    CloseHandle(h);
    fx_path(p, L"holes");
    StScan *s = store_scan(p, true, NULL, NULL, NULL, NULL);
    CHECK(s && s->files == 1 && s->bytes < 1 << 20);
    st_scan_free(s);
}

TEST(saved_state) {
    StoreInfo in = { 0 };
    CHECK(scans(root(), &in));
    if (!in.data) return;
    StoreData *d = in.data;
    CHECK(d->used == 5001000 && d->total == 0 && d->n >= 2);
    CHECK(d->pts[0].src == ST_ESTIMATE && d->pts[d->n - 1].src == ST_RECORDED);
#ifdef _WIN32
    CHECK(d->n >= 5 && fabs(st_value(d->pts, d->n, (double)(now_ - 30 * DAY)) - 3001000) < 2000);
#endif
    CHECK(d->change_n == 0);
    store_data_free(d);

    store_set_limit(STORE_FOLDER, root(), 6000000);
    store_note(STORE_FOLDER, root(), now_ - 5 * DAY, "Moved the videos");
    store_note(STORE_FOLDER, root(), now_ - 8 * DAY, "First");
    store_set_tracked(STORE_FOLDER, root(), true);
    CHECK(store_idle(5000));

    /* a new file: the watch sees it, and the limit is passed */
    sized(L"place\\old\\new.bin", 4000000, now_);
    store_calculate(STORE_FOLDER, root());
    CHECK(store_idle(20000));
    CHECK(store_get(STORE_FOLDER, root(), &in) && in.data);
    d = in.data;
    CHECK(d->used == 9001000 && d->limit == 6000000 && d->tracked && d->note_n == 2);
    CHECK(d->note_n == 2 && !strcmp(d->notes[0].text, "First") && !strcmp(d->notes[1].text, "Moved the videos"));
    CHECK(d->change_n == 1 && d->changes[0].delta == 4000000 && !strcmp(d->changes[0].name, "old"));
    store_data_free(d);
    wchar_t p[600];
    StoreKind k;
    uint64_t used, limit;
    CHECK(store_alert(p, 600, &k, &used, &limit) && k == STORE_FOLDER && used == 9001000 && limit == 6000000);
    CHECK_WSTR(p, root());
    CHECK(!store_alert(p, 600, &k, &used, &limit));
    store_note(STORE_FOLDER, root(), now_ - 8 * DAY, "");

    /* a file goes away */
    fx_path(p, L"place\\old\\b.mp4");
    CHECK(plat_delete_file(p));
    store_calculate(STORE_FOLDER, root());
    CHECK(store_idle(20000));
    CHECK(store_get(STORE_FOLDER, root(), &in) && in.data);
    d = in.data;
    CHECK(d->used == 6001000 && d->change_n == 2 && d->changes[1].delta == -3000000 && d->note_n == 1);
    store_data_free(d);
}

TEST(one_message_near_the_limit) {
    wchar_t p[600];
    StoreKind k;
    uint64_t used, limit;
    store_set_limit(STORE_FOLDER, root(), 6500000);     /* now 6001000 */
    CHECK(store_idle(5000));
    int told = 0;
    for (int i = 0; i < 6; i++) {       /* over, under, over: always near the limit */
        sized(L"place\\swing.bin", i % 2 ? 490000 : 510000, now_);
        store_calculate(STORE_FOLDER, root());
        CHECK(store_idle(20000));
        while (store_alert(p, 600, &k, &used, &limit)) told++;
    }
    CHECK(told == 1);
    fx_path(p, L"place\\swing.bin");
    CHECK(plat_delete_file(p));
    store_calculate(STORE_FOLDER, root());
    CHECK(store_idle(20000));
    sized(L"place\\swing.bin", 600000, now_);
    store_calculate(STORE_FOLDER, root());
    CHECK(store_idle(20000));
    CHECK(store_alert(p, 600, &k, &used, &limit) && used == 6601000);       /* it was clearly under the limit */
    fx_path(p, L"place\\swing.bin");
    CHECK(plat_delete_file(p));
    store_calculate(STORE_FOLDER, root());
    store_set_limit(STORE_FOLDER, root(), 6000000);
    CHECK(store_idle(20000));
    while (store_alert(p, 600, &k, &used, &limit)) {}
}

TEST(the_estimate_follows_its_setting) {
    StoreInfo in = { 0 };
    CHECK(scans(root(), &in) && in.data->pts[0].src == ST_ESTIMATE);
    store_data_free(in.data);
    store_past_set(false);
    CHECK(store_idle(5000));
    CHECK(store_get(STORE_FOLDER, root(), &in) && in.data && in.data->pts[0].src == ST_RECORDED);
    store_data_free(in.data);
    store_past_set(true);
    CHECK(store_idle(5000));
    CHECK(store_get(STORE_FOLDER, root(), &in) && in.data && in.data->pts[0].src == ST_ESTIMATE);
    store_data_free(in.data);
}

TEST(a_daily_record_stays_in_memory) {
    StoreInfo in = { 0 };
    CHECK(store_get(STORE_FOLDER, root(), &in) && in.data && in.data->tracked);
    store_data_free(in.data);
    fx_dir(L"many2");
    for (int i = 0; i < 40; i++) {      /* more folders than the memory keeps */
        wchar_t rel[60], p[600];
        swprintf(rel, 60, L"many2\\d%d", i);
        fx_dir(rel);
        fx_path(p, rel);
        store_show(0, STORE_FOLDER, p, false);
        CHECK(store_idle(5000));
    }
    bool there = store_get(STORE_FOLDER, root(), &in);
    CHECK(there && in.data && in.data->tracked);
    store_data_free(in.data);
}

TEST(after_a_restart_and_a_rename) {
    store_show(0, STORE_NONE, NULL, false);
    store_free();
    db_close();
    CHECK(db_open() == DB_OK);
    wchar_t to[600];
    fx_path(to, L"renamed");
    CHECK(plat_move(root(), to, 0));
    store_load(NULL);
    StoreInfo in = { 0 };
    CHECK(scans(to, &in));
    if (in.data) {                      /* the file ID is the same, so the limit, the note and the changes are there */
        CHECK(in.data->limit == 6000000 && in.data->note_n == 1 && in.data->tracked && in.data->change_n == 2);
        CHECK(in.data->recorded_from >= now_ - 5);
        store_data_free(in.data);
    }
    CHECK(store_idle(10000));
    CHECK(store_count() >= 1);
}

/* The first scan found only small subfolders. One of them that grows later is a change. */
TEST(a_small_folder_grows) {
    wchar_t p[600];
    StoreInfo in = { 0 };
    fx_dir(L"tiny");
    fx_dir(L"tiny\\sub");
    sized(L"tiny\\sub\\a.txt", 10, now_ - DAY);
    fx_path(p, L"tiny");
    CHECK(scans(p, &in) && in.data->used == 10 && in.data->change_n == 0);
    store_data_free(in.data);
    CHECK(store_idle(10000));
    sized(L"tiny\\sub\\b.bin", 4000000, now_);
    store_calculate(STORE_FOLDER, p);
    CHECK(store_idle(20000));
    CHECK(store_get(STORE_FOLDER, p, &in) && in.data && in.data->change_n == 1 && in.data->changes[0].delta == 4000010);
    store_data_free(in.data);
}

static bool ahead_job(sqlite3 *db, void *ctx) {
    (void)ctx;
    char sql[300];
    snprintf(sql, sizeof sql, "INSERT INTO storage_points(key,at,used,total,files,source) SELECT key,%lld,777,0,1,1 FROM storage_places "
             "WHERE path LIKE '%%tiny'", (long long)(now_ + 300 * DAY));
    char end[200];
    snprintf(end, sizeof end, "UPDATE storage_places SET scanned_at=%lld WHERE path LIKE '%%tiny'", (long long)(now_ + 300 * DAY));
    return sqlite3_exec(db, sql, NULL, NULL, NULL) == SQLITE_OK && sqlite3_exec(db, end, NULL, NULL, NULL) == SQLITE_OK;
}

/* The clock of the PC was ahead for some time. The record goes on after the correction. */
TEST(the_clock_was_ahead) {
    wchar_t p[600];
    StoreInfo in = { 0 };
    plat_sleep(1100);                           /* points have whole seconds: the next scan must have a later one */
    store_free();
    CHECK(db_call(ahead_job, NULL));
    store_load(NULL);
    fx_path(p, L"tiny");
    sized(L"tiny\\sub\\c.bin", 3000000, now_);
    store_show(0, STORE_FOLDER, p, false);      /* without the large view, only an old scan starts a new one */
    for (int i = 0; i < 500; i++) {             /* the scan waits a moment, and store_idle does not know that */
        CHECK(store_idle(20000));
        if (store_get(STORE_FOLDER, p, &in) && in.data && in.data->used != 777) break;
        store_data_free(in.data);
        in.data = NULL;
        plat_sleep(20);
    }
    CHECK(in.data != NULL);
    if (!in.data) return;
    const StPoint *last = &in.data->pts[in.data->n - 1];
    CHECK(last->at < now_ + DAY && last->used == 7000010 && last->src == ST_RECORDED && in.data->used == 7000010);
    store_data_free(in.data);
}

TEST(drives) {
    wchar_t dr[PLAT_PATH_MAX];
    CHECK(plat_drive_root(fixture_root, dr, PLAT_PATH_MAX));
    store_past_set(false);              /* a test must not read a whole drive */
    store_show(0, STORE_DRIVE, dr, false);
    store_show(1, STORE_PC, NULL, false);
    store_tick_now();
    CHECK(store_idle(10000));
    StoreInfo in;
    CHECK(store_get(STORE_DRIVE, dr, &in) && in.data);
    uint64_t total = 0, one = 0;
    plat_disk_space(dr, NULL, &total, NULL);
    if (in.data) {
        CHECK(in.data->total == total && in.data->used > 0 && in.data->used < total && in.data->n >= 1 && !in.scanning);
        one = in.data->used;
        store_data_free(in.data);
    }
    CHECK(store_get(STORE_PC, NULL, &in) && in.data);
    if (in.data) {
        CHECK(in.data->total >= total && in.data->used + 100000000 >= one && in.data->n >= 1);
        store_data_free(in.data);
    }
}

/* A disk that sleeps, or a volume that is mounted again, holds a call for many seconds. The folders must not wait for it. */
TEST(a_slow_drive_stops_nothing) {
    wchar_t dr[PLAT_PATH_MAX], p[600];
    StoreInfo in, drive;
    CHECK(plat_drive_root(fixture_root, dr, PLAT_PATH_MAX));
    fx_path(p, L"renamed");
    store_free();
    store_slow_drives(60000);
    store_load(NULL);
    CHECK(scans(p, &in));
    store_data_free(in.data);
    CHECK(store_idle(10000));
    CHECK(!store_get(STORE_DRIVE, dr, &drive));         /* no drive answered yet */
    store_show(1, STORE_PC, NULL, false);
    CHECK(store_idle(10000));                           /* This PC shows what is there */
    store_show(1, STORE_DRIVE, dr, false);
    plat_sleep(300);
    CHECK(store_get(STORE_DRIVE, dr, &drive) && drive.loading && !drive.data);
    uint64_t t = now_ms();
    store_free();                                       /* the end does not wait for the drive */
    CHECK(now_ms() - t < 3000);

    /* an order for a drive waits for the drive, and is not lost */
    store_slow_drives(1500);
    store_load(NULL);
    store_show(1, STORE_DRIVE, dr, false);
    store_set_limit(STORE_DRIVE, dr, 1);
    store_set_limit(STORE_DRIVE, dr, 12345);
    CHECK(store_idle(20000));
    CHECK(store_get(STORE_DRIVE, dr, &drive) && drive.data && drive.data->limit == 12345 && drive.data->used > 0);
    store_data_free(drive.data);
    store_set_limit(STORE_DRIVE, dr, 0);
    CHECK(store_idle(20000));
    store_slow_drives(0);
}

TEST(only_the_folder_on_the_screen) {
    wchar_t p[600];
    fx_path(p, L"many");
    store_show(1, STORE_NONE, NULL, false);
    store_show(0, STORE_FOLDER, p, false);
    plat_sleep(100);
    store_show(0, STORE_NONE, NULL, false);     /* the tab went on before the settle time */
    plat_sleep(1200);
    StoreInfo in;
    if (store_get(STORE_FOLDER, p, &in)) {
        CHECK(!in.scanning && !in.queued && (!in.data || !in.data->scan));
        store_data_free(in.data);
    }
}

static bool insert_job(sqlite3 *db, void *ctx) {
    (void)ctx;
    char sql[400];
    sqlite3_exec(db, "INSERT INTO storage_places(key,path,seen_at) VALUES('vol:test','X',4000000000)", NULL, NULL, NULL);
    for (int i = 0; i < 400; i++) {     /* 100 days ago: a row for each 15 minutes. 400 rows are a little more than 4 days */
        snprintf(sql, sizeof sql, "INSERT INTO storage_points(key,at,used,total,source) VALUES('vol:test',%lld,%d,1000,1)",
                 (long long)(now_ - 100 * DAY + i * 900), i);
        if (sqlite3_exec(db, sql, NULL, NULL, NULL) != SQLITE_OK) return false;
    }
    return true;
}
static bool rows_job(sqlite3 *db, void *ctx) {
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM storage_points WHERE key='vol:test'", -1, &st, NULL) != SQLITE_OK) return false;
    if (sqlite3_step(st) == SQLITE_ROW) *(int *)ctx = sqlite3_column_int(st, 0);
    sqlite3_finalize(st);
    return true;
}

TEST(old_rows_become_fewer) {
    store_free();
    CHECK(db_call(insert_job, NULL));
    store_load(NULL);                   /* the start thins the table */
    CHECK(store_idle(10000));
    int n = 0;
    CHECK(db_call(rows_job, &n));
    CHECK(n >= 5 && n <= 8);
    store_clear();
    CHECK(store_idle(10000));
    CHECK(db_call(rows_job, &n) && n == 0);
}

int main(void) {
    fx_begin(L"storescan");
    wchar_t state[MAX_PATH * 2];
    fx_dir(L"state");
    fx_path(state, L"state");
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", state);
    now_ = (int64_t)((plat_time_now() - PLAT_FILETIME_UNIX_EPOCH) / PLAT_FILETIME_PER_SECOND);
    CHECK(db_open() == DB_OK);
    store_load(NULL);
    RUN(one_scan);
    RUN(files_with_holes);
    RUN(saved_state);
    RUN(one_message_near_the_limit);
    RUN(the_estimate_follows_its_setting);
    RUN(a_daily_record_stays_in_memory);
    RUN(after_a_restart_and_a_rename);
    RUN(a_small_folder_grows);
    RUN(the_clock_was_ahead);
    RUN(drives);
    RUN(a_slow_drive_stops_nothing);
    RUN(only_the_folder_on_the_screen);
    RUN(old_rows_become_fewer);
    store_free();
    db_close();
    fx_end();
    return TEST_EXIT();
}
