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

/* git-core and .cargo have files with many names: a click on one must not select, and Delete must not remove, the others. */
TEST(hard_links_have_their_own_ids) {
    wchar_t a[MAX_PATH * 2], b[MAX_PATH * 2];
    fx_dir(L"links");
    fx_file(L"links\\one.txt", "1");
    fx_path(a, L"links\\one.txt");
    fx_path(b, L"links\\two.txt");
    CHECK(CreateHardLinkW(b, a, NULL));
    uint64_t id[2] = { 0 };
    for (int round = 0; round < 2; round++) {
        FsListing *l = open_rel(L"links", FS_SORT_NAME, false, false);
        FsSnap s = wait_ready(l);
        CHECK(s.count == 2);
        if (s.count == 2) {
            uint64_t x = fs_at(l, &s, 0)->id, y = fs_at(l, &s, 1)->id;
            CHECK(x && y && x != y);
            CHECK(fs_at(l, &s, 0)->file == fs_at(l, &s, 1)->file);  /* saved data goes by the file */
            CHECK(!round || (x == id[0] && y == id[1]));           /* the same after a refresh */
            id[0] = x, id[1] = y;
        }
        fs_release(l);
    }
}

#ifdef _WIN32
TEST(a_share_has_one_form) {
    wchar_t p[MAX_PATH];
    CHECK(path_parent(L"\\\\nas\\media\\films", p, MAX_PATH));
    CHECK_WSTR(p, L"\\\\nas\\media");
    CHECK(path_is_root(p) && !path_parent(p, p, MAX_PATH));
    CHECK(path_normalize(p, MAX_PATH, L"\\\\nas\\media\\"));
    CHECK_WSTR(p, L"\\\\nas\\media");
    CHECK(path_normalize(p, MAX_PATH, L"C:\\"));
    CHECK_WSTR(p, L"C:\\");
}
#endif

/* The fast loops of util.c against plain ones, with random text of few letters, so that near matches are common. */
static unsigned seed = 7;
static int rnd(int n) { seed = seed * 1103515245u + 12345u; return (int)((seed >> 16) % (unsigned)n); }

TEST(fast_text_search_finds_what_a_plain_loop_finds) {
    static const char letters[] = "aAbB.zZ@[`{";
    int bad = 0, hits = 0;
    for (int round = 0; round < 60000; round++) {
        char a[80], b[80];
        wchar_t wa[80], wb[80], wl[80], ws[80];
        int n = rnd(60), m = 1 + rnd(round & 1 ? 3 : 20);
        for (int i = 0; i < n; i++) wa[i] = a[i] = letters[rnd(11)];
        for (int i = 0; i < m; i++) wb[i] = b[i] = letters[rnd(round & 2 ? 4 : 11)];
        if (n > m && rnd(2)) {                  /* a true match, at each place */
            int at = rnd(n - m + 1);
            for (int i = 0; i < m; i++) b[i] = a[at + i], wb[i] = wa[at + i];
        }
        wa[n] = a[n] = 0, wb[m] = b[m] = 0;
        bool plain = false;
        for (int i = 0; i + m <= n && !plain; i++) plain = _strnicmp(a + i, b, (size_t)m) == 0;
        hits += plain;
        if (u8_contains_ci(a, n, b, m) != plain) bad++;
        if (w_find(wa, n, wb, m) != wcsstr(wa, wb)) bad++;
        for (int i = 0; i < n; i++) ws[i] = wl[i] = rnd(40) ? wa[i] : (wchar_t)(0xC0 + rnd(20));
        ws[n] = wl[n] = 0;
        plat_lower(wl, n);
        for (int i = 0; i < n; i++) if (wl[i] != ((ws[i] >= 'A' && ws[i] <= 'Z') || ws[i] >= 0xC0 ? ws[i] + 32 : ws[i])) bad++;
    }
    CHECK(bad == 0);
    CHECK(hits > 10000);
}

/* Extensions that differ after 8 letters, or only in their case: the number that the sort compares first is the same for them. */
TEST(sort_by_type_with_long_extensions) {
    static const char *const ext[] = { "longextension2", "LONGEXTENSION1", "longextensio", "a", "B", "ab", "", "zz", "longextension1" };
    fx_dir(L"types");
    for (int i = 0; i < 90; i++) {
        wchar_t rel[80];
        swprintf(rel, 80, ext[i % 9][0] ? L"types\\f%d.%hs" : L"types\\f%d%hs", (i * 37) % 90, ext[i % 9]);
        fx_file(rel, "x");
    }
    fx_dir(L"types\\folder.zz");
    for (int desc = 0; desc < 2; desc++) {
        FsListing *l = open_rel(L"types", FS_SORT_TYPE, desc != 0, false);
        FsSnap s = wait_ready(l);
        CHECK(s.count == 91);
        CHECK(fs_is_dir(fs_at(l, &s, 0)));
        for (int i = 2; i < s.count; i++) {
            const FsEntry *a = fs_at(l, &s, i - 1), *b = fs_at(l, &s, i);
            int r = _stricmp(a->name + a->ext, b->name + b->ext);
            if (!r) r = strcmp((const char *)a->key, (const char *)b->key);
            CHECK(desc ? r > 0 : r < 0);
        }
        fs_release(l);
    }
}

/* All orders, both ways: each neighbour pair must be right by the full rule. Many items share their size, type and start of name. */
TEST(each_sort_order_follows_the_full_rule) {
    fx_dir(L"orders");
    for (int i = 0; i < 160; i++) {
        wchar_t rel[90];
        swprintf(rel, 90, L"orders\\%lssame start %d%ls", i % 3 ? L"a " : L"", (i * 61) % 160, i % 5 ? L".txt" : L".Jpeg");
        if (i % 11 == 0) fx_dir(rel);
        else fx_file(rel, i % 4 ? "12" : "1234567");
    }
    static const FsSort orders[] = { FS_SORT_NAME, FS_SORT_DATE, FS_SORT_SIZE, FS_SORT_TYPE, FS_SORT_RELEVANCE, FS_SORT_RATING };
    for (int k = 0; k < 2 * countof(orders); k++) {
        FsSort sort = orders[k / 2];
        bool desc = k & 1;
        FsListing *l = open_rel(L"orders", sort, desc, false);
        FsSnap s = wait_ready(l);
        CHECK(s.count == 160);
        int bad = 0;
        for (int i = 1; i < s.count; i++) {
            const FsEntry *a = fs_at(l, &s, i - 1), *b = fs_at(l, &s, i);
            if (fs_is_dir(a) != fs_is_dir(b)) { bad += !fs_is_dir(a); continue; }
            int64_t r = 0;
            if (sort == FS_SORT_DATE) r = (int64_t)(a->mtime - b->mtime);
            if (sort == FS_SORT_SIZE) r = (int64_t)(a->size - b->size);
            if (sort == FS_SORT_TYPE) r = _stricmp(a->name + a->ext, b->name + b->ext);
            if (!r) r = strcmp((const char *)a->key, (const char *)b->key);
            bad += desc ? r <= 0 : r >= 0;
        }
        CHECK(bad == 0);
        fs_release(l);
    }
}

/* The media tools are in the folder ffmpeg next to the program. A build from before has them next to the program itself. */
TEST(media_tools_come_from_their_folder_first) {
    static const wchar_t tool[] = L"ffprobe" PLAT_EXE, other[] = L"rg" PLAT_EXE;
    wchar_t dir[MAX_PATH * 2], in[MAX_PATH * 2], beside[MAX_PATH * 2], out[MAX_PATH * 2];
    fx_dir(L"tools");
    fx_dir(L"tools\\ffmpeg");
    fx_path(dir, L"tools");
    fx_path(in, L"tools\\ffmpeg\\ffprobe" PLAT_EXE);
    fx_path(beside, L"tools\\ffprobe" PLAT_EXE);
    CHECK(!fs_tool_beside(dir, tool, out, countof(out)));
    fx_file(L"tools\\ffmpeg\\ffprobe" PLAT_EXE, "1");
    fx_file(L"tools\\ffmpeg\\rg" PLAT_EXE, "1");
    fx_file(L"tools\\ffprobe" PLAT_EXE, "1");
    CHECK(fs_tool_beside(dir, tool, out, countof(out)) && !wcscmp(out, in));
    CHECK(!fs_tool_beside(dir, other, out, countof(out)));      /* only the media tools use the folder */
    CHECK(!fs_tool_beside(dir, tool, out, 5));                  /* no place for the path */
    DeleteFileW(in);
    CHECK(fs_tool_beside(dir, tool, out, countof(out)) && !wcscmp(out, beside));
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
    RUN(fast_text_search_finds_what_a_plain_loop_finds);
    RUN(identity_survives_rename);
    RUN(watch_reports_changes);
    RUN(release_while_loading_is_safe);
    RUN(hard_links_have_their_own_ids);
#ifdef _WIN32
    RUN(a_share_has_one_form);
#endif
    RUN(sort_by_type_with_long_extensions);
    RUN(each_sort_order_follows_the_full_rule);
    RUN(media_tools_come_from_their_folder_first);
    fx_end();
    return TEST_EXIT();
}
