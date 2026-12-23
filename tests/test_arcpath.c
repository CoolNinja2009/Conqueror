/* Archive entry path checks against a disposable fixture: empty, absolute, traversal, bad/reserved names and
 * length refusals; normalised accepted names (Cyrillic, CJK, emoji, 250-character component); root containment
 * with a junction pointing outside, trailing slashes and different case. Fixtures only under fixture_root. */
#include "test.h"
#include "arcpath.h"
#include "util.h"
#include <stdlib.h>

static wchar_t out[40010];

static void check_refused(const wchar_t *entry, ArcPath want, OpsName want_why) {
    OpsName why = OPS_NAME_CHARS;
    ArcPath got = arc_path_check(entry, out, countof(out), &why);
    CHECK(got == want);
    CHECK(why == want_why);
    CHECK(out[0] == 0);
}

static void check_ok(const wchar_t *entry, const wchar_t *want) {
    OpsName why = OPS_NAME_CHARS;
    ArcPath got = arc_path_check(entry, out, countof(out), &why);
    CHECK(got == ARC_PATH_OK);
    CHECK(why == OPS_NAME_OK);
    CHECK_WSTR(out, want);
}

TEST(empty_and_absolute) {
    check_refused(NULL, ARC_PATH_EMPTY, OPS_NAME_OK);
    check_refused(L"", ARC_PATH_EMPTY, OPS_NAME_OK);
    check_refused(L".", ARC_PATH_EMPTY, OPS_NAME_OK);
    check_refused(L"././", ARC_PATH_EMPTY, OPS_NAME_OK);

    const wchar_t *abs[] = { L"/x", L"\\x", L"\\\\server\\s\\x", L"\\\\?\\C:\\x", L"\\\\.\\device",
#ifdef _WIN32
                             L"C:x", L"C:/x", L"Z:relative",
#endif
                             L"C:\\x" };
    for (int i = 0; i < countof(abs); i++) check_refused(abs[i], ARC_PATH_ABSOLUTE, OPS_NAME_OK);
}

TEST(traversal) {
    const wchar_t *bad[] = { L"..\\x", L"a/../x", L"a\\..", L"../x", L"a/./../b", L"..\\..\\x", L".." };
    for (int i = 0; i < countof(bad); i++) check_refused(bad[i], ARC_PATH_TRAVERSAL, OPS_NAME_OK);
}

#ifdef _WIN32
TEST(bad_names) {
    check_refused(L"con", ARC_PATH_BAD_NAME, OPS_NAME_RESERVED);
    check_refused(L"CON.txt", ARC_PATH_BAD_NAME, OPS_NAME_RESERVED);
    check_refused(L"dir\\com1 .zip", ARC_PATH_BAD_NAME, OPS_NAME_RESERVED);
    check_refused(L"LPT\u00B9", ARC_PATH_BAD_NAME, OPS_NAME_RESERVED);
    check_refused(L"COM\u00B2.log", ARC_PATH_BAD_NAME, OPS_NAME_RESERVED);
    check_refused(L"a:b", ARC_PATH_BAD_NAME, OPS_NAME_CHARS);
    check_refused(L"a:stream.txt", ARC_PATH_BAD_NAME, OPS_NAME_CHARS);
    check_refused(L"c:/x", ARC_PATH_BAD_NAME, OPS_NAME_CHARS);
    check_refused(L"file:stream.txt", ARC_PATH_BAD_NAME, OPS_NAME_CHARS);
    check_refused(L"folder/a?b", ARC_PATH_BAD_NAME, OPS_NAME_CHARS);
    check_refused(L"tab\there", ARC_PATH_BAD_NAME, OPS_NAME_CHARS);
    check_refused(L"name.", ARC_PATH_BAD_NAME, OPS_NAME_DOTS);
    check_refused(L"name ", ARC_PATH_BAD_NAME, OPS_NAME_DOTS);
    check_refused(L"   ", ARC_PATH_BAD_NAME, OPS_NAME_EMPTY);
    /* a component longer than a Windows name is refused, and why is optional */
    wchar_t big[300];
    for (int i = 0; i < 299; i++) big[i] = L'a';
    big[299] = 0;
    OpsName why = OPS_NAME_OK;
    CHECK(arc_path_check(big, out, countof(out), &why) == ARC_PATH_BAD_NAME);
    CHECK(why == OPS_NAME_LONG);
    CHECK(arc_path_check(L"con", out, countof(out), NULL) == ARC_PATH_BAD_NAME);
}
#else
TEST(bad_names) {   /* what an archive of a Linux folder can have is good, and only a long name is not */
    check_ok(L"con", L"con");
    check_ok(L"a:b?.txt", L"a:b?.txt");
    check_ok(L"dir/tab\there.", L"dir/tab\there.");
    check_refused(L"   ", ARC_PATH_BAD_NAME, OPS_NAME_EMPTY);
    wchar_t big[300];
    for (int i = 0; i < 299; i++) big[i] = L'a';
    big[299] = 0;
    check_refused(big, ARC_PATH_BAD_NAME, OPS_NAME_LONG);
}
#endif

TEST(accepted_names) {
    check_ok(L"a", L"a");
    check_ok(L"a//./b", L"a\\b");
    check_ok(L"a/./b/", L"a\\b");
    check_ok(L"dir/sub/./file.txt", L"dir\\sub\\file.txt");
    check_ok(L"\x041F\x0430\x043F\x043A\x0430\\\x0444\x0430\x0439\x043B.txt",
             L"\x041F\x0430\x043F\x043A\x0430\\\x0444\x0430\x0439\x043B.txt");
    check_ok(L"\u65E5\u672C\u8A9E\\\u6587\u4EF6.txt", L"\u65E5\u672C\u8A9E\\\u6587\u4EF6.txt");
    check_ok(L"\xD83C\xDF89\\party \xD83C\xDE00.txt", L"\xD83C\xDF89\\party \xD83C\xDE00.txt");
    check_ok(L"...name", L"...name");
    check_ok(L"a..b", L"a..b");
    check_ok(L"  leading.txt", L"  leading.txt");

    wchar_t name[251];
    for (int i = 0; i < 250; i++) name[i] = (wchar_t)(L'a' + i % 26);
    name[250] = 0;
    check_ok(name, name);
}

TEST(length_limits) {
    CHECK(arc_path_check(L"a\\b", out, 4, NULL) == ARC_PATH_OK);
    CHECK_WSTR(out, L"a\\b");
    CHECK(arc_path_check(L"a\\b", out, 3, NULL) == ARC_PATH_TOO_LONG);
    CHECK(arc_path_check(L"a\\b", out, 0, NULL) == ARC_PATH_TOO_LONG);

    /* 161 components of 200 characters: 32,360 characters, each component a valid name, result too long */
    const int parts = 161, each = 200;
    size_t n = (size_t)parts * (size_t)each + (size_t)(parts - 1);
    wchar_t *long_entry = malloc((n + 1) * sizeof *long_entry);
    CHECK(long_entry != NULL);
    if (long_entry) {
        size_t pos = 0;
        for (int i = 0; i < parts; i++) {
            if (i) long_entry[pos++] = L'/';
            for (int j = 0; j < each; j++) long_entry[pos++] = L'a';
        }
        long_entry[pos] = 0;
        CHECK(pos == n && n > ARC_PATH_MAX_CHARS);
        CHECK(arc_path_check(long_entry, out, countof(out), NULL) == ARC_PATH_TOO_LONG);
        free(long_entry);
    }
}

TEST(inside) {
    fx_dir(L"pref");
    fx_dir(L"pref\\out");
    fx_dir(L"pref\\out\\ok");
    fx_file(L"pref\\out\\ok\\file.txt", "ok");
    fx_file(L"pref\\out\\top.txt", "top");
    fx_dir(L"pref\\outside");
    fx_file(L"pref\\outside\\secret.txt", "secret");

    wchar_t root[MAX_PATH * 2], root_slash[MAX_PATH * 3], case_path[MAX_PATH * 2], missing[MAX_PATH * 2];
    fx_path(root, L"pref\\out");
    _snwprintf(root_slash, countof(root_slash), L"%ls\\", root);

    CHECK(arc_path_inside(root, L"ok\\file.txt"));
    CHECK(arc_path_inside(root, L"ok"));
    CHECK(arc_path_inside(root, L"top.txt"));
    CHECK(arc_path_inside(root, L"new\\deeper\\file.txt"));
    CHECK(arc_path_inside(root_slash, L"ok\\file.txt"));
    CHECK(!arc_path_inside(root, L""));
    CHECK(!arc_path_inside(root, L"..\\outside\\secret.txt"));
    CHECK(!arc_path_inside(root, L"C:\\Windows\\win.ini"));

#ifdef _WIN32
    wcscpy(case_path, root);
    CharLowerBuffW(case_path, (DWORD)wcslen(case_path));
    CHECK(arc_path_inside(case_path, L"ok\\file.txt"));
    wcscpy(case_path, root);
    CharUpperBuffW(case_path, (DWORD)wcslen(case_path));
    CHECK(arc_path_inside(case_path, L"ok\\file.txt"));
#endif

    fx_path(missing, L"pref\\missing-root");
    CHECK(!arc_path_inside(missing, L"ok\\file.txt"));

    /* jroot -> pref\out ; jlink points at pref\outside, whose name starts with "pref\out" but is not inside it */
    wchar_t link[MAX_PATH * 2], target[MAX_PATH * 2], cmd[MAX_PATH * 8];
    fx_path(link, L"pref\\out\\jlink");
    fx_path(target, L"pref\\outside");
    _snwprintf(cmd, countof(cmd), L"cmd.exe /d /c mklink /J \"%ls\" \"%ls\" >nul 2>nul", link, target);
    bool linked = _wsystem(cmd) == 0;
    CHECK(linked);
    if (linked) {
        CHECK(arc_path_inside(root, L"ok\\file.txt"));
        CHECK(!arc_path_inside(root, L"jlink"));
        CHECK(!arc_path_inside(root, L"jlink\\secret.txt"));
        CHECK(!arc_path_inside(root, L"jlink\\new.txt"));
        CHECK(RemoveDirectoryW(link) != 0);
    }

    /* A junction to a folder that doesn't exist can't be followed: refused, not walked past to its parent. */
    wchar_t dangling[MAX_PATH * 2], nowhere[MAX_PATH * 2];
    fx_path(dangling, L"pref\\out\\dangling");
    fx_path(nowhere, L"pref\\outside\\not-yet");
    _snwprintf(cmd, countof(cmd), L"cmd.exe /d /c mklink /J \"%ls\" \"%ls\" >nul 2>nul", dangling, nowhere);
    bool dangled = _wsystem(cmd) == 0;
    CHECK(dangled);
    if (dangled) {
        CHECK(!arc_path_inside(root, L"dangling"));
        CHECK(!arc_path_inside(root, L"dangling\\new.txt"));
        CHECK(arc_path_inside(root, L"new\\deeper\\file.txt"));   /* missing parts are still fine */
        CHECK(RemoveDirectoryW(dangling) != 0);
    }
}

int main(void) {
    fx_begin(L"arcpath");
    RUN(empty_and_absolute);
    RUN(traversal);
    RUN(bad_names);
    RUN(accepted_names);
    RUN(length_limits);
    RUN(inside);
    fx_end();
    return TEST_EXIT();
}
