/* Folder sizes (sizes.c) against a disposable fixture: totals, the saved cache, partial and empty folders, the
 * subtree watcher, a move between two folders, invalidation of ancestors, automatic calculation off, places,
 * a folder that is gone, a rename, distinct roots, the bounded queue and the display text.
 * Fixtures and the state database are only under fixture_root. */
#include "../src/words.h"
#include "test.h"
#include "sizes.h"
#include "db.h"
#include "ops.h"
#include "util.h"
#include <aclapi.h>
#include <stdlib.h>

static void wake(void) {}

/* Waits until no request waits or runs (and at least one revision passed after since), 10 s at most. */
static bool settle(uint64_t since) {
    for (int i = 0; i < 1000; i++) {
        if (sizes_revision() != since && sizes_pending() == 0) return true;
        Sleep(10);
    }
    return false;
}

static bool id_of(const wchar_t *rel, OpsId *id, wchar_t *path) {
    fx_path(path, rel);
    return ops_identity(path, id);
}

static SizeInfo calc(const wchar_t *rel) {
    wchar_t p[MAX_PATH * 2];
    OpsId id = { 0 };
    id_of(rel, &id, p);
    uint64_t r = sizes_revision();
    sizes_calculate((uint32_t)id.volume, id.file, p);
    settle(r);
    return sizes_get((uint32_t)id.volume, id.file);
}

static SizeInfo get(const wchar_t *rel) {
    wchar_t p[MAX_PATH * 2];
    OpsId id = { 0 };
    id_of(rel, &id, p);
    return sizes_get((uint32_t)id.volume, id.file);
}

static void open_state(void) {
    wchar_t dir[MAX_PATH * 2];
    fx_path(dir, L"state");
    CreateDirectoryW(dir, NULL);
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", dir);
    db_open();
    sizes_load(wake);
}

static void close_state(void) {
    sizes_free();
    db_close();
}

TEST(nested_total_and_cache) {
    fx_dir(L"nest");
    fx_dir(L"nest\\sub");
    fx_file(L"nest\\a.txt", "abc");
    fx_file(L"nest\\sub\\b.bin", "12345");
    SizeInfo s = calc(L"nest");
    CHECK(s.state == SIZE_COMPLETE && s.bytes == 8 && s.files == 2 && s.folders == 1 && !s.cached);
    close_state();
    open_state();
    s = get(L"nest");
    CHECK(s.state == SIZE_COMPLETE && s.bytes == 8 && s.cached);
    char cell[128];
    sizes_cell_text(&s, cell, sizeof cell);
    char want[32];
    fmt_size(want, sizeof want, 8);
    CHECK(!strcmp(cell, want));
}

TEST(empty_is_zero_kb) {
    fx_dir(L"empty");
    SizeInfo s = calc(L"empty");
    CHECK(s.state == SIZE_COMPLETE && s.bytes == 0);
    char cell[64];
    sizes_cell_text(&s, cell, sizeof cell);
    CHECK(!strcmp(cell, "0 KB"));
}

static bool deny(const wchar_t *path, bool on) {
    HANDLE tok;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return false;
    BYTE buf[256];
    DWORD n;
    bool ok = GetTokenInformation(tok, TokenUser, buf, sizeof buf, &n) != 0;
    CloseHandle(tok);
    if (!ok) return false;
    EXPLICIT_ACCESSW ea = { 0 };
    ea.grfAccessPermissions = FILE_LIST_DIRECTORY;
    ea.grfAccessMode = on ? DENY_ACCESS : REVOKE_ACCESS;
    ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    ea.Trustee.ptstrName = (LPWSTR)((TOKEN_USER *)buf)->User.Sid;
    PACL old = NULL, acl = NULL;
    PSECURITY_DESCRIPTOR sd = NULL;
    if (GetNamedSecurityInfoW(path, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, &old, NULL, &sd)) return false;
    ok = SetEntriesInAclW(1, &ea, old, &acl) == ERROR_SUCCESS &&
         SetNamedSecurityInfoW((LPWSTR)path, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, acl, NULL) ==
             ERROR_SUCCESS;
    LocalFree(acl);
    LocalFree(sd);
    return ok;
}

TEST(partial_never_zero) {
    fx_dir(L"part");
    fx_dir(L"part\\locked");
    fx_file(L"part\\x.bin", "1234");
    wchar_t locked[MAX_PATH * 2];
    fx_path(locked, L"part\\locked");
    if (!deny(locked, true)) { printf("  skipped: could not set a deny ACE\n"); return; }
    SizeInfo s = calc(L"part");
    deny(locked, false);
    CHECK(s.state == SIZE_PARTIAL && s.skipped == 1 && s.bytes == 4);
    char cell[128], size[32], want[128];
    sizes_cell_text(&s, cell, sizeof cell);
    fmt_size(size, sizeof size, 4);
    snprintf(want, sizeof want, "At least %s (1 folder skipped)", size);
    CHECK(!strcmp(cell, want));
}

TEST(watcher_marks_changed_child) {
    fx_dir(L"w");
    fx_dir(L"w\\a");
    fx_dir(L"w\\a\\deep");
    fx_dir(L"w\\b");
    fx_file(L"w\\a\\deep\\f.txt", "1");
    fx_file(L"w\\b\\g.txt", "1");
    calc(L"w");
    calc(L"w\\a");
    calc(L"w\\b");
    wchar_t w[MAX_PATH * 2];
    fx_path(w, L"w");
    sizes_watch(w);
    Sleep(300);
    fx_file(L"w\\a\\deep\\new.txt", "12345");
    bool stale = false;
    for (int i = 0; i < 300 && !stale; i++) {
        SizeInfo s = get(L"w\\a");
        stale = s.recalculating;
        Sleep(10);
    }
    CHECK(stale);
    CHECK(get(L"w").recalculating);              /* the watched folder is an ancestor */
    CHECK(!get(L"w\\b").recalculating);
    sizes_unwatch(w);
}

TEST(move_marks_both_parents) {
    fx_dir(L"m");
    fx_dir(L"m\\a");
    fx_dir(L"m\\b");
    fx_file(L"m\\a\\x.txt", "123");
    calc(L"m\\a");
    calc(L"m\\b");
    wchar_t m[MAX_PATH * 2], from[MAX_PATH * 2], to[MAX_PATH * 2];
    fx_path(m, L"m");
    fx_path(from, L"m\\a\\x.txt");
    fx_path(to, L"m\\b\\x.txt");
    sizes_watch(m);
    Sleep(300);
    CHECK(MoveFileExW(from, to, 0));
    bool both = false;
    for (int i = 0; i < 300 && !both; i++) {
        both = get(L"m\\a").recalculating && get(L"m\\b").recalculating;
        Sleep(10);
    }
    CHECK(both);
    sizes_unwatch(m);
}

TEST(invalidate_path_marks_ancestors) {
    fx_dir(L"i");
    fx_dir(L"i\\j");
    fx_dir(L"i\\j\\k");
    calc(L"i");
    calc(L"i\\j");
    calc(L"i\\j\\k");
    sizes_set_auto(false);
    wchar_t k[MAX_PATH * 2];
    fx_path(k, L"i\\j\\k");
    sizes_invalidate_path(k);
    CHECK(get(L"i").why == SIZE_WHY_CHANGED && get(L"i\\j").why == SIZE_WHY_CHANGED);
    CHECK(get(L"i\\j\\k").state == SIZE_NONE && get(L"i\\j\\k").why == SIZE_WHY_CHANGED);
    sizes_set_auto(true);
}

TEST(auto_off) {
    fx_dir(L"off");
    sizes_set_auto(false);
    wchar_t p[MAX_PATH * 2];
    OpsId id;
    id_of(L"off", &id, p);
    sizes_want((uint32_t)id.volume, id.file, p, SIZE_PLACE_LOCAL);
    CHECK(sizes_pending() == 0);
    SizeInfo s = sizes_get((uint32_t)id.volume, id.file);
    CHECK(s.state == SIZE_NONE && s.why == SIZE_WHY_AUTO_OFF);
    s = calc(L"off");                              /* Calculate now works with the setting off */
    CHECK(s.state == SIZE_COMPLETE && s.auto_off);
    sizes_set_auto(true);
}

#ifdef _WIN32
TEST(places) {
    uint64_t t = now_ms();
    CHECK(sizes_place(L"\\\\server\\share\\x") == SIZE_PLACE_ON_DEMAND);
    CHECK(sizes_place(L"\\\\?\\UNC\\server\\share\\x") == SIZE_PLACE_ON_DEMAND);
    CHECK(now_ms() - t < 50);
    CHECK(sizes_place(fixture_root) == SIZE_PLACE_LOCAL);
    sizes_want(1, 12345, L"\\\\server\\share\\y", SIZE_PLACE_ON_DEMAND);
    CHECK(sizes_pending() == 0);
    SizeInfo s = sizes_get(1, 12345);
    CHECK(s.state == SIZE_NONE && s.why == SIZE_WHY_ON_DEMAND);
}
#else
TEST(places) {
    CHECK(sizes_place(fixture_root) == SIZE_PLACE_LOCAL);
    CHECK(sizes_place(L"") == SIZE_PLACE_ON_DEMAND);
}
#endif

TEST(gone_folder) {
    fx_dir(L"gone");
    wchar_t p[MAX_PATH * 2];
    OpsId id;
    id_of(L"gone", &id, p);
    RemoveDirectoryW(p);
    uint64_t r = sizes_revision();
    sizes_calculate((uint32_t)id.volume, id.file, p);
    settle(r);
    SizeInfo s = sizes_get((uint32_t)id.volume, id.file);
    CHECK(s.state == SIZE_UNAVAILABLE && s.why == SIZE_WHY_GONE);
}

TEST(rename_keeps_total) {
    fx_dir(L"before");
    fx_file(L"before\\z.txt", "12");
    SizeInfo s = calc(L"before");
    CHECK(s.bytes == 2);
    wchar_t a[MAX_PATH * 2], b[MAX_PATH * 2];
    fx_path(a, L"before");
    fx_path(b, L"after");
    CHECK(MoveFileExW(a, b, 0));
    OpsId id;
    id_of(L"after", &id, b);
    sizes_want((uint32_t)id.volume, id.file, b, SIZE_PLACE_LOCAL);
    s = sizes_get((uint32_t)id.volume, id.file);
    CHECK(s.has_total && s.bytes == 2);
    SizeInfo by_path;
    CHECK(sizes_get_path(b, &by_path) && by_path.bytes == 2);
}

TEST(distinct_roots) {
    const wchar_t *p[] = { L"C:\\A", L"C:\\A\\B", L"C:\\A\\B\\c.txt", L"C:\\AB", L"C:\\A\\", L"C:\\A B" };
    bool keep[6];
    CHECK(sizes_distinct_roots(p, 6, keep) == 3);
    CHECK(keep[0] && !keep[1] && !keep[2] && keep[3] && !keep[4] && keep[5]);
}

TEST(queue_is_bounded) {
    for (int i = 0; i < 1000; i++) {
        wchar_t p[64];
        _snwprintf(p, 64, L"C:\\conqueror-test-missing-%d", i);
        sizes_want(7, 100000u + (unsigned)i, p, SIZE_PLACE_LOCAL);
    }
    CHECK(sizes_pending() <= 256 + 2);
    uint64_t t = now_ms();
    close_state();
    CHECK(now_ms() - t < 3000);
    open_state();
}

TEST(text) {
    SizeInfo s = { 0 };
    char out[1024];
    s.state = SIZE_CALCULATING;
    sizes_cell_text(&s, out, sizeof out);
    CHECK(!strcmp(out, "Calculating\xE2\x80\xA6"));
    sizes_spoken_text(&s, out, sizeof out);
    CHECK(!strcmp(out, "calculating size"));
    s.state = SIZE_UNAVAILABLE;
    s.why = SIZE_WHY_DENIED;
    sizes_cell_text(&s, out, sizeof out);
    CHECK(!strcmp(out, "Unavailable"));
    sizes_tooltip_text("Docs", &s, out, sizeof out);
    CHECK(!strcmp(out, "Docs\nSize unavailable\nYou don't have permission to read this folder. Ask for access, then "
                       "choose Calculate now."));
    s.state = SIZE_NONE;
    s.why = SIZE_WHY_ON_DEMAND;
    sizes_cell_text(&s, out, sizeof out);
    CHECK(!out[0]);
    sizes_spoken_text(&s, out, sizeof out);
    CHECK(!strcmp(out, "size not calculated"));
    s = (SizeInfo){ .state = SIZE_COMPLETE, .has_total = true, .bytes = 1234567, .files = 1, .folders = 2,
                    .duration_ms = 800, .cached = true };
    sizes_tooltip_text("Docs", &s, out, sizeof out);
    char size[32], want[1024];
    fmt_size(size, sizeof size, 1234567);
    snprintf(want, sizeof want, "Docs\n%s\nExact size: 1,234,567 bytes\n1 file, 2 folders\nCalculation time: 0.8 s\n"
             "Cached result. Choose Recalculate to update it.\nCounts every listed file inside; a file with several "
             "hard links counts once for each name. " W_LINK_FOLDERS " aren't followed or counted.", size);
    CHECK(!strcmp(out, want));
    s.recalculating = true;
    sizes_spoken_text(&s, out, sizeof out);
    snprintf(want, sizeof want, "size %s, recalculating", size);
    CHECK(!strcmp(out, want));
    s = (SizeInfo){ .state = SIZE_PARTIAL, .has_total = true, .bytes = 10, .skipped = 3 };
    sizes_spoken_text(&s, out, sizeof out);
    fmt_size(size, sizeof size, 10);
    snprintf(want, sizeof want, "at least %s, 3 folders skipped", size);
    CHECK(!strcmp(out, want));
}

int main(void) {
    fx_begin(L"sizes");
    open_state();
    RUN(nested_total_and_cache);
    RUN(empty_is_zero_kb);
    RUN(partial_never_zero);
    RUN(watcher_marks_changed_child);
    RUN(move_marks_both_parents);
    RUN(invalidate_path_marks_ancestors);
    RUN(auto_off);
    RUN(places);
    RUN(gone_folder);
    RUN(rename_keeps_total);
    RUN(distinct_roots);
    RUN(queue_is_bounded);
    RUN(text);
    close_state();
    fx_end();
    return TEST_EXIT();
}
