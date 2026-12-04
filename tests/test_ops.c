/* File operations against a disposable fixture: name checks, free names, New folder, Rename (taken names,
 * a change of case, an item open elsewhere) and permanent Delete through the shell. The Recycle Bin is not
 * exercised here, so a test run never adds to the user's Bin. */
#include "test.h"
#include "ops.h"
#include "util.h"

static bool is_dir(const wchar_t *rel) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    DWORD a = GetFileAttributesW(p);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
static bool there(const wchar_t *rel) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
}
/* The name as stored on disk (to see a change of case). */
static void disk_name(const wchar_t *rel, wchar_t *out) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW(p, &fd);
    out[0] = 0;
    if (f != INVALID_HANDLE_VALUE) { wcscpy(out, fd.cFileName); FindClose(f); }
}

TEST(names) {
    CHECK(ops_check_name(L"report.txt") == OPS_NAME_OK);
    CHECK(ops_check_name(L"  leading spaces are fine") == OPS_NAME_OK);
    CHECK(ops_check_name(L".gitignore") == OPS_NAME_OK);
    CHECK(ops_check_name(L"CONSOLE.txt") == OPS_NAME_OK);
    CHECK(ops_check_name(L"COM10") == OPS_NAME_OK);
    CHECK(ops_check_name(L"\x0444\x0430\x0439\x043B") == OPS_NAME_OK);
    CHECK(ops_check_name(L"") == OPS_NAME_EMPTY);
    CHECK(ops_check_name(L"   ") == OPS_NAME_EMPTY);
    CHECK(ops_check_name(NULL) == OPS_NAME_EMPTY);
    const wchar_t *bad[] = { L"a\\b", L"a/b", L"a:b", L"a*b", L"a?b", L"a\"b", L"a<b", L"a>b", L"a|b", L"tab\there" };
    for (int i = 0; i < countof(bad); i++) CHECK(ops_check_name(bad[i]) == OPS_NAME_CHARS);
    CHECK(ops_check_name(L"CON") == OPS_NAME_RESERVED);
    CHECK(ops_check_name(L"nul.txt") == OPS_NAME_RESERVED);
    CHECK(ops_check_name(L"Com1") == OPS_NAME_RESERVED);
    CHECK(ops_check_name(L"LPT9.tar.gz") == OPS_NAME_RESERVED);
    CHECK(ops_check_name(L"aux .txt") == OPS_NAME_RESERVED);
    CHECK(ops_check_name(L".") == OPS_NAME_DOTS);
    CHECK(ops_check_name(L"..") == OPS_NAME_DOTS);
    CHECK(ops_check_name(L"trailing.") == OPS_NAME_DOTS);
    CHECK(ops_check_name(L"trailing ") == OPS_NAME_DOTS);
    wchar_t long_name[300];
    for (int i = 0; i < 256; i++) long_name[i] = L'a';
    long_name[256] = 0;
    CHECK(ops_check_name(long_name) == OPS_NAME_LONG);
    long_name[255] = 0;
    CHECK(ops_check_name(long_name) == OPS_NAME_OK);
}

TEST(new_folder_and_free_names) {
    wchar_t name[300];
    CHECK(ops_free_name(fixture_root, L"New folder", name, countof(name)));
    CHECK_WSTR(name, L"New folder");
    CHECK(ops_new_folder(fixture_root, name) == 0);
    CHECK(is_dir(L"New folder"));
    CHECK(ops_new_folder(fixture_root, L"New folder") == ERROR_ALREADY_EXISTS);
    CHECK(ops_new_folder(fixture_root, L"new FOLDER") == ERROR_ALREADY_EXISTS);   /* names ignore case */
    CHECK(ops_free_name(fixture_root, L"New folder", name, countof(name)));
    CHECK_WSTR(name, L"New folder (2)");
    CHECK(ops_new_folder(fixture_root, name) == 0);
    CHECK(ops_free_name(fixture_root, L"New folder", name, countof(name)));
    CHECK_WSTR(name, L"New folder (3)");
    fx_file(L"taken.txt", "x");
    CHECK(ops_new_folder(fixture_root, L"taken.txt") == ERROR_ALREADY_EXISTS);   /* a file has the name */
    CHECK(ops_new_folder(fixture_root, L"bad:name") == ERROR_INVALID_NAME);
    CHECK(!there(L"bad"));
    CHECK(ops_new_folder(fixture_root, L"CON") == ERROR_INVALID_NAME);
    wchar_t missing[MAX_PATH * 2];
    fx_path(missing, L"no such folder");
    CHECK(ops_new_folder(missing, L"x") != 0);
}

TEST(renames) {
    wchar_t p[MAX_PATH * 2], got[MAX_PATH];
    fx_file(L"draft.txt", "x");
    fx_file(L"other.txt", "y");
    fx_path(p, L"draft.txt");
    CHECK(ops_rename(p, L"final.txt") == 0);
    CHECK(!there(L"draft.txt") && there(L"final.txt"));
    fx_path(p, L"final.txt");
    CHECK(ops_rename(p, L"other.txt") == ERROR_ALREADY_EXISTS);   /* never replaces */
    CHECK(there(L"final.txt") && there(L"other.txt"));
    CHECK(ops_rename(p, L"Final.TXT") == 0);                     /* only the case */
    disk_name(L"final.txt", got);
    CHECK_WSTR(got, L"Final.TXT");
    fx_path(p, L"Final.TXT");
    CHECK(ops_rename(p, L"Final.TXT") == 0);                     /* unchanged */
    CHECK(ops_rename(p, L"a|b.txt") == ERROR_INVALID_NAME);
    CHECK(ops_rename(p, L"") == ERROR_INVALID_NAME);
    CHECK(ops_rename(L"C:\\", L"x") == ERROR_ACCESS_DENIED);     /* a drive isn't renamed */
    fx_dir(L"Folder");
    fx_file(L"Folder\\inside.txt", "z");
    fx_path(p, L"Folder");
    CHECK(ops_rename(p, L"Renamed folder") == 0);
    CHECK(there(L"Renamed folder\\inside.txt"));
    /* open elsewhere without sharing delete: the rename is refused, the file stays */
    fx_file(L"locked.txt", "l");
    fx_path(p, L"locked.txt");
    HANDLE h = CreateFileW(p, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(h != INVALID_HANDLE_VALUE);
    CHECK(ops_rename(p, L"unlocked.txt") == ERROR_SHARING_VIOLATION);
    CloseHandle(h);
    CHECK(there(L"locked.txt"));
}

static OpsResult wait_job(OpsJob *j) {
    OpsResult r = { 0 };
    for (int i = 0; i < 2000 && !ops_finished(j, &r); i++) Sleep(5);
    ops_free(j);
    return r;
}

TEST(delete_permanently) {
    fx_dir(L"gone");
    fx_dir(L"gone\\sub");
    fx_file(L"gone\\sub\\a.txt", "a");
    fx_file(L"gone too.txt", "b");
    fx_file(L"stays.txt", "c");
    wchar_t a[MAX_PATH * 2], b[MAX_PATH * 2];
    fx_path(a, L"gone");
    fx_path(b, L"gone too.txt");
    const wchar_t *paths[] = { a, b };
    OpsResult r = wait_job(ops_delete(paths, 2, false, NULL, NULL));
    CHECK(r.count == 2 && r.done == 2 && r.failed == 0 && !r.aborted);
    CHECK(!there(L"gone") && !there(L"gone too.txt") && there(L"stays.txt"));

    /* a file that's open: it stays, and counts as failed; the other one still goes */
    fx_file(L"busy.txt", "d");
    fx_file(L"free.txt", "e");
    fx_path(a, L"busy.txt");
    fx_path(b, L"free.txt");
    HANDLE h = CreateFileW(a, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    r = wait_job(ops_delete(paths, 2, false, NULL, NULL));
    CloseHandle(h);
    CHECK(r.failed == 1 && r.done == 1);
    CHECK(there(L"busy.txt") && !there(L"free.txt"));

    const wchar_t *root[] = { L"C:\\" };
    CHECK(ops_delete(root, 1, false, NULL, NULL) == NULL);   /* never a whole drive */
    CHECK(ops_delete(paths, 0, false, NULL, NULL) == NULL);
}

int main(void) {
    fx_begin(L"ops");
    RUN(names);
    RUN(new_folder_and_free_names);
    RUN(renames);
    RUN(delete_permanently);
    fx_end();
    return TEST_EXIT();
}
