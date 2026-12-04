/* Copy and Move through the shell against a disposable fixture: per-item outcomes, Keep both / Skip / Replace,
 * a folder into itself, an item already where it's going, a file another program holds, cancelling, identities
 * across a move, undoing New folder, and the clipboard's file list (built and read back, never put on the real
 * clipboard). Nothing here touches the Recycle Bin or the clipboard. */
#include "test.h"
#include "ops.h"
#include "util.h"
#include "clip.h"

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

static OpsResult wait(OpsJob *j) {
    OpsResult r = { 0 };
    for (int i = 0; j && i < 4000 && !ops_finished(j, &r); i++) Sleep(5);
    return r;
}

/* A job over fixture-relative paths, all into one fixture-relative folder. */
static OpsJob *run(const wchar_t *const *rel, int n, const wchar_t *to, bool move, OpsConflict how) {
    static wchar_t paths[16][MAX_PATH * 2], dir[MAX_PATH * 2];
    const wchar_t *p[16], *d[16];
    fx_path(dir, to);
    for (int i = 0; i < n; i++) {
        fx_path(paths[i], rel[i]);
        p[i] = paths[i];
        d[i] = dir;
    }
    OpsJob *j = ops_transfer(p, d, NULL, n, move, how, NULL, NULL);
    wait(j);
    return j;
}

static const wchar_t *leaf_now(OpsJob *j, int i) {
    const wchar_t *now = NULL;
    ops_item(j, i, &now, NULL, NULL);
    return now ? path_leaf(now) : L"";
}

TEST(copies) {
    fx_dir(L"src");
    fx_dir(L"src\\folder");
    fx_file(L"src\\folder\\inner.txt", "inner");
    fx_file(L"src\\a.txt", "a");
    fx_file(L"src\\b.txt", "b");
    fx_dir(L"dst");
    const wchar_t *items[] = { L"src\\a.txt", L"src\\b.txt", L"src\\folder" };
    OpsJob *j = run(items, 3, L"dst", false, OPS_KEEP_BOTH);
    OpsResult r;
    CHECK(ops_finished(j, &r));
    CHECK(r.count == 3 && r.done == 3 && r.failed == 0 && r.skipped == 0 && !r.aborted);
    CHECK(has(L"dst\\a.txt", "a") && has(L"dst\\b.txt", "b") && has(L"dst\\folder\\inner.txt", "inner"));
    CHECK(has(L"src\\a.txt", "a") && there(L"src\\folder\\inner.txt"));   /* a copy leaves the originals */
    OpsId id = { 0 }, check = { 0 };
    const wchar_t *now = NULL;
    CHECK(ops_item(j, 0, &now, NULL, &id) == OPS_ITEM_DONE);
    CHECK(now && !wcscmp(path_leaf(now), L"a.txt"));
    CHECK(now && ops_identity(now, &check) && ops_same(id, check));
    ops_free(j);

    /* again: Keep both gives the copies free names and leaves the first ones as they were */
    fx_file(L"src\\a.txt", "a2");
    j = run(items, 1, L"dst", false, OPS_KEEP_BOTH);
    CHECK(ops_item(j, 0, NULL, NULL, NULL) == OPS_ITEM_DONE);
    CHECK(wcscmp(leaf_now(j, 0), L"a.txt") != 0 && wcsstr(leaf_now(j, 0), L"a") == leaf_now(j, 0));
    CHECK(has(L"dst\\a.txt", "a"));
    ops_free(j);

    /* Skip leaves the one there alone */
    j = run(items, 2, L"dst", false, OPS_SKIP);
    CHECK(ops_finished(j, &r) && r.skipped == 2 && r.done == 0);
    CHECK(ops_item(j, 0, NULL, NULL, NULL) == OPS_ITEM_SKIPPED);
    CHECK(has(L"dst\\a.txt", "a"));
    ops_free(j);

    /* Replace puts the new one in its place */
    j = run(items, 1, L"dst", false, OPS_REPLACE);
    CHECK(ops_item(j, 0, NULL, NULL, NULL) == OPS_ITEM_DONE);
    CHECK(has(L"dst\\a.txt", "a2"));
    ops_free(j);

    /* a copy into its own folder: Keep both makes a second one beside it, the others leave it alone */
    const wchar_t *self[] = { L"dst\\b.txt" };
    j = run(self, 1, L"dst", false, OPS_KEEP_BOTH);
    CHECK(ops_item(j, 0, NULL, NULL, NULL) == OPS_ITEM_DONE && wcscmp(leaf_now(j, 0), L"b.txt") != 0);
    ops_free(j);
    j = run(self, 1, L"dst", false, OPS_REPLACE);
    CHECK(ops_item(j, 0, NULL, NULL, NULL) == OPS_ITEM_SKIPPED && has(L"dst\\b.txt", "b"));
    ops_free(j);
}

TEST(moves) {
    fx_dir(L"m1");
    fx_dir(L"m2");
    fx_dir(L"m1\\tree");
    fx_file(L"m1\\tree\\leaf.txt", "leaf");
    fx_file(L"m1\\one.txt", "one");
    wchar_t p[MAX_PATH * 2];
    OpsId before = { 0 }, after = { 0 };
    fx_path(p, L"m1\\one.txt");
    CHECK(ops_identity(p, &before));
    const wchar_t *items[] = { L"m1\\one.txt", L"m1\\tree" };
    OpsJob *j = run(items, 2, L"m2", true, OPS_KEEP_BOTH);
    OpsResult r;
    CHECK(ops_finished(j, &r) && r.done == 2 && r.failed == 0);
    CHECK(!there(L"m1\\one.txt") && !there(L"m1\\tree"));
    CHECK(has(L"m2\\one.txt", "one") && has(L"m2\\tree\\leaf.txt", "leaf"));
    CHECK(ops_item(j, 0, NULL, NULL, &after) == OPS_ITEM_DONE && ops_same(before, after));   /* the same file */
    ops_free(j);

    /* already where it's going: nothing happens to it */
    const wchar_t *here[] = { L"m2\\one.txt" };
    j = run(here, 1, L"m2", true, OPS_KEEP_BOTH);
    CHECK(ops_item(j, 0, NULL, NULL, NULL) == OPS_ITEM_SKIPPED && has(L"m2\\one.txt", "one"));
    ops_free(j);

    /* undo of a move: back to its folder under its first name, even when the move had renamed it */
    fx_file(L"m1\\one.txt", "other");
    const wchar_t *again[] = { L"m1\\one.txt" };
    j = run(again, 1, L"m2", true, OPS_KEEP_BOTH);   /* lands as a free name beside the first */
    const wchar_t *now = NULL;
    CHECK(ops_item(j, 0, &now, NULL, NULL) == OPS_ITEM_DONE && now && wcscmp(path_leaf(now), L"one.txt"));
    wchar_t back_from[MAX_PATH * 2], back_dir[MAX_PATH * 2];
    wcscpy(back_from, now ? now : L"");
    ops_free(j);
    fx_path(back_dir, L"m1");
    const wchar_t *bp[] = { back_from }, *bd[] = { back_dir }, *bn[] = { L"one.txt" };
    j = ops_transfer(bp, bd, bn, 1, true, OPS_SKIP, NULL, NULL);
    wait(j);
    CHECK(ops_item(j, 0, NULL, NULL, NULL) == OPS_ITEM_DONE);
    CHECK(has(L"m1\\one.txt", "other") && has(L"m2\\one.txt", "one"));
    ops_free(j);
}

TEST(refusals_and_failures) {
    fx_dir(L"r");
    fx_dir(L"r\\outer");
    fx_dir(L"r\\outer\\inner");
    fx_file(L"r\\held.txt", "held");
    fx_file(L"r\\free.txt", "free");
    fx_dir(L"r\\to");

    /* a folder into itself, or into a folder inside it */
    const wchar_t *outer[] = { L"r\\outer" };
    OpsJob *j = run(outer, 1, L"r\\outer\\inner", false, OPS_KEEP_BOTH);
    CHECK(ops_item(j, 0, NULL, NULL, NULL) == OPS_ITEM_INTO_ITSELF);
    ops_free(j);
    j = run(outer, 1, L"r\\outer", true, OPS_KEEP_BOTH);
    CHECK(ops_item(j, 0, NULL, NULL, NULL) == OPS_ITEM_INTO_ITSELF && there(L"r\\outer\\inner"));
    ops_free(j);
    wchar_t a[MAX_PATH * 2], b[MAX_PATH * 2];
    fx_path(a, L"r\\outer\\inner");
    fx_path(b, L"r\\outer");
    CHECK(ops_inside(a, b) && ops_inside(b, b) && !ops_inside(b, a));
    fx_path(a, L"r\\outer2");
    CHECK(!ops_inside(a, b));   /* "outer2" isn't inside "outer" */
    CHECK(ops_inside(L"C:\\Windows", L"C:\\"));

    /* a file another program holds without sharing: it fails, and the other one still goes */
    fx_path(a, L"r\\held.txt");
    HANDLE h = CreateFileW(a, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(h != INVALID_HANDLE_VALUE);
    const wchar_t *two[] = { L"r\\held.txt", L"r\\free.txt" };
    j = run(two, 2, L"r\\to", true, OPS_KEEP_BOTH);
    CloseHandle(h);
    OpsResult r;
    uint32_t err = 0;
    CHECK(ops_finished(j, &r) && r.done == 1 && r.failed == 1);
    CHECK(ops_item(j, 0, NULL, &err, NULL) == OPS_ITEM_FAILED && err != 0);
    CHECK(ops_item(j, 1, NULL, NULL, NULL) == OPS_ITEM_DONE);
    CHECK(has(L"r\\held.txt", "held") && !there(L"r\\to\\held.txt") && has(L"r\\to\\free.txt", "free"));
    ops_free(j);

    /* missing source, bad arguments */
    const wchar_t *missing[] = { L"r\\not here.txt" };
    j = run(missing, 1, L"r\\to", false, OPS_KEEP_BOTH);
    CHECK(ops_item(j, 0, NULL, NULL, NULL) == OPS_ITEM_FAILED);
    ops_free(j);
    const wchar_t *none[] = { NULL };
    CHECK(ops_transfer(none, none, NULL, 1, false, OPS_KEEP_BOTH, NULL, NULL) == NULL);
    CHECK(ops_transfer(none, none, NULL, 0, false, OPS_KEEP_BOTH, NULL, NULL) == NULL);
}

TEST(cancelling) {
    /* many items, cancelled at once: whatever is reported done is really there, and every original stays */
    static wchar_t names[16][64];
    const wchar_t *items[16];
    fx_dir(L"c");
    fx_dir(L"c\\to");
    for (int i = 0; i < 16; i++) {
        _snwprintf(names[i], 64, L"c\\file %02d.txt", i);
        fx_file(names[i], "x");
        items[i] = names[i];
    }
    static wchar_t paths[16][MAX_PATH * 2], dir[MAX_PATH * 2];
    const wchar_t *p[16], *d[16];
    fx_path(dir, L"c\\to");
    for (int i = 0; i < 16; i++) { fx_path(paths[i], items[i]); p[i] = paths[i]; d[i] = dir; }
    OpsJob *j = ops_transfer(p, d, NULL, 16, false, OPS_KEEP_BOTH, NULL, NULL);
    ops_cancel(j);
    OpsResult r = wait(j);
    CHECK(ops_finished(j, &r));
    CHECK(r.done + r.failed + r.skipped <= r.count);
    int pending = 0;
    for (int i = 0; i < 16; i++) {
        const wchar_t *now = NULL;
        OpsItemState s = ops_item(j, i, &now, NULL, NULL);
        if (s == OPS_ITEM_DONE) CHECK(now && GetFileAttributesW(now) != INVALID_FILE_ATTRIBUTES);
        if (s == OPS_ITEM_PENDING) pending++;
        CHECK(there(items[i]));
    }
    CHECK(r.aborted ? pending + r.done + r.failed + r.skipped == 16 : r.done == 16);
    ops_free(j);
}

TEST(undo_new_folder) {
    wchar_t p[MAX_PATH * 2];
    OpsId id;
    fx_path(p, L"made");
    CHECK(ops_new_folder(fixture_root, L"made") == 0);
    CHECK(ops_identity(p, &id));
    CHECK(ops_remove_new_folder(p, id) == 0 && !there(L"made"));

    /* something put in it since: it stays */
    CHECK(ops_new_folder(fixture_root, L"made") == 0);
    CHECK(ops_identity(p, &id));
    fx_file(L"made\\kept.txt", "kept");
    CHECK(ops_remove_new_folder(p, id) == ERROR_DIR_NOT_EMPTY && there(L"made\\kept.txt"));

    /* a different folder by that name now: it stays */
    OpsId other = id;
    other.file ^= 1;
    CHECK(ops_remove_new_folder(p, other) == ERROR_FILE_NOT_FOUND && there(L"made"));
    OpsId zero = { 0 };
    CHECK(!ops_same(zero, zero));
}

TEST(hdrop_lists) {
    const wchar_t *paths[] = { L"C:\\Temp\\a.txt", L"C:\\Temp\\\x0444\x0430\x0439\x043B \xD83D\xDE00.txt",
                               L"\\\\server\\share\\dir" };
    void *mem = clip_hdrop_make(paths, 3);
    CHECK(mem != NULL);
    wchar_t **list = NULL;
    int n = clip_hdrop_read(mem, &list);
    CHECK(n == 3);
    for (int i = 0; i < n && i < 3; i++) CHECK_WSTR(list[i], paths[i]);
    clip_free_list(list, n);
    GlobalFree(mem);
    const wchar_t *empty[] = { L"" };
    CHECK(clip_hdrop_make(empty, 1) == NULL && clip_hdrop_make(paths, 0) == NULL);
    CHECK(clip_hdrop_read(NULL, &list) == 0 && list == NULL);
}

int main(void) {
    fx_begin(L"transfer");
    RUN(copies);
    RUN(moves);
    RUN(refusals_and_failures);
    RUN(cancelling);
    RUN(undo_new_folder);
    RUN(hdrop_lists);
    fx_end();
    return TEST_EXIT();
}
