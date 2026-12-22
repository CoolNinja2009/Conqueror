/* test_names.c: unusual file names go through each part and stay the same: make, list, rename, copy, the state database and
 * delete. Names with spaces, emoji, other scripts, two forms of one letter, and on Linux line breaks, "\", a wrong UTF-8 byte
 * and the characters that Windows refuses. test-text: as it is */
#include "test.h"
#include "db.h"
#include "fs.h"
#include "ops.h"
#include "util.h"
#include "plat/plat_fileop.h"
#include "plat/plat_sync.h"

#ifdef _WIN32
#define SEP L"\\"
#else
#define SEP L"/"
#endif

static const wchar_t *const good[] = {
    L"two  spaces and more .txt", L"\U0001F600 smile \U0001F468\u200D\U0001F469\u200D\U0001F467.txt", L"\u041F\u0440\u0438\u0432\u0435\u0442 \u65E5\u672C\u8A9E",
    L"\u00E9 one.txt", L"e\u0301 two.txt", L"100% & 'quotes' $HOME `x` ;.txt", L"-rf", L"#1 [a] {b} (c) ~!@^+=,.txt", L"\u202Eright to left.txt", L"no\u00A0break\u3000wide",
#ifndef _WIN32
    L" space at the start",   /* the Shell of Windows removes this space in a copy */
    L"line\nbreak\ttab", L"back\\slash", L"wrong \xDCFF byte \xDC80.txt", L"what? <a|b> \"c\" *: d.", L"trailing space ", L"CON", L"\x01\x1F control",
#endif
};
#define N ((int)(sizeof good / sizeof *good))

static void at(wchar_t *out, const wchar_t *dir, const wchar_t *name) { _snwprintf(out, MAX_PATH * 2, L"%ls" SEP L"%ls" SEP L"%ls", fixture_root, dir, name); }
static bool there(const wchar_t *dir, const wchar_t *name) { wchar_t p[MAX_PATH * 2]; at(p, dir, name); return plat_attrs(p) != PLAT_ATTR_INVALID; }
static void wake(void) {}

/* The folder has exactly the names. The names of the list are UTF-8. */
static int listed(const wchar_t *dir, const wchar_t *const *name, int n) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, dir);
    FsOptions o = { .hidden = true, .sort = FS_SORT_NAME, .wake = wake };
    FsListing *l = fs_open(p, &o);
    FsSnap s = fs_snap(l);
    for (int i = 0; i < 1000 && (s.status == FS_LOADING || !s.sorted); i++) { Sleep(5); s = fs_snap(l); }
    int found = 0;
    for (int i = 0; i < n; i++)
        for (int k = 0; k < s.count; k++) {
            wchar_t w[600];
            w_from_u8(w, 600, fs_at(l, &s, k)->name, -1);
            if (!wcscmp(w, name[i])) { found++; break; }
        }
    CHECK(s.count == n);
    fs_release(l);
    return found;
}

TEST(make_and_list) {
    wchar_t dir[MAX_PATH * 2];
    fx_dir(L"one");
    fx_path(dir, L"one");
    for (int i = 0; i < N; i++) {
        CHECK(ops_check_name(good[i]) == OPS_NAME_OK);
        CHECK((i & 1 ? ops_new_folder(dir, good[i]) : ops_new_data(dir, good[i], "data", 4)) == 0);
        CHECK(there(L"one", good[i]));
    }
    CHECK(listed(L"one", good, N) == N);
}

TEST(rename_there_and_back) {
    wchar_t p[MAX_PATH * 2];
    for (int i = 0; i < N; i++) {
        at(p, L"one", good[i]);
        CHECK(ops_rename(p, L"plain") == 0);
        CHECK(there(L"one", L"plain") && !there(L"one", good[i]));
        at(p, L"one", L"plain");
        CHECK(ops_rename(p, good[i]) == 0);
        CHECK(there(L"one", good[i]) && !there(L"one", L"plain"));
    }
}

static void queued(void *u, int i, PlatResult r) { (void)i; if (r < 0) ++*(int *)u; }
static PlatResult before(void *u, const PlatChar *p) { (void)u; (void)p; return 0; }
static PlatResult after(void *u, const PlatChar *p, PlatResult r, PlatFileOpMade *m) { (void)p; (void)m; if (r < 0) ++*(int *)u; return 0; }
static void progress(void *u, uint32_t t, uint32_t d) { (void)u; (void)t; (void)d; }
static int run(PlatFileOpKind kind, const wchar_t *from, const wchar_t *to) {
    static wchar_t path[N][MAX_PATH * 2], dir[MAX_PATH * 2];
    PlatFileOpItem item[N] = { 0 };
    int bad = 0;
    bool stopped = false;
    PlatAtomic cancel = 0;
    PlatFileOpSink sink = { &bad, &cancel, queued, before, after, progress };
    if (to) fx_path(dir, to);
    for (int i = 0; i < N; i++) { at(path[i], from, good[i]); item[i].path = path[i]; item[i].dir = to ? dir : NULL; }
    bool begun = plat_thread_os_begin(PLAT_APARTMENT_UI);   /* as each worker of the app: Windows wants COM */
    PlatResult r = plat_fileop_run(kind, false, false, NULL, item, N, &sink, &stopped);
    if (begun) plat_thread_os_end();
    return bad + (r < 0) + stopped;
}

TEST(copy_move_delete) {
    fx_dir(L"two");
    fx_dir(L"three");
    CHECK(run(PLAT_FILEOP_COPY, L"one", L"two") == 0);
    CHECK(listed(L"one", good, N) == N && listed(L"two", good, N) == N);
    CHECK(run(PLAT_FILEOP_MOVE, L"two", L"three") == 0);
    CHECK(listed(L"three", good, N) == N);
    CHECK(listed(L"two", NULL, 0) == 0);
    CHECK(run(PLAT_FILEOP_DELETE, L"three", NULL) == 0);
    CHECK(listed(L"three", NULL, 0) == 0);
}

TEST(state_database) {
    wchar_t dir[MAX_PATH * 2], back[600];
    char u[1200], got[1200];
    fx_dir(L"state");
    fx_path(dir, L"state");
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", dir);
    CHECK(db_open() == DB_OK);
    for (int i = 0; i < N; i++) { char k[20]; sprintf(k, "name.%d", i); u8_from_w(u, sizeof u, good[i], -1); db_set_text(k, u); }
    db_close();
    CHECK(db_open() == DB_OK);
    for (int i = 0; i < N; i++) {
        char k[20];
        sprintf(k, "name.%d", i);
        CHECK(db_get_text(k, got, sizeof got));
        w_from_u8(back, 600, got, -1);
        CHECK(!wcscmp(back, good[i]));
    }
    db_close();
}

TEST(names_that_are_refused) {
    wchar_t dir[MAX_PATH * 2], longest[300];
    fx_path(dir, L"one");
#ifdef _WIN32
    static const wchar_t *const bad[] = { L"", L"  ", L"..", L"line\nbreak", L"a:b", L"what?", L"end.", L"end ", L"CON", L"a\\b", L"a/b" };
#else
    static const wchar_t *const bad[] = { L"", L"  ", L".", L"..", L"a/b" };
#endif
    for (int i = 0; i < (int)(sizeof bad / sizeof *bad); i++) {
        CHECK(ops_check_name(bad[i]) != OPS_NAME_OK);
        CHECK(ops_new_folder(dir, bad[i]) != 0);
    }
    for (int i = 0; i < 256; i++) longest[i] = L'x';
    longest[256] = 0;
    CHECK(ops_check_name(longest) == OPS_NAME_LONG);
    longest[255] = 0;
    CHECK(ops_check_name(longest) == OPS_NAME_OK);
#ifndef _WIN32
    longest[128] = 0;           /* 128 letters of 2 bytes: more than 255 bytes */
    for (int i = 0; i < 128; i++) longest[i] = 0xE4;
    CHECK(ops_check_name(longest) == OPS_NAME_LONG);
#endif
}

int main(void) {
    fx_begin(L"names");
    RUN(make_and_list);
    RUN(rename_there_and_back);
    RUN(copy_move_delete);
    RUN(state_database);
    RUN(names_that_are_refused);
    fx_end();
    return TEST_EXIT();
}
