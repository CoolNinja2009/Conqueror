/* The name index of all drives (nameindex.h) on a disposable folder. After each change, a search with the index must give what a
 * walk gives. The index of the test covers only the fixture. */
#include "test.h"
#include "fs.h"
#include "nameindex.h"
#include "query.h"
#include "util.h"

#include <aclapi.h>
#include <stdlib.h>

static uint64_t now_ft(void) {
    FILETIME f;
    GetSystemTimeAsFileTime(&f);
    return (uint64_t)f.dwHighDateTime << 32 | f.dwLowDateTime;
}

static void wake(void) {}
static wchar_t root[MAX_PATH * 2], state[MAX_PATH * 2];

static FsListing *search_in(const wchar_t *dir, const char *text, bool hidden, bool index) {
    char err[200];
    Query *q = query_parse(text, now_ft(), err, sizeof err);
    if (!q) return NULL;
    FsOptions o = { .sort = FS_SORT_NAME, .hidden = hidden, .wake = wake, .name_index = index };
    FsListing *l = fs_search(dir, q, &o);
    for (int i = 0; i < 4000; i++) {
        FsSnap s = fs_snap(l);
        if (s.status != FS_LOADING && (s.sorted || s.status != FS_READY)) break;
        Sleep(2);
    }
    return l;
}

static int by_text(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* All results as sorted lines: folder, name, size. */
static char **lines(FsListing *l, int *n) {
    FsSnap s = fs_snap(l);
    char **out = calloc((size_t)s.count + 1, sizeof *out);
    for (int i = 0; i < s.count; i++) {
        const FsEntry *e = fs_at(l, &s, i);
        size_t cap = strlen(e->name) + strlen(e->dir ? e->dir : "") + 40;
        out[i] = malloc(cap);
        snprintf(out[i], cap, "%s|%s|%llu", e->dir ? e->dir : "", e->name, (unsigned long long)e->size);
    }
    qsort(out, (size_t)s.count, sizeof *out, by_text);
    *n = s.count;
    return out;
}

/* The number of results, or -1 when the index did not answer or gave something else than the walk. */
static int same_in(const wchar_t *dir, const char *text, bool hidden) {
    FsListing *a = search_in(dir, text, hidden, true), *b = search_in(dir, text, hidden, false);
    int an, bn;
    char **al = lines(a, &an), **bl = lines(b, &bn);
    FsSearchProgress pa = fs_search_progress(a), pb = fs_search_progress(b);
    bool ok = pa.indexed && !pb.indexed && an == bn && pa.skipped == pb.skipped;
    for (int i = 0; ok && i < an; i++) ok = !strcmp(al[i], bl[i]);
    if (!ok) printf("  \"%s\": index %d (indexed %d, skipped %d), walk %d (skipped %d)\n", text, an, pa.indexed, pa.skipped, bn, pb.skipped);
    for (int i = 0; i < an; i++) free(al[i]);
    for (int i = 0; i < bn; i++) free(bl[i]);
    free(al);
    free(bl);
    fs_release(a);
    fs_release(b);
    return ok ? an : -1;
}
static int same(const char *text) { return same_in(root, text, false); }

static bool wait_ready(void) {
    for (int i = 0; i < 2000; i++) {
        NameIndexState s = nameindex_state();
        if (s.ready == 1 && !s.reading) return true;
        Sleep(5);
    }
    return false;
}

static void move(const wchar_t *from, const wchar_t *to) {
    wchar_t a[MAX_PATH * 2], b[MAX_PATH * 2];
    fx_path(a, from);
    fx_path(b, to);
    CHECK(MoveFileW(a, b));
}
static void hide(const wchar_t *rel, bool on) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    CHECK(SetFileAttributesW(p, on ? FILE_ATTRIBUTE_HIDDEN : FILE_ATTRIBUTE_NORMAL));
}
static void drop(const wchar_t *rel) { wchar_t p[MAX_PATH * 2]; fx_path(p, rel); fx_remove_tree(p); }
static void unlink_(const wchar_t *rel) { wchar_t p[MAX_PATH * 2]; fx_path(p, rel); CHECK(DeleteFileW(p)); }

/* Everyone may not list the folder, or everyone may do all. */
static void access_of(const wchar_t *rel, bool closed) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    EXPLICIT_ACCESSW e = { .grfAccessPermissions = closed ? FILE_LIST_DIRECTORY : GENERIC_ALL, .grfAccessMode = closed ? DENY_ACCESS : GRANT_ACCESS,
                           .grfInheritance = NO_INHERITANCE };
    BuildTrusteeWithNameW(&e.Trustee, L"Everyone");
    PACL acl = NULL;
    CHECK(SetEntriesInAclW(1, &e, NULL, &acl) == ERROR_SUCCESS);
    CHECK(SetNamedSecurityInfoW(p, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | (closed ? 0 : UNPROTECTED_DACL_SECURITY_INFORMATION), NULL, NULL, acl, NULL) == ERROR_SUCCESS);
    LocalFree(acl);
}

TEST(queries_give_the_results_of_a_walk) {
    CHECK(same("report") == 5);
    CHECK(same("REPORT") == 5);
    CHECK(same("rep") == 5);
    CHECK(same("*.txt") >= 5);
    CHECK(same("ext:md") == 1);
    CHECK(same("regex:^rep.*t$") == 2);
    CHECK(same("report -final") == 4);
    CHECK(same("docs\\report") == 1);
    CHECK(same("folder: deep") == 1);
    CHECK(same("report size:>3") == 1);
    CHECK(same("\xC3\x9C" "bersicht") == 1);                /* the other case of a letter that is not ASCII */
    CHECK(same("\xC3\xBC" "bersicht") == 1);
    CHECK(same("plan \xE6\x97\xA5") == 1);
    CHECK(same("nothing has this name") == 0);
    CHECK(same("\"annual long name of a report that has more than sixteen letters\"") == 1);
    CHECK(same_in(root, "report", true) == 7);              /* hidden items and hidden folders too */
    wchar_t sub[MAX_PATH * 2];
    fx_path(sub, L"tree\\b");
    CHECK(same_in(sub, "report", false) == 2);
    CHECK(same_in(sub, "deep\\er", false) == 2);
}

TEST(a_query_without_a_name_walks) {
    FsListing *l = search_in(root, "size:>1", false, true);
    CHECK(!fs_search_progress(l).indexed && fs_snap(l).count > 0);
    fs_release(l);
    l = search_in(state, "names", false, true);             /* a folder that the index does not cover */
    CHECK(!fs_search_progress(l).indexed && fs_snap(l).count > 0);
    fs_release(l);
}

TEST(changes_are_there_at_once) {
    fx_file(L"tree\\a\\fresh.txt", "x");
    CHECK(same("fresh") == 1);
    fx_file(L"tree\\a\\fresh.txt", "longer");               /* the size comes from the disk */
    CHECK(same("fresh size:>5") == 1);
    move(L"tree\\a\\fresh.txt", L"tree\\b\\fresh two.txt");
    CHECK(same("fresh") == 1);
    unlink_(L"tree\\b\\fresh two.txt");
    CHECK(same("fresh") == 0);

    fx_dir(L"tree\\new");                                   /* folders in folders, made between two searches */
    fx_dir(L"tree\\new\\one");
    fx_dir(L"tree\\new\\one\\two");
    fx_file(L"tree\\new\\one\\two\\fresh.txt", "x");
    CHECK(same("fresh") == 1);
    move(L"tree\\new", L"tree\\a\\renamed");                /* a folder takes its content with it */
    fx_file(L"tree\\a\\renamed\\one\\fresh too.txt", "x");
    CHECK(same("fresh") == 2);
    CHECK(same("renamed\\one") == 4);
    CHECK(same("new\\one") == 0);
    move(L"tree\\a\\renamed\\one\\two", L"tree\\b\\two");
    CHECK(same("fresh") == 2);
    drop(L"tree\\a\\renamed");
    CHECK(same("fresh") == 1);
    drop(L"tree\\b\\two");
    CHECK(same("fresh") == 0);
}

TEST(a_folder_that_leaves_and_comes_back) {
    fx_dir(L"tree\\trip");
    fx_dir(L"tree\\trip\\in");
    fx_file(L"tree\\trip\\in\\fresh.txt", "x");
    CHECK(same("fresh") == 1);
    move(L"tree\\trip", L"outside\\trip");
    CHECK(same("fresh") == 0);
    fx_file(L"outside\\trip\\in\\fresh more.txt", "x");     /* a change that the index cannot see */
    CHECK(same("fresh") == 0);
    move(L"outside\\trip", L"tree\\trip");
    CHECK(same("fresh") == 2);
    drop(L"tree\\trip");
    CHECK(same("fresh") == 0);
}

TEST(hidden_folders_and_closed_folders) {
    fx_dir(L"tree\\cloak");
    fx_file(L"tree\\cloak\\fresh.txt", "x");
    CHECK(same("fresh") == 1);
    hide(L"tree\\cloak", true);
    CHECK(same("fresh") == 0);
    CHECK(same_in(root, "fresh", true) == 1);
    hide(L"tree\\cloak", false);
    CHECK(same("fresh") == 1);
    access_of(L"tree\\cloak", true);
    CHECK(same("fresh") == 0);                              /* one folder skipped, as the walk says */
    access_of(L"tree\\cloak", false);
    CHECK(same("fresh") == 1);
    drop(L"tree\\cloak");
}

TEST(links_are_not_followed) {
    wchar_t link[MAX_PATH * 2], target[MAX_PATH * 2], line[MAX_PATH * 5];
    fx_path(link, L"tree\\link report");
    fx_path(target, L"outside");
    fx_file(L"outside\\fresh.txt", "x");
    _snwprintf(line, countof(line), L"cmd /c mklink /j \"%ls\" \"%ls\" >nul", link, target);
    CHECK(_wsystem(line) == 0);
    CHECK(same("fresh") == 0);
    CHECK(same("link") == 1);
    CHECK(RemoveDirectoryW(link));
    fx_file(L"tree\\a\\fresh.txt", "x");
    wchar_t a[MAX_PATH * 2], b[MAX_PATH * 2];
    fx_path(a, L"tree\\a\\fresh.txt");
    fx_path(b, L"tree\\b\\fresh second name.txt");
    CHECK(CreateHardLinkW(b, a, NULL));
    CHECK(same("fresh") == 2);
    CHECK(DeleteFileW(b));
    CHECK(same("fresh") == 1);
    CHECK(DeleteFileW(a));
}

/* A few thousand changes with a fixed seed, compared again and again. */
TEST(many_mixed_changes) {
    unsigned seed = 7;
    int wrong = 0;
    for (int i = 0; i < 40; i++) { wchar_t d[64]; _snwprintf(d, 64, L"tree\\m%d", i); fx_dir(d); }
    for (int step = 0; step < 3000; step++) {
        seed = seed * 1103515245u + 12345u;
        unsigned r = seed >> 8, x = r % 40, y = (r / 40) % 40, what = (r / 1600) % 6;
        wchar_t a[64], b[64], pa[MAX_PATH * 2], pb[MAX_PATH * 2];
        _snwprintf(a, 64, L"tree\\m%u\\s%u", x, y % 5);
        _snwprintf(b, 64, L"tree\\m%u\\s%u", y, x % 5);
        fx_path(pa, a);
        fx_path(pb, b);
        if (what <= 1) { fx_dir(a); wcscat(a, L"\\mixed item.txt"); fx_file(a, "x"); }
        else if (what <= 3) MoveFileW(pa, pb);
        else if (what == 4) drop(a);
        else SetFileAttributesW(pa, step % 2 ? FILE_ATTRIBUTE_HIDDEN : FILE_ATTRIBUTE_NORMAL);
        if (step % 100 == 99) wrong += same("mixed") < 0 || same("s3") < 0 || same("m1*") < 0;
    }
    CHECK(wrong == 0);
    CHECK(same("mixed") > 10);
}

TEST(rebuild_and_damaged_file) {
    nameindex_rebuild();
    Sleep(50);
    CHECK(wait_ready());
    CHECK(same("report") == 5);
}

static void other_run(const wchar_t *what) {
    wchar_t exe[MAX_PATH], line[MAX_PATH * 6];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    _snwprintf(line, countof(line), L"\"%ls\" %ls \"%ls\"", exe, what, fixture_root);
    STARTUPINFOW si = { .cb = sizeof si };
    PROCESS_INFORMATION pi;
    CHECK(CreateProcessW(NULL, line, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi));
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CHECK(code == 0);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
}

static int count_files(void) {
    wchar_t pat[MAX_PATH * 2];
    fx_path(pat, L"state\\names\\*.*");
    WIN32_FIND_DATAW fd;
    int n = 0;
    HANDLE f = FindFirstFileW(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return 0;
    do n += !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY); while (FindNextFileW(f, &fd));
    FindClose(f);
    return n;
}

static void begin(void) {
    wchar_t names[MAX_PATH * 2];
    fx_path(root, L"tree");
    fx_path(state, L"state");
    fx_path(names, L"state\\names");
    const wchar_t *roots[] = { root };
    nameindex_start(names, roots, 1, wake);
    nameindex_enable(true);
}

/* A process for each start of the app: the index has one life in a process. */
static int child(const char *what) {
    begin();
    CHECK(wait_ready());
    if (!strcmp(what, "--again")) {                         /* the saved file, and changes from the time between */
        CHECK(same("report") == 5);
        CHECK(same("between") == 1);
    } else if (!strcmp(what, "--damaged")) {
        same("report");                                     /* the first search can find the damage and walk */
        Sleep(50);
        CHECK(wait_ready());
        CHECK(same("report") == 5);
    } else {
        int64_t names = nameindex_state().names;
        fx_file(L"tree\\b\\counted.txt", "x");
        CHECK(same("counted") == 1);
        CHECK(nameindex_state().names == names);            /* a search that reads folders again adds nothing */
        fx_file(L"state\\names\\names-00000000deadbeef.idx", "the index of a drive that is not connected");
        nameindex_enable(false);
        for (int i = 0; i < 400 && count_files(); i++) Sleep(5);
        CHECK(count_files() == 0);
        FsListing *l = search_in(root, "report", false, true);
        CHECK(!fs_search_progress(l).indexed && fs_snap(l).count == 5);
        fs_release(l);
    }
    nameindex_stop();
    if (test_failures) printf("%s: %d failed\n", what, test_failures);
    return test_failures != 0;
}

static void damage(void) {
    wchar_t pat[MAX_PATH * 2], p[MAX_PATH * 2];
    fx_path(pat, L"state\\names\\*.idx");
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW(pat, &fd);
    CHECK(f != INVALID_HANDLE_VALUE);
    if (f == INVALID_HANDLE_VALUE) return;
    FindClose(f);
    _snwprintf(p, countof(p), L"%ls\\state\\names\\%ls", fixture_root, fd.cFileName);
    HANDLE h = CreateFileW(p, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    DWORD put;
    SetFilePointer(h, -200, NULL, FILE_END);
    CHECK(WriteFile(h, "damage damage", 13, &put, NULL));
    CloseHandle(h);
}

int main(int argc, char **argv) {
    if (argc == 3) {
        MultiByteToWideChar(CP_ACP, 0, argv[2], -1, fixture_root, MAX_PATH);
        return child(argv[1]);
    }
    fx_begin(L"nameindex");
    fx_dir(L"state");
    fx_dir(L"outside");
    fx_dir(L"tree");
    fx_dir(L"tree\\a");
    fx_dir(L"tree\\a\\docs");
    fx_dir(L"tree\\b");
    fx_dir(L"tree\\b\\deep");
    fx_dir(L"tree\\b\\deep\\er");
    fx_dir(L"tree\\secret");
    fx_dir(L"tree\\empty");
    fx_file(L"tree\\report", "x");
    fx_file(L"tree\\a\\docs\\report final.txt", "text");
    fx_file(L"tree\\b\\my report.txt", "x");
    fx_file(L"tree\\b\\deep\\er\\old report.md", "x");
    fx_file(L"tree\\b\\hidden report.txt", "x");
    fx_file(L"tree\\secret\\report.txt", "x");
    fx_file(L"tree\\a\\The Annual Long Name Of A Report That Has More Than Sixteen Letters.txt", "x");
    fx_file(L"tree\\a\\\x00DC" L"bersicht.txt", "x");
    fx_file(L"tree\\a\\Plan \x65E5\x672C.txt", "x");
    fx_file(L"tree\\a\\more.txt", "x");
    hide(L"tree\\b\\hidden report.txt", true);
    hide(L"tree\\secret", true);
    fx_path(root, L"tree");
    begin();
    if (!nameindex_available() || !wait_ready()) {
        /* %TEMP% on a drive without a change journal: the search must walk, and there is no more to test */
        printf("no change journal here\n");
        FsListing *l = search_in(root, "report", false, true);
        CHECK(!fs_search_progress(l).indexed && fs_snap(l).count == 5);
        fs_release(l);
    } else {
        RUN(queries_give_the_results_of_a_walk);
        RUN(a_query_without_a_name_walks);
        RUN(changes_are_there_at_once);
        RUN(a_folder_that_leaves_and_comes_back);
        RUN(hidden_folders_and_closed_folders);
        RUN(links_are_not_followed);
        RUN(rebuild_and_damaged_file);
        RUN(many_mixed_changes);
        nameindex_stop();
        fx_file(L"tree\\a\\between.txt", "x");
        printf("other starts\n");
        other_run(L"--again");
        damage();
        other_run(L"--damaged");
        other_run(L"--off");
    }
    nameindex_stop();
    fx_end();
    return TEST_EXIT();
}
