/* Copy and Move through the shell against a disposable fixture: per-item outcomes, Keep both / Skip / Replace,
 * a folder into itself, an item already where it's going, a file another program holds, cancelling, identities
 * across a move, undoing New folder, and the clipboard's file list (built and read back, never put on the real
 * clipboard). Nothing here touches the Recycle Bin or the clipboard. */
#define COBJMACROS
#include "test.h"
#include <ole2.h>
#include <shlobj.h>
#include "ops.h"
#include "util.h"
#include "clip.h"
#include "plat/plat_clip.h"

static bool fast_engine;   /* the tests run one time with each engine */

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

static bool has_abs(const wchar_t *full, const char *want) {
    HANDLE h = CreateFileW(full, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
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

    OpsResult r;
#ifdef _WIN32
    /* a file another program holds without sharing: it fails, and the other one still goes */
    fx_path(a, L"r\\held.txt");
    HANDLE h = CreateFileW(a, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(h != INVALID_HANDLE_VALUE);
    const wchar_t *two[] = { L"r\\held.txt", L"r\\free.txt" };
    j = run(two, 2, L"r\\to", true, OPS_KEEP_BOTH);
    CloseHandle(h);
    uint32_t err = 0;
    CHECK(ops_finished(j, &r) && r.done == 1 && r.failed == 1);
    CHECK(!r.aborted);                /* a failure is not a stop: the window shows the item, and not "Stopped" */
    CHECK(ops_item(j, 0, NULL, &err, NULL) == OPS_ITEM_FAILED && err != 0);
    CHECK(ops_item(j, 1, NULL, NULL, NULL) == OPS_ITEM_DONE);
    CHECK(has(L"r\\held.txt", "held") && !there(L"r\\to\\held.txt") && has(L"r\\to\\free.txt", "free"));
    ops_free(j);
#else
    /* a file that the user cannot read: its copy fails, and the other one still goes */
    fx_path(a, L"r/held.txt");
    CHECK(chmod(wx(a), 0) == 0);
    const wchar_t *two[] = { L"r/held.txt", L"r/free.txt" };
    j = run(two, 2, L"r/to", false, OPS_KEEP_BOTH);
    chmod(wx(a), 0644);
    uint32_t err = 0;
    CHECK(ops_finished(j, &r) && r.done == 1 && r.failed == 1);
    CHECK(ops_item(j, 0, NULL, &err, NULL) == OPS_ITEM_FAILED && err != 0);
    CHECK(ops_item(j, 1, NULL, NULL, NULL) == OPS_ITEM_DONE);
    CHECK(has(L"r/held.txt", "held") && !there(L"r/to/held.txt") && has(L"r/to/free.txt", "free"));
    ops_free(j);
#endif

    /* missing source, bad arguments */
    const wchar_t *missing[] = { L"r\\not here.txt" };
    j = run(missing, 1, L"r\\to", false, OPS_KEEP_BOTH);
    CHECK(ops_item(j, 0, NULL, NULL, NULL) == OPS_ITEM_FAILED);
    ops_free(j);
    const wchar_t *none[] = { NULL };
    CHECK(ops_transfer(none, none, NULL, 1, false, OPS_KEEP_BOTH, NULL, NULL) == NULL);
    CHECK(ops_transfer(none, none, NULL, 0, false, OPS_KEEP_BOTH, NULL, NULL) == NULL);
}

#ifdef _WIN32
/* A file inside a folder that another program holds: the other files go, and the job names the one that stays behind. */
TEST(names_a_file_that_stays_behind) {
    wchar_t held[MAX_PATH * 2];
    fx_dir(L"m");
    fx_dir(L"m\\lock");
    fx_dir(L"m\\lock\\deep");
    fx_dir(L"m\\out");
    fx_file(L"m\\lock\\1.txt", "1");
    fx_file(L"m\\lock\\deep\\2.txt", "2");
    fx_file(L"m\\lock\\3.txt", "3");
    fx_file(L"m\\plain.txt", "plain");
    fx_path(held, L"m\\lock\\deep\\2.txt");
    HANDLE h = CreateFileW(held, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(h != INVALID_HANDLE_VALUE);
    const wchar_t *items[] = { L"m\\plain.txt", L"m\\lock" };
    OpsJob *j = run(items, 2, L"m\\out", false, OPS_KEEP_BOTH);
    CloseHandle(h);
    OpsResult r = { 0 };
    const wchar_t *path = NULL;
    uint32_t error = 0;
    CHECK(ops_finished(j, &r) && r.done == 2 && r.failed == 0 && r.missing == 1 && !r.aborted);
    CHECK(ops_missing(j, 0, &path, &error) == 0 && !path && !error);
    CHECK(ops_missing(j, 1, &path, &error) == 1 && error == ERROR_SHARING_VIOLATION && path && !_wcsicmp(path, held));
    CHECK(there(L"m\\out\\lock\\1.txt") && !there(L"m\\out\\lock\\deep\\2.txt") && there(L"m\\out\\lock\\3.txt"));
    ops_free(j);
}
#endif

#ifdef _WIN32
/* One job for both engines: a new file goes fast, and the shell does the taken name and the folder with a junction. */
TEST(two_engines_in_one_job) {
    static char block[1 << 20];
    wchar_t p[MAX_PATH * 2], q[MAX_PATH * 2], cmd[MAX_PATH * 5];
    fx_dir(L"e");
    fx_dir(L"e\\to");
    fx_dir(L"e\\real");
    fx_dir(L"e\\links");
    fx_file(L"e\\links\\a.txt", "a");
    fx_path(p, L"e\\links\\junction");
    fx_path(q, L"e\\real");
    _snwprintf(cmd, countof(cmd), L"cmd /c mklink /J \"%ls\" \"%ls\" >nul", p, q);
    CHECK(_wsystem(cmd) == 0);
    fx_file(L"e\\taken.txt", "new");
    fx_file(L"e\\to\\taken.txt", "old");
    fx_path(q, L"e\\new.bin");
    HANDLE h = CreateFileW(q, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    for (DWORD i = 0, n; i < 40; i++) { memset(block, (int)i, sizeof block); CHECK(WriteFile(h, block, sizeof block, &n, NULL)); }
    CloseHandle(h);

    const wchar_t *rel[] = { L"e\\new.bin", L"e\\taken.txt", L"e\\links" }, *from[3], *dir[3];
    static wchar_t full[3][MAX_PATH * 2], into[MAX_PATH * 2];
    fx_path(into, L"e\\to");
    for (int i = 0; i < 3; i++) { fx_path(full[i], rel[i]); from[i] = full[i]; dir[i] = into; }
    OpsJob *j = ops_transfer(from, dir, NULL, 3, false, OPS_KEEP_BOTH, NULL, NULL);
    OpsResult r = { 0 };
    double last = 0;
    bool back = false, between = false;
    while (!ops_finished(j, &r)) {
        OpsProgress now;
        ops_progress(j, &now);
        if (now.fraction < last) back = true;
        if (now.fraction > 0 && now.fraction < 1) between = true;
        last = now.fraction;
        Sleep(1);
    }
    CHECK(r.done == 3 && !r.failed && !r.missing && !r.aborted && !back && between);
    FastFigures s;
    CHECK(ops_figures(j, &s) == fast_engine && (!fast_engine || (s.files == 1 && s.bytes == 40u << 20)));
    const wchar_t *now = NULL;
    OpsId id, real;
    CHECK(ops_item(j, 0, &now, NULL, &id) == OPS_ITEM_DONE && ops_identity(now, &real) && ops_same(id, real) && !wcscmp(path_leaf(now), L"new.bin"));
    CHECK(ops_item(j, 1, &now, NULL, NULL) == OPS_ITEM_DONE && has_abs(now, "new") && has(L"e\\to\\taken.txt", "old"));
    CHECK(has(L"e\\to\\links\\a.txt", "a"));
    ops_free(j);
    RemoveDirectoryW(p);
    fx_path(p, L"e\\to\\links\\junction");
    RemoveDirectoryW(p);
}
#endif

/* What the window shows: all bytes and files. The shell of Windows does not give them. */
TEST(figures_of_a_copy) {
    fx_dir(L"fig");
    fx_dir(L"fig\\in");
    fx_dir(L"fig\\in\\deep");
    fx_dir(L"fig\\to");
    fx_dir(L"fig\\moved");
    fx_file(L"fig\\in\\a.txt", "12345");
    fx_file(L"fig\\in\\b.txt", "");
    fx_file(L"fig\\in\\deep\\c.txt", "1234567");
    fx_file(L"fig\\d.txt", "123");
#ifdef _WIN32
    bool gives = fast_engine;
#else
    bool gives = true;
#endif
    OpsJob *j = run((const wchar_t *[]){ L"fig\\in", L"fig\\d.txt" }, 2, L"fig\\to", false, OPS_KEEP_BOTH);
    OpsResult r = wait(j);
    FastFigures f = { 0 };
    CHECK(r.done == 2 && ops_figures(j, &f) == gives);
    if (gives) CHECK(f.items == 2 && f.files == 4 && f.files_total == 4 && f.bytes == 15 && f.bytes_total == 15 && !f.failed && !f.now[0].busy);
    ops_free(j);
    j = run((const wchar_t *[]){ L"fig\\in" }, 1, L"fig\\moved", true, OPS_KEEP_BOTH);   /* only a new name */
    r = wait(j);
    CHECK(r.done == 1 && !ops_figures(j, &f));
    ops_free(j);
}

/* A name that is free at the start of the job, and taken when its item comes: Skip must not replace. */
TEST(skip_a_name_from_the_same_job) {
    fx_dir(L"sk");
    fx_dir(L"sk\\a");
    fx_dir(L"sk\\b");
    fx_dir(L"sk\\to");
    fx_file(L"sk\\a\\x.txt", "first");
    fx_file(L"sk\\b\\x.txt", "second");
    fx_file(L"sk\\b\\y.txt", "other");
    OpsJob *j = run((const wchar_t *[]){ L"sk\\a\\x.txt", L"sk\\b\\x.txt", L"sk\\b\\y.txt" }, 3, L"sk\\to", false, OPS_SKIP);
    OpsResult r = wait(j);
    CHECK(r.done == 2 && r.skipped == 1 && !r.failed && !r.aborted);
    CHECK(ops_item(j, 0, NULL, NULL, NULL) == OPS_ITEM_DONE && ops_item(j, 1, NULL, NULL, NULL) == OPS_ITEM_SKIPPED);
    CHECK(has(L"sk\\to\\x.txt", "first") && has(L"sk\\to\\y.txt", "other"));
    ops_free(j);
}

#ifdef _WIN32
/* The user stops in the middle of a folder. The part that is there must be an item that Undo can remove. */
TEST(stopping_inside_a_folder) {
    wchar_t rel[64], first[MAX_PATH * 2], from[MAX_PATH * 2], to[MAX_PATH * 2];
    fx_dir(L"st");
    fx_dir(L"st\\big");
    fx_dir(L"st\\to");
    for (int i = 0; i < 1500; i++) { _snwprintf(rel, 64, L"st\\big\\file %04d.txt", i); fx_file(rel, "x"); }
    fx_path(first, L"st\\to\\big\\file 0000.txt");
    fx_path(from, L"st\\big");
    fx_path(to, L"st\\to");
    OpsJob *j = ops_transfer((const wchar_t *[]){ from }, (const wchar_t *[]){ to }, NULL, 1, false, OPS_KEEP_BOTH, NULL, NULL);
    OpsResult r = { 0 };
    while (!ops_finished(j, &r) && GetFileAttributesW(first) == INVALID_FILE_ATTRIBUTES) Sleep(0);
    ops_cancel(j);
    r = wait(j);
    const wchar_t *now = NULL;
    OpsId id = { 0 }, real;
    CHECK(there(L"st\\to\\big") && !there(L"st\\to\\big\\file 1499.txt"));
    CHECK(r.aborted && r.done == 1 && r.partial == 1 && !r.failed && !r.missing);
    CHECK(ops_item(j, 0, &now, NULL, &id) == OPS_ITEM_DONE && now && ops_identity(now, &real) && ops_same(id, real));
    ops_free(j);
}

/* A folder that only the shell engine can copy, and a file inside it as an item of its own (from search results). */
TEST(an_item_inside_an_item) {
    wchar_t p[MAX_PATH * 2], q[MAX_PATH * 2], cmd[MAX_PATH * 5];
    fx_dir(L"in");
    fx_dir(L"in\\to");
    fx_dir(L"in\\real");
    fx_dir(L"in\\f");
    fx_file(L"in\\f\\x.txt", "x");
    fx_path(p, L"in\\f\\junction");
    fx_path(q, L"in\\real");
    _snwprintf(cmd, countof(cmd), L"cmd /c mklink /J \"%ls\" \"%ls\" >nul", p, q);
    CHECK(_wsystem(cmd) == 0);
    OpsJob *j = run((const wchar_t *[]){ L"in\\f\\x.txt", L"in\\f" }, 2, L"in\\to", false, OPS_KEEP_BOTH);
    OpsResult r = wait(j);
    const wchar_t *now = NULL;
    CHECK(r.done == 2 && !r.failed);
    fx_path(p, L"in\\to\\x.txt");
    if (fast_engine) CHECK(ops_item(j, 0, &now, NULL, NULL) == OPS_ITEM_DONE && now && !_wcsicmp(now, p));
    ops_free(j);
}
#endif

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

#ifdef _WIN32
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
#endif

TEST(checked_move_leaves_a_replacement_in_place) {
    fx_dir(L"checked destination");
    fx_file(L"checked source.txt", "original");
    fx_file(L"checked replacement.txt", "replace me");
    fx_file(L"checked other.txt", "move me");
    wchar_t src[MAX_PATH * 2], alternate[MAX_PATH * 2], other[MAX_PATH * 2], dest[MAX_PATH * 2];
    fx_path(src, L"checked source.txt");
    fx_path(alternate, L"checked replacement.txt");
    fx_path(other, L"checked other.txt");
    fx_path(dest, L"checked destination");
    OpsId expected[2], group;
    CHECK(ops_identity(src, &expected[0]));
    CHECK(ops_identity(other, &expected[1]));
    CHECK(ops_identity(dest, &group));
    CHECK(MoveFileExW(alternate, src, MOVEFILE_REPLACE_EXISTING));

    const wchar_t *paths[] = { src, other }, *dirs[] = { dest, dest };
    OpsJob *j = ops_transfer_checked(paths, dirs, NULL, 2, true, OPS_KEEP_BOTH, NULL, NULL, expected, group);
    CHECK(j != NULL);
    if (!j) return;
    OpsResult result = wait(j);
    CHECK(result.done == 1 && result.failed == 1);
    CHECK(ops_item(j, 0, NULL, NULL, NULL) == OPS_ITEM_FAILED);
    CHECK(has(L"checked source.txt", "replace me"));
    CHECK(has(L"checked destination\\checked other.txt", "move me"));
    CHECK(!there(L"checked destination\\checked source.txt"));
    ops_free(j);
}

TEST(clipboard_text_creates_utf8_and_keeps_existing_file) {
    fx_dir(L"text paste");
    wchar_t folder[MAX_PATH * 2];
    fx_path(folder, L"text paste");
    CHECK(ops_new_text(folder, L"Pasted.txt", L"caf\x00E9\r\n\x6771\x4EAC") == 0);
    CHECK(has(L"text paste\\Pasted.txt", "caf\xC3\xA9\r\n\xE6\x9D\xB1\xE4\xBA\xAC"));
    DWORD conflict = ops_new_text(folder, L"Pasted.txt", L"replacement");
    CHECK(conflict == ERROR_ALREADY_EXISTS || conflict == ERROR_FILE_EXISTS);
    CHECK(has(L"text paste\\Pasted.txt", "caf\xC3\xA9\r\n\xE6\x9D\xB1\xE4\xBA\xAC"));
    CHECK(ops_new_text(folder, L"..\\unsafe.txt", L"x") == ERROR_INVALID_NAME);
}

#ifdef _WIN32   /* the OLE data objects; on Linux the clipboard needs a window (tools/linux/test_ui.sh) */
TEST(shell_file_data_object) {
    HRESULT ole = OleInitialize(NULL);
    CHECK(SUCCEEDED(ole));
    if (FAILED(ole)) return;
    fx_dir(L"second folder");
    fx_file(L"a.txt", "first");
    fx_file(L"second folder\\\x00E9.txt", "second");
    wchar_t a[MAX_PATH * 2], b[MAX_PATH * 2];
    fx_path(a, L"a.txt");
    fx_path(b, L"second folder\\\x00E9.txt");
    const wchar_t *paths[] = { a, b };
    IDataObject *obj = (IDataObject *)clip_shell_data(paths, 2);
    CHECK(obj != NULL);
    if (obj) {
        CHECK(clip_data_effect((PlatClipData *)obj, CFSTR_PREFERREDDROPEFFECT, DROPEFFECT_MOVE));
        FORMATETC format = { CF_HDROP, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
        STGMEDIUM medium;
        HRESULT hr = IDataObject_GetData(obj, &format, &medium);
        CHECK(SUCCEEDED(hr));
        if (SUCCEEDED(hr)) {
            wchar_t **received = NULL;
            int n = clip_hdrop_read(medium.hGlobal, &received);
            CHECK(n == 2);
            if (n == 2) CHECK((!_wcsicmp(received[0], a) && !_wcsicmp(received[1], b)) ||
                              (!_wcsicmp(received[0], b) && !_wcsicmp(received[1], a)));
            clip_free_list(received, n);
            ReleaseStgMedium(&medium);
        }
        format.cfFormat = (CLIPFORMAT)RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT);
        hr = IDataObject_GetData(obj, &format, &medium);
        CHECK(SUCCEEDED(hr));
        if (SUCCEEDED(hr)) {
            DWORD *effect = GlobalLock(medium.hGlobal);
            CHECK(effect && *effect == DROPEFFECT_MOVE);
            if (effect) GlobalUnlock(medium.hGlobal);
            ReleaseStgMedium(&medium);
        }
        IDataObject_Release(obj);
    }
    OleUninitialize();
}

/* What a copy and a cut tell other programs. File Explorer gives COPY and LINK for a copy: without LINK, "Paste
 * shortcut" is gray in Windows. The clipboard is that of a new window station, so the user keeps their own. */
typedef struct { HDESK desk; const wchar_t *file; uint32_t effect[2]; bool cut[2]; int files[2]; } ClipEffects;

static DWORD WINAPI clip_effects_thread(void *arg) {
    ClipEffects *c = arg;
    if (!SetThreadDesktop(c->desk) || FAILED(OleInitialize(NULL))) return 0;
    HWND w = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 10, 10, NULL, NULL, NULL, NULL);
    for (int i = 0; i < 2; i++) {
        wchar_t **list = NULL;
        if (!clip_put_files(&c->file, 1, i == 1, w)) continue;
        c->files[i] = plat_clip_get_files(&list, &c->effect[i], w);
        clip_free_list(list, c->files[i]);
        list = NULL;
        int n = clip_get_files(&list, &c->cut[i], w);
        clip_free_list(list, n);
    }
    DestroyWindow(w);
    OleUninitialize();
    return 0;
}

TEST(copied_files_can_paste_as_shortcuts) {
    fx_file(L"app.exe", "x");
    wchar_t file[MAX_PATH * 2];
    fx_path(file, L"app.exe");
    HWINSTA old = GetProcessWindowStation(), own = CreateWindowStationW(NULL, 0, WINSTA_ALL_ACCESS, NULL);
    CHECK(own != NULL);
    if (!own) return;
    if (SetProcessWindowStation(own)) {
        ClipEffects c = { .desk = CreateDesktopW(L"clip", NULL, NULL, 0, GENERIC_ALL, NULL), .file = file };
        HANDLE t = c.desk ? CreateThread(NULL, 0, clip_effects_thread, &c, 0, NULL) : NULL;
        CHECK(t != NULL);
        if (t) { WaitForSingleObject(t, INFINITE); CloseHandle(t); }
        SetProcessWindowStation(old);
        if (c.desk) CloseDesktop(c.desk);
        CHECK(c.files[0] == 1 && c.files[1] == 1);
        CHECK(c.effect[0] == (PLAT_CLIP_EFFECT_COPY | PLAT_CLIP_EFFECT_LINK));
        CHECK(c.effect[1] == PLAT_CLIP_EFFECT_MOVE);
        CHECK(!c.cut[0] && c.cut[1]);   /* a paste in Conqueror still copies the first and moves the second */
    }
    CloseWindowStation(own);
}

TEST(clipboard_screenshot_encodes_a_png) {
    HRESULT ole = OleInitialize(NULL);
    CHECK(SUCCEEDED(ole));
    if (FAILED(ole)) return;
    BITMAPINFO info = { 0 };
    info.bmiHeader.biSize = sizeof info.bmiHeader;
    info.bmiHeader.biWidth = 3;
    info.bmiHeader.biHeight = -2;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void *pixels = NULL;
    HBITMAP bitmap = CreateDIBSection(NULL, &info, DIB_RGB_COLORS, &pixels, NULL, 0);
    CHECK(bitmap != NULL);
    if (bitmap) {
        memset(pixels, 0x73, 3 * 2 * 4);
        uint32_t count;
        unsigned char *png = clip_encode_png(bitmap, &count);
        CHECK(png && count >= 24);
        if (png && count >= 24) {
            CHECK(!memcmp(png, "\x89PNG\r\n\x1A\n", 8));
            CHECK(!memcmp(png + 16, "\0\0\0\3\0\0\0\2", 8));
            CHECK(ops_new_data(fixture_root, L"Screenshot.png", png, count) == 0);
            CHECK(there(L"Screenshot.png"));
        }
        free(png);
        DeleteObject(bitmap);
    }
    OleUninitialize();
}
#endif

TEST(into_itself_and_onto_itself) {
    /* a folder moved into a folder inside it: refused, and nothing on disk changes */
    fx_dir(L"self");
    fx_dir(L"self\\folder");
    fx_dir(L"self\\folder\\sub");
    fx_file(L"self\\folder\\sub\\keep.txt", "keep");
    const wchar_t *into[] = { L"self\\folder" };
    OpsJob *j = run(into, 1, L"self\\folder\\sub", true, OPS_KEEP_BOTH);
    OpsResult r;
    CHECK(ops_finished(j, &r));
    CHECK(ops_item(j, 0, NULL, NULL, NULL) == OPS_ITEM_INTO_ITSELF);
    CHECK(r.done == 0 && r.failed == 0 && r.skipped == 1);
    CHECK(there(L"self\\folder") && there(L"self\\folder\\sub"));
    CHECK(has(L"self\\folder\\sub\\keep.txt", "keep"));
    CHECK(!there(L"self\\folder\\sub\\folder"));
    ops_free(j);

    /* a copy into the folder it's already in: a free name beside it, the original untouched */
    fx_dir(L"onto copy");
    fx_file(L"onto copy\\same.txt", "same");
    const wchar_t *copy_self[] = { L"onto copy\\same.txt" };
    j = run(copy_self, 1, L"onto copy", false, OPS_KEEP_BOTH);
    CHECK(ops_finished(j, &r) && r.done == 1 && r.failed == 0 && r.skipped == 0);
    const wchar_t *now = NULL;
    CHECK(ops_item(j, 0, &now, NULL, NULL) == OPS_ITEM_DONE);
    CHECK(now && has_abs(now, "same"));
    CHECK(now && wcscmp(path_leaf(now), L"same.txt") != 0);
    CHECK(has(L"onto copy\\same.txt", "same"));
    ops_free(j);

    /* a move into the folder it's already in: skipped, untouched */
    fx_dir(L"onto move");
    fx_file(L"onto move\\stay.txt", "stay");
    const wchar_t *move_self[] = { L"onto move\\stay.txt" };
    j = run(move_self, 1, L"onto move", true, OPS_KEEP_BOTH);
    CHECK(ops_finished(j, &r) && r.done == 0 && r.failed == 0 && r.skipped == 1);
    CHECK(ops_item(j, 0, NULL, NULL, NULL) == OPS_ITEM_SKIPPED);
    CHECK(has(L"onto move\\stay.txt", "stay"));
    ops_free(j);
}

TEST(multi_folder_move) {
    /* five files from three folders into one folder in one job: two clash with names there, Keep both */
    fx_dir(L"multi");
    fx_dir(L"multi\\s1");
    fx_dir(L"multi\\s2");
    fx_dir(L"multi\\s3");
    fx_dir(L"multi\\keep_dst");
    fx_file(L"multi\\s1\\a.txt", "a");
    fx_file(L"multi\\s1\\taken1.txt", "new1");
    fx_file(L"multi\\s2\\b.txt", "b");
    fx_file(L"multi\\s2\\taken2.txt", "new2");
    fx_file(L"multi\\s3\\c.txt", "c");
    fx_file(L"multi\\keep_dst\\taken1.txt", "old1");
    fx_file(L"multi\\keep_dst\\taken2.txt", "old2");
    const wchar_t *items[] = { L"multi\\s1\\a.txt", L"multi\\s1\\taken1.txt", L"multi\\s2\\b.txt",
                               L"multi\\s2\\taken2.txt", L"multi\\s3\\c.txt" };
    OpsJob *j = run(items, 5, L"multi\\keep_dst", true, OPS_KEEP_BOTH);
    OpsResult r;
    CHECK(ops_finished(j, &r));
    CHECK(r.count == 5 && r.done == 5 && r.failed == 0 && r.skipped == 0);
    CHECK(!there(L"multi\\s1\\a.txt") && !there(L"multi\\s1\\taken1.txt"));
    CHECK(!there(L"multi\\s2\\b.txt") && !there(L"multi\\s2\\taken2.txt") && !there(L"multi\\s3\\c.txt"));
    CHECK(has(L"multi\\keep_dst\\a.txt", "a") && has(L"multi\\keep_dst\\b.txt", "b") &&
          has(L"multi\\keep_dst\\c.txt", "c"));
    CHECK(has(L"multi\\keep_dst\\taken1.txt", "old1") && has(L"multi\\keep_dst\\taken2.txt", "old2"));
    const wchar_t *n1 = NULL, *n2 = NULL;
    CHECK(ops_item(j, 1, &n1, NULL, NULL) == OPS_ITEM_DONE && n1 && has_abs(n1, "new1"));
    CHECK(ops_item(j, 3, &n2, NULL, NULL) == OPS_ITEM_DONE && n2 && has_abs(n2, "new2"));
    CHECK(n1 && wcscmp(path_leaf(n1), L"taken1.txt") != 0);
    CHECK(n2 && wcscmp(path_leaf(n2), L"taken2.txt") != 0);
    wchar_t dst[MAX_PATH * 2], parent[MAX_PATH * 2];
    fx_path(dst, L"multi\\keep_dst");
    CHECK(n1 && path_parent(n1, parent, countof(parent)) && !_wcsicmp(parent, dst));
    CHECK(n2 && path_parent(n2, parent, countof(parent)) && !_wcsicmp(parent, dst));
    ops_free(j);

    /* the same with Skip: the clashing ones stay where they are, the others move */
    fx_dir(L"multi2");
    fx_dir(L"multi2\\s1");
    fx_dir(L"multi2\\s2");
    fx_dir(L"multi2\\s3");
    fx_dir(L"multi2\\dst");
    fx_file(L"multi2\\s1\\a.txt", "a");
    fx_file(L"multi2\\s1\\taken1.txt", "new1");
    fx_file(L"multi2\\s2\\b.txt", "b");
    fx_file(L"multi2\\s2\\taken2.txt", "new2");
    fx_file(L"multi2\\s3\\c.txt", "c");
    fx_file(L"multi2\\dst\\taken1.txt", "old1");
    fx_file(L"multi2\\dst\\taken2.txt", "old2");
    const wchar_t *items2[] = { L"multi2\\s1\\a.txt", L"multi2\\s1\\taken1.txt", L"multi2\\s2\\b.txt",
                                L"multi2\\s2\\taken2.txt", L"multi2\\s3\\c.txt" };
    j = run(items2, 5, L"multi2\\dst", true, OPS_SKIP);
    CHECK(ops_finished(j, &r));
    CHECK(r.count == 5 && r.done == 3 && r.failed == 0 && r.skipped == 2);
    CHECK(ops_item(j, 0, NULL, NULL, NULL) == OPS_ITEM_DONE && ops_item(j, 1, NULL, NULL, NULL) == OPS_ITEM_SKIPPED);
    CHECK(ops_item(j, 2, NULL, NULL, NULL) == OPS_ITEM_DONE && ops_item(j, 3, NULL, NULL, NULL) == OPS_ITEM_SKIPPED);
    CHECK(ops_item(j, 4, NULL, NULL, NULL) == OPS_ITEM_DONE);
    CHECK(has(L"multi2\\s1\\taken1.txt", "new1") && has(L"multi2\\s2\\taken2.txt", "new2"));
    CHECK(has(L"multi2\\dst\\taken1.txt", "old1") && has(L"multi2\\dst\\taken2.txt", "old2"));
    CHECK(!there(L"multi2\\s1\\a.txt") && !there(L"multi2\\s2\\b.txt") && !there(L"multi2\\s3\\c.txt"));
    CHECK(has(L"multi2\\dst\\a.txt", "a") && has(L"multi2\\dst\\b.txt", "b") && has(L"multi2\\dst\\c.txt", "c"));
    ops_free(j);
}

TEST(non_latin_move_and_back) {
    fx_dir(L"unicode");
    fx_dir(L"unicode\\from");
    fx_dir(L"unicode\\to");
    const wchar_t *names[] = { L"\x0444\x0430\x0439\x043B.txt", L"\x6587\x4EF6.txt", L"\xD83D\xDE00.txt" };
    const char *data[] = { "cyrillic", "cjk", "emoji" };
    wchar_t rel[3][128], in_to[3][128];
    const wchar_t *items[3], *back[3];
    for (int i = 0; i < 3; i++) {
        _snwprintf(rel[i], countof(rel[i]), L"unicode\\from\\%ls", names[i]);
        fx_file(rel[i], data[i]);
        items[i] = rel[i];
    }
    OpsJob *j = run(items, 3, L"unicode\\to", true, OPS_KEEP_BOTH);
    OpsResult r;
    CHECK(ops_finished(j, &r) && r.done == 3 && r.failed == 0 && r.skipped == 0);
    for (int i = 0; i < 3; i++) {
        CHECK(!there(rel[i]));
        CHECK(ops_item(j, i, NULL, NULL, NULL) == OPS_ITEM_DONE);
        _snwprintf(in_to[i], countof(in_to[i]), L"unicode\\to\\%ls", names[i]);
        back[i] = in_to[i];
        CHECK(has(in_to[i], data[i]));
    }
    ops_free(j);

    /* and back where they came from */
    j = run(back, 3, L"unicode\\from", true, OPS_KEEP_BOTH);
    CHECK(ops_finished(j, &r) && r.done == 3 && r.failed == 0 && r.skipped == 0);
    for (int i = 0; i < 3; i++) {
        CHECK(ops_item(j, i, NULL, NULL, NULL) == OPS_ITEM_DONE);
        CHECK(has(rel[i], data[i]));
        CHECK(!there(in_to[i]));
    }
    ops_free(j);
}

static void all(bool fast) {
    printf("---- %s\n", fast ? "the fast engine" : "the shell engine");
    fast_engine = fast;
    ops_use_shell(!fast);
    fx_begin(L"transfer");
    RUN(copies);
    RUN(moves);
    RUN(refusals_and_failures);
#ifdef _WIN32
    RUN(names_a_file_that_stays_behind);
    RUN(two_engines_in_one_job);
    RUN(stopping_inside_a_folder);
    RUN(an_item_inside_an_item);
#endif
    RUN(figures_of_a_copy);
    RUN(skip_a_name_from_the_same_job);
    RUN(cancelling);
    RUN(undo_new_folder);
    RUN(checked_move_leaves_a_replacement_in_place);
#ifdef _WIN32
    RUN(hdrop_lists);
#endif
#ifdef _WIN32
    RUN(shell_file_data_object);
    RUN(copied_files_can_paste_as_shortcuts);
#endif
    RUN(clipboard_text_creates_utf8_and_keeps_existing_file);
#ifdef _WIN32
    RUN(clipboard_screenshot_encodes_a_png);
#endif
    RUN(into_itself_and_onto_itself);
    RUN(multi_folder_move);
    RUN(non_latin_move_and_back);
    fx_end();
}

int main(void) {
    all(false);
#ifdef _WIN32
    all(true);
#endif
    return TEST_EXIT();
}
