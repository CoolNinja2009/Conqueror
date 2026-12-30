/* Searching several folders at once (Ctrl+Shift+F, fs_search_roots), against a disposable fixture: results
 * from every root carry their folder's full path, a missing root is skipped rather than failing the
 * search, the same relative name under two roots stays two results, and the search fails only when no
 * root can be read. */
#include "test.h"
#include "catalog.h"
#include "fs.h"
#include "query.h"
#include "util.h"

static uint64_t now_ft(void) {
    FILETIME f;
    GetSystemTimeAsFileTime(&f);
    return (uint64_t)f.dwHighDateTime << 32 | f.dwLowDateTime;
}

static void wake(void) {}

static FsSnap wait_done(FsListing *l) {
    for (int i = 0; i < 1000; i++) {
        FsSnap s = fs_snap(l);
        if (s.status != FS_LOADING && (s.sorted || s.status != FS_READY)) return s;
        Sleep(5);
    }
    return fs_snap(l);
}

static wchar_t root_a[MAX_PATH * 2], root_b[MAX_PATH * 2], root_gone[MAX_PATH * 2];

static FsListing *search_roots(const wchar_t *const *roots, int n, const char *query) {
    char err[200];
    Query *q = query_parse(query, now_ft(), err, sizeof err);
    if (!q) return NULL;
    FsOptions o = { .sort = FS_SORT_NAME, .wake = wake };
    return fs_search_roots(roots, n, q, &o);
}

/* The result named name whose folder (a full path, as UTF-8) is dir. */
static int find(FsListing *l, const FsSnap *s, const char *name, const wchar_t *dir) {
    char d8[MAX_PATH * 3];
    u8_from_w(d8, sizeof d8, dir, -1);
    for (int i = 0; i < s->count; i++) {
        const FsEntry *e = fs_at(l, s, i);
        if (!strcmp(e->name, name) && e->dir && !_stricmp(e->dir, d8)) return i;
    }
    return -1;
}

TEST(results_from_every_root_with_full_folders) {
    const wchar_t *roots[] = { root_a, root_b };
    FsListing *l = search_roots(roots, 2, "report");
    FsSnap s = wait_done(l);
    CHECK(s.status == FS_READY);
    CHECK(s.count == 4);
    wchar_t sub[MAX_PATH * 2];
    _snwprintf(sub, MAX_PATH * 2, L"%ls\\docs", root_a);
    CHECK(find(l, &s, "report.txt", root_a) >= 0);
    CHECK(find(l, &s, "report final.txt", sub) >= 0);
    CHECK(find(l, &s, "report.txt", root_b) >= 0);   /* the same name under another root is its own result */
    _snwprintf(sub, MAX_PATH * 2, L"%ls\\deep\\er", root_b);
    CHECK(find(l, &s, "old report.md", sub) >= 0);
    /* identities differ between the two report.txt rows, so selection tells them apart */
    int a = find(l, &s, "report.txt", root_a), b = find(l, &s, "report.txt", root_b);
    if (a >= 0 && b >= 0) CHECK(fs_at(l, &s, a)->id != fs_at(l, &s, b)->id);
    FsSearchProgress p = fs_search_progress(l);
    CHECK(p.skipped == 0);
    fs_release(l);
}

/* A drive and a folder on it (Home's search walks both): the folder is searched once, as its own root, and an
 * excluded folder (the Windows folder, in the app) not at all. */
TEST(a_root_inside_a_root_is_walked_once) {
    wchar_t docs[MAX_PATH * 2], deep[MAX_PATH * 2];
    _snwprintf(docs, MAX_PATH * 2, L"%ls\\docs", root_a);
    _snwprintf(deep, MAX_PATH * 2, L"%ls\\deep", root_b);
    const wchar_t *roots[] = { docs, root_a, root_b };
    const wchar_t *exclude[] = { deep };
    char err[200];
    Query *q = query_parse("report", now_ft(), err, sizeof err);
    FsOptions o = { .sort = FS_SORT_NAME, .wake = wake };
    FsListing *l = fs_search_roots_except(roots, 3, exclude, 1, q, &o);
    FsSnap s = wait_done(l);
    CHECK(s.status == FS_READY);
    CHECK(s.count == 3);                                  /* report final.txt once; old report.md excluded */
    CHECK(find(l, &s, "report final.txt", docs) >= 0);
    CHECK(find(l, &s, "report.txt", root_a) >= 0);
    CHECK(find(l, &s, "report.txt", root_b) >= 0);
    fs_release(l);
}

TEST(a_missing_root_is_skipped) {
    const wchar_t *roots[] = { root_gone, root_a };
    FsListing *l = search_roots(roots, 2, "report");
    FsSnap s = wait_done(l);
    CHECK(s.status == FS_READY);
    CHECK(s.count == 2);
    CHECK(fs_search_progress(l).skipped == 1);
    fs_release(l);
}

TEST(no_readable_root_fails) {
    const wchar_t *roots[] = { root_gone };
    FsListing *l = search_roots(roots, 1, "report");
    FsSnap s = wait_done(l);
    CHECK(s.status == FS_NOT_FOUND);
    fs_release(l);
    CHECK(search_roots(roots, 0, "report") == NULL);
}

TEST(filters_apply_across_roots) {
    const wchar_t *roots[] = { root_a, root_b };
    FsListing *l = search_roots(roots, 2, "ext:md");
    FsSnap s = wait_done(l);
    CHECK(s.count == 1);
    l = (fs_release(l), search_roots(roots, 2, "folder:"));
    s = wait_done(l);
    CHECK(s.count == 3);   /* docs, deep, deep\er */
    fs_release(l);
}

TEST(release_while_running) {
    const wchar_t *roots[] = { root_a, root_b };
    for (int i = 0; i < 20; i++) fs_release(search_roots(roots, 2, "e"));   /* cancels at once, no leak or crash */
    CHECK(true);
}

static bool indexed_search(const wchar_t *const *roots, int n, const char *text, int want) {
    for (int attempt = 0; attempt < 100; attempt++) {
        char error[120];
        Query *q = query_parse(text, now_ft(), error, sizeof error);
        FsOptions o = { .sort = FS_SORT_NAME, .local_index = true };
        FsListing *l = fs_search_roots(roots, n, q, &o);
        FsSnap s = wait_done(l);
        bool ok = fs_search_progress(l).indexed && s.status == FS_READY && s.count == want;
        fs_release(l);
        if (ok) return true;
        Sleep(35);
    }
    return false;
}

TEST(local_index_reconciles_changes) {
    wchar_t state[MAX_PATH * 2], docs[MAX_PATH * 2];
    fx_dir(L"index-state");
    fx_path(state, L"index-state\\state.db");
    fx_path(docs, L"A\\docs");
    const wchar_t *roots[] = { root_a, docs, root_b };
    fx_file(L"index-state\\filename-index.db", "not a database, but a text that is longer than the head of one. It fills more than 100 bytes, as a damaged file does.");
    catalog_start(state, NULL);
    catalog_roots(roots, countof(roots), false);
    CHECK(indexed_search(roots, countof(roots), "report", 4));
    CHECK(indexed_search(roots, countof(roots), "new fixture", 0));
    fx_file(L"A\\docs\\new fixture.txt", "added");
    CHECK(indexed_search(roots, countof(roots), "new fixture", 1));

    char bytes[1400];
    memset(bytes, 'a', sizeof bytes - 1);
    bytes[sizeof bytes - 1] = 0;
    fx_file(L"A\\docs\\new fixture.txt", bytes);
    CHECK(indexed_search(roots, countof(roots), "new fixture size:>1kb", 1));
    wchar_t file[MAX_PATH * 2], renamed[MAX_PATH * 2];
    fx_path(file, L"A\\docs\\new fixture.txt");
    fx_path(renamed, L"A\\docs\\moved fixture.txt");
    CHECK(MoveFileW(file, renamed));
    CHECK(indexed_search(roots, countof(roots), "new fixture", 0));
    CHECK(indexed_search(roots, countof(roots), "moved fixture", 1));
    catalog_roots(roots, countof(roots), true);
    catalog_reset(true);
    catalog_stop();
}

int main(void) {
    fx_begin(L"roots");
    fx_dir(L"A");
    fx_dir(L"A\\docs");
    fx_dir(L"B");
    fx_dir(L"B\\deep");
    fx_dir(L"B\\deep\\er");
    fx_file(L"A\\report.txt", "x");
    fx_file(L"A\\docs\\report final.txt", "x");
    fx_file(L"A\\notes.txt", "x");
    fx_file(L"B\\report.txt", "x");
    fx_file(L"B\\deep\\er\\old report.md", "x");
    fx_path(root_a, L"A");
    fx_path(root_b, L"B");
    fx_path(root_gone, L"Gone");
    RUN(results_from_every_root_with_full_folders);
    RUN(a_root_inside_a_root_is_walked_once);
    RUN(a_missing_root_is_skipped);
    RUN(no_readable_root_fails);
    RUN(filters_apply_across_roots);
    RUN(release_while_running);
    RUN(local_index_reconciles_changes);
    fx_end();
    return TEST_EXIT();
}
