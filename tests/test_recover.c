/* test_recover.c: the Recycle Bin records and list, previous versions, File History names, the cloud state, the
 * command line of the elevated helper and the helper itself (as a normal process), and the programs that use a
 * file (recover.h, elevate.h, plat_safety.h).
 *
 * The real Recycle Bin is touched only for one file that this test puts there from its own fixture folder, and
 * that file is then deleted for good. */
#include "test.h"
#include <shellapi.h>
#include "recover.h"
#include "elevate.h"
#include "ops.h"
#include "plat/plat_fileop.h"
#include "plat/plat_safety.h"

#include <stdlib.h>

static void write_bytes(const wchar_t *path, const void *data, DWORD n) {
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD w;
    if (f != INVALID_HANDLE_VALUE) { WriteFile(f, data, n, &w, NULL); CloseHandle(f); }
}

static void set_written(const wchar_t *path, uint64_t t) {
    HANDLE f = CreateFileW(path, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    FILETIME ft = { (DWORD)t, (DWORD)(t >> 32) };
    SetFileTime(f, NULL, NULL, &ft);
    CloseHandle(f);
}

static uint64_t filetime_of(WORD y, WORD mo, WORD d, WORD h, WORD mi, WORD s) {
    SYSTEMTIME st = { y, mo, 0, d, h, mi, s, 0 };
    FILETIME ft;
    SystemTimeToFileTime(&st, &ft);
    return (uint64_t)ft.dwHighDateTime << 32 | ft.dwLowDateTime;
}

static bool exists(const wchar_t *p) { return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }

/* ---- the Recycle Bin ------------------------------------------------------------------------------------------- */

TEST(info_records) {
    uint8_t buf[2048];
    wchar_t orig[300];
    uint64_t size = 0, when = 0;
    size_t n = rb_make_info(buf, sizeof buf, L"C:\\Users\\x\\report.docx", 1234, 99887766);
    CHECK(n == 28 + 23 * 2);
    CHECK(rb_parse_info(buf, n, orig, 300, &size, &when));
    CHECK_WSTR(orig, L"C:\\Users\\x\\report.docx");
    CHECK(size == 1234 && when == 99887766);
    CHECK(!rb_parse_info(buf, n - 2, orig, 300, NULL, NULL));   /* cut short */
    CHECK(!rb_parse_info(buf, n, orig, 10, NULL, NULL));        /* longer than the buffer */
    /* version 1: 24 bytes, then 260 characters */
    uint8_t v1[24 + 520] = { 1 };
    v1[8] = 5;
    const wchar_t *p = L"D:\\old.txt";
    for (int i = 0; p[i]; i++) v1[24 + 2 * i] = (uint8_t)p[i];
    CHECK(rb_parse_info(v1, sizeof v1, orig, 300, &size, NULL));
    CHECK_WSTR(orig, L"D:\\old.txt");
    CHECK(size == 5);
    uint8_t bad[64] = { 3 };
    CHECK(!rb_parse_info(bad, sizeof bad, orig, 300, NULL, NULL));
    CHECK(!rb_parse_info(v1, 20, orig, 300, NULL, NULL));
    CHECK(rb_under(L"C:\\a\\b\\c.txt", L"C:\\a"));
    CHECK(rb_under(L"C:\\a\\b\\c.txt", L"C:\\a\\"));
#ifdef _WIN32
    CHECK(rb_under(L"C:\\a", L"c:\\A"));
#else
    CHECK(rb_under(L"C:\\a", L"C:\\a") && !rb_under(L"C:\\a", L"C:\\A"));
#endif
    CHECK(!rb_under(L"C:\\ab\\c.txt", L"C:\\a"));
    CHECK(rb_under(L"C:\\x.txt", L"C:\\"));
}

TEST(list_fixture_bin) {
    fx_dir(L"bin");
    fx_dir(L"src");
    wchar_t bin[MAX_PATH * 2], p[MAX_PATH * 2], orig[MAX_PATH * 2];
    fx_path(bin, L"bin");
    uint8_t buf[2048];
    /* two items from src, one from elsewhere, and one record with no item */
    struct { const wchar_t *id, *from; uint64_t when; bool dir; } it[] = {
        { L"AB12.txt", L"src\\a.txt", 300, false },
        { L"CD34", L"src\\folder", 500, true },
        { L"EF56.txt", L"other\\b.txt", 400, false },
        { L"GH78.txt", L"src\\gone.txt", 600, false },
    };
    for (int i = 0; i < 4; i++) {
        fx_path(orig, it[i].from);
        size_t n = rb_make_info(buf, sizeof buf, orig, 10 + (uint64_t)i, it[i].when);
        _snwprintf(p, MAX_PATH * 2, L"%ls\\$I%ls", bin, it[i].id);
        write_bytes(p, buf, (DWORD)n);
        if (i == 3) continue;
        _snwprintf(p, MAX_PATH * 2, L"%ls\\$R%ls", bin, it[i].id);
        if (it[i].dir) CreateDirectoryW(p, NULL);
        else write_bytes(p, "x", 1);
    }
    const wchar_t *bins[] = { bin };
    RbList l;
    CHECK(rb_list_bins(bins, 1, NULL, &l) == 3);
    if (l.count == 3) {
        fx_path(orig, L"src\\folder");
        CHECK_WSTR(l.items[0].original, orig);   /* the newest delete first */
        CHECK(l.items[0].dir && l.items[0].deleted == 500 && l.items[0].size == 11);
        _snwprintf(p, MAX_PATH * 2, L"%ls\\$RCD34", bin);
        CHECK_WSTR(l.items[0].recycled, p);
        fx_path(orig, L"other\\b.txt");
        CHECK_WSTR(l.items[1].original, orig);
        CHECK(!l.items[2].dir);
    }
    rb_free(&l);
    fx_path(orig, L"src");
    CHECK(rb_list_bins(bins, 1, orig, &l) == 2);
    rb_free(&l);
    /* a folder that is not at the root of its volume is never a Recycle Bin */
    _snwprintf(p, MAX_PATH * 2, L"%ls\\$RAB12.txt", bin);
    CHECK(plat_recycle_purge(p) == ERROR_INVALID_PARAMETER);
    CHECK(exists(p));
}

/* One file of this test to the real Recycle Bin, then it is listed by its folder and deleted for good. */
TEST(real_bin_round_trip) {
    fx_dir(L"todelete");
    fx_file(L"todelete\\recover-test.txt", "recover");
    wchar_t p[MAX_PATH * 2], dir[MAX_PATH * 2];
    fx_path(p, L"todelete\\recover-test.txt");
    fx_path(dir, L"todelete");
    const wchar_t *paths[] = { p };
    OpsJob *j = ops_delete(paths, 1, true, NULL, NULL);
    CHECK(j != NULL);
    if (!j) return;
    OpsResult r = { 0 };
    for (int i = 0; i < 2000 && !ops_finished(j, &r); i++) Sleep(5);
    const wchar_t *now = NULL;
    wchar_t recycled[MAX_PATH * 2] = L"";
    if (ops_item(j, 0, &now, NULL, NULL) == OPS_ITEM_DONE && now) wcscpy(recycled, now);
    ops_free(j);
    CHECK(recycled[0] != 0);
    if (!recycled[0]) return;
    RbList l;
    CHECK(rb_list(dir, &l) == 1);
    if (l.count == 1) {
        CHECK_WSTR(l.items[0].original, p);
        CHECK_WSTR(l.items[0].recycled, recycled);
        CHECK(l.items[0].size == 7);
    }
    rb_free(&l);
    CHECK(plat_recycle_purge(recycled) == 0);
    CHECK(!exists(recycled));
    CHECK(rb_list(dir, &l) == 0);
    rb_free(&l);
    CHECK(plat_recycle_purge(recycled) == ERROR_FILE_NOT_FOUND);
}

/* ---- previous versions --------------------------------------------------------------------------------------- */

TEST(file_history_names) {
    wchar_t item[260];
    uint64_t when = 0;
    CHECK(ver_fh_name(L"report (2026_12_18 10_00_05 UTC).docx", item, 260, &when));
    CHECK_WSTR(item, L"report.docx");
    CHECK(when == filetime_of(2026, 12, 18, 10, 0, 5));
    CHECK(ver_fh_name(L"notes (1999_01_31 23_59_59 UTC)", item, 260, &when));
    CHECK_WSTR(item, L"notes");
    CHECK(when == filetime_of(1999, 1, 31, 23, 59, 59));
    CHECK(ver_fh_name(L"a.b (2024_02_29 00_00_00 UTC).tar.gz", item, 260, NULL) == false);   /* not before the last dot */
    CHECK(ver_fh_name(L"a.tar (2024_02_29 00_00_00 UTC).gz", item, 260, &when));
    CHECK_WSTR(item, L"a.tar.gz");
    CHECK(!ver_fh_name(L"report.docx", item, 260, NULL));
    CHECK(!ver_fh_name(L"report (2026_13_18 10_00_00 UTC).docx", item, 260, NULL));
    CHECK(!ver_fh_name(L"report (2026_12_18 10_00_00 GMT).docx", item, 260, NULL));
    CHECK(!ver_fh_name(L" (2026_12_18 10_00_00 UTC).docx", item, 260, NULL));
}

#ifdef _WIN32
TEST(versions_from_roots) {
    /* a "volume" (the fixture folder vol), two snapshots of it, and File History data */
    fx_dir(L"vol");
    fx_dir(L"vol\\docs");
    fx_dir(L"s1");
    fx_dir(L"s1\\docs");
    fx_dir(L"s2");
    fx_dir(L"s2\\docs");
    fx_dir(L"s3");
    fx_file(L"vol\\docs\\plan.txt", "now!");
    fx_file(L"s1\\docs\\plan.txt", "old");
    fx_file(L"s2\\docs\\plan.txt", "now!");
    uint64_t t_now = filetime_of(2026, 12, 18, 9, 0, 0), t_old = filetime_of(2026, 12, 1, 9, 0, 0);
    wchar_t p[MAX_PATH * 2], vol[MAX_PATH * 2], r1[MAX_PATH * 2], r2[MAX_PATH * 2], r3[MAX_PATH * 2];
    fx_path(p, L"vol\\docs\\plan.txt");
    set_written(p, t_now);
    fx_path(r1, L"s1\\docs\\plan.txt");
    set_written(r1, t_old);
    fx_path(r2, L"s2\\docs\\plan.txt");
    set_written(r2, t_now);   /* the same as the file now: left out */
    fx_path(vol, L"vol\\");
    fx_path(r1, L"s1\\");
    fx_path(r2, L"s2\\");
    fx_path(r3, L"s3\\");   /* has no copy of the file */
    /* File History: <data>\<drive>\<the folder below the volume>\plan (time UTC).txt */
    wchar_t fh[MAX_PATH * 2], fhdir[MAX_PATH * 2], drive[2] = { vol[0], 0 }, f[MAX_PATH * 2];
    fx_dir(L"fh");
    fx_dir(L"fh\\Data");
    fx_path(fh, L"fh\\Data");
    _snwprintf(fhdir, MAX_PATH * 2, L"%ls\\%ls", fh, drive);
    CreateDirectoryW(fhdir, NULL);
    wcscat(fhdir, L"\\docs");
    CreateDirectoryW(fhdir, NULL);
    _snwprintf(f, MAX_PATH * 2, L"%ls\\plan (2026_11_20 08_00_00 UTC).txt", fhdir);
    write_bytes(f, "older", 5);
    set_written(f, filetime_of(2026, 11, 20, 7, 0, 0));
    _snwprintf(f, MAX_PATH * 2, L"%ls\\plan (2026_11_21 08_00_00 UTC).txt", fhdir);
    write_bytes(f, "older", 5);   /* the same change again: one row */
    set_written(f, filetime_of(2026, 11, 20, 7, 0, 0));
    _snwprintf(f, MAX_PATH * 2, L"%ls\\other (2026_11_20 08_00_00 UTC).txt", fhdir);
    write_bytes(f, "x", 1);
    const wchar_t *roots[] = { r1, r2, r3 };
    VerList l;
    CHECK(ver_list_roots(p, vol, roots, 3, fh, &l) == 2);
    if (l.count == 2) {
        CHECK(l.items[0].source == VER_SNAPSHOT && l.items[0].time == t_old && l.items[0].size == 3);
        fx_path(f, L"s1\\docs\\plan.txt");
        CHECK_WSTR(l.items[0].path, f);
        CHECK(l.items[1].source == VER_FILE_HISTORY && l.items[1].size == 5);
        CHECK(l.items[1].taken == filetime_of(2026, 11, 21, 8, 0, 0) || l.items[1].taken == filetime_of(2026, 11, 20, 8, 0, 0));
    }
    ver_free(&l);
    /* a folder: the snapshots only, one row for each, also when the folder times are the same as the folder now
     * (the time of a folder does not change when a file in it changes) */
    fx_path(p, L"vol\\docs");
    wchar_t d[MAX_PATH * 2];
    set_written(p, t_now);
    fx_path(d, L"s1\\docs");
    set_written(d, t_now);
    fx_path(d, L"s2\\docs");
    set_written(d, t_now);
    CHECK(ver_list_roots(p, vol, roots, 3, fh, &l) == 2);
    CHECK(l.count == 2 && l.items[0].dir && l.items[1].dir);
    ver_free(&l);
    /* not on that volume */
    CHECK(ver_list_roots(L"Q:\\x.txt", vol, roots, 3, fh, &l) == 0);
    ver_free(&l);
    /* the configuration of File History */
    char xml[2048];
    char fx8[MAX_PATH * 3];
    WideCharToMultiByte(CP_UTF8, 0, fixture_root, -1, fx8, sizeof fx8, NULL, NULL);
    fx_dir(L"fh\\me");
    fx_dir(L"fh\\me\\PC1");
    fx_dir(L"fh\\me\\PC1\\Data");
    snprintf(xml, sizeof xml, "<?xml version=\"1.0\"?><DataHistoryConfig><Target><TargetUrl>%s\\fh\\</TargetUrl>"
             "</Target></DataHistoryConfig>", fx8);
    wchar_t out[MAX_PATH * 2], want[MAX_PATH * 2];
    CHECK(ver_fh_data(xml, L"me", L"PC1", out, MAX_PATH * 2));
    fx_path(want, L"fh\\me\\PC1\\Data");
    CHECK_WSTR(out, want);
    CHECK(ver_fh_data(xml, L"you", L"PC1", out, MAX_PATH * 2));
    CHECK_WSTR(out, fh);
    CHECK(!ver_fh_data("<x>nothing</x>", NULL, NULL, out, MAX_PATH * 2));
}

/* CONQUEROR_TEST_SNAPSHOTS adds copies of the volume in a developer build only. */
TEST(test_snapshots_only_with_dev_tools) {
    fx_dir(L"snap");
    fx_dir(L"snaps");
    fx_dir(L"snaps\\one");
    fx_file(L"snap\\kept.txt", "now!");
    wchar_t p[MAX_PATH * 2], snaps[MAX_PATH * 2], copy[MAX_PATH * 2], vol[MAX_PATH];
    fx_path(p, L"snap\\kept.txt");
    set_written(p, filetime_of(2026, 12, 18, 9, 0, 0));
    fx_path(snaps, L"snaps");
    CHECK(GetVolumePathNameW(p, vol, MAX_PATH));
    /* the same path below the volume, in the copy "one" */
    _snwprintf(copy, MAX_PATH * 2, L"%ls\\one\\%ls", snaps, p + wcslen(vol));
    for (wchar_t *c = copy + wcslen(snaps) + 5; *c; c++) {
        if (*c != L'\\') continue;
        *c = 0;
        CreateDirectoryW(copy, NULL);
        *c = L'\\';
    }
    write_bytes(copy, "old", 3);
    set_written(copy, filetime_of(2026, 12, 1, 9, 0, 0));
    SetEnvironmentVariableW(L"CONQUEROR_TEST_SNAPSHOTS", snaps);
    VerList l;
    int n = ver_list(p, &l);
    SetEnvironmentVariableW(L"CONQUEROR_TEST_SNAPSHOTS", NULL);
#ifdef CONQUEROR_DEV_TOOLS
    CHECK(n == 1 && l.count == 1 && l.items[0].size == 3);
#else
    CHECK(n == 0 && l.count == 0);
#endif
    ver_free(&l);
}
#endif

/* ---- cloud files --------------------------------------------------------------------------------------------- */

TEST(cloud_states) {
    CHECK(cloud_state(PLAT_ATTR_ARCHIVE, false) == CLOUD_NONE);
    CHECK(cloud_state(PLAT_ATTR_ARCHIVE, true) == CLOUD_WAITING);
    CHECK(cloud_state(PLAT_ATTR_REPARSE_POINT, true) == CLOUD_LOCAL);
    CHECK(cloud_state(PLAT_ATTR_REPARSE_POINT, false) == CLOUD_NONE);   /* a link outside a cloud folder */
    CHECK(cloud_state(PLAT_ATTR_REPARSE_POINT | PLAT_ATTR_RECALL_ON_DATA_ACCESS, true) == CLOUD_ONLINE);
    CHECK(cloud_state(PLAT_ATTR_OFFLINE, false) == CLOUD_ONLINE);
    CHECK(cloud_state(PLAT_ATTR_REPARSE_POINT | PLAT_ATTR_PINNED, true) == CLOUD_PINNED);
    CHECK(cloud_state(PLAT_ATTR_PINNED | PLAT_ATTR_RECALL_ON_DATA_ACCESS, true) == CLOUD_PINNED);
    CHECK(cloud_state(PLAT_ATTR_REPARSE_POINT | PLAT_ATTR_UNPINNED, true) == CLOUD_FREEING);
    CHECK(cloud_state(PLAT_ATTR_UNPINNED | PLAT_ATTR_RECALL_ON_DATA_ACCESS, true) == CLOUD_ONLINE);
    CHECK(cloud_state(PLAT_ATTR_INVALID, true) == CLOUD_NONE);
    CHECK(!strcmp(cloud_state_name(CLOUD_PINNED), "Always keep on this device"));
    CHECK(!strcmp(cloud_state_name(CLOUD_NONE), ""));
    /* a fixture folder is not a cloud folder, and its files have no pin state */
    wchar_t p[MAX_PATH * 2];
    fx_file(L"plain.txt", "x");
    fx_path(p, L"plain.txt");
    CHECK(!plat_cloud_root(fixture_root));
#ifdef _WIN32
    CHECK(plat_cloud_pin(p, true) == 376);   /* ERROR_CLOUD_FILE_NOT_IN_SYNC_ROOT */
#else
    CHECK(plat_cloud_pin(p, true) == PLAT_ERR_NOT_SUPPORTED);
#endif
    CHECK(!(GetFileAttributesW(p) & FILE_ATTRIBUTE_PINNED));
}

/* ---- the elevated helper ------------------------------------------------------------------------------------- */

TEST(helper_words) {
    wchar_t *paths[] = { L"C:\\a b\\x.txt", L"C:\\plain\\y.txt", L"C:\\ends with slash\\" };
    ElevJob j = { ELEV_COPY, ELEV_REPLACE, L"D:\\to here\\", paths, 3 };
    wchar_t *cmd = elev_build(&j);
    CHECK(cmd != NULL);
    if (!cmd) return;
    int argc = 0;
    wchar_t **argv = elev_split(cmd, &argc);
    CHECK(argc == 7);
    ElevJob back = { 0 };
    CHECK(argv && elev_parse(argc, (const wchar_t *const *)argv, &back));
    CHECK(back.op == ELEV_COPY && back.how == ELEV_REPLACE && back.count == 3);
    if (back.count == 3) {
        CHECK_WSTR(back.target, L"D:\\to here\\");
        CHECK_WSTR(back.paths[0], L"C:\\a b\\x.txt");
        CHECK_WSTR(back.paths[2], L"C:\\ends with slash\\");
    }
    /* the C runtime splits it the same way */
    int n2 = 0;
    wchar_t **sys = CommandLineToArgvW(cmd, &n2);
    CHECK(sys && n2 == argc);
    for (int i = 0; sys && i < n2 && i < argc; i++) CHECK_WSTR(sys[i], argv[i]);
    LocalFree(sys);
    elev_free(&back);
    for (int i = 0; i < argc; i++) free(argv[i]);
    free(argv);
    free(cmd);
    /* jobs that are not valid */
    ElevJob bad = { ELEV_RENAME, 0, L"new.txt", paths, 2 };
    CHECK(elev_build(&bad) == NULL);
    bad.op = ELEV_MOVE;
    bad.target = NULL;
    CHECK(elev_build(&bad) == NULL);
    const wchar_t *w1[] = { L"delete", L"--" };
    CHECK(!elev_parse(2, w1, &back));
    const wchar_t *w2[] = { L"copy", L"D:\\x", L"sometimes", L"--", L"C:\\a" };
    CHECK(!elev_parse(5, w2, &back));
    const wchar_t *w3[] = { L"format", L"--", L"C:\\a" };
    CHECK(!elev_parse(3, w3, &back));
    const wchar_t *w4[] = { L"recycle", L"--", L"C:\\a", L"C:\\b" };
    CHECK(elev_parse(4, w4, &back) && back.op == ELEV_RECYCLE && back.count == 2 && !back.target);
    elev_free(&back);
    /* restore takes pairs; clean takes a pipe, a group word, the list and an optional data folder */
    ElevJob rs = { .op = ELEV_RESTORE, .paths = paths, .count = 3 };
    CHECK(elev_build(&rs) == NULL);
    rs.count = 2;
    cmd = elev_build(&rs);
    CHECK(cmd != NULL);
    free(cmd);
    const wchar_t *w5[] = { L"clean", L"\\\\.\\pipe\\x", L"review", L"--", L"C:\\list.jsonl", L"C:\\data" };
    CHECK(elev_parse(6, w5, &back) && back.op == ELEV_CLEAN && back.review && back.count == 2);
    elev_free(&back);
    w5[2] = L"all";
    CHECK(!elev_parse(6, w5, &back));
}

static DWORD run_helper(const wchar_t *params) {
    wchar_t exe[MAX_PATH], cmd[4096];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    wchar_t *slash = wcsrchr(exe, L'\\');
    if (slash) wcscpy(slash + 1, L"ConquerorAdmin" PLAT_EXE);
    _snwprintf(cmd, 4096, L"\"%ls\" %ls", exe, params);
    STARTUPINFOW si = { sizeof si };
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) return 0xFFFFFFFF;
    WaitForSingleObject(pi.hProcess, 30000);
    DWORD code = 0xFFFFFFFE;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return code;
}

TEST(helper_runs) {
    fx_dir(L"h");
    fx_dir(L"h\\to");
    fx_file(L"h\\one.txt", "1");
    fx_file(L"h\\to\\one.txt", "old");
    wchar_t src[MAX_PATH * 2], to[MAX_PATH * 2], p[MAX_PATH * 2];
    fx_path(src, L"h\\one.txt");
    fx_path(to, L"h\\to");
    wchar_t *paths[] = { src };
    /* copy with skip: the name is taken, nothing changes */
    ElevJob j = { ELEV_COPY, ELEV_SKIP, to, paths, 1 };
    wchar_t *cmd = elev_build(&j);
    CHECK(cmd && run_helper(cmd) == 0);
    free(cmd);
    fx_path(p, L"h\\to\\one.txt");
    HANDLE f = CreateFileW(p, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    char got[8] = { 0 };
    DWORD n = 0;
    if (f != INVALID_HANDLE_VALUE) { ReadFile(f, got, 7, &n, NULL); CloseHandle(f); }
    CHECK(!strcmp(got, "old"));
    /* copy with replace */
    j.how = ELEV_REPLACE;
    cmd = elev_build(&j);
    CHECK(cmd && run_helper(cmd) == 0);
    free(cmd);
    f = CreateFileW(p, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    memset(got, 0, sizeof got);
    if (f != INVALID_HANDLE_VALUE) { ReadFile(f, got, 7, &n, NULL); CloseHandle(f); }
    CHECK(!strcmp(got, "1"));
    /* rename, then a rename to a taken name */
    ElevJob rn = { ELEV_RENAME, 0, L"two.txt", paths, 1 };
    cmd = elev_build(&rn);
    CHECK(cmd && run_helper(cmd) == 0);
    free(cmd);
    fx_path(p, L"h\\two.txt");
    CHECK(exists(p) && !exists(src));
    fx_file(L"h\\one.txt", "again");
    paths[0] = p;
    rn.target = L"one.txt";
    cmd = elev_build(&rn);
    CHECK(cmd && run_helper(cmd) == ERROR_ALREADY_EXISTS);
    free(cmd);
    /* delete for good */
    ElevJob del = { ELEV_DELETE, 0, NULL, paths, 1 };
    cmd = elev_build(&del);
    CHECK(cmd && run_helper(cmd) == 0);
    free(cmd);
    CHECK(!exists(p));
    /* restore: a path that is not in the Recycle Bin is refused. clean: the pipe must be a pipe, not a file */
#ifndef _WIN32
    CHECK(run_helper(L"recycle -- /C/x") == PLAT_ERR_NOT_SUPPORTED);       /* the Trash of root is not that of the user */
    CHECK(run_helper(L"restore -- /C/x /C/y") == PLAT_ERR_NOT_SUPPORTED);
    CHECK(run_helper(L"clean /C/x safe -- /C/list.jsonl") == PLAT_ERR_NOT_SUPPORTED);
    CHECK(run_helper(L"rename a/b -- /C/x") == PLAT_ERR_INVALID_NAME && run_helper(L"copy to keep -- /C/x") == PLAT_ERR_INVALID_PARAMETER);
#else
    CHECK(run_helper(L"restore -- C:\\Windows\\notepad.exe C:\\x.exe") == ERROR_INVALID_PARAMETER);
    CHECK(run_helper(L"clean C:\\x safe -- C:\\list.jsonl") == ERROR_INVALID_NAME);
#endif
    /* words that are not a job */
    CHECK(run_helper(L"format -- C:\\") == ERROR_INVALID_PARAMETER);
    CHECK(run_helper(L"") == ERROR_INVALID_PARAMETER);
}

/* ---- the programs that use a file ------------------------------------------------------------------------------ */

TEST(lockers) {
    fx_file(L"locked.txt", "x");
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"locked.txt");
    const wchar_t *paths[] = { p };
    PlatLocker l[8];
    CHECK(plat_lockers(paths, 1, l, 8) == 0);
    HANDLE h = CreateFileW(p, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(h != INVALID_HANDLE_VALUE);
    int n = plat_lockers(paths, 1, l, 8);
    CHECK(n == 1);
    if (n == 1) {
        CHECK(l[0].pid == GetCurrentProcessId() && l[0].self);
        CHECK(l[0].name[0] != 0);
        CHECK(l[0].started != 0);
#ifdef _WIN32
        CHECK(plat_locker_close(l[0].pid, l[0].started) == ERROR_ACCESS_DENIED);   /* never this process */
#else
        CHECK(plat_locker_close(l[0].pid, l[0].started) != 0);
#endif
    }
#ifdef _WIN32          /* Linux deletes a file that is open */
    /* a delete of the file fails with "in use", so that the UI can show the sheet with the programs */
    OpsJob *j = ops_delete(paths, 1, true, NULL, NULL);
    CHECK(j != NULL);
    OpsResult r = { 0 };
    bool fin = false;
    for (int i = 0; j && i < 2000 && !(fin = ops_finished(j, &r)); i++) Sleep(5);
    CHECK(fin);
    uint32_t e = 0;
    OpsItemState st = j ? ops_item(j, 0, NULL, &e, NULL) : OPS_ITEM_PENDING;
    CHECK(st == OPS_ITEM_FAILED && r.failed == 1);
    CHECK(e == ERROR_SHARING_VIOLATION || e == ERROR_LOCK_VIOLATION);
    CHECK(exists(p));
    if (j) ops_free(j);
#endif
    CloseHandle(h);
    CHECK(plat_lockers(paths, 1, l, 8) == 0);
    CHECK(!plat_locker_front(GetCurrentProcessId(), 1));   /* not the same start time */
}

int main(void) {
    fx_begin(L"recover");
    RUN(info_records);
    RUN(list_fixture_bin);
    RUN(real_bin_round_trip);
    RUN(file_history_names);
#ifdef _WIN32
    RUN(versions_from_roots);
    RUN(test_snapshots_only_with_dev_tools);
#endif
    RUN(cloud_states);
    RUN(helper_words);
    RUN(helper_runs);
    RUN(lockers);
    fx_end();
    return TEST_EXIT();
}
