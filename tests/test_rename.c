/* Bulk rename rules and apply: numbering, find/replace, extension handling, case changes (Latin, Cyrillic and
 * accented), refusals (same, duplicate, taken, invalid, locked), swaps and chains through temporary names, and
 * items from two folders in one batch. Fixtures live under %TEMP%. */
#include "test.h"
#include "rename.h"
#include "util.h"
#include <stdlib.h>

static bool there(const wchar_t *rel) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
}

static bool has(const wchar_t *rel, const char *want) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    HANDLE h = CreateFileW(p, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    char buf[256] = { 0 };
    DWORD got = 0;
    ReadFile(h, buf, sizeof buf - 1, &got, NULL);
    CloseHandle(h);
    return !strcmp(buf, want);
}

static bool has_exact_leaf(const wchar_t *dir_rel, const wchar_t *want) {
    wchar_t dir[MAX_PATH * 2], pat[MAX_PATH * 2];
    fx_path(dir, dir_rel);
    _snwprintf(pat, MAX_PATH * 2, L"%ls\\*", dir);
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    do {
        if (!wcscmp(fd.cFileName, want)) { found = true; break; }
    } while (FindNextFileW(f, &fd));
    FindClose(f);
    return found;
}

static bool any_temp_in(const wchar_t *dir_rel) {
    wchar_t dir[MAX_PATH * 2], pat[MAX_PATH * 2];
    fx_path(dir, dir_rel);
    _snwprintf(pat, MAX_PATH * 2, L"%ls\\*~renaming-*", dir);
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return false;
    FindClose(f);
    return true;
}

static void free_names(wchar_t **names, int n) {
    for (int i = 0; i < n; i++) free(names[i]);
}

static int plan_rel(const wchar_t *const *rel, int n, const RenameRule *rule, wchar_t **out, RenameIssue *issue) {
    wchar_t paths[16][MAX_PATH * 2];
    const wchar_t *p[16];
    for (int i = 0; i < n; i++) {
        fx_path(paths[i], rel[i]);
        p[i] = paths[i];
    }
    return rename_plan(p, n, NULL, rule, out, issue);
}

static int apply_rel(const wchar_t *const *rel, const wchar_t *const *names, int n, uint32_t *errors, wchar_t **now) {
    wchar_t paths[16][MAX_PATH * 2];
    const wchar_t *p[16];
    for (int i = 0; i < n; i++) {
        fx_path(paths[i], rel[i]);
        p[i] = paths[i];
    }
    return rename_apply(p, names, n, errors, now);
}

TEST(remote_folders_keep_their_whole_name) {
    const wchar_t *p[] = { L"sftp://host/backup.2024", L"sftp://host/notes.txt" };
    const bool folder[] = { true, false };
    RenameRule rule = { 0 };
    rule.name = L"old";
    wchar_t *out[2] = { 0 };
    RenameIssue issue[2] = { 0 };
    rename_plan(p, 2, folder, &rule, out, issue);
    CHECK(out[0] && !wcscmp(out[0], L"old (1)"));
    CHECK(out[1] && !wcscmp(out[1], L"old (2).txt"));
    free_names(out, 2);
}

TEST(trip_hashes) {
    fx_dir(L"trip");
    fx_file(L"trip\\a.jpg", "a");
    fx_file(L"trip\\b.jpg", "b");
    fx_file(L"trip\\c.jpg", "c");
    const wchar_t *rel[] = { L"trip\\a.jpg", L"trip\\b.jpg", L"trip\\c.jpg" };
    RenameRule rule = { 0 };
    rule.name = L"Trip ###";
    rule.start = 1;
    wchar_t *out[3] = { 0 };
    RenameIssue issue[3] = { 0 };
    CHECK(plan_rel(rel, 3, &rule, out, issue) == 3);
    CHECK(issue[0] == RENAME_OK && issue[1] == RENAME_OK && issue[2] == RENAME_OK);
    CHECK(out[0] && !wcscmp(out[0], L"Trip 001.jpg"));
    CHECK(out[1] && !wcscmp(out[1], L"Trip 002.jpg"));
    CHECK(out[2] && !wcscmp(out[2], L"Trip 003.jpg"));
    uint32_t errors[3] = { 1, 1, 1 };
    wchar_t *now[3] = { 0 };
    CHECK(apply_rel(rel, (const wchar_t *const *)out, 3, errors, now) == 3);
    CHECK(errors[0] == 0 && errors[1] == 0 && errors[2] == 0);
    CHECK(has(L"trip\\Trip 001.jpg", "a") && has(L"trip\\Trip 002.jpg", "b") && has(L"trip\\Trip 003.jpg", "c"));
    CHECK(!there(L"trip\\a.jpg") && !there(L"trip\\b.jpg") && !there(L"trip\\c.jpg"));
    free_names(out, 3);
    free_names(now, 3);

    /* no # gives "Trip (1)", "Trip (2)" for a batch; one item alone gets "Trip" */
    fx_dir(L"tripn");
    fx_file(L"tripn\\a.jpg", "a");
    fx_file(L"tripn\\b.jpg", "b");
    const wchar_t *multi[] = { L"tripn\\a.jpg", L"tripn\\b.jpg" };
    rule.name = L"Trip";
    rule.start = 0;
    CHECK(plan_rel(multi, 2, &rule, out, issue) == 2);
    CHECK(issue[0] == RENAME_OK && issue[1] == RENAME_OK);
    CHECK(out[0] && !wcscmp(out[0], L"Trip (1).jpg"));
    CHECK(out[1] && !wcscmp(out[1], L"Trip (2).jpg"));
    free_names(out, 2);

    fx_dir(L"trips");
    fx_file(L"trips\\only.jpg", "one");
    const wchar_t *single[] = { L"trips\\only.jpg" };
    CHECK(plan_rel(single, 1, &rule, out, issue) == 1);
    CHECK(issue[0] == RENAME_OK && out[0] && !wcscmp(out[0], L"Trip.jpg"));
    free_names(out, 1);
}

TEST(find_replace) {
    fx_dir(L"find");
    fx_file(L"find\\IMG_0001.jpg", "one");
    fx_file(L"find\\img_0002.jpg", "two");
    const wchar_t *rel[] = { L"find\\IMG_0001.jpg", L"find\\img_0002.jpg" };
    RenameRule rule = { 0 };
    rule.find = L"IMG_";
    rule.replace = L"";
    wchar_t *out[2] = { 0 };
    RenameIssue issue[2] = { 0 };
    CHECK(plan_rel(rel, 2, &rule, out, issue) == 2);
    CHECK(issue[0] == RENAME_OK && out[0] && !wcscmp(out[0], L"0001.jpg"));
    CHECK(issue[1] == RENAME_OK && out[1] && !wcscmp(out[1], L"0002.jpg"));
    free_names(out, 2);

    rule.match_case = true;
    CHECK(plan_rel(rel, 2, &rule, out, issue) == 1);
    CHECK(issue[0] == RENAME_OK && out[0] && !wcscmp(out[0], L"0001.jpg"));
    CHECK(issue[1] == RENAME_SAME && out[1] && !wcscmp(out[1], L"img_0002.jpg"));
    free_names(out, 2);
}

TEST(find_dot_and_extension) {
    fx_dir(L"dotext");
    fx_file(L"dotext\\note.v1.txt", "note");
    const wchar_t *rel[] = { L"dotext\\note.v1.txt" };
    RenameRule rule = { 0 };
    rule.find = L".";
    rule.replace = L"_";
    wchar_t *out[1] = { 0 };
    RenameIssue issue[1] = { 0 };
    CHECK(plan_rel(rel, 1, &rule, out, issue) == 1);
    CHECK(issue[0] == RENAME_OK && out[0] && !wcscmp(out[0], L"note_v1.txt"));
    free_names(out, 1);

    rule.include_ext = true;
    CHECK(plan_rel(rel, 1, &rule, out, issue) == 1);
    CHECK(issue[0] == RENAME_OK && out[0] && !wcscmp(out[0], L"note_v1_txt"));
    uint32_t errors[1] = { 1 };
    wchar_t *now[1] = { 0 };
    CHECK(apply_rel(rel, (const wchar_t *const *)out, 1, errors, now) == 1);
    CHECK(errors[0] == 0 && has(L"dotext\\note_v1_txt", "note") && !there(L"dotext\\note.v1.txt"));
    free_names(out, 1);
    free_names(now, 1);
}

TEST(change_case) {
    RenameRule rule = { 0 };
    wchar_t *out[3] = { 0 };
    RenameIssue issue[3] = { 0 };
    uint32_t errors[3] = { 0 };
    wchar_t *now[3] = { 0 };
    const char *data[] = { "one", "two", "three" };

    const wchar_t *lower_rel[] = { L"cclower\\My Holiday Photo.txt",
        L"cclower\\\x041F\x0420\x0418\x0412\x0415\x0422 \x041C\x0418\x0420.txt",
        L"cclower\\CAF\x00C9 AU LAIT.txt" };
    const wchar_t *lower_want[] = { L"my holiday photo.txt",
        L"\x043F\x0440\x0438\x0432\x0435\x0442 \x043C\x0438\x0440.txt", L"caf\x00E9 au lait.txt" };
    fx_dir(L"cclower");
    for (int i = 0; i < 3; i++) fx_file(lower_rel[i], data[i]);
    rule.change_case = RENAME_CASE_LOWER;
    CHECK(plan_rel(lower_rel, 3, &rule, out, issue) == 3);
    for (int i = 0; i < 3; i++)
        CHECK(issue[i] == RENAME_OK && out[i] && !wcscmp(out[i], lower_want[i]));
    free_names(out, 3);

    const wchar_t *upper_rel[] = { L"ccupper\\my holiday photo.txt",
        L"ccupper\\\x043F\x0440\x0438\x0432\x0435\x0442 \x043C\x0438\x0440.txt",
        L"ccupper\\caf\x00E9 au lait.txt" };
    const wchar_t *upper_want[] = { L"MY HOLIDAY PHOTO.txt",
        L"\x041F\x0420\x0418\x0412\x0415\x0422 \x041C\x0418\x0420.txt", L"CAF\x00C9 AU LAIT.txt" };
    fx_dir(L"ccupper");
    for (int i = 0; i < 3; i++) fx_file(upper_rel[i], data[i]);
    rule.change_case = RENAME_CASE_UPPER;
    CHECK(plan_rel(upper_rel, 3, &rule, out, issue) == 3);
    for (int i = 0; i < 3; i++)
        CHECK(issue[i] == RENAME_OK && out[i] && !wcscmp(out[i], upper_want[i]));
    free_names(out, 3);

    const wchar_t *title_rel[] = { L"cctitle\\my holiday photo.txt",
        L"cctitle\\\x043F\x0440\x0438\x0432\x0435\x0442 \x043C\x0438\x0440.txt",
        L"cctitle\\caf\x00E9 au lait.txt" };
    const wchar_t *title_want[] = { L"My Holiday Photo.txt",
        L"\x041F\x0440\x0438\x0432\x0435\x0442 \x041C\x0438\x0440.txt", L"Caf\x00E9 Au Lait.txt" };
    fx_dir(L"cctitle");
    for (int i = 0; i < 3; i++) fx_file(title_rel[i], data[i]);
    rule.change_case = RENAME_CASE_TITLE;
    CHECK(plan_rel(title_rel, 3, &rule, out, issue) == 3);
    for (int i = 0; i < 3; i++)
        CHECK(issue[i] == RENAME_OK && out[i] && !wcscmp(out[i], title_want[i]));
    CHECK(apply_rel(title_rel, (const wchar_t *const *)out, 3, errors, now) == 3);
    CHECK(errors[0] == 0 && errors[1] == 0 && errors[2] == 0);
    for (int i = 0; i < 3; i++) {
        CHECK(has_exact_leaf(L"cctitle", title_want[i]));
        CHECK(now[i] && has_exact_leaf(L"cctitle", path_leaf(now[i])));
    }
    free_names(out, 3);
    free_names(now, 3);
}

TEST(same_name_untouched) {
    fx_dir(L"same");
    fx_file(L"same\\photo.txt", "pic");
    wchar_t full[MAX_PATH * 2];
    fx_path(full, L"same\\photo.txt");
    WIN32_FILE_ATTRIBUTE_DATA before, after;
    CHECK(GetFileAttributesExW(full, GetFileExInfoStandard, &before));
    const wchar_t *rel[] = { L"same\\photo.txt" };
    RenameRule rule = { 0 };
    rule.change_case = RENAME_CASE_LOWER;
    wchar_t *out[1] = { 0 };
    RenameIssue issue[1] = { 0 };
    CHECK(plan_rel(rel, 1, &rule, out, issue) == 0);
    CHECK(issue[0] == RENAME_SAME && out[0] && !wcscmp(out[0], L"photo.txt"));
    uint32_t errors[1] = { 1 };
    wchar_t *now[1] = { 0 };
    CHECK(apply_rel(rel, (const wchar_t *const *)out, 1, errors, now) == 0);
    CHECK(errors[0] == 0 && has(L"same\\photo.txt", "pic"));
    CHECK(GetFileAttributesExW(full, GetFileExInfoStandard, &after));
    CHECK(before.ftLastWriteTime.dwLowDateTime == after.ftLastWriteTime.dwLowDateTime &&
          before.ftLastWriteTime.dwHighDateTime == after.ftLastWriteTime.dwHighDateTime);
    free_names(out, 1);
    free_names(now, 1);
}

TEST(duplicate_names) {
    fx_dir(L"dup");
    fx_file(L"dup\\ab.txt", "ab");
    fx_file(L"dup\\ba.txt", "ba");
    const wchar_t *rel[] = { L"dup\\ab.txt", L"dup\\ba.txt" };
    RenameRule rule = { 0 };
    rule.find = L"a";
    rule.replace = L"";
    wchar_t *out[2] = { 0 };
    RenameIssue issue[2] = { 0 };
    CHECK(plan_rel(rel, 2, &rule, out, issue) == 0);
    CHECK(issue[0] == RENAME_DUPLICATE && out[0] && !wcscmp(out[0], L"b.txt"));
    CHECK(issue[1] == RENAME_DUPLICATE && out[1] && !wcscmp(out[1], L"b.txt"));
    const wchar_t *names[2] = { NULL, NULL };
    uint32_t errors[2] = { 1, 1 };
    wchar_t *now[2] = { 0 };
    CHECK(apply_rel(rel, names, 2, errors, now) == 0);
    CHECK(errors[0] == 0 && errors[1] == 0);
    CHECK(has(L"dup\\ab.txt", "ab") && has(L"dup\\ba.txt", "ba") && !there(L"dup\\b.txt"));
    free_names(out, 2);
    free_names(now, 2);
}

TEST(taken_outside_batch) {
    fx_dir(L"taken");
    fx_file(L"taken\\a.txt", "a");
    fx_file(L"taken\\c.txt", "c");
    fx_file(L"taken\\taken.txt", "outside");
    const wchar_t *rel[] = { L"taken\\a.txt", L"taken\\c.txt" };
    RenameRule rule = { 0 };
    rule.find = L"a";
    rule.replace = L"taken";
    wchar_t *out[2] = { 0 };
    RenameIssue issue[2] = { 0 };
    CHECK(plan_rel(rel, 2, &rule, out, issue) == 0);
    CHECK(issue[0] == RENAME_TAKEN && out[0] && !wcscmp(out[0], L"taken.txt"));
    CHECK(issue[1] == RENAME_SAME && out[1] && !wcscmp(out[1], L"c.txt"));
    CHECK(has(L"taken\\taken.txt", "outside") && has(L"taken\\a.txt", "a"));
    free_names(out, 2);
}

TEST(swap) {
    fx_dir(L"swap");
    fx_file(L"swap\\a.txt", "A");
    fx_file(L"swap\\b.txt", "B");
    const wchar_t *rel[] = { L"swap\\a.txt", L"swap\\b.txt" };
    const wchar_t *names[] = { L"b.txt", L"a.txt" };
    uint32_t errors[2] = { 1, 1 };
    wchar_t *now[2] = { 0 };
    CHECK(apply_rel(rel, names, 2, errors, now) == 2);
    CHECK(errors[0] == 0 && errors[1] == 0);
    CHECK(has(L"swap\\a.txt", "B") && has(L"swap\\b.txt", "A"));
    CHECK(!any_temp_in(L"swap"));
    free_names(now, 2);
}

TEST(chain) {
    fx_dir(L"chain");
    fx_file(L"chain\\1.txt", "one");
    fx_file(L"chain\\2.txt", "two");
    fx_file(L"chain\\3.txt", "three");
    const wchar_t *rel[] = { L"chain\\1.txt", L"chain\\2.txt", L"chain\\3.txt" };
    const wchar_t *names[] = { L"2.txt", L"3.txt", L"4.txt" };
    uint32_t errors[3] = { 1, 1, 1 };
    wchar_t *now[3] = { 0 };
    CHECK(apply_rel(rel, names, 3, errors, now) == 3);
    CHECK(errors[0] == 0 && errors[1] == 0 && errors[2] == 0);
    CHECK(!there(L"chain\\1.txt"));
    CHECK(has(L"chain\\2.txt", "one") && has(L"chain\\3.txt", "two") && has(L"chain\\4.txt", "three"));
    CHECK(!any_temp_in(L"chain"));
    free_names(now, 3);
}

TEST(two_circles_and_a_chain) {
    fx_dir(L"mix");
    fx_file(L"mix\\a", "a"); fx_file(L"mix\\b", "b"); fx_file(L"mix\\c", "c");      /* a circle of three */
    fx_file(L"mix\\p", "p"); fx_file(L"mix\\q", "q");                               /* and of two */
    fx_file(L"mix\\3", "3"); fx_file(L"mix\\1", "1"); fx_file(L"mix\\2", "2");      /* a chain, not in its order */
    const wchar_t *rel[] = { L"mix\\a", L"mix\\p", L"mix\\3", L"mix\\b", L"mix\\1", L"mix\\q", L"mix\\c", L"mix\\2" };
    const wchar_t *names[] = { L"b", L"q", L"4", L"c", L"2", L"p", L"a", L"3" };
    uint32_t errors[8] = { 0 };
    wchar_t *now[8] = { 0 };
    CHECK(apply_rel(rel, names, 8, errors, now) == 8);
    CHECK(has(L"mix\\b", "a") && has(L"mix\\c", "b") && has(L"mix\\a", "c") && has(L"mix\\q", "p") && has(L"mix\\p", "q"));
    CHECK(has(L"mix\\4", "3") && has(L"mix\\3", "2") && has(L"mix\\2", "1") && !there(L"mix\\1"));
    CHECK(!any_temp_in(L"mix"));
    free_names(now, 8);
}

TEST(case_only_change) {
    fx_dir(L"caseonly");
    fx_file(L"caseonly\\photo.JPG", "pic");
    const wchar_t *rel[] = { L"caseonly\\photo.JPG" };
    RenameRule rule = { 0 };
    rule.change_case = RENAME_CASE_LOWER;
    rule.include_ext = true;
    wchar_t *out[1] = { 0 };
    RenameIssue issue[1] = { 0 };
    CHECK(plan_rel(rel, 1, &rule, out, issue) == 1);
    CHECK(issue[0] == RENAME_OK && out[0] && !wcscmp(out[0], L"photo.jpg"));
    uint32_t errors[1] = { 1 };
    wchar_t *now[1] = { 0 };
    CHECK(apply_rel(rel, (const wchar_t *const *)out, 1, errors, now) == 1);
    CHECK(errors[0] == 0 && has_exact_leaf(L"caseonly", L"photo.jpg") && has(L"caseonly\\photo.jpg", "pic"));
    free_names(out, 1);
    free_names(now, 1);
}

TEST(invalid_names) {
    fx_dir(L"invalid");
    fx_file(L"invalid\\colon.txt", "c");
    fx_file(L"invalid\\reserved.txt", "r");
    fx_file(L"invalid\\dot.txt", "d");
    RenameRule rule = { 0 };
    wchar_t *out[1] = { 0 };
    RenameIssue issue[1] = { 0 };
    const wchar_t *rel[1];

    rel[0] = L"invalid\\colon.txt";
    rule.find = L"colon";
#ifdef _WIN32
#define BAD L"bad:name"
#else
#define BAD L"bad/name"
#endif
    rule.replace = BAD;
    CHECK(plan_rel(rel, 1, &rule, out, issue) == 0);
    CHECK(issue[0] == RENAME_INVALID && out[0] && !wcscmp(out[0], BAD L".txt"));
    free_names(out, 1);
#ifdef _WIN32

    memset(&rule, 0, sizeof rule);
    rule.name = L"CON";
    rel[0] = L"invalid\\reserved.txt";
    CHECK(plan_rel(rel, 1, &rule, out, issue) == 0);
    CHECK(issue[0] == RENAME_INVALID && out[0] && !wcscmp(out[0], L"CON.txt"));
    free_names(out, 1);

    memset(&rule, 0, sizeof rule);
    rule.find = L"txt";
    rule.replace = L"";
    rule.include_ext = true;
    rel[0] = L"invalid\\dot.txt";
    CHECK(plan_rel(rel, 1, &rule, out, issue) == 0);
    CHECK(issue[0] == RENAME_INVALID && out[0] && !wcscmp(out[0], L"dot."));
    free_names(out, 1);
#endif
}

#ifdef _WIN32
TEST(locked_item) {
    fx_dir(L"locked");
    fx_file(L"locked\\one.txt", "1");
    fx_file(L"locked\\two.txt", "2");
    fx_file(L"locked\\three.txt", "3");
    const wchar_t *rel[] = { L"locked\\one.txt", L"locked\\two.txt", L"locked\\three.txt" };
    RenameRule rule = { 0 };
    rule.name = L"Trip ###";
    rule.start = 1;
    wchar_t *out[3] = { 0 };
    RenameIssue issue[3] = { 0 };
    CHECK(plan_rel(rel, 3, &rule, out, issue) == 3);
    CHECK(issue[0] == RENAME_OK && issue[1] == RENAME_OK && issue[2] == RENAME_OK);
    wchar_t locked[MAX_PATH * 2];
    fx_path(locked, rel[1]);
    HANDLE h = CreateFileW(locked, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, 0, NULL);
    CHECK(h != INVALID_HANDLE_VALUE);
    uint32_t errors[3] = { 1, 1, 1 };
    wchar_t *now[3] = { 0 };
    int done = apply_rel(rel, (const wchar_t *const *)out, 3, errors, now);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    CHECK(done == 2);
    CHECK(errors[1] != 0 && errors[0] == 0 && errors[2] == 0);
    CHECK(has(L"locked\\two.txt", "2"));
    CHECK(has(L"locked\\Trip 001.txt", "1") && has(L"locked\\Trip 003.txt", "3"));
    CHECK(!there(L"locked\\one.txt") && !there(L"locked\\three.txt"));
    CHECK(!any_temp_in(L"locked"));
    free_names(out, 3);
    free_names(now, 3);
}
#endif

TEST(two_folders) {
    fx_dir(L"two");
    fx_dir(L"two\\a");
    fx_dir(L"two\\b");
    fx_file(L"two\\a\\one.txt", "a1");
    fx_file(L"two\\b\\one.txt", "b1");
    fx_file(L"two\\b\\two.txt", "b2");
    const wchar_t *rel[] = { L"two\\a\\one.txt", L"two\\b\\one.txt", L"two\\b\\two.txt" };
    RenameRule rule = { 0 };
    rule.name = L"Trip ###";
    rule.start = 1;
    wchar_t *out[3] = { 0 };
    RenameIssue issue[3] = { 0 };
    CHECK(plan_rel(rel, 3, &rule, out, issue) == 3);
    CHECK(issue[0] == RENAME_OK && issue[1] == RENAME_OK && issue[2] == RENAME_OK);
    CHECK(out[0] && !wcscmp(out[0], L"Trip 001.txt"));
    CHECK(out[1] && !wcscmp(out[1], L"Trip 002.txt"));
    CHECK(out[2] && !wcscmp(out[2], L"Trip 003.txt"));
    uint32_t errors[3] = { 1, 1, 1 };
    wchar_t *now[3] = { 0 };
    CHECK(apply_rel(rel, (const wchar_t *const *)out, 3, errors, now) == 3);
    CHECK(errors[0] == 0 && errors[1] == 0 && errors[2] == 0);
    CHECK(has(L"two\\a\\Trip 001.txt", "a1"));
    CHECK(has(L"two\\b\\Trip 002.txt", "b1") && has(L"two\\b\\Trip 003.txt", "b2"));
    CHECK(!there(L"two\\a\\one.txt") && !there(L"two\\b\\one.txt") && !there(L"two\\b\\two.txt"));
    free_names(out, 3);
    free_names(now, 3);
}

/* A search shows a folder and a file in it. Both get new names, also when the folder is first, and Undo takes both back. */
TEST(folder_and_a_file_in_it) {
    fx_dir(L"nest");
    fx_dir(L"nest\\old");
    fx_file(L"nest\\old\\old.txt", "x");
    for (int first = 0; first < 2; first++) {
        const wchar_t *rel[] = { first ? L"nest\\old\\old.txt" : L"nest\\old", first ? L"nest\\old" : L"nest\\old\\old.txt" };
        const wchar_t *names[] = { first ? L"new.txt" : L"new", first ? L"new" : L"new.txt" };
        uint32_t errors[2] = { 1, 1 };
        wchar_t *now[2] = { 0 };
        CHECK(apply_rel(rel, names, 2, errors, now) == 2 && !errors[0] && !errors[1]);
        CHECK(has(L"nest\\new\\new.txt", "x"));
        const wchar_t *olds[] = { path_leaf(rel[0]), path_leaf(rel[1]) };
        CHECK(rename_apply((const wchar_t *const *)now, olds, 2, errors, NULL) == 2);
        CHECK(has(L"nest\\old\\old.txt", "x"));
        free_names(now, 2);
    }
}

int main(void) {
    fx_begin(L"rename");
    RUN(trip_hashes);
    RUN(find_replace);
    RUN(find_dot_and_extension);
    RUN(change_case);
    RUN(same_name_untouched);
    RUN(duplicate_names);
    RUN(taken_outside_batch);
    RUN(swap);
    RUN(chain);
    RUN(two_circles_and_a_chain);
    RUN(case_only_change);
    RUN(invalid_names);
#ifdef _WIN32
    RUN(locked_item);
#endif
    RUN(two_folders);
    RUN(folder_and_a_file_in_it);
    fx_end();
    return TEST_EXIT();
}
