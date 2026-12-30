/* Smart tree view cache (treecache.c) against disposable fixtures under fixture_root:
 * initial scan, memory hit, live PlatWatch incremental patch (add/resize/delete/move folder),
 * binary disk cache persistence with clean verification, offline change detection while closed,
 * Unicode names, empty folder, missing folder, and folder replacement by a new folder ID. */
#include "test.h"
#include "treecache.h"
#include "db.h"
#include "util.h"
#include <stdlib.h>
#include <string.h>

static void wake(void) {}

static void open_state(void) {
    wchar_t dir[MAX_PATH * 2];
    fx_path(dir, L"tc_state");
    CreateDirectoryW(dir, NULL);
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", dir);
    db_open();
    treecache_load(wake);
}

static void close_state(void) {
    treecache_free();
    db_close();
}

static bool wait_ready(const wchar_t *root, bool want_verified, uint64_t expected_bytes, bool check_bytes,
                       TreeInfo *out) {
    for (int i = 0; i < 600; i++) {
        TreeInfo info;
        if (treecache_get(root, &info)) {
            bool ok = info.state == TREE_READY && info.snap != NULL;
            if (ok && want_verified) ok = !info.verifying && !info.updating;
            if (ok && check_bytes) ok = info.snap->total_bytes == expected_bytes;
            if (ok) {
                if (out) *out = info;
                else treecache_snap_release(info.snap);
                return true;
            }
            treecache_snap_release(info.snap);
        }
        Sleep(20);
    }
    if (out) memset(out, 0, sizeof *out);
    return false;
}

static bool wait_failed(const wchar_t *root) {
    for (int i = 0; i < 300; i++) {
        TreeInfo info;
        if (treecache_get(root, &info)) {
            bool failed = info.state == TREE_FAILED;
            treecache_snap_release(info.snap);
            if (failed) return true;
        }
        Sleep(20);
    }
    return false;
}

static void write_sized(const wchar_t *rel, size_t bytes, char ch) {
    char *buf = malloc(bytes ? bytes : 1);
    if (!buf) return;
    if (bytes) memset(buf, ch, bytes);
    wchar_t path[MAX_PATH * 2];
    fx_path(path, rel);
    HANDLE f = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f != INVALID_HANDLE_VALUE) {
        DWORD put = 0;
        if (bytes) WriteFile(f, buf, (DWORD)bytes, &put, NULL);
        CloseHandle(f);
    }
    free(buf);
}

TEST(scan_and_mem_hit) {
    fx_dir(L"tc_root");
    fx_dir(L"tc_root\\alpha");
    fx_dir(L"tc_root\\beta");
    fx_dir(L"tc_root\\alpha\\deep");
    write_sized(L"tc_root\\alpha\\photo.png", 1000, 'p');
    write_sized(L"tc_root\\alpha\\deep\\clip.mp4", 2500, 'v');
    write_sized(L"tc_root\\beta\\notes.txt", 400, 't');
    write_sized(L"tc_root\\beta\\\x041F\x0440\x0438\x0432\x0435\x0442_\x4E2D\x6587.md", 100, 'u');

    wchar_t root[MAX_PATH * 2];
    fx_path(root, L"tc_root");
    treecache_request(root, false);
    TreeInfo info = { 0 };
    CHECK(wait_ready(root, true, 4000, true, &info));
    CHECK(info.snap->total_files == 4);
    CHECK(info.snap->total_dirs == 3);
    CHECK(info.snap->total_bytes == 4000);
    CHECK(info.watched);
    CHECK(info.snap->file_count == 4);
    /* Ranked largest first: clip.mp4 (2500), photo.png (1000), notes.txt (400), unicode (100). */
    CHECK(info.snap->nodes[info.snap->files[0]].size == 2500);
    CHECK(info.snap->nodes[info.snap->files[0]].group == 1);
    CHECK(info.snap->nodes[info.snap->files[1]].group == 3);
    /* Path and relative path resolution round-trip. */
    uint32_t nearest = 0;
    uint32_t deep = treecache_find_rel(info.snap, L"alpha\\deep", &nearest);
    CHECK(deep != TREE_NONE && info.snap->nodes[deep].size == 2500);
    wchar_t *rel = treecache_node_rel_dup(info.snap, deep);
    CHECK(rel && !_wcsicmp(rel, L"alpha\\deep"));
    free(rel);
    treecache_snap_release(info.snap);

    TreeStats st1 = treecache_stats();
    CHECK(st1.full_scans == 1);
    treecache_request(root, false);
    TreeStats st2 = treecache_stats();
    CHECK(st2.mem_hits >= 1);
    CHECK(st2.full_scans == 1);
}

TEST(live_watch_incremental_updates) {
    wchar_t root[MAX_PATH * 2];
    fx_path(root, L"tc_root");
    TreeStats before = treecache_stats();

    /* Add file deep inside alpha. */
    write_sized(L"tc_root\\alpha\\deep\\extra.bin", 500, 'x');
    TreeInfo info = { 0 };
    bool ready = wait_ready(root, true, 4500, true, &info);
    CHECK(ready);
    if (!ready) return;
    CHECK(info.snap->total_files == 5);
    treecache_snap_release(info.snap);
    TreeStats after = treecache_stats();
    CHECK(after.patch_scans > before.patch_scans);
    CHECK(after.full_scans == before.full_scans);

    /* Modify existing file in-place. */
    write_sized(L"tc_root\\beta\\notes.txt", 900, 'm');
    CHECK(wait_ready(root, true, 5000, true, &info));
    uint32_t notes = treecache_find_rel(info.snap, L"beta\\notes.txt", NULL);
    CHECK(notes != TREE_NONE && info.snap->nodes[notes].size == 900);
    treecache_snap_release(info.snap);

    /* Move subfolder alpha\deep -> beta\deep. */
    wchar_t from[MAX_PATH * 2], to[MAX_PATH * 2];
    fx_path(from, L"tc_root\\alpha\\deep");
    fx_path(to, L"tc_root\\beta\\deep");
    CHECK(MoveFileW(from, to) != 0);
    Sleep(300);   /* the size of the tree stays the same, so it says nothing about the event */
    CHECK(wait_ready(root, true, 5000, true, &info));
    CHECK(treecache_find_rel(info.snap, L"alpha\\deep", NULL) == TREE_NONE);
    uint32_t moved = treecache_find_rel(info.snap, L"beta\\deep", NULL);
    CHECK(moved != TREE_NONE && info.snap->nodes[moved].size == 3000);
    treecache_snap_release(info.snap);

    /* Delete file. */
    wchar_t del[MAX_PATH * 2];
    fx_path(del, L"tc_root\\beta\\deep\\extra.bin");
    CHECK(DeleteFileW(del) != 0);
    CHECK(wait_ready(root, true, 4500, true, &info));
    CHECK(info.snap->total_files == 4);
    treecache_snap_release(info.snap);
}

TEST(release_closes_the_watch) {
    wchar_t root[MAX_PATH * 2];
    fx_path(root, L"tc_root");
    treecache_release(root);
    TreeInfo info = { 0 };
    bool watched = true;
    for (int i = 0; i < 300 && watched; i++) {
        if (!treecache_get(root, &info)) break;
        watched = info.watched;
        treecache_snap_release(info.snap);
        if (watched) Sleep(20);
    }
    CHECK(!watched);
    treecache_request(root, false);
    CHECK(wait_ready(root, true, 4500, true, &info));
    CHECK(info.watched);
    treecache_snap_release(info.snap);
}

TEST(disk_cache_and_offline_changes) {
    wchar_t root[MAX_PATH * 2];
    fx_path(root, L"tc_root");

    /* Restart: nothing changed on disk -> loads from .ctree and verifies clean. */
    close_state();
    open_state();
    treecache_request(root, false);
    TreeInfo info = { 0 };
    CHECK(wait_ready(root, true, 4500, true, &info));
    treecache_snap_release(info.snap);
    TreeStats st = treecache_stats();
    CHECK(st.disk_loads >= 1);
    CHECK(st.verify_clean >= 1);
    CHECK(st.full_scans == 0);

    /* Restart with offline changes: add, resize in-place, and delete while closed. */
    close_state();
    write_sized(L"tc_root\\alpha\\offline_new.dat", 700, 'n');
    write_sized(L"tc_root\\beta\\notes.txt", 1200, 'r');   /* +300 */
    wchar_t del[MAX_PATH * 2];
    fx_path(del, L"tc_root\\alpha\\photo.png");           /* -1000 */
    CHECK(DeleteFileW(del) != 0);
    /* Expected: 4500 + 700 + 300 - 1000 = 4500, files still 4. */

    open_state();
    treecache_request(root, false);
    CHECK(wait_ready(root, true, 4500, true, &info));
    CHECK(info.snap->total_files == 4);
    CHECK(treecache_find_rel(info.snap, L"alpha\\offline_new.dat", NULL) != TREE_NONE);
    CHECK(treecache_find_rel(info.snap, L"alpha\\photo.png", NULL) == TREE_NONE);
    uint32_t notes = treecache_find_rel(info.snap, L"beta\\notes.txt", NULL);
    CHECK(notes != TREE_NONE && info.snap->nodes[notes].size == 1200);
    treecache_snap_release(info.snap);
    st = treecache_stats();
    CHECK(st.disk_loads >= 1);
    CHECK(st.verify_dirty >= 1);
    CHECK(st.patch_scans >= 1);
}

#ifdef _WIN32
/* A patch must take the new attributes of a folder, not those of the cached tree. */
TEST(hidden_folder_in_patch) {
    fx_dir(L"tc_attr");
    fx_dir(L"tc_attr\\sub");
    write_sized(L"tc_attr\\sub\\a.bin", 100, 'a');
    wchar_t root[MAX_PATH * 2], sub[MAX_PATH * 2];
    fx_path(root, L"tc_attr");
    fx_path(sub, L"tc_attr\\sub");
    treecache_request(root, false);
    TreeInfo info = { 0 };
    CHECK(wait_ready(root, true, 100, true, &info));
    treecache_snap_release(info.snap);
    close_state();
    CHECK(SetFileAttributesW(sub, FILE_ATTRIBUTE_HIDDEN) != 0);
    write_sized(L"tc_attr\\b.bin", 50, 'b');
    open_state();
    treecache_request(root, false);
    CHECK(wait_ready(root, true, 150, true, &info));
    uint32_t n = treecache_find_rel(info.snap, L"sub", NULL);
    CHECK(n != TREE_NONE && (info.snap->nodes[n].flags & TNODE_HIDDEN));
    treecache_snap_release(info.snap);
}
#endif

TEST(empty_and_missing_and_replaced) {
    fx_dir(L"tc_empty");
    wchar_t empty[MAX_PATH * 2], missing[MAX_PATH * 2];
    fx_path(empty, L"tc_empty");
    fx_path(missing, L"tc_missing");

    treecache_request(empty, false);
    TreeInfo info = { 0 };
    CHECK(wait_ready(empty, true, 0, true, &info));
    CHECK(info.snap->total_files == 0 && info.snap->total_dirs == 0 && info.snap->total_bytes == 0);
    treecache_snap_release(info.snap);

    treecache_request(missing, false);
    CHECK(wait_failed(missing));

    /* Delete and recreate folder at same path with different contents while closed. */
    close_state();
    RemoveDirectoryW(empty);
    fx_dir(L"tc_empty");
    write_sized(L"tc_empty\\fresh.bin", 321, 'f');
    open_state();
    treecache_request(empty, false);
    CHECK(wait_ready(empty, true, 321, true, &info));
    CHECK(info.snap->total_files == 1);
    treecache_snap_release(info.snap);
}

int main(void) {
    fx_begin(L"treecache");
    open_state();
    RUN(scan_and_mem_hit);
    RUN(live_watch_incremental_updates);
    RUN(release_closes_the_watch);
    RUN(disk_cache_and_offline_changes);
#ifdef _WIN32
    RUN(hidden_folder_in_patch);
#endif
    RUN(empty_and_missing_and_replaced);
    treecache_clear_disk();
    close_state();
    fx_end();
    return TEST_EXIT();
}
