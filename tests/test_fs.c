/* Folder listings against a disposable fixture: an empty folder, nested
 * folders, an invalid path, hidden items, natural sort order, identity,
 * re-sorting and change notifications. */
#include "test.h"
#include "fs.h"
#include "util.h"

static volatile LONG wakes;
static void wake(void) { InterlockedIncrement(&wakes); }

static FsSnap wait_ready(FsListing *l) {
    for (int i = 0; i < 500; i++) {
        FsSnap s = fs_snap(l);
        if (s.status != FS_LOADING && s.sorted) return s;
        if (s.status != FS_LOADING && s.status != FS_READY) return s;
        Sleep(5);
    }
    return fs_snap(l);
}

static FsListing *open_rel(const wchar_t *rel, FsSort sort, bool desc, bool hidden) {
    wchar_t p[MAX_PATH * 2];
    if (rel) fx_path(p, rel); else wcscpy(p, fixture_root);
    FsOptions o = { .hidden = hidden, .sort = sort, .desc = desc, .wake = wake };
    return fs_open(p, &o);
}

TEST(empty_folder_is_ready_with_nothing) {
    FsListing *l = open_rel(L"empty", FS_SORT_NAME, false, false);
    FsSnap s = wait_ready(l);
    CHECK(s.status == FS_READY);
    CHECK(s.count == 0);
    fs_release(l);
}

TEST(invalid_paths_fail_distinctly) {
    FsListing *l = open_rel(L"does not exist", FS_SORT_NAME, false, false);
    FsSnap s = wait_ready(l);
    CHECK(s.status == FS_NOT_FOUND);
    fs_release(l);
    l = open_rel(L"b.txt", FS_SORT_NAME, false, false);           /* a file, not a folder */
    s = wait_ready(l);
    CHECK(s.status == FS_NOT_FOUND);
    fs_release(l);
}

TEST(folders_first_then_natural_order) {
    FsListing *l = open_rel(NULL, FS_SORT_NAME, false, false);
    FsSnap s = wait_ready(l);
    CHECK(s.status == FS_READY);
    const char *want[] = { "empty", "nested", "Ωmega", "b.txt", "file2.txt", "file10.txt", "Zeta.TXT" };
    CHECK(s.count == countof(want));                               /* hidden.txt left out */
    for (int i = 0; i < s.count && i < countof(want); i++) {
        const FsEntry *e = fs_at(l, &s, i);
        if (strcmp(e->name, want[i]) != 0) {
            test_failures++;
            printf("  FAIL order %d: %s, want %s\n", i, e->name, want[i]);
        }
        test_checks++;
    }
    const FsEntry *f10 = NULL;
    for (int i = 0; i < s.count; i++) if (!strcmp(fs_at(l, &s, i)->name, "file10.txt")) f10 = fs_at(l, &s, i);
    CHECK(f10 && f10->size == 10 && strcmp(f10->name + f10->ext, "txt") == 0 && f10->id != 0);
    CHECK(fs_volume(l) != 0);

    fs_sort(l, FS_SORT_SIZE, true);                                /* re-sort on the worker */
    s = wait_ready(l);
    CHECK(s.sorted);
    CHECK(fs_is_dir(fs_at(l, &s, 0)));                              /* folders still first */
    CHECK(!strcmp(fs_at(l, &s, 3)->name, "file10.txt"));            /* then biggest */
    fs_release(l);

    l = open_rel(NULL, FS_SORT_NAME, false, true);
    s = wait_ready(l);
    CHECK(s.count == countof(want) + 1);                             /* with hidden */
    fs_release(l);
}

TEST(identity_survives_rename) {
    FsListing *l = open_rel(L"nested", FS_SORT_NAME, false, false);
    FsSnap s = wait_ready(l);
    CHECK(s.count == 1);
    uint64_t id = s.count ? fs_at(l, &s, 0)->id : 0;
    fs_release(l);
    wchar_t a[MAX_PATH * 2], b[MAX_PATH * 2];
    fx_path(a, L"nested\\inner.txt");
    fx_path(b, L"nested\\renamed.txt");
    CHECK(MoveFileW(a, b));
    l = open_rel(L"nested", FS_SORT_NAME, false, false);
    s = wait_ready(l);
    CHECK(s.count == 1 && fs_at(l, &s, 0)->id == id && !strcmp(fs_at(l, &s, 0)->name, "renamed.txt"));
    fs_release(l);
}

TEST(watch_reports_changes) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"nested");
    FsWatch *w = fs_watch_start(p, wake);
    CHECK(w != NULL);
    Sleep(50);
    CHECK(!fs_watch_changed(w));
    fx_file(L"nested\\new.txt", "x");
    bool seen = false;
    for (int i = 0; i < 100 && !seen; i++) { Sleep(10); seen = fs_watch_changed(w); }
    CHECK(seen);
    fs_watch_stop(w);
}

TEST(release_while_loading_is_safe) {
    for (int i = 0; i < 50; i++) {
        FsListing *l = open_rel(NULL, FS_SORT_NAME, false, false);
        fs_release(l);
    }
    Sleep(100);
    CHECK(true);
}

int main(void) {
    SetConsoleOutputCP(CP_UTF8);
    fx_begin(L"fs");
    fx_dir(L"empty");
    fx_dir(L"nested");
    fx_dir(L"Ωmega");
    fx_file(L"nested\\inner.txt", "1");
    fx_file(L"file10.txt", "0123456789");
    fx_file(L"file2.txt", "01");
    fx_file(L"b.txt", "0");
    fx_file(L"Zeta.TXT", "");
    fx_file(FX_DOT L"hidden.txt", "h");
    wchar_t h[MAX_PATH * 2];
    fx_path(h, FX_DOT L"hidden.txt");
    SetFileAttributesW(h, FILE_ATTRIBUTE_HIDDEN);
    RUN(empty_folder_is_ready_with_nothing);
    RUN(invalid_paths_fail_distinctly);
    RUN(folders_first_then_natural_order);
    RUN(identity_survives_rename);
    RUN(watch_reports_changes);
    RUN(release_while_loading_is_safe);
    fx_end();
    return TEST_EXIT();
}
