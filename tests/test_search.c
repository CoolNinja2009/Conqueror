/* Search queries and the search walker, against a disposable fixture: words,
 * phrases, exclusions, wildcards, paths, ext/size/date/kind filters, regular
 * expressions, syntax errors, ranking, hidden items, skipped folders,
 * cancellation and an invalid root. Content searches with ripgrep run when
 * rg.exe is found (CONQUEROR_RG, next to the test, or on PATH) and are
 * skipped otherwise. */
#include "test.h"
#include "fs.h"
#include "query.h"
#include "util.h"

#define DAY_FT 864000000000ull

static uint64_t now_ft(void) {
    FILETIME f;
    GetSystemTimeAsFileTime(&f);
    return (uint64_t)f.dwHighDateTime << 32 | f.dwLowDateTime;
}

/* Matches one made-up item against a query. */
static bool m(const char *query, const wchar_t *rel, uint32_t attrs, uint64_t size, uint64_t mtime, int *rank) {
    char err[200];
    Query *q = query_parse(query, now_ft(), err, sizeof err);
    if (!q) { printf("  (parse error for %s: %s)\n", query, err); return false; }
    const wchar_t *name = wcsrchr(rel, L'\\');
    name = name ? name + 1 : rel;
    QueryItem it = { name, (int)wcslen(name), rel, (int)wcslen(rel), attrs, size, mtime };
    bool r = query_match(q, &it, rank);
    query_free(q);
    return r;
}
static bool mf(const char *query, const wchar_t *rel) { return m(query, rel, 0, 100, now_ft(), NULL); }

static bool parse_fails(const char *query) {
    char err[200];
    Query *q = query_parse(query, now_ft(), err, sizeof err);
    query_free(q);
    return q == NULL && err[0];
}

TEST(words_phrases_and_exclusions) {
    CHECK(mf("report", L"Annual Report.pdf"));
    CHECK(mf("annual report", L"report for the annual meeting.pdf"));   /* every word, any order */
    CHECK(!mf("\"annual report\"", L"report for the annual meeting.pdf"));
    CHECK(mf("\"annual report\"", L"Annual Report 2026.pdf"));
    CHECK(!mf("report -draft", L"report draft.docx"));
    CHECK(mf("report -draft", L"report final.docx"));
    CHECK(mf("\xCE\xA9mega", L"\x03C9mega notes.txt"));               /* non-Latin, case-insensitive */
    char err[200];
    Query *q = query_parse("   ", now_ft(), err, sizeof err);
    CHECK(q && query_empty(q));
    query_free(q);
}

TEST(query_edge_cases) {
    /* Non-Latin names: Cyrillic folds case, CJK matches exactly. */
    CHECK(mf("\xD1\x84\xD0\xB0\xD0\xB9\xD0\xBB", L"\x0444\x0430\x0439\x043B.txt"));   /* файл */
    CHECK(mf("\xD1\x84\xD0\xB0\xD0\xB9\xD0\xBB", L"\x0424\x0410\x0419\x041B.TXT"));   /* upper case */
    CHECK(!mf("\xD1\x84\xD0\xB0\xD0\xB9\xD0\xBB", L"\x043E\x0442\x0447\x0451\x0442.txt"));
    CHECK(mf("\xE6\x9D\xB1\xE4\xBA\xAC", L"\x6771\x4EAC.txt"));                          /* CJK */
    CHECK(!mf("\xE6\x9D\xB1\xE4\xBA\xAC", L"\x4EAC\x6771.txt"));                         /* order matters */

    /* A name at the longest length Windows allows (255 characters). */
    static wchar_t longrel[260];
    for (int i = 0; i < 240; i++) longrel[i] = L'x';
    wcscpy(longrel + 240, L"needle.txt");
    CHECK(mf("needle", longrel));
    CHECK(mf("x*needle.txt", longrel));
    CHECK(mf("*.txt", longrel));

    /* Empty quotes make no term at all. */
    char err[200];
    Query *q = query_parse("\"\"", now_ft(), err, sizeof err);
    CHECK(q && query_empty(q));
    query_free(q);
    CHECK(mf("\"\"", L"anything.txt"));
    CHECK(mf("report \"\"", L"report.txt"));

    /* A lone '-' is plain text, not an exclusion marker. */
    CHECK(mf("-", L"my-file.txt"));
    CHECK(!mf("-", L"mydash.txt"));

    /* ext: with spaces: a space splits the term, and spaces inside quotes are dropped. */
    CHECK(parse_fails("ext: jpg"));
    CHECK(m("ext:\"foo bar\"", L"x.foobar", 0, 1, now_ft(), NULL));
    CHECK(!m("ext:\"foo bar\"", L"x.foo bar", 0, 1, now_ft(), NULL));

    /* size: with decimals. */
    CHECK(m("size:1.5mb", L"x.bin", 0, 1572864, now_ft(), NULL));
    CHECK(!m("size:1.5mb", L"x.bin", 0, 1572865, now_ft(), NULL));
    CHECK(m("size:>1.5mb", L"x.bin", 0, 1572865, now_ft(), NULL));
    CHECK(m("size:1.25kb", L"x.bin", 0, 1280, now_ft(), NULL));
}

TEST(wildcards_and_paths) {
    CHECK(mf("*.jpg", L"photos\\IMG_001.JPG"));
    CHECK(!mf("*.jpg", L"photos\\IMG_001.jpg.txt"));
    CHECK(mf("img_00?.*", L"IMG_007.png"));
    CHECK(mf("photos\\img", L"trip\\photos\\img_1.png"));               /* a separator matches the path */
    CHECK(mf("photos/img", L"trip\\photos\\img_1.png"));
    CHECK(!mf("photos\\img", L"trip\\img_1.png"));
    CHECK(mf("trip\\*\\*.png", L"trip\\photos\\a.png"));
    CHECK(!mf("\"img*\"", L"img_1.png"));                             /* quoted: '*' is literal, not a wildcard */
#ifdef _WIN32
    CHECK(mf("*.*", L"README"));                                      /* all names, as in Windows */
    CHECK(mf("src\\*.*", L"src\\Makefile"));
#endif
}

TEST(size_units_follow_the_list) {
    fmt_size_units(false);
    CHECK(m("size:>1gb", L"x.bin", 0, 1050000000, now_ft(), NULL));
    CHECK(m("size:1kb", L"x.bin", 0, 1000, now_ft(), NULL));
    fmt_size_units(true);
}

TEST(filters) {
    uint64_t now = now_ft();
    CHECK(m("ext:jpg;png", L"a.PNG", 0, 1, now, NULL));
    CHECK(m("ext:.jpg,png", L"a.jpg", 0, 1, now, NULL));
    CHECK(!m("ext:jpg", L"a.jpeg", 0, 1, now, NULL));
    CHECK(!m("ext:jpg", L"folder.jpg", FILE_ATTRIBUTE_DIRECTORY, 0, now, NULL));
    CHECK(!m("ext:jpg", L"jpg", 0, 1, now, NULL));
    CHECK(m("size:>10mb", L"big.iso", 0, 11ull << 20, now, NULL));
    CHECK(!m("size:>10mb", L"big.iso", 0, 10ull << 20, now, NULL));
    CHECK(m("size:>=10mb", L"big.iso", 0, 10ull << 20, now, NULL));
    CHECK(m("size:1kb..2kb", L"x.bin", 0, 2047, now, NULL));
    CHECK(!m("size:1kb..2kb", L"x.bin", 0, 4096, now, NULL));
    CHECK(m("size:empty", L"x.bin", 0, 0, now, NULL));
    CHECK(m("size:huge", L"x.bin", 0, 2ull << 30, now, NULL));
    CHECK(!m("size:<1kb", L"dir", FILE_ATTRIBUTE_DIRECTORY, 0, now, NULL));   /* sizes are for files */
    CHECK(m("date:today", L"x", 0, 1, now, NULL));
    CHECK(!m("date:today", L"x", 0, 1, now - 3 * DAY_FT, NULL));
    CHECK(m("date:week", L"x", 0, 1, now - 3 * DAY_FT, NULL));
    CHECK(!m("date:week", L"x", 0, 1, now - 9 * DAY_FT, NULL));
    CHECK(m("date:>2000-01-01", L"x", 0, 1, now, NULL));
    CHECK(!m("date:<2000", L"x", 0, 1, now, NULL));
    CHECK(m("date:2000..2100", L"x", 0, 1, now, NULL));
    CHECK(m("folder:", L"stuff", FILE_ATTRIBUTE_DIRECTORY, 0, now, NULL));
    CHECK(!m("folder:", L"stuff.txt", 0, 1, now, NULL));
    CHECK(m("file: stuff", L"stuff.txt", 0, 1, now, NULL));
    CHECK(m("kind:folder", L"src", FILE_ATTRIBUTE_DIRECTORY, 0, now, NULL));
    CHECK(m("-ext:tmp", L"keep.txt", 0, 1, now, NULL));
    CHECK(!m("-ext:tmp", L"junk.tmp", 0, 1, now, NULL));
    CHECK(mf("c:\\users", L"c:\\users"));                               /* an unknown key is plain text */
}

static int stars_asked;
static int fake_stars(const QueryItem *it) {   /* a.jpg has 4 stars, b.jpg none, all other files can't have a rating */
    stars_asked++;
    return it->name[0] == L'a' ? 4 : it->name[0] == L'b' ? 0 : -1;
}

TEST(ratings) {
    uint64_t now = now_ft();
    CHECK(!mf("rating:4", L"a.jpg"));                 /* nobody can tell the rating */
    query_stars = fake_stars;
    CHECK(mf("rating:4", L"a.jpg") && !mf("rating:3", L"a.jpg"));
    CHECK(mf("stars:>=4", L"a.jpg") && !mf("rating:>4", L"a.jpg"));
    CHECK(mf("rating:3..5", L"a.jpg") && !mf("rating:1..3", L"a.jpg"));
    CHECK(mf("rating:", L"a.jpg") && !mf("rating:", L"b.jpg"));       /* any rating */
    CHECK(mf("rating:none", L"b.jpg") && mf("rating:0", L"b.jpg") && !mf("rating:none", L"a.jpg"));
    CHECK(!mf("rating:none", L"notes.txt") && !mf("rating:<3", L"notes.txt"));
    CHECK(mf("-rating:>=4", L"b.jpg") && mf("-rating:>=4", L"notes.txt") && !mf("-rating:>=4", L"a.jpg"));
    CHECK(!m("rating:4", L"a", FILE_ATTRIBUTE_DIRECTORY, 0, now, NULL));
    CHECK(parse_fails("rating:6") && parse_fails("rating:good"));

    stars_asked = 0;
    CHECK(!mf("ext:png rating:4", L"a.jpg") && !mf("rating:4 beach", L"a.jpg"));
    CHECK(stars_asked == 0);                          /* a file that another term rejects is not read */

    char err[200];
    Query *q = query_parse("rating:>=4", now, err, sizeof err), *no = query_parse("-rating:>=4", now, err, sizeof err);
    Query *plain = query_parse("beach", now, err, sizeof err);
    CHECK(query_needs_stars(q) && query_needs_stars(no) && !query_needs_stars(plain));
    QueryItem it = { L"x.jpg", 5, L"x.jpg", 5, 0, 1, now };
    it.stars = 5 + 1;
    CHECK(query_match(q, &it, NULL) && !query_match(no, &it, NULL));   /* the caller knows it */
    it.stars = QUERY_STARS_UNKNOWN;
    CHECK(!query_match(q, &it, NULL) && !query_match(no, &it, NULL));  /* not read yet: it waits */
    CHECK(stars_asked == 0);
    query_free(q);
    query_free(no);
    query_free(plain);
    query_stars = NULL;
}

TEST(regular_expressions) {
    CHECK(mf("regex:^img_\\d+\\.jpg$", L"IMG_0042.jpg"));
    CHECK(!mf("regex:^img_\\d+\\.jpg$", L"IMG_0042.jpg.bak"));
    CHECK(!mf("regex:^img_\\d+\\.jpg$", L"my IMG_0042.jpg"));
    CHECK(mf("regex:[a-c]x+y?z", L"--bxxz--"));
    CHECK(!mf("regex:[^a-c]xz", L"bxz"));
    CHECK(mf("regex:\\.(png|jpg)$", L"x.png") == false);              /* groups are refused, so this can't match */
    CHECK(mf("regex:\\.png$|\\.jpg$", L"x.JPG"));
    CHECK(mf("re:\\s\\w", L"a b"));
    CHECK(!mf("re:\\S\\S\\S", L"a b"));
    CHECK(mf("regex:^\xD0\xA4", L"\x0424\x043E\x0442\x043E.jpg"));     /* a capital letter outside A-Z */
}

TEST(syntax_errors_are_reported) {
    CHECK(parse_fails("regex:(a|b)"));
    CHECK(parse_fails("regex:*a"));
    CHECK(parse_fails("regex:[abc"));
    CHECK(parse_fails("regex:a\\"));
    CHECK(parse_fails("regex:"));
    CHECK(parse_fails("size:lots"));
    CHECK(parse_fails("date:2026-02-30"));
    CHECK(parse_fails("date:tomorrowish"));
    CHECK(parse_fails("ext:"));
    CHECK(parse_fails("kind:pictures"));
}

TEST(ranking) {
    int r = -1;
    CHECK(m("notes", L"Notes", 0, 1, now_ft(), &r) && r == QUERY_RANK_EXACT);
    CHECK(m("notes", L"notes.txt", 0, 1, now_ft(), &r) && r == QUERY_RANK_EXACT);
    CHECK(m("notes", L"notes 2026.txt", 0, 1, now_ft(), &r) && r == QUERY_RANK_PREFIX);
    CHECK(m("notes", L"meeting notes.txt", 0, 1, now_ft(), &r) && r == QUERY_RANK_WORD);
    CHECK(m("notes", L"footnotes.txt", 0, 1, now_ft(), &r) && r == QUERY_RANK_OTHER);
}

/* ---- the walker -------------------------------------------------------------------------------------------- */

static volatile LONG wakes;
static void wake(void) { InterlockedIncrement(&wakes); }

static FsSnap wait_done(FsListing *l) {
    for (int i = 0; i < 1000; i++) {
        FsSnap s = fs_snap(l);
        if (s.status != FS_LOADING && (s.sorted || s.status != FS_READY)) return s;
        Sleep(5);
    }
    return fs_snap(l);
}

static FsListing *search(const wchar_t *root_rel, const char *query, bool hidden, FsSort sort) {
    wchar_t p[MAX_PATH * 2];
    if (root_rel) fx_path(p, root_rel); else wcscpy(p, fixture_root);
    char err[200];
    Query *q = query_parse(query, now_ft(), err, sizeof err);
    if (!q) return NULL;
    FsOptions o = { .hidden = hidden, .sort = sort, .wake = wake };
    return fs_search(p, q, &o);
}

static int find(FsListing *l, const FsSnap *s, const char *name, const char *dir) {
    for (int i = 0; i < s->count; i++) {
        const FsEntry *e = fs_at(l, s, i);
        if (!strcmp(e->name, name) && (!dir || !strcmp(e->dir, dir))) return i;
    }
    return -1;
}

TEST(walker_finds_nested_matches_with_their_folders) {
    FsListing *l = search(NULL, "notes", false, FS_SORT_RELEVANCE);
    FsSnap s = wait_done(l);
    CHECK(s.status == FS_READY);
    CHECK(s.count == 5);                                            /* the hidden one is left out */
    CHECK(find(l, &s, "notes.txt", "") >= 0);
    CHECK(find(l, &s, "notes.txt", "a\\b") >= 0);
    CHECK(find(l, &s, "notes", "a") >= 0);                         /* a folder matches too */
    CHECK(find(l, &s, "meeting notes.txt", "a\\b\\c") >= 0);
    CHECK(find(l, &s, "footnotes.md", "a") >= 0);
    /* relevance: exact names first (folders first among equals), "footnotes" last */
    CHECK(s.count == 5 && !strcmp(fs_at(l, &s, 0)->name, "notes") && fs_is_dir(fs_at(l, &s, 0)));
    CHECK(s.count == 5 && !strcmp(fs_at(l, &s, 4)->name, "footnotes.md"));
    /* identities differ for the same name in different folders */
    int i = find(l, &s, "notes.txt", ""), j = find(l, &s, "notes.txt", "a\\b");
    CHECK(i >= 0 && j >= 0 && fs_at(l, &s, i)->id != fs_at(l, &s, j)->id);
    /* explicit sort across all matches */
    fs_sort(l, FS_SORT_SIZE, true);
    s = wait_done(l);
    CHECK(s.sorted && !strcmp(fs_at(l, &s, 1)->name, "meeting notes.txt"));   /* after the folder, the biggest */
    FsSearchProgress p = fs_search_progress(l);
    CHECK(p.folders >= 5 && p.skipped == 0 && !p.truncated);
    fs_release(l);

    l = search(NULL, "notes", true, FS_SORT_RELEVANCE);
    s = wait_done(l);
    CHECK(s.count == 6);                                            /* with hidden */
    fs_release(l);
}

TEST(walker_filters_and_paths) {
    FsListing *l = search(NULL, "ext:md", false, FS_SORT_NAME);
    FsSnap s = wait_done(l);
    CHECK(s.count == 1 && find(l, &s, "footnotes.md", "a") >= 0);
    fs_release(l);
    l = search(NULL, "b\\c\\", false, FS_SORT_NAME);                /* everything in a\b\c */
    s = wait_done(l);
    CHECK(s.count == 2 && find(l, &s, "meeting notes.txt", "a\\b\\c") >= 0 && find(l, &s, "other.txt", NULL) >= 0);
    l = (fs_release(l), search(NULL, "c\\meet", false, FS_SORT_NAME));
    s = wait_done(l);
    CHECK(s.count == 1 && find(l, &s, "meeting notes.txt", "a\\b\\c") >= 0);
    fs_release(l);
    l = search(L"a\\b", "notes", false, FS_SORT_NAME);              /* a narrower root */
    s = wait_done(l);
    CHECK(s.count == 2 && find(l, &s, "notes.txt", "") >= 0 && find(l, &s, "meeting notes.txt", "c") >= 0);
    fs_release(l);
    l = search(L"empty", "x", false, FS_SORT_NAME);
    s = wait_done(l);
    CHECK(s.status == FS_READY && s.count == 0);
    fs_release(l);
}

TEST(walker_invalid_roots_fail) {
    FsListing *l = search(L"missing", "x", false, FS_SORT_NAME);
    FsSnap s = wait_done(l);
    CHECK(s.status == FS_NOT_FOUND);
    fs_release(l);
    l = search(L"notes.txt", "x", false, FS_SORT_NAME);             /* a file */
    s = wait_done(l);
    CHECK(s.status == FS_NOT_FOUND);
    fs_release(l);
}

TEST(walker_cancels_promptly) {
    /* a wide tree, released while it's still walking */
    for (int i = 0; i < 300; i++) {
        wchar_t d[64];
        _snwprintf(d, 64, L"wide\\d%03d", i);
        fx_dir(d);
        _snwprintf(d, 64, L"wide\\d%03d\\file.txt", i);
        fx_file(d, "x");
    }
    FsListing *l = search(L"wide", "file", false, FS_SORT_NAME);
    Sleep(1);
    uint64_t t0 = GetTickCount64();
    fs_release(l);
    CHECK(GetTickCount64() - t0 < 100);
    l = search(L"wide", "file", false, FS_SORT_NAME);
    FsSnap s = wait_done(l);
    CHECK(s.count == 300);
    fs_release(l);
}

#ifdef _WIN32
#define HIDDEN_NAME "secret.txt"
#else
#define HIDDEN_NAME ".secret.txt"
#endif

/* ---- content search (ripgrep) ----------------------------------------------------------------------------- */

static wchar_t rg[32768];
#ifdef _WIN32
#define CLOUD_FILES 1
#else
#define CLOUD_FILES 0      /* no attribute for files that are only online */
#endif

static void fx_bytes(const wchar_t *rel, const void *data, DWORD n) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    HANDLE h = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD w;
    WriteFile(h, data, n, &w, NULL);
    CloseHandle(h);
}

static FsListing *grep(const char *pattern, bool regex, bool hidden) {
    FsOptions o = { .hidden = hidden, .sort = FS_SORT_NAME, .wake = wake };
    return fs_content_search(fixture_root, pattern, regex, rg, &o);
}

TEST(content_finds_lines_with_snippets) {
    FsListing *l = grep("budget", false, false);
    FsSnap s = wait_done(l);
    CHECK(s.status == FS_READY);
    CHECK(s.count == 3);    /* not the hidden file, the binary or the file without it */
    int i = find(l, &s, "plan.txt", "");
    CHECK(i >= 0);
    if (i >= 0) {
        const FsEntry *e = fs_at(l, &s, i);
        CHECK(e->line == 2 && e->hits == 2);
        CHECK(e->snippet && !strcmp(e->snippet, "the Budget for 2027"));   /* leading spaces trimmed */
        CHECK(e->snippet && e->hit == 4 && e->hit_len == 6);
        CHECK(e->size == 53 && !fs_is_dir(e));
    }
    i = find(l, &s, "deep.md", "x\\y");
    CHECK(i >= 0 && fs_at(l, &s, i)->line == 1);
    i = find(l, &s, "[x] #1 !.txt", "x");   /* glob characters in a name */
    CHECK(i >= 0);
    CHECK(find(l, &s, "secret.txt", NULL) < 0 && find(l, &s, "blob.bin", NULL) < 0);
    FsSearchProgress p = fs_search_progress(l);
    CHECK(!p.error[0] && p.cloud == CLOUD_FILES);   /* offline.txt, an online-only file */
    fs_release(l);

    l = grep("budget", false, true);   /* with hidden items */
    s = wait_done(l);
    CHECK(s.count == 4 && find(l, &s, HIDDEN_NAME, "") >= 0);
    fs_release(l);

    l = grep("caf\xC3\xA9", false, false);   /* UTF-16 with a BOM, found through its text */
    s = wait_done(l);
    CHECK(s.count == 1 && find(l, &s, "utf16.txt", "") >= 0);
    fs_release(l);

    l = grep("nothing here at all", false, false);
    s = wait_done(l);
    p = fs_search_progress(l);
    CHECK(s.status == FS_READY && s.count == 0 && !p.error[0]);
    fs_release(l);
}

/* An online-only file (FILE_ATTRIBUTE_OFFLINE stands in for a cloud placeholder) is counted and left out, unless
 * the search was told to include it after asking. */
#ifdef _WIN32
TEST(content_online_only_files_only_when_asked) {
    FsListing *l = grep("cloudword", false, false);
    FsSnap s = wait_done(l);
    FsSearchProgress p = fs_search_progress(l);
    CHECK(s.status == FS_READY && s.count == 0 && p.cloud == 1);
    fs_release(l);

    FsOptions o = { .sort = FS_SORT_NAME, .wake = wake, .include_cloud = true };
    l = fs_content_search(fixture_root, "cloudword", false, rg, &o);
    s = wait_done(l);
    p = fs_search_progress(l);
    CHECK(s.status == FS_READY && s.count == 1 && p.cloud == 0 && find(l, &s, "offline.txt", "") >= 0);
    fs_release(l);
}
#endif

TEST(content_long_lines_are_cut_around_the_match) {
    FsListing *l = grep("needle", false, false);
    FsSnap s = wait_done(l);
    int i = find(l, &s, "long.txt", "");
    CHECK(i >= 0);
    if (i >= 0) {
        const FsEntry *e = fs_at(l, &s, i);
        CHECK(e->snippet && !strncmp(e->snippet, "\xE2\x80\xA6", 3));           /* starts with an ellipsis */
        CHECK(e->snippet && !strncmp(e->snippet + e->hit, "needle", 6) && e->hit_len == 6);
        CHECK(e->snippet && strlen(e->snippet) <= 403);
    }
    fs_release(l);
}

/* A file in an old code page: rg gives its bytes, and each bad byte becomes three in the snippet. */
TEST(content_in_an_old_code_page) {
    fx_bytes(L"ansi.txt", "\xE9\xE8\xFC codepage here\n", 18);
    char line[420];
    memset(line, 0xE0, 400);
    memcpy(line + 400, " longcodepage\n", 14);
    fx_bytes(L"cyrillic.txt", line, 414);
    FsListing *l = grep("codepage", false, false);
    FsSnap s = wait_done(l);
    static const char *const names[] = { "ansi.txt", "cyrillic.txt" };
    CHECK(s.count == 2);
    for (int k = 0; k < 2; k++) {
        int i = find(l, &s, names[k], "");
        CHECK(i >= 0);
        if (i < 0) continue;
        const FsEntry *e = fs_at(l, &s, i);
        CHECK(e->snippet && e->hit_len == 8 && strlen(e->snippet) > e->hit && !strncmp(e->snippet + e->hit, "codepage", 8));
    }
    fs_release(l);
}

TEST(content_regex_and_its_errors) {
    FsListing *l = grep("bud[a-z]+t\\s+for", true, false);      /* a regex */
    FsSnap s = wait_done(l);
    CHECK(s.count == 1 && find(l, &s, "plan.txt", "") >= 0);
    fs_release(l);
    l = grep("(unclosed", true, false);
    s = wait_done(l);
    FsSearchProgress p = fs_search_progress(l);
    CHECK(s.count == 0 && p.error[0]);
    printf("  regex error reads: %s\n", p.error);
    fs_release(l);
    l = grep("(unclosed", false, false);   /* the same text as plain text is fine */
    s = wait_done(l);
    p = fs_search_progress(l);
    CHECK(s.count == 1 && !p.error[0]);
    fs_release(l);
    l = grep("-v", false, false);   /* a pattern that looks like a flag */
    s = wait_done(l);
    CHECK(s.count == 1 && find(l, &s, "flag.txt", "") >= 0);
    fs_release(l);
    l = grep("lines;$", true, false);   /* $ before \r\n */
    s = wait_done(l);
    CHECK(s.count == 1 && find(l, &s, "crlf.txt", "") >= 0);
    fs_release(l);
    l = grep("lines;\\r", true, false);   /* a regex for \r itself */
    s = wait_done(l);
    CHECK(s.count == 1 && find(l, &s, "crlf.txt", "") >= 0);
    fs_release(l);
}

TEST(content_cancels_promptly) {
    FsListing *l = grep("zzz", false, false);
    Sleep(30);   /* rg is running by now */
    uint64_t t0 = GetTickCount64();
    fs_release(l);
    CHECK(GetTickCount64() - t0 < 100);
}

int main(void) {
    SetConsoleOutputCP(CP_UTF8);
    fmt_size_units(true);   /* the size cases below use 1,024 */
    RUN(size_units_follow_the_list);
    RUN(words_phrases_and_exclusions);
    RUN(query_edge_cases);
    RUN(wildcards_and_paths);
    RUN(filters);
    RUN(ratings);
    RUN(regular_expressions);
    RUN(syntax_errors_are_reported);
    RUN(ranking);

    fx_begin(L"search");
    fx_dir(L"empty");
    fx_dir(L"a");
    fx_dir(L"a\\notes");
    fx_dir(L"a\\b");
    fx_dir(L"a\\b\\c");
    fx_dir(L"wide");
    fx_file(L"notes.txt", "1");
    fx_file(L"a\\footnotes.md", "12");
    fx_file(L"a\\b\\notes.txt", "123");
    fx_file(L"a\\b\\c\\meeting notes.txt", "1234567890");
    fx_file(L"a\\b\\c\\other.txt", "1");
    fx_file(L"a\\" FX_DOT L"hidden notes.txt", "1");
    {
        wchar_t p[MAX_PATH * 2];
        fx_path(p, L"a\\" FX_DOT L"hidden notes.txt");
        SetFileAttributesW(p, FILE_ATTRIBUTE_HIDDEN);
    }
    RUN(walker_finds_nested_matches_with_their_folders);
    RUN(walker_filters_and_paths);
    RUN(walker_invalid_roots_fail);
    RUN(walker_cancels_promptly);
    fx_end();

    if (!fs_find_rg(rg, countof(rg))) {
        printf("content search: skipped, no rg.exe (set CONQUEROR_RG)\n");
        return TEST_EXIT();
    }
    fx_begin(L"content");
    fx_dir(L"x");
    fx_dir(L"x\\y");
    fx_file(L"plan.txt", "intro\n    the Budget for 2027\nbudget again\n(unclosed\n");
    fx_file(L"x\\y\\deep.md", "budget: deep\n");
    fx_file(L"x\\[x] #1 !.txt", "a budget line\n");
    fx_file(L"none.txt", "nothing to see\n");
    fx_file(L"flag.txt", "use -v for more\n");
    fx_bytes(L"crlf.txt", "windows lines;\r\n", 16);
    fx_file(FX_DOT L"secret.txt", "budget hidden\n");
    {
        wchar_t p[MAX_PATH * 2];
        fx_path(p, FX_DOT L"secret.txt");
        SetFileAttributesW(p, FILE_ATTRIBUTE_HIDDEN);
    }
    fx_bytes(L"blob.bin", "budget\0\0\0binary", 16);
    fx_file(L"offline.txt", "cloudword here\n");
    {
        wchar_t p[MAX_PATH * 2];
        fx_path(p, L"offline.txt");
        SetFileAttributesW(p, FILE_ATTRIBUTE_OFFLINE);
    }
    fx_bytes(L"utf16.txt", "\xFF\xFE" "c\0a\0f\0\xE9\0", 10);
    {
        static char longline[3000];
        memset(longline, 'a', sizeof longline - 1);
        memcpy(longline + 2000, " needle ", 8);
        fx_file(L"long.txt", longline);
    }
    RUN(content_finds_lines_with_snippets);
#ifdef _WIN32
    RUN(content_online_only_files_only_when_asked);
#endif
    RUN(content_long_lines_are_cut_around_the_match);
    RUN(content_in_an_old_code_page);
        RUN(content_regex_and_its_errors);
    {
        /* enough for rg to still be busy when it's released */
        static char big[1 << 20];
        memset(big, 'q', sizeof big - 1);
        for (int i = 0; i < 40; i++) {
            wchar_t d[64];
            _snwprintf(d, 64, L"big%02d.txt", i);
            fx_file(d, big);
        }
    }
    RUN(content_cancels_promptly);
    fx_end();
    return TEST_EXIT();
}
