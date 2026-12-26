/* File operations against a disposable fixture: name checks, free names, New folder, Rename (taken names,
 * a change of case, an item open elsewhere), permanent Delete through the shell, a delete to the Recycle Bin and
 * its restore, and the kill of a process tree. The Recycle Bin test sends only its own fixture items to the
 * Recycle Bin, and it removes them from the Recycle Bin again (by a restore, or else by a permanent delete of its
 * own "$R" and "$I" files). */
#include "test.h"
#include "ops.h"
#include "util.h"
#include "plat/plat_fileop.h"
#include "plat/plat_proc.h"
#include "plat/plat_sync.h"
#include <tlhelp32.h>

/* A full fixture path goes through path_for_api, since a 255-character name makes it too long for a
 * plain Win32 call. */
static bool is_dir(const wchar_t *rel) {
    wchar_t p[MAX_PATH * 2], api[32768];
    fx_path(p, rel);
    path_for_api(api, countof(api), p);
    DWORD a = GetFileAttributesW(api);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
static bool there(const wchar_t *rel) {
    wchar_t p[MAX_PATH * 2], api[32768];
    fx_path(p, rel);
    path_for_api(api, countof(api), p);
    return GetFileAttributesW(api) != INVALID_FILE_ATTRIBUTES;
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
#ifdef _WIN32
    const wchar_t *bad[] = { L"a\\b", L"a/b", L"a:b", L"a*b", L"a?b", L"a\"b", L"a<b", L"a>b", L"a|b", L"tab\there" };
    for (int i = 0; i < countof(bad); i++) CHECK(ops_check_name(bad[i]) == OPS_NAME_CHARS);
    CHECK(ops_check_name(L"CON") == OPS_NAME_RESERVED);
    CHECK(ops_check_name(L"nul.txt") == OPS_NAME_RESERVED);
    CHECK(ops_check_name(L"Com1") == OPS_NAME_RESERVED);
    CHECK(ops_check_name(L"LPT9.tar.gz") == OPS_NAME_RESERVED);
    CHECK(ops_check_name(L"CON.tar.gz") == OPS_NAME_RESERVED);
    CHECK(ops_check_name(L"aux .txt") == OPS_NAME_RESERVED);
    CHECK(ops_check_name(L"COM0") == OPS_NAME_OK);              /* not reserved, like COM10 */
    CHECK(ops_check_name(L"LPT0") == OPS_NAME_OK);
    /* Windows counts the superscript digits U+00B9, U+00B2 and U+00B3 as digits too, so these are
     * reserved names. */
    CHECK(ops_check_name(L"COM\x00B9") == OPS_NAME_RESERVED);
    CHECK(ops_check_name(L"COM\x00B2") == OPS_NAME_RESERVED);
    CHECK(ops_check_name(L"LPT\x00B3.tar.gz") == OPS_NAME_RESERVED);
    CHECK(ops_check_name(L"trailing.") == OPS_NAME_DOTS);
    CHECK(ops_check_name(L"trailing ") == OPS_NAME_DOTS);
#else
    CHECK(ops_check_name(L"a/b") == OPS_NAME_CHARS);
    const wchar_t *good[] = { L"a:b", L"a*b?", L"a\"b", L"a<b>|", L"line\nbreak", L"CON", L"nul.txt", L"trailing.", L"trailing " };
    for (int i = 0; i < countof(good); i++) CHECK(ops_check_name(good[i]) == OPS_NAME_OK);
#endif
    CHECK(ops_check_name(L".") == OPS_NAME_DOTS);
    CHECK(ops_check_name(L"..") == OPS_NAME_DOTS);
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
#ifdef _WIN32
    CHECK(ops_new_folder(fixture_root, L"new FOLDER") == ERROR_ALREADY_EXISTS);   /* names ignore case */
#endif
    CHECK(ops_free_name(fixture_root, L"New folder", name, countof(name)));
    CHECK_WSTR(name, L"New folder (2)");
    CHECK(ops_new_folder(fixture_root, name) == 0);
    CHECK(ops_free_name(fixture_root, L"New folder", name, countof(name)));
    CHECK_WSTR(name, L"New folder (3)");
    fx_file(L"taken.txt", "x");
    CHECK(ops_new_folder(fixture_root, L"taken.txt") == ERROR_ALREADY_EXISTS);   /* a file has the name */
#ifdef _WIN32
    CHECK(ops_new_folder(fixture_root, L"bad:name") == ERROR_INVALID_NAME);
    CHECK(!there(L"bad"));
    CHECK(ops_new_folder(fixture_root, L"CON") == ERROR_INVALID_NAME);
#endif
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
    CHECK(ops_rename(p, L"a/b|c.txt") == ERROR_INVALID_NAME);
    CHECK(ops_rename(p, L"") == ERROR_INVALID_NAME);
#ifdef _WIN32
    CHECK(ops_rename(L"C:\\", L"x") == ERROR_ACCESS_DENIED);     /* a drive isn't renamed */
#endif
    fx_dir(L"Folder");
    fx_file(L"Folder\\inside.txt", "z");
    fx_path(p, L"Folder");
    CHECK(ops_rename(p, L"Renamed folder") == 0);
    CHECK(there(L"Renamed folder\\inside.txt"));
    fx_dir(L"Case only");
    fx_path(p, L"Case only");
    CHECK(ops_rename(p, L"case only") == 0);                     /* only the case */
    disk_name(L"Case only", got);
    CHECK_WSTR(got, L"case only");
    fx_dir(L"taken folder");
    fx_dir(L"mine");
    fx_path(p, L"mine");
    CHECK(ops_rename(p, L"taken folder") == ERROR_ALREADY_EXISTS);   /* never replaces a folder */
    CHECK(there(L"mine") && there(L"taken folder"));
#ifdef _WIN32
    /* open elsewhere without sharing delete: the rename is refused, the file stays */
    fx_file(L"locked.txt", "l");
    fx_path(p, L"locked.txt");
    HANDLE h = CreateFileW(p, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(h != INVALID_HANDLE_VALUE);
    CHECK(ops_rename(p, L"unlocked.txt") == ERROR_SHARING_VIOLATION);
    CloseHandle(h);
    CHECK(there(L"locked.txt"));
#endif
}

TEST(long_name_folder) {
    wchar_t name[300], p[MAX_PATH * 2];
    for (int i = 0; i < 255; i++) name[i] = L'a';
    name[255] = 0;
    CHECK(ops_check_name(name) == OPS_NAME_OK);
    CHECK(ops_new_folder(fixture_root, name) == 0);
    CHECK(is_dir(name));
    fx_path(p, name);
    CHECK(ops_rename(p, L"was-long") == 0);
    CHECK(!there(name) && is_dir(L"was-long"));
}

TEST(emoji_folder) {
    wchar_t p[MAX_PATH * 2], got[MAX_PATH];
    const wchar_t *emoji = L"\xD83D\xDE00";   /* U+1F600, a surrogate pair */
    CHECK(ops_check_name(emoji) == OPS_NAME_OK);
    CHECK(ops_new_folder(fixture_root, emoji) == 0);
    CHECK(is_dir(emoji));
    fx_path(p, emoji);
    CHECK(ops_rename(p, L"emoji renamed") == 0);
    CHECK(there(L"emoji renamed") && !there(emoji));
    fx_path(p, L"emoji renamed");
    CHECK(ops_rename(p, emoji) == 0);
    disk_name(emoji, got);
    CHECK_WSTR(got, emoji);
}

TEST(free_names_after_six) {
    wchar_t name[300], n[64];
    for (int i = 1; i <= 5; i++) {
        if (i == 1) fx_dir(L"New folder");
        else { _snwprintf(n, countof(n), L"New folder (%d)", i); fx_dir(n); }
    }
    CHECK(ops_free_name(fixture_root, L"New folder", name, countof(name)));
    CHECK_WSTR(name, L"New folder (6)");
    CHECK(ops_new_folder(fixture_root, name) == 0);
    CHECK(is_dir(L"New folder (6)"));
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
#ifdef _WIN32
    HANDLE h = CreateFileW(a, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    r = wait_job(ops_delete(paths, 2, false, NULL, NULL));
    CloseHandle(h);
    CHECK(r.failed == 1 && r.done == 1);
    CHECK(there(L"busy.txt") && !there(L"free.txt"));

    const wchar_t *root[] = { L"C:\\" };
    CHECK(ops_delete(root, 1, false, NULL, NULL) == NULL);   /* never a whole drive */
#else   /* here a folder without the write permission keeps its files. No test asks for a delete of "/": test_util has the rule */
    wchar_t lock[MAX_PATH * 2];
    fx_dir(L"keep");
    fx_file(L"keep/busy.txt", "d");
    fx_path(lock, L"keep");
    fx_path(a, L"keep/busy.txt");
    CHECK(chmod(wx(lock), 0555) == 0);
    r = wait_job(ops_delete(paths, 2, false, NULL, NULL));
    chmod(wx(lock), 0755);
    CHECK(r.failed == 1 && r.done == 1);
    CHECK(there(L"keep/busy.txt") && !there(L"free.txt"));
#endif
    CHECK(ops_delete(paths, 0, false, NULL, NULL) == NULL);
}

#ifdef _WIN32
/* The fast engine: a junction goes, and what it shows stays. Read-only and hidden files go. A folder with a file in use stays
 * with that file, and the job says so. A web page and its folder are for the shell, and they go too. */
TEST(delete_a_tree_permanently) {
    wchar_t rel[MAX_PATH], tree[MAX_PATH * 2], p[MAX_PATH * 2], outside[MAX_PATH * 2], cmd[MAX_PATH * 6];
    fx_dir(L"outside");
    fx_file(L"outside\\precious.txt", "keep");
    fx_path(outside, L"outside");
    for (int busy = 0; busy < 2; busy++) {
        fx_dir(L"tree");
        for (int d = 0; d < 12; d++) {
            swprintf(rel, MAX_PATH, L"tree\\d%d", d);
            fx_dir(rel);
            for (int f = 0; f < 40; f++) { swprintf(rel, MAX_PATH, L"tree\\d%d\\f%d.txt", d, f); fx_file(rel, "x"); }
        }
        fx_dir(L"tree\\empty");
        fx_path(p, L"tree\\d3\\f3.txt");
        CHECK(SetFileAttributesW(p, FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN));
        fx_path(p, L"tree\\way out");
        swprintf(cmd, countof(cmd), L"cmd.exe /d /c mklink /J \"%ls\" \"%ls\" >nul 2>nul", p, outside);
        CHECK(_wsystem(cmd) == 0 && there(L"tree\\way out\\precious.txt"));
        fx_path(p, L"tree\\d5\\f7.txt");
        HANDLE h = busy ? CreateFileW(p, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL) : NULL;
        fx_path(tree, L"tree");
        const wchar_t *one[] = { tree };
        OpsResult r = wait_job(ops_delete(one, 1, false, NULL, NULL));
        if (h) CloseHandle(h);
        CHECK(there(L"outside\\precious.txt"));
        CHECK(there(L"tree") == (busy == 1) && r.done == !busy && r.failed + r.skipped == busy);
        if (busy) CHECK(there(L"tree\\d5\\f7.txt"));
    }
    fx_dir(L"page_files");
    fx_file(L"page_files\\a.css", "x");
    fx_file(L"page.htm", "x");
    fx_path(p, L"page.htm");
    fx_path(tree, L"page_files");
    const wchar_t *web[] = { p, tree };
    OpsResult r = wait_job(ops_delete(web, 2, false, NULL, NULL));
    CHECK(r.done == 2 && !there(L"page.htm") && !there(L"page_files"));
    /* the junction itself as the item */
    fx_path(p, L"link");
    swprintf(cmd, countof(cmd), L"cmd.exe /d /c mklink /J \"%ls\" \"%ls\" >nul 2>nul", p, outside);
    CHECK(_wsystem(cmd) == 0);
    const wchar_t *link[] = { p };
    r = wait_job(ops_delete(link, 1, false, NULL, NULL));
    CHECK(r.done == 1 && !there(L"link") && there(L"outside\\precious.txt"));
}
#endif

static bool exists_w(const wchar_t *p) { return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }

static bool same_bytes(const wchar_t *path, const char *want) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    char buf[256];
    DWORD got = 0;
    BOOL ok = ReadFile(h, buf, sizeof buf, &got, NULL);
    CloseHandle(h);
    return ok && got == strlen(want) && !memcmp(buf, want, got);
}

/* Waits for the job and keeps it (ops_item needs it). */
static bool job_done(OpsJob *j, OpsResult *r) {
    for (int i = 0; i < 2000; i++) {
        if (ops_finished(j, r)) return true;
        Sleep(5);
    }
    return false;
}

#ifndef _WIN32
/* The form "<trash>/files/<name>", with "<trash>/info/<name>.trashinfo". */
static bool bin_form(const wchar_t *p, wchar_t *info) {
    const wchar_t *files = wcsstr(p, L"/files/"), *leaf = wcsrchr(p, L'/');
    if (!files || files + 6 != leaf) return false;
    _snwprintf(info, MAX_PATH, L"%.*ls/info/%ls.trashinfo", (int)(files - p), p, leaf + 1);
    return true;
}
#else
/* Checks the form "<root>\$Recycle.Bin\<SID>\$R..." and writes the path of the "$I" file of the same item. */
static bool bin_form(const wchar_t *p, wchar_t *info) {
    const wchar_t *leaf = wcsrchr(p, L'\\'), *bin = wcsstr(p, L"\\$Recycle.Bin\\");
    if (!leaf || _wcsnicmp(leaf + 1, L"$R", 2) || !bin || wcschr(bin + 14, L'\\') != leaf) return false;
    wcscpy(info, p);
    info[leaf - p + 2] = L'I';
    return true;
}
#endif

/* Removes a fixture item from the Recycle Bin when a check failed before its restore. Only the "$R" and "$I"
 * names that the delete of this test gave are touched. */
static void bin_cleanup(const wchar_t *bin, const wchar_t *info) {
    DWORD a = bin[0] ? GetFileAttributesW(bin) : INVALID_FILE_ATTRIBUTES;
    if (a != INVALID_FILE_ATTRIBUTES) {
        printf("  cleanup: %ls\n", bin);
        if (a & FILE_ATTRIBUTE_DIRECTORY) fx_remove_tree(bin);
        else { SetFileAttributesW(bin, FILE_ATTRIBUTE_NORMAL); DeleteFileW(bin); }
    }
    if (info[0] && exists_w(info)) DeleteFileW(info);
}

/* Sends rel to the Recycle Bin and writes the path in the Recycle Bin and the "$I" path ("" when not there). */
static void recycle(const wchar_t *rel, wchar_t *bin, wchar_t *info) {
    wchar_t p[MAX_PATH * 2];
    bin[0] = info[0] = 0;
    fx_path(p, rel);
    const wchar_t *paths[] = { p };
    OpsJob *j = ops_delete(paths, 1, true, NULL, NULL);
    CHECK(j != NULL);
    if (!j) return;
    OpsResult r = { 0 };
    CHECK(job_done(j, &r));
    CHECK(r.count == 1 && r.done == 1 && r.failed == 0 && !r.aborted);
    const wchar_t *now = NULL;
    CHECK(ops_item(j, 0, &now, NULL, NULL) == OPS_ITEM_DONE);
    CHECK(now != NULL);
    if (now && wcslen(now) < MAX_PATH) {
        CHECK(bin_form(now, info));
        wcscpy(bin, now);
    }
    ops_free(j);
    CHECK(!there(rel));
}

TEST(recycle_and_restore) {
    const char *bytes = "Conqueror recycle fixture 0123456789";
    wchar_t p[MAX_PATH * 2], other[MAX_PATH * 2], taken[MAX_PATH * 2], bin[MAX_PATH], info[MAX_PATH];
    fx_file(L"recycle me.txt", bytes);
    fx_file(L"taken.txt", "keep");
    fx_file(L"bystander.txt", "stays");
    fx_path(p, L"recycle me.txt");
    fx_path(other, L"second place.txt");
    fx_path(taken, L"taken.txt");
    recycle(L"recycle me.txt", bin, info);
    CHECK(bin[0] && exists_w(bin) && info[0] && exists_w(info));
    printf("  in the Recycle Bin: %ls\n", bin);

    if (bin[0]) {
        /* a taken name: refused, and nothing changes */
        CHECK(plat_recycle_restore(bin, taken) == ERROR_ALREADY_EXISTS);
        CHECK(same_bytes(taken, "keep"));
        CHECK(exists_w(bin) && exists_w(info));
        /* the "$I" file is not an item */
        CHECK(plat_recycle_restore(info, other) == ERROR_INVALID_PARAMETER);
        CHECK(exists_w(info) && !exists_w(other));
        /* a "." part and a relative path are refused */
        wchar_t odd[MAX_PATH * 2];
        const wchar_t *leaf = wcsrchr(bin, L'\\');
        _snwprintf(odd, countof(odd), L"%.*ls\\.%ls", (int)(wcslen(bin) - wcslen(leaf)), bin, leaf);
        CHECK(plat_recycle_restore(odd, other) == ERROR_INVALID_PARAMETER);
        CHECK(exists_w(bin) && !exists_w(other));
        CHECK(plat_recycle_restore(bin + 3, other) == ERROR_INVALID_PARAMETER);   /* no drive: relative */

        /* the restore: the same bytes, and the "$R" and "$I" files are gone */
        CHECK(plat_recycle_restore(bin, p) == 0);
        CHECK(same_bytes(p, bytes));
        CHECK(!exists_w(bin) && !exists_w(info));
        /* a second restore fails and changes nothing */
        CHECK(plat_recycle_restore(bin, other) == ERROR_FILE_NOT_FOUND);
        CHECK(!exists_w(other) && same_bytes(p, bytes));
    }
    CHECK(same_bytes(taken, "keep"));
    wchar_t by[MAX_PATH * 2];
    fx_path(by, L"bystander.txt");
    CHECK(same_bytes(by, "stays"));
    bin_cleanup(bin, info);

    /* paths outside the Recycle Bin are refused, also a copy of its form in the fixture */
    fx_file(L"$Rfake.txt", "f");
    fx_path(p, L"$Rfake.txt");
    CHECK(plat_recycle_restore(p, other) == ERROR_INVALID_PARAMETER);
    fx_dir(L"$Recycle.Bin");
    fx_dir(L"$Recycle.Bin\\S-1-5-21-1");
    fx_file(L"$Recycle.Bin\\S-1-5-21-1\\$Rabc.txt", "g");
    fx_path(p, L"$Recycle.Bin\\S-1-5-21-1\\$Rabc.txt");
    CHECK(plat_recycle_restore(p, other) == ERROR_INVALID_PARAMETER);
    CHECK(plat_recycle_restore(L"$Recycle.Bin\\S-1-5-21-1\\$Rabc.txt", other) == ERROR_INVALID_PARAMETER);
    CHECK(plat_recycle_restore(L"C:\\$Recycle.Bin\\S-1-5-21-1", other) == ERROR_INVALID_PARAMETER);
    CHECK(plat_recycle_restore(L"C:\\$Recycle.Bin", other) == ERROR_INVALID_PARAMETER);
    CHECK(plat_recycle_restore(NULL, other) == ERROR_INVALID_PARAMETER);
    CHECK(there(L"$Rfake.txt") && there(L"$Recycle.Bin\\S-1-5-21-1\\$Rabc.txt") && !exists_w(other));
}

TEST(recycle_and_restore_folder) {
    wchar_t p[MAX_PATH * 2], bin[MAX_PATH], info[MAX_PATH];
    fx_dir(L"bin folder");
    fx_dir(L"bin folder\\sub");
    fx_file(L"bin folder\\sub\\inside.txt", "inside bytes");
    recycle(L"bin folder", bin, info);
    if (bin[0]) {
        CHECK(GetFileAttributesW(bin) & FILE_ATTRIBUTE_DIRECTORY);
        fx_path(p, L"bin folder");
        CHECK(plat_recycle_restore(bin, p) == 0);
        fx_path(p, L"bin folder\\sub\\inside.txt");
        CHECK(same_bytes(p, "inside bytes"));
        CHECK(!exists_w(bin) && !exists_w(info));
    }
    bin_cleanup(bin, info);
}

/* A restore to a path of 260 characters or more: the caller gives the form of path_for_api (as the Undo of a delete
 * does), and the item comes back. */
TEST(recycle_and_restore_long_path) {
    wchar_t bin[MAX_PATH], info[MAX_PATH], d1[MAX_PATH * 2], d2[MAX_PATH * 3], to[MAX_PATH * 3];
    wchar_t api[32768], part[121];
    fx_file(L"long return.txt", "long bytes");
    recycle(L"long return.txt", bin, info);
    for (int i = 0; i < 120; i++) part[i] = L'a';
    part[120] = 0;
    fx_path(d1, part);
    path_for_api(api, countof(api), d1);
    CHECK(CreateDirectoryW(api, NULL));
    for (int i = 0; i < 120; i++) part[i] = L'b';
    _snwprintf(d2, countof(d2), L"%ls\\%ls", d1, part);
    path_for_api(api, countof(api), d2);
    CHECK(CreateDirectoryW(api, NULL));
    _snwprintf(to, countof(to), L"%ls\\long return.txt", d2);
    printf("  the path to restore has %d characters\n", (int)wcslen(to));
    CHECK(wcslen(to) >= 260);
    if (bin[0]) {
        path_for_api(api, countof(api), to);
#ifdef _WIN32
        CHECK(!wcsncmp(api, L"\\\\?\\", 4));
#endif
        CHECK(plat_recycle_restore(bin, api) == 0);
        CHECK(GetFileAttributesW(api) != INVALID_FILE_ATTRIBUTES);
        CHECK(!exists_w(bin) && !exists_w(info));
        DeleteFileW(api);
    }
    bin_cleanup(bin, info);
    path_for_api(api, countof(api), d2);
    RemoveDirectoryW(api);
    path_for_api(api, countof(api), d1);
    RemoveDirectoryW(api);
}

TEST(permanent_delete_has_no_path) {
    wchar_t p[MAX_PATH * 2];
    fx_file(L"gone for good.txt", "p");
    fx_path(p, L"gone for good.txt");
    const wchar_t *paths[] = { p };
    OpsJob *j = ops_delete(paths, 1, false, NULL, NULL);
    CHECK(j != NULL);
    if (!j) return;
    OpsResult r = { 0 };
    CHECK(job_done(j, &r));
    const wchar_t *now = L"not set";
    CHECK(ops_item(j, 0, &now, NULL, NULL) == OPS_ITEM_DONE);
    CHECK(now == NULL);
    ops_free(j);
    CHECK(!there(L"gone for good.txt"));
}

/* The creation time of a process, 0 when it cannot be read (it ended, or no access). */
static ULONGLONG created_of_pid(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return 0;
    FILETIME c, e, k, u;
    ULONGLONG t = GetProcessTimes(h, &c, &e, &k, &u) ? ((ULONGLONG)c.dwHighDateTime << 32) | c.dwLowDateTime : 0;
    CloseHandle(h);
    return t;
}

/* The descendants of pid, in the order of a walk from pid. Windows gives the id of an ended process to a new process
 * again, and a process keeps the parent id of a parent that ended: so a process that is older than its "parent" is
 * not a child of it. Without this check, an unrelated process of the computer was in the list (the test then
 * waited for it and failed, and it could end that process). */
static int descendants(DWORD pid, DWORD *out, int cap) {
    int n = 0;
    ULONGLONG made[16];
    ULONGLONG root = created_of_pid(pid);
    if (!root || cap > 16) return 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    for (int k = -1; k < n && n < cap; k++) {
        DWORD parent = k < 0 ? pid : out[k];
        ULONGLONG parent_made = k < 0 ? root : made[k];
        PROCESSENTRY32W e = { sizeof e };
        for (BOOL ok = Process32FirstW(snap, &e); ok && n < cap; ok = Process32NextW(snap, &e)) {
            if (e.th32ParentProcessID != parent || e.th32ProcessID == pid) continue;
            ULONGLONG c = created_of_pid(e.th32ProcessID);
            if (!c || c < parent_made) continue;   /* a reused id: not a child */
            made[n] = c;
            out[n++] = e.th32ProcessID;
        }
    }
    CloseHandle(snap);
    return n;
}

static bool has_exe(const DWORD *ids, int n, const wchar_t *exe) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    bool found = false;
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W e = { sizeof e };
    for (BOOL ok = Process32FirstW(snap, &e); ok && !found; ok = Process32NextW(snap, &e))
        for (int i = 0; i < n; i++)
            if (ids[i] == e.th32ProcessID && !_wcsicmp(e.szExeFile, exe)) found = true;
    CloseHandle(snap);
    return found;
}

/* cmd starts cmd, and that cmd starts ping: a tree of depth 3. 0: no job, 1: a job, 2: by process id only. */
TEST(kill_tree) {
    for (int how = 0; how < 3; how++) {
#ifdef _WIN32
        wchar_t cmd[] = L"cmd.exe /d /c cmd.exe /d /c ping.exe -n 120 127.0.0.1";
        const wchar_t *last = L"ping.exe";
#else
        wchar_t cmd[] = L"sh -c \"sh -c 'sleep 120; :'; :\"";
        const wchar_t *last = L"sleep";
#endif
        PlatProcSpec s = { 0 };
        s.cmdline = cmd;
        s.flags = PLAT_PROC_NO_WINDOW | (how == 1 ? PLAT_PROC_KILL_ON_CLOSE : 0);
        PlatProc *p = plat_proc_start(&s);
        CHECK(p != NULL);
        if (!p) continue;
        DWORD ids[16];
        int n = 0;
        for (int i = 0; i < 500; i++) {
            n = descendants(plat_proc_id(p), ids, 16);
            if (has_exe(ids, n, last)) break;
            Sleep(10);
        }
        CHECK(has_exe(ids, n, last));
        HANDLE h[16];
        for (int i = 0; i < n; i++)
            h[i] = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, ids[i]);
        if (how == 2) CHECK(plat_proc_kill_tree_id(plat_proc_id(p), 7));
        else plat_proc_kill_tree(p, 7);
        CHECK(plat_wait(p, 5000));
        uint32_t code = 0;
        CHECK(plat_proc_exit_code(p, &code) && (code == 7 || (how == 2 && FX_SEP[0] == L'/' && code)));   /* by id: a signal */
        for (int i = 0; i < n; i++) {
            if (!h[i]) continue;
            CHECK(WaitForSingleObject(h[i], 5000) == WAIT_OBJECT_0);
            DWORD c = 0;
            CHECK(GetExitCodeProcess(h[i], &c) && c != STILL_ACTIVE);
            TerminateProcess(h[i], 1);   /* only when a check above failed: no test process stays */
            CloseHandle(h[i]);
        }
        plat_proc_free(p);
    }
    CHECK(!plat_proc_kill_tree_id(0, 1));
    CHECK(!plat_proc_kill_tree_id(GetCurrentProcessId(), 1));
    CHECK(!plat_proc_kill_tree_id(0xFFFFFFF0u, 1));
}

int main(void) {
    fx_begin(L"ops");
    RUN(names);
    RUN(new_folder_and_free_names);
    RUN(renames);
    RUN(delete_permanently);
#ifdef _WIN32
    RUN(delete_a_tree_permanently);
#endif
    RUN(long_name_folder);
    RUN(emoji_folder);
    RUN(free_names_after_six);
    RUN(recycle_and_restore);
    RUN(recycle_and_restore_folder);
    RUN(recycle_and_restore_long_path);
    RUN(permanent_delete_has_no_path);
    RUN(kill_tree);
    fx_end();
    return TEST_EXIT();
}
