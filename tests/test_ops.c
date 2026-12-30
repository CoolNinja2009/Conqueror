/* File operations against a disposable fixture: name checks, free names, New folder, Rename (taken names,
 * a change of case, an item open elsewhere), permanent Delete through the shell, a delete to the Recycle Bin and
 * its restore, and the kill of a process tree. The Recycle Bin test sends only its own fixture items to the
 * Recycle Bin, and it removes them from the Recycle Bin again (by a restore, or else by a permanent delete of its
 * own "$R" and "$I" files). */
#include "test.h"
#include "ops.h"
#include "fastbin.h"
#include "remoteview.h"
#include "rpath.h"
#include "util.h"
#include "plat/plat_fileop.h"
#include "plat/plat_proc.h"
#include "plat/plat_sync.h"
#include <tlhelp32.h>
#ifdef _WIN32
#include <shellapi.h>
#include <aclapi.h>
#endif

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
    CHECK(ops_free_name(fixture_root, L"taken.txt", name, countof(name)));
    CHECK_WSTR(name, L"taken (2).txt");                      /* the file keeps its type */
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

#ifdef _WIN32
static int count_in(const wchar_t *rel) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    wcscat(p, L"\\*");
    WIN32_FIND_DATAW fd;
    int n = 0;
    HANDLE f = FindFirstFileW(p, &fd);
    if (f == INVALID_HANDLE_VALUE) return -1;
    do if (wcscmp(fd.cFileName, L".") && wcscmp(fd.cFileName, L"..")) n++; while (FindNextFileW(f, &fd));
    FindClose(f);
    return n;
}
#endif

static int size_of(const wchar_t *rel) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    PlatStat s;
    return plat_stat(p, &s) ? (int)s.size : -1;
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

#ifdef _WIN32
/* The record of a bin item. Returns its length. */
static int record(const wchar_t *info, unsigned char *b, int cap) {
    HANDLE h = CreateFileW(info, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    DWORD n = 0;
    CHECK(h != INVALID_HANDLE_VALUE && ReadFile(h, b, (DWORD)cap, &n, NULL));
    CloseHandle(h);
    return (int)n;
}

/* The fast engine writes the same record as Windows, for a file and for a folder. Only the time of the delete is different. */
TEST(recycle_record_is_that_of_windows) {
    const wchar_t *item[] = { L"record.test.txt", L"record folder.v2" };
    for (int i = 0; i < 2; i++) {
        unsigned char b[2][1024];
        int n[2];
        for (int shell = 0; shell < 2; shell++) {
            wchar_t bin[MAX_PATH], info[MAX_PATH];
            if (i) { fx_dir(item[i]); fx_dir(L"record folder.v2\\sub"); fx_file(L"record folder.v2\\a.txt", "12345"); fx_file(L"record folder.v2\\sub\\b.txt", "1234567"); }
            else fx_file(item[i], "hello");
            ops_use_shell(shell != 0);
            long count = fastbin_count();
            recycle(item[i], bin, info);
            ops_use_shell(false);
            CHECK(fastbin_count() - count == !shell);
            n[shell] = record(info, b[shell], 1024);
            CHECK(!wcscmp(wcsrchr(bin, L'.'), wcsrchr(item[i], L'.')));
            bin_cleanup(bin, info);
        }
        uint64_t t[2];
        for (int k = 0; k < 2; k++) { memcpy(&t[k], b[k] + 16, 8); memset(b[k] + 16, 0, 8); }
        CHECK(n[0] == n[1] && !memcmp(b[0], b[1], (size_t)n[0]));
        CHECK(t[1] >= t[0] && t[1] - t[0] < 600000000ull);      /* less than a minute */
    }
}

/* Many items at once, one of them with an open file inside, which no rename can move: Windows counts each item that went. */
TEST(recycle_many_items) {
    enum { N = 40 };
    static wchar_t p[N][MAX_PATH * 2];
    const wchar_t *paths[N];
    fx_dir(L"many");
    for (int i = 0; i < N; i++) {
        wchar_t rel[64];
        swprintf(rel, 64, i % 4 ? L"many\\f%d.txt" : L"many\\d%d", i);
        if (i % 4) fx_file(rel, "x"); else { fx_dir(rel); wcscat(rel, L"\\in.txt"); fx_file(rel, "inside"); }
        swprintf(rel, 64, i % 4 ? L"many\\f%d.txt" : L"many\\d%d", i);
        fx_path(p[i], rel);
        paths[i] = p[i];
    }
    wchar_t held[MAX_PATH * 2];
    fx_path(held, L"many\\d8\\in.txt");
    HANDLE h = CreateFileW(held, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(h != INVALID_HANDLE_VALUE);
    SHQUERYRBINFO q0 = { sizeof q0 }, q1 = { sizeof q1 };
    wchar_t root[4] = { p[0][0], L':', L'\\', 0 };
    CHECK(SHQueryRecycleBinW(root, &q0) == S_OK);
    long count = fastbin_count();
    OpsJob *j = ops_delete(paths, N, true, NULL, NULL);
    OpsResult r = { 0 };
    CHECK(job_done(j, &r));
    CHECK(r.done == N - 1 && r.failed == 1);
    CHECK(fastbin_count() - count == N - 1);
    CHECK(SHQueryRecycleBinW(root, &q1) == S_OK);
    printf("  Windows counts %lld more\n", (long long)(q1.i64NumItems - q0.i64NumItems));
    CHECK(q1.i64NumItems - q0.i64NumItems == N - 1);
    CHECK(GetFileAttributesW(held) != INVALID_FILE_ATTRIBUTES);   /* the held folder is as before */
    CloseHandle(h);
    for (int i = 0; i < N; i++) {
        const wchar_t *now = NULL;
        if (ops_item(j, i, &now, NULL, NULL) != OPS_ITEM_DONE) { CHECK(i == 8); continue; }
        CHECK(now && exists_w(now) && !exists_w(p[i]));
        if (!now) continue;
        if (i < 6) { CHECK(plat_recycle_restore(now, p[i]) == 0); CHECK(exists_w(p[i])); }
        else CHECK(plat_recycle_purge(now) == 0);
    }
    ops_free(j);
    CHECK(same_bytes(p[1], "x"));
}

/* The entries for all users in the permissions of an item. */
static int open_to_all(const wchar_t *path) {
    BYTE all[SECURITY_MAX_SID_SIZE];
    DWORD n = sizeof all;
    PACL acl = NULL;
    PSECURITY_DESCRIPTOR d = NULL;
    int found = 0;
    CHECK(CreateWellKnownSid(WinWorldSid, NULL, all, &n));
    CHECK(!GetNamedSecurityInfoW((LPWSTR)path, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, &acl, NULL, &d));
    for (DWORD i = 0; acl && i < acl->AceCount; i++) {
        ACCESS_ALLOWED_ACE *a;
        if (GetAce(acl, i, (void **)&a) && EqualSid(&a->SidStart, all)) found++;
    }
    LocalFree(d);
    return found;
}

/* A file that leaves a folder for all users must not stay open to all users. */
TEST(move_takes_the_permissions_of_the_new_folder) {
    wchar_t open[MAX_PATH * 2], file[MAX_PATH * 2], inner[MAX_PATH * 2], to[MAX_PATH * 2], at[MAX_PATH * 2];
    fx_dir(L"open"); fx_dir(L"private");
    fx_path(open, L"open"); fx_path(to, L"private"); fx_path(file, L"open\\f.txt"); fx_path(inner, L"open\\d");
    BYTE all[SECURITY_MAX_SID_SIZE];
    DWORD n = sizeof all;
    PACL old = NULL, acl = NULL;
    PSECURITY_DESCRIPTOR d = NULL;
    CHECK(CreateWellKnownSid(WinWorldSid, NULL, all, &n));
    CHECK(!GetNamedSecurityInfoW(open, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, &old, NULL, &d));
    EXPLICIT_ACCESSW e = { FILE_GENERIC_READ, GRANT_ACCESS, SUB_CONTAINERS_AND_OBJECTS_INHERIT, { NULL, NO_MULTIPLE_TRUSTEE, TRUSTEE_IS_SID, TRUSTEE_IS_WELL_KNOWN_GROUP, (LPWSTR)all } };
    CHECK(!SetEntriesInAclW(1, &e, old, &acl) && !SetNamedSecurityInfoW(open, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, acl, NULL));
    LocalFree(acl);
    LocalFree(d);
    fx_file(L"open\\f.txt", "x"); fx_dir(L"open\\d"); fx_file(L"open\\d\\in.txt", "y");
    CHECK(open_to_all(file) == 1);
    const wchar_t *paths[] = { file, inner }, *dirs[] = { to, to };
    OpsJob *j = ops_transfer(paths, dirs, NULL, 2, true, OPS_KEEP_BOTH, NULL, NULL);
    OpsResult r = { 0 };
    CHECK(job_done(j, &r) && r.done == 2);
    ops_free(j);
    const wchar_t *now[] = { L"private\\f.txt", L"private\\d", L"private\\d\\in.txt" };
    for (int i = 0; i < 3; i++) { fx_path(at, now[i]); CHECK(open_to_all(at) == 0); }
}
#endif

#ifdef _WIN32
static void dotted_file(const wchar_t *rel) {
    wchar_t p[MAX_PATH * 2], api[32768];
    fx_path(p, rel);
    path_for_api(api, countof(api), p);
    HANDLE h = CreateFileW(api, GENERIC_WRITE, 0, NULL, CREATE_NEW, 0, NULL);
    CHECK(h != INVALID_HANDLE_VALUE);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
}

/* "notes." is not "notes": a delete and a copy act on the item that was named. */
TEST(names_that_end_in_a_dot_or_a_space) {
    CHECK(path_dotted(L"C:\\a\\notes.") && path_dotted(L"C:\\a \\b") && path_dotted(L"\\\\server\\share\\x "));
    CHECK(!path_dotted(L"C:\\a\\..\\.\\b.txt") && !path_dotted(L"a\\notes.") && !path_dotted(L"\\\\.\\pipe\\x."));
    fx_dir(L"dots");
    fx_dir(L"dots\\to");
    fx_file(L"dots\\notes", "keep");
    fx_file(L"dots\\n2", "keep");
    dotted_file(L"dots\\notes.");
    dotted_file(L"dots\\n2 ");
    wchar_t a[MAX_PATH * 2], b[MAX_PATH * 2], to[MAX_PATH * 2];
    fx_path(a, L"dots\\notes.");
    fx_path(b, L"dots\\n2 ");
    fx_path(to, L"dots\\to");
    const wchar_t *one[] = { a }, *two[] = { b }, *dirs[] = { to };
    OpsResult r = wait_job(ops_transfer(two, dirs, NULL, 1, false, OPS_KEEP_BOTH, NULL, NULL));
    CHECK(r.done == 1 && there(L"dots\\to\\n2 ") && there(L"dots\\n2 "));
    r = wait_job(ops_transfer(one, dirs, NULL, 1, true, OPS_KEEP_BOTH, NULL, NULL));
    CHECK(r.done == 1 && there(L"dots\\to\\notes.") && !there(L"dots\\notes.") && there(L"dots\\notes"));
    fx_file(L"dots\\to\\notes", "keep");
    fx_path(a, L"dots\\to\\notes.");
    r = wait_job(ops_delete(one, 1, false, NULL, NULL));
    CHECK(r.done == 1 && !there(L"dots\\to\\notes.") && there(L"dots\\to\\notes"));
    r = wait_job(ops_delete(two, 1, false, NULL, NULL));
    CHECK(r.done == 1 && !there(L"dots\\n2 ") && there(L"dots\\n2"));
    fx_path(a, L"dots\\to\\n2 ");
    r = wait_job(ops_delete(one, 1, false, NULL, NULL));
    CHECK(r.done == 1);
}
#endif

/* Search results: two files with one name go to a folder that has that name too. Replace is for the file there, not for the other one. */
TEST(replace_never_takes_an_item_of_the_job) {
    fx_dir(L"twin"); fx_dir(L"twin\\a"); fx_dir(L"twin\\b"); fx_dir(L"twin\\to");
    fx_file(L"twin\\a\\x.txt", "a"); fx_file(L"twin\\b\\x.txt", "bb"); fx_file(L"twin\\to\\x.txt", "old one");
    wchar_t a[MAX_PATH * 2], b[MAX_PATH * 2], to[MAX_PATH * 2];
    fx_path(a, L"twin\\a\\x.txt"); fx_path(b, L"twin\\b\\x.txt"); fx_path(to, L"twin\\to");
    const wchar_t *paths[] = { a, b }, *dirs[] = { to, to };
    OpsResult r = wait_job(ops_transfer(paths, dirs, NULL, 2, true, OPS_REPLACE, NULL, NULL));
    CHECK(r.done == 2 && size_of(L"twin\\to\\x.txt") == 1 && size_of(L"twin\\to\\x (2).txt") == 2);

    /* Undo asks which item replaced something: only the first one */
    fx_file(L"twin\\a\\x.txt", "a"); fx_file(L"twin\\b\\x.txt", "bb");
    OpsJob *j = ops_transfer(paths, dirs, NULL, 2, false, OPS_REPLACE, NULL, NULL);
    CHECK(!ops_free_named(j, 2));
    for (int i = 0; i < 3000 && !ops_finished(j, &r); i++) Sleep(10);
    const wchar_t *now = NULL;
    CHECK(ops_finished(j, &r) && r.done == 2 && !ops_free_named(j, 0) && ops_free_named(j, 1));
    CHECK(ops_item(j, 1, &now, NULL, NULL) == OPS_ITEM_DONE && now && !wcscmp(path_leaf(now), L"x (3).txt"));   /* not the file that was there */
    CHECK(size_of(L"twin\\to\\x (2).txt") == 2);
    ops_free(j);
}

#ifdef _WIN32
/* The folder of a saved web page goes with its page. With both selected, nothing comes twice. */
TEST(web_page_with_its_folder) {
    fx_dir(L"web"); fx_dir(L"web\\to"); fx_dir(L"web\\to2");
    fx_dir(L"web\\page_files");
    fx_file(L"web\\page_files\\a.css", "a");
    fx_file(L"web\\page.htm", "<html>");
    wchar_t a[MAX_PATH * 2], b[MAX_PATH * 2], to[MAX_PATH * 2];
    fx_path(a, L"web\\page_files"); fx_path(b, L"web\\page.htm"); fx_path(to, L"web\\to");
    const wchar_t *paths[] = { a, b }, *dirs[] = { to, to };
    OpsResult r = wait_job(ops_transfer(paths, dirs, NULL, 2, false, OPS_KEEP_BOTH, NULL, NULL));
    CHECK(r.done == 2 && !r.failed && there(L"web\\to\\page.htm") && there(L"web\\to\\page_files\\a.css"));
    CHECK(count_in(L"web\\to") == 2);
    fx_path(to, L"web\\to2");
    r = wait_job(ops_transfer(paths, dirs, NULL, 2, true, OPS_KEEP_BOTH, NULL, NULL));
    CHECK(r.done == 2 && !r.failed && !there(L"web\\page.htm") && !there(L"web\\page_files"));
    CHECK(count_in(L"web\\to2") == 2);
    /* a delete gives the place of both in the Recycle Bin, for Undo */
    fx_path(a, L"web\\to2\\page_files"); fx_path(b, L"web\\to2\\page.htm");
    OpsJob *j = ops_delete(paths, 2, true, NULL, NULL);
    CHECK(job_done(j, &r) && r.done == 2 && count_in(L"web\\to2") == 0);
    for (int i = 0; i < 2; i++) {
        const wchar_t *now = NULL;
        CHECK(ops_item(j, i, &now, NULL, NULL) == OPS_ITEM_DONE && now);
        if (now) CHECK(!plat_recycle_restore(now, paths[i]));
    }
    ops_free(j);
    CHECK(count_in(L"web\\to2") == 2);
}

/* The transfers with a location, against the ConquerorRemote.exe next to this test. */
TEST(remote_transfers) {
    wchar_t exe[MAX_PATH], srv[MAX_PATH * 2], up[MAX_PATH * 2], down[MAX_PATH * 2], p[MAX_PATH * 2];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    wcscpy(wcsrchr(exe, L'\\') + 1, L"ConquerorRemote.exe");
    if (GetFileAttributesW(exe) == INVALID_FILE_ATTRIBUTES) { printf("  no ConquerorRemote.exe, left out\n"); return; }
    fx_dir(L"srv"); fx_dir(L"down");
    fx_path(srv, L"srv"); fx_path(down, L"down"); fx_path(up, L"up");
    remote_configure(exe, srv);
    rpath_allow_test(true);
    remoteview_init(NULL);
    RemoteView *v = remoteview_of(L"test://x/", true);
    for (int i = 0; v && v->state == RV_CONNECTING && i < 2000; i++) { Sleep(5); remoteview_update(); }
    CHECK(v && v->state == RV_READY);
    if (v && v->state == RV_READY) {
        /* twelve levels, a folder without items and a read-only file */
        wchar_t rel[200] = L"up";
        fx_dir(rel);
        fx_dir(L"up\\empty");
        for (int i = 0; i < 12; i++) { wcscat(rel, L"\\d"); fx_dir(rel); }
        wcscat(rel, L"\\f.txt");
        fx_file(rel, "deep");
        const wchar_t *from[] = { up }, *to[] = { L"test://x/" };
        OpsResult r = wait_job(ops_transfer(from, to, NULL, 1, false, OPS_KEEP_BOTH, NULL, NULL));
        CHECK(r.done == 1 && there(L"srv\\up\\empty") && there(L"srv\\up\\d\\d\\d\\d\\d\\d\\d\\d\\d\\d\\d\\d\\f.txt"));
        const wchar_t *back[] = { L"test://x/up" }, *here[] = { down };
        r = wait_job(ops_transfer(back, here, NULL, 1, true, OPS_KEEP_BOTH, NULL, NULL));
        CHECK(r.done == 1 && !there(L"srv\\up") && there(L"down\\up\\empty") && there(L"down\\up\\d\\d\\d\\d\\d\\d\\d\\d\\d\\d\\d\\d\\f.txt"));
        fx_file(L"ro.txt", "x");
        fx_path(p, L"ro.txt");
        SetFileAttributesW(p, FILE_ATTRIBUTE_READONLY);
        from[0] = p;
        r = wait_job(ops_transfer(from, to, NULL, 1, true, OPS_KEEP_BOTH, NULL, NULL));
        CHECK(r.done == 1 && !there(L"ro.txt") && there(L"srv\\ro.txt"));
        /* the file there is open: it stays, and no part of the download stays */
        fx_file(L"srv\\busy.txt", "new");
        fx_file(L"down\\busy.txt", "old");
        fx_path(p, L"down\\busy.txt");
        HANDLE h = CreateFileW(p, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
        back[0] = L"test://x/busy.txt";
        r = wait_job(ops_transfer(back, here, NULL, 1, false, OPS_REPLACE, NULL, NULL));
        CloseHandle(h);
        CHECK(r.failed == 1 && there(L"down\\busy.txt") && !there(L"down\\busy.txt.conqpart"));
    }
    remoteview_quit();
    remote_quit();
    rpath_allow_test(false);
}
#endif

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
#ifdef _WIN32
    RUN(recycle_record_is_that_of_windows);
    RUN(recycle_many_items);
    RUN(move_takes_the_permissions_of_the_new_folder);
#endif
#ifdef _WIN32
    RUN(names_that_end_in_a_dot_or_a_space);
    RUN(web_page_with_its_folder);
    RUN(remote_transfers);
#endif
    RUN(permanent_delete_has_no_path);
    RUN(replace_never_takes_an_item_of_the_job);
    RUN(kill_tree);
    fx_end();
    return TEST_EXIT();
}
