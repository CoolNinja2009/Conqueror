/* Saved state: first open and migrations, settings across a reopen, queued jobs, and the fallbacks for a
 * damaged, read-only or newer file. Every case uses its own BARESPLORER_STATE_DIR under %TEMP%, so the real
 * %LOCALAPPDATA%\BareSplorer is never touched. */
#include "test.h"
#include "db.h"
#include "util.h"

static wchar_t state_file[MAX_PATH * 2];

static void use_state_dir(const wchar_t *rel) {
    wchar_t dir[MAX_PATH * 2];
    fx_dir(rel);
    fx_path(dir, rel);
    SetEnvironmentVariableW(L"BARESPLORER_STATE_DIR", dir);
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
    CHECK(scalar("SELECT count(*) FROM schema_migrations") == db_schema_latest());
    db_close();
    CHECK(db_status() == DB_CLOSED);
    CHECK(db_open() == DB_OK);                 /* nothing left to apply */
    CHECK(scalar("SELECT count(*) FROM schema_migrations") == db_schema_latest());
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

int main(void) {
    fx_begin(L"db");
    RUN(first_open_and_reopen);
    RUN(settings_survive_a_reopen);
    RUN(jobs);
    RUN(damaged_file_is_set_aside);
    RUN(read_only_file_runs_in_memory);
    RUN(newer_file_is_left_alone);
    fx_end();
    return TEST_EXIT();
}
