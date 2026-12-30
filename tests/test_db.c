/* Saved state: first open and migrations, settings across a reopen, queued jobs, and the fallbacks for a
 * damaged, read-only or newer file. Every case uses its own CONQUEROR_STATE_DIR under %TEMP%, so the real
 * %LOCALAPPDATA%\Conqueror is never touched. */
#include "test.h"
#include "db.h"
#include "util.h"

#include <stdint.h>

static wchar_t state_file[MAX_PATH * 2];

static void use_state_dir(const wchar_t *rel) {
    wchar_t dir[MAX_PATH * 2];
    fx_dir(rel);
    fx_path(dir, rel);
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", dir);
    _snwprintf(state_file, countof(state_file), L"%ls\\state.db", dir);
}

/* A job that runs one statement and keeps the first column of its first row. */
typedef struct Q { const char *sql; long long n; } Q;
static bool query_job(sqlite3 *db, void *ctx) {
    Q *q = ctx;
    sqlite3_stmt *st;
    q->n = -1;
    if (sqlite3_prepare_v2(db, q->sql, -1, &st, NULL) != SQLITE_OK) return false;
    int rc = sqlite3_step(st);
    if (rc == SQLITE_ROW) q->n = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    return rc == SQLITE_ROW || rc == SQLITE_DONE;
}
static long long scalar(const char *sql) { Q q = { sql, -1 }; return db_call(query_job, &q) ? q.n : -1; }

static bool fail_job(sqlite3 *db, void *ctx) {
    (void)ctx;
    sqlite3_exec(db, "INSERT INTO settings VALUES ('rolled.back', 'x', 0)", NULL, NULL, NULL);
    return false;
}
static int done_calls;
static void count_done(void *ctx) { (void)ctx; done_calls++; }

TEST(first_open_and_reopen) {
    use_state_dir(L"first");
    CHECK(db_open() == DB_OK);
    CHECK(db_problem()[0] == 0);
    CHECK(db_schema_version() == db_schema_latest());
    CHECK(GetFileAttributesW(state_file) != INVALID_FILE_ATTRIBUTES);
    CHECK(scalar("SELECT max(version) FROM schema_migrations") == db_schema_latest());
    db_close();
    CHECK(db_status() == DB_CLOSED);
    CHECK(db_open() == DB_OK);                 /* nothing left to apply */
    CHECK(scalar("SELECT max(version) FROM schema_migrations") == db_schema_latest());
    db_close();
}

TEST(settings_survive_a_reopen) {
    use_state_dir(L"settings");
    CHECK(db_open() == DB_OK);
    CHECK(db_get_bool("missing", true) == true);
    CHECK(db_get_int("missing", 7) == 7);
    char text[64] = "untouched";
    CHECK(!db_get_text("missing", text, sizeof text));
    CHECK(!strcmp(text, "untouched"));

    db_set_bool("b", true);
    db_set_int("i", -1234567890123LL);
    db_set_float("f", 0.1);
    db_set_text("t", "\xD0\xBF\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82 \xE6\x97\xA5\xE6\x9C\xAC \xF0\x9F\x98\x80");
    db_set_text("gone", "soon");
    db_unset("gone");
    for (int i = 0; i < 500; i++) db_set_float("dragged", i);   /* a column drag: one row in the end */
    CHECK(db_get_int("i", 0) == -1234567890123LL);              /* the cache answers before the disk */
    db_close();

    CHECK(db_open() == DB_OK);
    CHECK(db_get_bool("b", false) == true);
    CHECK(db_get_int("i", 0) == -1234567890123LL);
    CHECK(db_get_float("f", 0) == 0.1);
    CHECK(db_get_text("t", text, sizeof text));
    CHECK(!strcmp(text, "\xD0\xBF\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82 \xE6\x97\xA5\xE6\x9C\xAC \xF0\x9F\x98\x80"));
    CHECK(!db_has("gone"));
    CHECK(db_get_float("dragged", 0) == 499);
    CHECK(db_get_int("t", 5) == 5);                             /* not a number: the default */
    db_close();
}

TEST(jobs) {
    use_state_dir(L"jobs");
    CHECK(db_open() == DB_OK);
    done_calls = 0;
    CHECK(db_post(fail_job, NULL, count_done));
    db_set_text("kept", "yes");                                 /* same batch: a failed job doesn't undo it */
    db_flush();
    CHECK(done_calls == 1);
    CHECK(scalar("SELECT count(*) FROM settings WHERE key = 'rolled.back'") == 0);
    CHECK(scalar("SELECT count(*) FROM settings WHERE key = 'kept'") == 1);
    db_close();
    CHECK(!db_post(fail_job, NULL, count_done));                /* closed: refused, and ctx still freed */
    CHECK(done_calls == 2);
    CHECK(!db_call(query_job, &(Q){ "SELECT 1", 0 }));
}

TEST(damaged_file_is_set_aside) {
    use_state_dir(L"damaged");
    char junk[8192];
    for (int i = 0; i < (int)sizeof junk - 1; i++) junk[i] = (char)('a' + (i * 7919) % 26);
    junk[sizeof junk - 1] = 0;
    fx_file(L"damaged\\state.db", junk);
    CHECK(db_open() == DB_FRESH);
    CHECK(strstr(db_problem(), "state.db.damaged-") != NULL);
    db_set_text("after", "1");
    db_close();
    CHECK(db_open() == DB_OK);                                  /* the new file works and is kept */
    CHECK(db_has("after"));
    db_close();

    wchar_t pat[MAX_PATH * 2];
    fx_path(pat, L"damaged\\state.db.damaged-*");
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW(pat, &fd);
    CHECK(f != INVALID_HANDLE_VALUE);                           /* the damaged one is still there to look at */
    if (f != INVALID_HANDLE_VALUE) FindClose(f);
}

TEST(read_only_file_runs_in_memory) {
    use_state_dir(L"readonly");
    CHECK(db_open() == DB_OK);
    db_set_text("theme", "dark");
    db_close();
    SetFileAttributesW(state_file, FILE_ATTRIBUTE_READONLY);
    CHECK(db_open() == DB_NOT_SAVED);
    CHECK(strstr(db_problem(), "read-only") != NULL);
    char text[16];
    CHECK(db_get_text("theme", text, sizeof text) && !strcmp(text, "dark"));   /* what was saved still loads */
    db_set_text("theme", "light");
    db_flush();
    db_close();
    SetFileAttributesW(state_file, FILE_ATTRIBUTE_NORMAL);
    CHECK(db_open() == DB_OK);
    CHECK(db_get_text("theme", text, sizeof text) && !strcmp(text, "dark"));   /* and the file wasn't written */
    db_close();
}

static bool future_job(sqlite3 *db, void *ctx) {
    (void)ctx;
    return sqlite3_exec(db, "INSERT INTO schema_migrations VALUES (9999, 'from the future', 0)", NULL, NULL,
                        NULL) == SQLITE_OK;
}

TEST(newer_file_is_left_alone) {
    use_state_dir(L"newer");
    CHECK(db_open() == DB_OK);
    db_set_text("kept", "1");
    CHECK(db_call(future_job, NULL));
    db_close();
    CHECK(db_open() == DB_NOT_SAVED);
    CHECK(strstr(db_problem(), "newer") != NULL);
    CHECK(db_has("kept"));
    db_set_text("lost", "1");
    db_close();
    CHECK(db_open() == DB_NOT_SAVED);
    CHECK(!db_has("lost"));
    db_close();
}

/* One of a thousand jobs: make the table, then add a row. ctx carries the row's number. */
static bool scratch_job(sqlite3 *db, void *ctx) {
    char sql[64];
    snprintf(sql, sizeof sql, "INSERT INTO scratch (n) VALUES (%lld)", (long long)(intptr_t)ctx);
    if (sqlite3_exec(db, "CREATE TABLE IF NOT EXISTS scratch (n INTEGER)", NULL, NULL, NULL) != SQLITE_OK)
        return false;
    return sqlite3_exec(db, sql, NULL, NULL, NULL) == SQLITE_OK;
}

TEST(a_thousand_posted_jobs) {
    use_state_dir(L"manyjobs");
    CHECK(db_open() == DB_OK);
    for (int i = 0; i < 1000; i++) CHECK(db_post(scratch_job, (void *)(intptr_t)i, NULL));
    db_close();                                                 /* drains the queue */
    CHECK(db_open() == DB_OK);
    CHECK(scalar("SELECT count(*) FROM scratch") == 1000);
    CHECK(scalar("SELECT count(DISTINCT n) FROM scratch") == 1000);
    CHECK(scalar("SELECT min(n) FROM scratch") == 0);
    CHECK(scalar("SELECT max(n) FROM scratch") == 999);
    db_close();
}

TEST(a_thousand_setting_keys) {
    use_state_dir(L"manykeys");
    char key[32];
    CHECK(db_open() == DB_OK);
    for (int i = 0; i < 1000; i++) {
        snprintf(key, sizeof key, "key.%04d", i);
        db_set_int(key, i);
    }
    CHECK(db_get_int("key.0999", -1) == 999);                   /* the cache has them all before the disk */
    db_close();

    CHECK(db_open() == DB_OK);
    for (int i = 0; i < 1000; i++) {
        snprintf(key, sizeof key, "key.%04d", i);
        CHECK(db_get_int(key, -1) == i);
    }
    db_close();
}

TEST(a_call_sees_everything_queued_before_it) {
    use_state_dir(L"ordering");
    CHECK(db_open() == DB_OK);
    CHECK(db_post(scratch_job, (void *)(intptr_t)0, NULL));
    for (int i = 1; i < 5; i++) CHECK(db_post(scratch_job, (void *)(intptr_t)i, NULL));
    Q q = { "SELECT count(*) FROM scratch", -1 };
    CHECK(db_call(query_job, &q));
    CHECK(q.n == 5);                                            /* not fewer, not later */
    CHECK(db_post(scratch_job, (void *)(intptr_t)5, NULL));
    CHECK(db_call(query_job, &q));
    CHECK(q.n == 6);
    db_close();
}

#ifdef _WIN32
static bool old_rows(sqlite3 *db, void *ctx) {
    (void)ctx;
    return sqlite3_exec(db,
        "DELETE FROM settings WHERE key = 'paths.form';"
        "INSERT INTO history VALUES ('location', '\\\\nas\\media\\', '\\\\nas\\Media\\', 2, 1), ('location', '\\\\nas\\media', '\\\\nas\\Media', 1, 1),"
        " ('location', 'c:\\', 'C:\\', 1, 1), ('location', 'c:\\app\\sftp:\\h\\x', 'sftp://h/X', 1, 1);"
        "INSERT INTO favorites (kind, label, norm_path, display_path, position, created_at) VALUES"
        " ('folder', 'm', '\\\\nas\\media\\', '\\\\nas\\Media\\', 0, 0);"
        "INSERT INTO smart_folders VALUES ('s', '\\\\nas\\Media\\', 'q', 0)", NULL, NULL, NULL) == SQLITE_OK;
}

TEST(old_path_forms_are_converted) {
    use_state_dir(L"forms");
    CHECK(db_open() == DB_OK);
    CHECK(db_call(old_rows, NULL));
    db_close();
    CHECK(db_open() == DB_OK);
    CHECK(scalar("SELECT count(*) FROM history") == 3);          /* the two forms of the share are one entry */
    CHECK(scalar("SELECT count(*) FROM history WHERE norm = '\\\\nas\\media' AND value = '\\\\nas\\Media'") == 1);
    CHECK(scalar("SELECT count(*) FROM history WHERE norm = 'c:\\' AND value = 'C:\\'") == 1);
    CHECK(scalar("SELECT count(*) FROM history WHERE norm = 'sftp://h/X'") == 1);
    CHECK(scalar("SELECT count(*) FROM favorites WHERE display_path = '\\\\nas\\Media' AND norm_path = '\\\\nas\\media'") == 1);
    CHECK(scalar("SELECT count(*) FROM smart_folders WHERE folder = '\\\\nas\\Media'") == 1);
    db_close();
}
#endif

static bool full_job(sqlite3 *db, void *ctx) {   /* the next COMMIT fails, as on a full disk */
    (void)ctx;
    return sqlite3_exec(db, "CREATE TABLE IF NOT EXISTS late_p (n INTEGER PRIMARY KEY);"
                            "CREATE TABLE IF NOT EXISTS late_c (n INTEGER REFERENCES late_p(n) DEFERRABLE INITIALLY DEFERRED);"
                            "INSERT INTO late_c VALUES (7)", NULL, NULL, NULL) == SQLITE_OK;
}
static volatile LONG hold;
static bool wait_job(sqlite3 *db, void *ctx) { (void)db; (void)ctx; while (hold) Sleep(1); return true; }

TEST(a_setting_survives_a_failed_commit) {
    use_state_dir(L"commit");
    CHECK(db_open() == DB_OK);
    hold = 1;
    CHECK(db_post(wait_job, NULL, NULL));       /* the next two go into one batch */
    db_set_text("kept", "yes");
    CHECK(db_post(full_job, NULL, NULL));
    hold = 0;
    db_close();
    CHECK(db_open() == DB_OK);
    CHECK(db_has("kept"));
    db_close();
}

typedef struct Writer { char key[32]; int count; } Writer;
static DWORD WINAPI write_thread(void *arg) {
    Writer *w = arg;
    for (int i = 0; i < w->count; i++) db_set_int(w->key, i);
    return 0;
}

TEST(four_threads_set_their_own_keys) {
    use_state_dir(L"threads");
    CHECK(db_open() == DB_OK);
    Writer w[4];
    HANDLE h[4];
    for (int i = 0; i < 4; i++) {
        snprintf(w[i].key, sizeof w[i].key, "thread.%d", i);
        w[i].count = 250;
        h[i] = CreateThread(NULL, 0, write_thread, &w[i], 0, NULL);
        CHECK(h[i] != NULL);
    }
    CHECK(WaitForMultipleObjects(4, h, TRUE, 30000) == WAIT_OBJECT_0);
    for (int i = 0; i < 4; i++) if (h[i]) CloseHandle(h[i]);
    for (int i = 0; i < 4; i++) CHECK(db_get_int(w[i].key, -1) == 249);
    db_close();

    char key[32];
    CHECK(db_open() == DB_OK);
    for (int i = 0; i < 4; i++) {
        snprintf(key, sizeof key, "thread.%d", i);
        CHECK(db_get_int(key, -1) == 249);
    }
    db_close();
}

TEST(non_latin_state_folder) {
    use_state_dir(L"\u041F\u0440\u0438\u0432\u0435\u0442 \u65E5\u672C\u8A9E \xD83D\xDE00");
    CHECK(db_open() == DB_OK);
    CHECK(db_problem()[0] == 0);
    db_set_text("who", "\xD0\xBF\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82");
    db_close();
    CHECK(db_open() == DB_OK);
    char text[32];
    CHECK(db_get_text("who", text, sizeof text));
    CHECK(!strcmp(text, "\xD0\xBF\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82"));
    db_close();
}

TEST(empty_file_opens_fresh) {
    use_state_dir(L"emptyfile");
    fx_file(L"emptyfile\\state.db", NULL);
    CHECK(GetFileAttributesW(state_file) != INVALID_FILE_ATTRIBUTES);
    CHECK(db_open() == DB_OK);                                   /* an empty file is a new database, not damage */
    CHECK(db_problem()[0] == 0);
    CHECK(db_schema_version() == db_schema_latest());
    db_set_text("made", "now");
    db_close();
    CHECK(db_open() == DB_OK);
    CHECK(db_has("made"));
    db_close();
}

TEST(state_folder_that_is_a_file) {
    fx_file(L"not_a_folder", "this file sits where the state folder should be");
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"not_a_folder");
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", p);
    _snwprintf(state_file, countof(state_file), L"%ls\\state.db", p);
    CHECK(db_open() == DB_NOT_SAVED);
    CHECK(db_problem()[0] != 0);
    db_set_text("kept", "this run only");
    CHECK(db_has("kept"));
    db_close();
}

int main(void) {
    fx_begin(L"db");
    RUN(first_open_and_reopen);
    RUN(settings_survive_a_reopen);
    RUN(jobs);
    RUN(damaged_file_is_set_aside);
    RUN(read_only_file_runs_in_memory);
    RUN(newer_file_is_left_alone);
    RUN(a_thousand_posted_jobs);
    RUN(a_thousand_setting_keys);
    RUN(a_call_sees_everything_queued_before_it);
#ifdef _WIN32
    RUN(old_path_forms_are_converted);
#endif
    RUN(a_setting_survives_a_failed_commit);
    RUN(four_threads_set_their_own_keys);
    RUN(non_latin_state_folder);
    RUN(empty_file_opens_fresh);
    RUN(state_folder_that_is_a_file);
    fx_end();
    return TEST_EXIT();
}
