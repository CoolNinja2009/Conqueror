/* Portable mode: no change without the marker file; with it, the data folder and the environment; a state folder
 * that is set already (the tests) stays; portable_set makes and removes the marker and copies state.db. Fixtures are
 * under %TEMP%. */
#include "test.h"
#include "db.h"
#include "portable.h"

static wchar_t app_dir[MAX_PATH * 2];

static bool env_is(const wchar_t *name, const wchar_t *want) {
    wchar_t v[MAX_PATH * 2];
    DWORD n = GetEnvironmentVariableW(name, v, MAX_PATH * 2);
    if (!want) return n == 0;
    return n > 0 && !wcscmp(v, want);
}

static bool exists(const wchar_t *rel) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
}

TEST(off_without_marker) {
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", NULL);
    SetEnvironmentVariableW(L"CONQUEROR_NET_DIR", NULL);
    SetEnvironmentVariableW(L"CONQUEROR_PORTABLE", NULL);
    CHECK(!portable_detect(app_dir, NULL, 0));
    CHECK(!portable_apply_in(app_dir));
    CHECK(!portable_on());
    CHECK(!portable_env());
    CHECK(!portable_data_dir()[0]);
    CHECK(env_is(L"CONQUEROR_STATE_DIR", NULL));
    CHECK(!exists(L"app\\ConquerorData"));
}

TEST(on_with_marker) {
    fx_file(L"app\\Conqueror.portable", "");
    wchar_t data[MAX_PATH * 2], net[MAX_PATH * 2];
    fx_path(data, L"app\\ConquerorData");
    fx_path(net, L"app\\ConquerorData\\net");
    wchar_t got[MAX_PATH * 2];
    CHECK(portable_detect(app_dir, got, MAX_PATH * 2));
    CHECK_WSTR(got, data);
    CHECK(portable_apply_in(app_dir));
    CHECK(portable_on());
    CHECK(portable_env());
    CHECK_WSTR(portable_data_dir(), data);
    CHECK(exists(L"app\\ConquerorData"));
    CHECK(env_is(L"CONQUEROR_STATE_DIR", data));
    CHECK(env_is(L"CONQUEROR_NET_DIR", net));
    CHECK(env_is(L"BARE_BEATER", L"0"));
    CHECK(portable_next_start());

    /* the database opens in the data folder */
    CHECK(db_open() == DB_OK);
    wchar_t want[MAX_PATH * 2];
    fx_path(want, L"app\\ConquerorData\\state.db");
    CHECK_WSTR(db_file(), want);
    db_close();
}

TEST(state_dir_set_already) {
    wchar_t other[MAX_PATH * 2];
    fx_path(other, L"other");
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", other);
    CHECK(portable_apply_in(app_dir));
    CHECK(env_is(L"CONQUEROR_STATE_DIR", other));   /* a test or a capture keeps its own folder */
}

TEST(set_and_copy) {
    /* a normal run (state in "normal") turns portable mode on: the marker, and state.db copied */
    SetEnvironmentVariableW(L"CONQUEROR_PORTABLE", NULL);
    fx_dir(L"normal");
    fx_dir(L"normal\\rules");
    fx_file(L"normal\\rules\\tidy.yaml", "rules: []\n");
    fx_dir(L"app2");
    wchar_t normal[MAX_PATH * 2], app2[MAX_PATH * 2];
    fx_path(normal, L"normal");
    fx_path(app2, L"app2");
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", normal);
    CHECK(!portable_apply_in(app2));
    CHECK(db_open() == DB_OK);
    db_set_text("test.portable", "kept");
    char why[200];
    CHECK(portable_set(true, why, sizeof why));
    CHECK(exists(L"app2\\Conqueror.portable"));
    CHECK(exists(L"app2\\ConquerorData\\state.db"));
    CHECK(exists(L"app2\\ConquerorData\\rules\\tidy.yaml"));
    CHECK(portable_next_start());
    CHECK(!portable_on());   /* at the next start */
    CHECK(portable_copied() == PORTABLE_COPIED);
    CHECK(portable_set(true, why, sizeof why));
    CHECK(portable_copied() == PORTABLE_KEPT);   /* the state.db that is there stays */
    db_close();

    /* the next start reads the copy */
    wchar_t data[MAX_PATH * 2];
    fx_path(data, L"app2\\ConquerorData");
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", NULL);
    CHECK(portable_apply_in(app2));
    CHECK(env_is(L"CONQUEROR_STATE_DIR", data));
    CHECK(db_open() == DB_OK);
    char v[32] = "";
    CHECK(db_get_text("test.portable", v, sizeof v) && !strcmp(v, "kept"));
    db_close();

    CHECK(portable_set(false, why, sizeof why));
    CHECK(!exists(L"app2\\Conqueror.portable"));
    CHECK(exists(L"app2\\ConquerorData\\state.db"));   /* the data stays */
    CHECK(!portable_next_start());
}

int main(void) {
    fx_begin(L"portable");
    fx_dir(L"app");
    fx_path(app_dir, L"app");
    RUN(off_without_marker);
    RUN(on_with_marker);
    RUN(state_dir_set_already);
    RUN(set_and_copy);
    SetEnvironmentVariableW(L"CONQUEROR_PORTABLE", NULL);
    fx_end();
    return TEST_EXIT();
}
