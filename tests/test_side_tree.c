/* Folder tree model of the navigation pane: the read on a worker, the natural sort, the hidden folders, files left
 * out, the retire list and a folder that does not exist. Fixtures only under fixture_root. */
#include "test.h"
#include "side_tree.h"

/* Waits until the worker ends the read of path. */
static SideTreeState wait_ready(const wchar_t *path, const SideTreeKid **kids, int *n) {
    SideTreeState st = SIDE_TREE_UNREAD;
    for (int i = 0; i < 500; i++) {
        *n = side_tree_get(path, kids, &st);
        if (st != SIDE_TREE_LOADING) break;
        Sleep(10);
    }
    return st;
}

TEST(read_sort_and_hidden) {
    fx_dir(L"t");
    fx_dir(L"t\\item10");
    fx_dir(L"t\\item2");
    fx_dir(L"t\\Alpha");
    fx_dir(L"t\\" FX_DOT L"secret");
    fx_file(L"t\\file.txt", "x");
    wchar_t sp[MAX_PATH * 2], root[MAX_PATH * 2];
    fx_path(sp, L"t\\" FX_DOT L"secret");
    SetFileAttributesW(sp, FILE_ATTRIBUTE_HIDDEN);
    fx_path(root, L"t");
    CHECK(!side_tree_is_open(root));
    CHECK(side_tree_has_kids(root, true) == -1);
    side_tree_toggle(root);
    CHECK(side_tree_is_open(root));
    const SideTreeKid *k = NULL;
    int n = 0;
    CHECK(wait_ready(root, &k, &n) == SIDE_TREE_READY);
    CHECK(n == 4);
    if (n == 4) {
        const int first = FX_DOT[0] ? 1 : 0, last = first ? 0 : 3;     /* a name with a dot comes first */
        CHECK_WSTR(k[first].name, L"Alpha");
        CHECK_WSTR(k[first + 1].name, L"item2");
        CHECK_WSTR(k[first + 2].name, L"item10");
        CHECK_WSTR(k[last].name, FX_DOT L"secret");
        CHECK(k[last].hidden && !k[first].hidden);
        wchar_t want[MAX_PATH * 2];
        fx_path(want, L"t\\Alpha");
        CHECK_WSTR(k[first].path, want);
    }
    CHECK(side_tree_has_kids(root, false) == 1);
    /* a trailing backslash names the same node */
    wchar_t slash[MAX_PATH * 2];
    _snwprintf(slash, MAX_PATH * 2, L"%ls\\", root);
    CHECK(side_tree_is_open(slash));
    side_tree_toggle(slash);
    CHECK(!side_tree_is_open(root));
}

TEST(reread_after_change) {
    wchar_t root[MAX_PATH * 2];
    fx_path(root, L"t");
    fx_dir(L"t\\new");
    side_tree_toggle(root);   /* opens again and reads again */
    const SideTreeKid *k = NULL;
    int n = 0;
    CHECK(wait_ready(root, &k, &n) == SIDE_TREE_READY);
    CHECK(n == 5);
    side_tree_frame();   /* frees the list that the new read replaced */
}

#ifdef _WIN32
TEST(name_that_ends_in_a_dot) {
    wchar_t p[MAX_PATH * 2], api[MAX_PATH * 2];
    fx_dir(L"dots");
    fx_dir(L"dots\\plain");
    fx_path(p, L"dots\\plain.");
    _snwprintf(api, MAX_PATH * 2, L"\\\\?\\%ls", p);
    CHECK(CreateDirectoryW(api, NULL));
    wcscat(api, L"\\inside");
    CHECK(CreateDirectoryW(api, NULL));
    side_tree_toggle(p);
    const SideTreeKid *k = NULL;
    int n = -1;
    CHECK(wait_ready(p, &k, &n) == SIDE_TREE_READY);
    CHECK(n == 1);                             /* not the folders of "plain" */
    CHECK(RemoveDirectoryW(api));
    api[wcslen(api) - 7] = 0;
    CHECK(RemoveDirectoryW(api));
}
#endif

TEST(empty_and_missing) {
    fx_dir(L"empty");
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"empty");
    side_tree_toggle(p);
    const SideTreeKid *k = NULL;
    int n = -1;
    CHECK(wait_ready(p, &k, &n) == SIDE_TREE_READY);
    CHECK(n == 0 && side_tree_has_kids(p, true) == 0);
    fx_path(p, L"missing");
    side_tree_toggle(p);
    CHECK(wait_ready(p, &k, &n) == SIDE_TREE_FAILED);
    CHECK(n == 0 && side_tree_has_kids(p, true) == 0);
    side_tree_toggle(p);   /* a closed node without subfolders keeps its chevron */
    CHECK(side_tree_has_kids(p, true) == -1);
}

int main(void) {
    fx_begin(L"sidetree");
    RUN(read_sort_and_hidden);
    RUN(reread_after_change);
    RUN(empty_and_missing);
    fx_end();
    return TEST_EXIT();
}
