/* Folder size scanner against a disposable fixture: empty and nested trees, a junction cycle, hard links
 * counted twice, a denied subfolder with an ACE restored afterwards, cancellation from progress, a path over
 * 260 characters, and missing/file roots. Fixtures only under fixture_root. */
#include "test.h"
#include "dirsize.h"
#include "util.h"
#include <aclapi.h>
#include <stdlib.h>

typedef struct ProgressLog {
    int calls;
    DirSize last;
} ProgressLog;

static void log_progress(const DirSize *s, void *ctx) {
    ProgressLog *l = ctx;
    l->calls++;
    l->last = *s;
}

TEST(empty_folder) {
    fx_dir(L"empty");
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"empty");
    DirSize ds;
    memset(&ds, 0xAA, sizeof ds);
    CHECK(dirsize_scan(p, NULL, NULL, NULL, &ds) == DIRSIZE_OK);
    CHECK(ds.bytes == 0 && ds.files == 0 && ds.folders == 0 && ds.skipped == 0 && ds.complete);
}

TEST(nested_tree) {
    fx_dir(L"nest");
    fx_dir(L"nest\\sub");
    fx_dir(L"nest\\sub\\deep");
    fx_dir(L"nest\\emptydir");
    fx_file(L"nest\\a.txt", "abc");                /* 3 */
    fx_file(L"nest\\zero.bin", NULL);              /* 0 */
    fx_file(L"nest\\sub\\b.bin", "12345");         /* 5 */
    fx_file(L"nest\\sub\\deep\\c.bin", "1234567"); /* 7 */
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"nest");
    ProgressLog log = { 0 };
    DirSize ds;
    CHECK(dirsize_scan(p, NULL, log_progress, &log, &ds) == DIRSIZE_OK);
    CHECK(ds.bytes == 15 && ds.files == 4 && ds.folders == 3 && ds.skipped == 0 && ds.complete);
    CHECK(log.calls >= 1);
    CHECK(!log.last.complete);
}

TEST(hard_link_counts_twice) {
    fx_dir(L"hl");
    char data[124];
    for (int i = 0; i < 123; i++) data[i] = 'x';
    data[123] = 0;
    fx_file(L"hl\\orig.bin", data);
    wchar_t orig[MAX_PATH * 2], link[MAX_PATH * 2];
    fx_path(orig, L"hl\\orig.bin");
    fx_path(link, L"hl\\link.bin");
    CHECK(CreateHardLinkW(link, orig, NULL) != 0);
    wchar_t root[MAX_PATH * 2];
    fx_path(root, L"hl");
    DirSize ds;
    CHECK(dirsize_scan(root, NULL, NULL, NULL, &ds) == DIRSIZE_OK);
    CHECK(ds.files == 2 && ds.bytes == 246 && ds.folders == 0 && ds.skipped == 0 && ds.complete);
}

static bool make_junction(const wchar_t *link_rel, const wchar_t *target_rel) {
    wchar_t link[MAX_PATH * 2], target[MAX_PATH * 2], cmd[MAX_PATH * 8];
    fx_path(link, link_rel);
    fx_path(target, target_rel);
    _snwprintf(cmd, countof(cmd), L"cmd.exe /d /c mklink /J \"%ls\" \"%ls\" >nul 2>nul", link, target);
    return _wsystem(cmd) == 0;
}

TEST(junction_cycle) {
    fx_dir(L"jt");
    fx_dir(L"jt\\child");
    fx_file(L"jt\\child\\data.bin", "0123456789"); /* 10 */
    wchar_t link[MAX_PATH * 2], root[MAX_PATH * 2];
    fx_path(link, L"jt\\child\\loop");
    fx_path(root, L"jt");
    bool linked = make_junction(L"jt\\child\\loop", L"jt");
    CHECK(linked);
    if (linked) {
        DirSize ds;
        CHECK(dirsize_scan(root, NULL, NULL, NULL, &ds) == DIRSIZE_OK);
        CHECK(ds.bytes == 10 && ds.files == 1 && ds.folders == 1 && ds.skipped == 0 && ds.complete);
        CHECK(RemoveDirectoryW(link) != 0);
    }
}

static PSID current_user_sid(void) {
    HANDLE tok = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return NULL;
    DWORD size = 0;
    GetTokenInformation(tok, TokenUser, NULL, 0, &size);
    BYTE *buf = malloc(size ? size : 1);
    PSID sid = NULL;
    if (buf && GetTokenInformation(tok, TokenUser, buf, size, &size)) {
        PSID src = ((TOKEN_USER *)buf)->User.Sid;
        DWORD len = GetLengthSid(src);
        sid = malloc(len);
        if (sid) CopySid(len, sid, src);
    }
    free(buf);
    CloseHandle(tok);
    return sid;
}

static bool deny_list(const wchar_t *full_path, PSID sid, PSECURITY_DESCRIPTOR *sd_out, PACL *dacl_out) {
    PSECURITY_DESCRIPTOR sd = NULL;
    PACL old_dacl = NULL;
    if (GetNamedSecurityInfoW(full_path, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, &old_dacl, NULL,
                              &sd) != ERROR_SUCCESS)
        return false;
    EXPLICIT_ACCESS_W ea;
    memset(&ea, 0, sizeof ea);
    ea.grfAccessPermissions = FILE_GENERIC_READ;
    ea.grfAccessMode = DENY_ACCESS;
    ea.grfInheritance = NO_INHERITANCE;
    ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    ea.Trustee.TrusteeType = TRUSTEE_IS_USER;
    ea.Trustee.ptstrName = (LPWSTR)sid;
    PACL new_dacl = NULL;
    if (SetEntriesInAclW(1, &ea, old_dacl, &new_dacl) != ERROR_SUCCESS) {
        LocalFree(sd);
        return false;
    }
    DWORD e = SetNamedSecurityInfoW((LPWSTR)full_path, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL,
                                    new_dacl, NULL);
    LocalFree(new_dacl);
    if (e != ERROR_SUCCESS) {
        LocalFree(sd);
        return false;
    }
    *sd_out = sd;
    *dacl_out = old_dacl;
    return true;
}

static void restore_dacl(const wchar_t *full_path, PSECURITY_DESCRIPTOR sd, PACL old_dacl) {
    SetNamedSecurityInfoW((LPWSTR)full_path, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, old_dacl, NULL);
    LocalFree(sd);
}

TEST(denied_subfolder) {
    fx_dir(L"deny");
    fx_dir(L"deny\\root");
    fx_dir(L"deny\\root\\open");
    fx_dir(L"deny\\root\\denied");
    fx_file(L"deny\\root\\ok.txt", "abcd");                /* 4 */
    fx_file(L"deny\\root\\open\\more.txt", "123456");      /* 6 */
    fx_file(L"deny\\root\\denied\\hidden.txt", "not read"); /* stays uncounted */
    wchar_t denied_path[MAX_PATH * 2], root[MAX_PATH * 2];
    fx_path(denied_path, L"deny\\root\\denied");
    fx_path(root, L"deny\\root");

    PSID sid = current_user_sid();
    CHECK(sid != NULL);
    PSECURITY_DESCRIPTOR sd = NULL;
    PACL old_dacl = NULL;
    bool denied = sid && deny_list(denied_path, sid, &sd, &old_dacl);
    CHECK(denied);
    if (denied) {
        DirSize ds;
        DirSizeStatus st = dirsize_scan(root, NULL, NULL, NULL, &ds);
        CHECK(st == DIRSIZE_OK);
        CHECK(ds.bytes == 10);
        CHECK(ds.files == 2);
        CHECK(ds.folders == 1);
        CHECK(ds.skipped == 1);
        CHECK(!ds.complete);
        restore_dacl(denied_path, sd, old_dacl);
    }
    if (sid) free(sid);
}

typedef struct CancelCtx {
    volatile LONG *cancel;
    int calls;
} CancelCtx;

static void cancel_on_progress(const DirSize *s, void *ctx) {
    (void)s;
    CancelCtx *c = ctx;
    c->calls++;
    *c->cancel = 1;
}

TEST(cancel_from_progress) {
    fx_dir(L"canceltree");
    fx_file(L"canceltree\\a.txt", "abc");
    fx_file(L"canceltree\\b.txt", "de");
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"canceltree");
    volatile LONG cancel = 0;
    CancelCtx ctx = { &cancel, 0 };
    DirSize ds;
    memset(&ds, 0x55, sizeof ds);
    CHECK(dirsize_scan(p, &cancel, cancel_on_progress, &ctx, &ds) == DIRSIZE_CANCELLED);
    CHECK(ctx.calls >= 1);
    CHECK(!ds.complete);
    CHECK(ds.bytes == 0 && ds.files == 0);
}

/* Always-extended path for the recursive cleanup below. */
static void api_path_always(const wchar_t *full, wchar_t *out, size_t cap) {
    if (wcsncmp(full, L"\\\\?\\", 4) == 0) _snwprintf(out, cap, L"%ls", full);
    else if (full[0] == L'\\' && full[1] == L'\\') _snwprintf(out, cap, L"\\\\?\\UNC\\%ls", full + 2);
    else _snwprintf(out, cap, L"\\\\?\\%ls", full);
}

static void remove_tree_api(const wchar_t *dir) {
    size_t dn = wcslen(dir);
    wchar_t *pat = malloc((dn + 3) * sizeof *pat);
    if (!pat) return;
    size_t pn = dn;
    wmemcpy(pat, dir, dn);
    if (dn && dir[dn - 1] != L'\\') pat[pn++] = L'\\';
    pat[pn++] = L'*';
    pat[pn] = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(pat, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 0);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            size_t fnm = wcslen(fd.cFileName);
            wchar_t *child = malloc((dn + fnm + 2) * sizeof *child);
            if (!child) continue;
            size_t pos = dn;
            wmemcpy(child, dir, dn);
            if (dn && child[pos - 1] != L'\\') child[pos++] = L'\\';
            wmemcpy(child + pos, fd.cFileName, fnm + 1);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) remove_tree_api(child);
            else DeleteFileW(child);
            free(child);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    free(pat);
    RemoveDirectoryW(dir);
}

TEST(long_path) {
    fx_dir(L"long");
    wchar_t rel[MAX_PATH * 2] = L"long";
    for (int i = 0; i < 6; i++) {
        wchar_t seg[53];
        seg[0] = L's';
        seg[1] = (wchar_t)(L'0' + i);
        for (int j = 2; j < 50; j++) seg[j] = (wchar_t)(L'a' + (i * 7 + j) % 26);
        seg[50] = 0;
        wcscat(rel, L"\\");
        wcscat(rel, seg);
        wchar_t full[MAX_PATH * 2], api[32768];
        fx_path(full, rel);
        path_for_api(api, countof(api), full);
        CHECK(CreateDirectoryW(api, NULL) != 0);
    }
    wchar_t deep_rel[MAX_PATH * 2];
    wcscpy(deep_rel, rel);
    wchar_t leaf_rel[MAX_PATH * 2], leaf_full[MAX_PATH * 2], api[32768];
    _snwprintf(leaf_rel, countof(leaf_rel), L"%ls\\leaf.bin", deep_rel);
    fx_path(leaf_full, leaf_rel);
    path_for_api(api, countof(api), leaf_full);
    HANDLE h = CreateFileW(api, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    CHECK(h != INVALID_HANDLE_VALUE);
    if (h != INVALID_HANDLE_VALUE) {
        char data[100];
        memset(data, 'x', sizeof data);
        DWORD wr = 0;
        WriteFile(h, data, (DWORD)sizeof data, &wr, NULL);
        CloseHandle(h);
    }

    wchar_t short_root[MAX_PATH * 2], deep_root[MAX_PATH * 2];
    fx_path(short_root, L"long");
    fx_path(deep_root, deep_rel);
    CHECK(wcslen(deep_root) > 260);

    DirSize ds;
    CHECK(dirsize_scan(short_root, NULL, NULL, NULL, &ds) == DIRSIZE_OK);
    CHECK(ds.bytes == 100 && ds.files == 1 && ds.folders == 6 && ds.skipped == 0 && ds.complete);
    DirSize ds2;
    CHECK(dirsize_scan(deep_root, NULL, NULL, NULL, &ds2) == DIRSIZE_OK);
    CHECK(ds2.bytes == 100 && ds2.files == 1 && ds2.folders == 0 && ds2.skipped == 0 && ds2.complete);

    wchar_t short_full[MAX_PATH * 2], short_api[32768];
    fx_path(short_full, L"long");
    api_path_always(short_full, short_api, countof(short_api));
    remove_tree_api(short_api);
}

TEST(bad_roots) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"no_such_folder_xyz");
    DirSize ds;
    CHECK(dirsize_scan(p, NULL, NULL, NULL, &ds) == DIRSIZE_NOT_FOUND);
    CHECK(!ds.complete && ds.bytes == 0 && ds.files == 0);

    fx_file(L"afile.txt", "x");
    fx_path(p, L"afile.txt");
    CHECK(dirsize_scan(p, NULL, NULL, NULL, &ds) == DIRSIZE_NOT_A_FOLDER);
    CHECK(!ds.complete && ds.bytes == 0);
}

int main(void) {
    fx_begin(L"dirsize");
    RUN(empty_folder);
    RUN(nested_tree);
    RUN(hard_link_counts_twice);
    RUN(junction_cycle);
    RUN(denied_subfolder);
    RUN(cancel_from_progress);
    RUN(long_path);
    RUN(bad_roots);
    fx_end();
    return TEST_EXIT();
}
