/* The editor's regular expressions, folder search and folder replace (src/ed/edsearch.c): literal queries, case,
 * whole word, UTF-8, groups, empty matches, a pattern that is not valid, a slow pattern that stops at a limit, the
 * counts of a folder search over a tree with hidden, binary, large and junction items, cancel, and a folder
 * replace that keeps all other bytes and skips changed and open files.
 *
 * Fixtures only under %TEMP%\Conqueror-edsearch-<pid>. */
#include "test.h"
#include "edsearch.h"

#include <stdlib.h>

static bool write_bytes(const wchar_t *rel, const void *data, size_t n) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    HANDLE h = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD w = 0;
    BOOL ok = n == 0 || WriteFile(h, data, (DWORD)n, &w, NULL);
    CloseHandle(h);
    return ok && w == n;
}

static bool same_bytes(const wchar_t *rel, const void *data, size_t n) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    HANDLE h = CreateFileW(p, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    char *b = malloc(n + 16);
    DWORD got = 0;
    BOOL ok = ReadFile(h, b, (DWORD)(n + 16), &got, NULL);
    CloseHandle(h);
    bool same = ok && got == n && !memcmp(b, data, n);
    if (!same) printf("  got %lu bytes: \"%.*s\"\n", got, (int)got, b);
    free(b);
    return same;
}

static bool match(const char *query, int flags, const char *s, int from, int *start, int *end) {
    char err[256];
    EdRegex *re = edregex_compile(query, flags, err, (int)sizeof err);
    if (!re) { printf("  \"%s\": %s\n", query, err); return false; }
    bool m = edregex_match(re, s, (int)strlen(s), from, start, end);
    edregex_free(re);
    return m;
}

/* ---- regular expressions --------------------------------------------------------------------------------------- */

TEST(literal_queries) {
    int a, b;
    CHECK(match(".*+?()[]\\E", 0, "a .*+?()[]\\E b", 0, &a, &b) && a == 2 && b == 12);
    CHECK(!match(".*", 0, "abc", 0, &a, &b));
    CHECK(match("\\Q", 0, "x\\Qy", 0, &a, &b) && a == 1 && b == 3);
    CHECK(match("$1", 0, "cost $1", 0, &a, &b) && a == 5 && b == 7);
    CHECK(match("ABC", 0, "xabc", 0, &a, &b) && a == 1 && b == 4);       /* case ignored */
    CHECK(!match("ABC", ED_FIND_CASE, "xabc", 0, &a, &b));
    CHECK(match("ABC", ED_FIND_CASE, "abcABC", 0, &a, &b) && a == 3);
    CHECK(match("cat", ED_FIND_WORD, "concat cat", 0, &a, &b) && a == 7 && b == 10);
    CHECK(!match("cat", ED_FIND_WORD, "concat", 0, &a, &b));
    CHECK(match("abc", 0, "abc abc", 1, &a, &b) && a == 4);             /* from */
}

TEST(utf8_text) {
    int a, b;
    /* "Äpfel und äpfel": the word query in the other case matches at 0; Ä is 2 bytes */
    CHECK(match("\xC3\xA4pfel", ED_FIND_WORD, "\xC3\x84pfel und \xC3\xA4pfel", 0, &a, &b) && a == 0 && b == 6);
    CHECK(match("\xC3\xA4pfel", ED_FIND_WORD | ED_FIND_CASE, "\xC3\x84pfel und \xC3\xA4pfel", 0, &a, &b) && a == 11);
    CHECK(match("\xC3\xA9+", ED_FIND_REGEX, "caf\xC3\xA9\xC3\xA9\xC3\xA9", 0, &a, &b) && a == 3 && b == 9);
    CHECK(match("\\w+", ED_FIND_REGEX, "\xE6\x97\xA5\xE6\x9C\xAC text", 0, &a, &b) && a == 0 && b == 6);
    /* bad UTF-8 in the text does not stop the search */
    CHECK(match("ok", 0, "\xC3\x28 ok", 0, &a, &b) && a == 3);
}

TEST(groups_in_replacement) {
    char err[256], out[64];
    EdRegex *re = edregex_compile("(\\w+)@(\\w+)", ED_FIND_REGEX, err, (int)sizeof err);
    CHECK(re != NULL);
    const char *s = "mail me@host now";
    int a, b;
    CHECK(edregex_match(re, s, (int)strlen(s), 0, &a, &b) && a == 5 && b == 12);
    int n = edregex_substitute(re, s, (int)strlen(s), a, "$2 at $1", out, (int)sizeof out);
    CHECK(n == 10 && !memcmp(out, "host at me", 10));
    /* too small: the needed room comes back, and a call with that room works */
    n = edregex_substitute(re, s, (int)strlen(s), a, "$2 at $1", out, 4);
    CHECK(n > 4);
    int m = edregex_substitute(re, s, (int)strlen(s), a, "$2 at $1", out, n);
    CHECK(m == 10 && !memcmp(out, "host at me", 10));
    CHECK(edregex_substitute(re, s, (int)strlen(s), 0, "x", out, (int)sizeof out) == -1);   /* no match at 0 */
    edregex_free(re);
    re = edregex_compile("(?<user>\\w+)@", ED_FIND_REGEX, err, (int)sizeof err);
    CHECK(re != NULL);
    n = edregex_substitute(re, "me@host", 7, 0, "<${user}>", out, (int)sizeof out);
    CHECK(n == 4 && !memcmp(out, "<me>", 4));
    edregex_free(re);
    /* Without ED_FIND_REGEX the replacement is literal text: "$" and the backslash are not special. */
    re = edregex_compile("a", 0, err, (int)sizeof err);
    CHECK(re != NULL);
    n = edregex_substitute(re, "a", 1, 0, "$$5", out, (int)sizeof out);
    CHECK(n == 3 && !memcmp(out, "$$5", 3));
    n = edregex_substitute(re, "a", 1, 0, "C:\\Users\\new $1 ${x} $x", out, (int)sizeof out);
    CHECK(n == 23 && !memcmp(out, "C:\\Users\\new $1 ${x} $x", 23));
    /* too small: the needed room (with the 0 byte) comes back, and a call with that room works */
    n = edregex_substitute(re, "a", 1, 0, "C:\\Users\\new", out, 4);
    CHECK(n == 13);
    CHECK(edregex_substitute(re, "a", 1, 0, "C:\\Users\\new", out, n) == 12 && !memcmp(out, "C:\\Users\\new", 12));
    CHECK(edregex_substitute(re, "ba", 2, 0, "x", out, (int)sizeof out) == -1);   /* no match at 0 */
    edregex_free(re);
}

TEST(empty_matches) {
    int a, b;
    CHECK(!match("x*", ED_FIND_REGEX, "abc", 0, &a, &b));
    CHECK(!match("^", ED_FIND_REGEX, "abc", 0, &a, &b));
    CHECK(!match("\\b", ED_FIND_REGEX, "abc", 0, &a, &b));
    CHECK(match("a*", ED_FIND_REGEX, "baa", 0, &a, &b) && a == 1 && b == 3);
    CHECK(!match("x*", ED_FIND_REGEX, "", 0, &a, &b));
    CHECK(!match("", 0, "abc", 0, &a, &b));
}

TEST(invalid_pattern) {
    char err[256] = "";
    EdRegex *re = edregex_compile("(abc", ED_FIND_REGEX, err, (int)sizeof err);
    CHECK(re == NULL && strstr(err, "missing") != NULL);
    printf("  message: %s\n", err);
    re = edregex_compile("a{2,1}", ED_FIND_REGEX, err, (int)sizeof err);
    CHECK(re == NULL && err[0]);
    re = edregex_compile("(abc", 0, err, (int)sizeof err);   /* literal: valid */
    CHECK(re != NULL);
    edregex_free(re);
    char longq[300];
    memset(longq, 'a', 299);
    longq[299] = 0;
    re = edregex_compile(longq, 0, err, (int)sizeof err);
    CHECK(re == NULL && err[0]);
    char deep[600] = "";
    for (int i = 0; i < 260; i++) strcat(deep, "(");
    strcat(deep, "a");
    for (int i = 0; i < 260; i++) strcat(deep, ")");
    re = edregex_compile(deep, ED_FIND_REGEX, err, (int)sizeof err);
    CHECK(re == NULL);   /* longer than 255 bytes, and deeper than 250 */
    char nest[256] = "";
    for (int i = 0; i < 120; i++) strcat(nest, "(");
    for (int i = 0; i < 120; i++) strcat(nest, ")");
    re = edregex_compile(nest, ED_FIND_REGEX, err, (int)sizeof err);
    CHECK(re != NULL);
    edregex_free(re);
}

TEST(slow_pattern_stops) {
    char *s = malloc(5002);
    memset(s, 'a', 5000);
    s[5000] = 'b';
    s[5001] = 0;
    char err[256];
    EdRegex *re = edregex_compile("(a+)+$", ED_FIND_REGEX, err, (int)sizeof err);
    CHECK(re != NULL);
    LARGE_INTEGER f, t0, t1;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    int a, b;
    bool m = edregex_match(re, s, 5001, 0, &a, &b);
    QueryPerformanceCounter(&t1);
    double ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)f.QuadPart;
    printf("  (a+)+$ ended after %.1f ms\n", ms);
    CHECK(!m && edregex_stopped(re) && !edregex_too_slow(re));
    CHECK(ms < 1000.0);
    edregex_clear_stopped(re);
    CHECK(!edregex_stopped(re));
    edregex_free(re);
    /* the time limit */
    re = edregex_compile("a", 0, err, (int)sizeof err);
    edregex_time_limit(re, 1);
    Sleep(5);
    CHECK(!edregex_match(re, "a", 1, 0, &a, &b) && edregex_stopped(re) && edregex_too_slow(re));
    edregex_time_limit(re, 0);
    edregex_clear_stopped(re);
    CHECK(edregex_match(re, "a", 1, 0, &a, &b));
    edregex_free(re);
    free(s);
}

/* ---- folder search --------------------------------------------------------------------------------------------- */

static bool make_junction(const wchar_t *link_rel, const wchar_t *target_rel) {
    wchar_t link[MAX_PATH * 2], target[MAX_PATH * 2], cmd[MAX_PATH * 8];
    fx_path(link, link_rel);
    fx_path(target, target_rel);
    _snwprintf(cmd, (MAX_PATH * 8), L"cmd.exe /d /c mklink /J \"%ls\" \"%ls\" >nul 2>nul", link, target);
    return _wsystem(cmd) == 0;
}

static volatile LONG wakes;
static void on_wake(void *user) { (void)user; InterlockedIncrement(&wakes); }

TEST(folder_search_counts) {
    fx_dir(L"tree");
    fx_dir(L"tree\\sub");
    fx_dir(L"tree\\sub\\deep");
    CHECK(write_bytes(L"tree\\a.txt", "hello world\nsay hello\n", 22));
    CHECK(write_bytes(L"tree\\sub\\b.txt", "Hello there\n", 12));
    CHECK(write_bytes(L"tree\\sub\\deep\\c.md", "nothing\nhello\r\nhello hello\r\n", 28));
    CHECK(write_bytes(L"tree\\empty.txt", "", 0));
    CHECK(write_bytes(L"tree\\bom.txt", "\xEF\xBB\xBF" "hello\n", 9));
    CHECK(write_bytes(L"tree\\hidden.txt", "hello\n", 6));
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"tree\\hidden.txt");
    SetFileAttributesW(p, FILE_ATTRIBUTE_HIDDEN);
    CHECK(write_bytes(L"tree\\bin.dat", "hello\0world", 11));
    CHECK(write_bytes(L"tree\\bad.txt", "hello \xC3\x28\n", 9));
    fx_path(p, L"tree\\large.txt");
    HANDLE h = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    LARGE_INTEGER size;
    size.QuadPart = 17LL * 1024 * 1024;
    CHECK(h != INVALID_HANDLE_VALUE && SetFilePointerEx(h, size, NULL, FILE_BEGIN) && SetEndOfFile(h));
    CloseHandle(h);
    CHECK(make_junction(L"tree\\jn", L"tree\\sub"));

    fx_path(p, L"tree");
    EdFindSpec spec = { p, "hello", 0, false };
    char err[256];
    wakes = 0;
    EdFind *f = edfind_start(&spec, on_wake, NULL, err, (int)sizeof err);
    CHECK(f != NULL);
    if (!f) return;
    CHECK(edfind_wait(f, 20000));
    EdFindProgress pr;
    edfind_progress(f, &pr);
    printf("  files %d, with matches %d, matches %d, skipped %d (hidden %d, binary %d, encoding %d, large %d, "
           "links %d, online %d, error %d)\n", pr.files, pr.files_with_matches, pr.matches, pr.skipped,
           pr.skipped_hidden, pr.skipped_binary, pr.skipped_encoding, pr.skipped_large, pr.skipped_links,
           pr.skipped_online, pr.skipped_error);
    CHECK(pr.done && !pr.cancelled && !pr.limit);
    CHECK(pr.files == 5 && pr.files_with_matches == 4 && pr.matches == 7);
    CHECK(pr.skipped == 5 && pr.skipped_hidden == 1 && pr.skipped_binary == 1 && pr.skipped_encoding == 1 &&
          pr.skipped_large == 1 && pr.skipped_links == 1 && pr.skipped_online == 0 && pr.skipped_error == 0);
    CHECK(wakes >= 1);
    /* the matches of c.md */
    bool seen_c = false;
    for (int i = 0; i < pr.files_with_matches; i++) {
        const EdFindFile *file = edfind_file(f, i);
        CHECK(file != NULL);
        if (!file) continue;
        const wchar_t *leaf = wcsrchr(file->path, L'\\');
        if (leaf && !wcscmp(leaf + 1, L"c.md")) {
            seen_c = true;
            CHECK(file->count == 3 && file->size == 28);
            const EdFindMatch *m0 = edfind_match(f, file->first);
            const EdFindMatch *m2 = edfind_match(f, file->first + 2);
            CHECK(m0 && m0->line == 1 && m0->col == 0 && m0->len == 5 && m0->text_len == 5);
            CHECK(m2 && m2->line == 2 && m2->col == 6 && m2->len == 5 && m2->text_col == 0 &&
                  m2->text_len == 11 && !memcmp(m2->text, "hello hello", 11));
        }
        if (leaf && !wcscmp(leaf + 1, L"bom.txt")) {
            const EdFindMatch *m = edfind_match(f, file->first);
            CHECK(m && m->line == 0 && m->col == 0);
        }
    }
    CHECK(seen_c);
    CHECK(edfind_file(f, pr.files_with_matches) == NULL && edfind_match(f, pr.matches) == NULL);
    edfind_free(f);

    /* With hidden items shown, the hidden file counts. */
    spec.show_hidden = true;
    f = edfind_start(&spec, NULL, NULL, err, (int)sizeof err);
    CHECK(f && edfind_wait(f, 20000));
    if (f) {
        edfind_progress(f, &pr);
        CHECK(pr.files == 6 && pr.matches == 8 && pr.skipped == 4 && pr.skipped_hidden == 0);
    }
    edfind_free(f);

    /* An invalid pattern does not start. */
    spec.query = "(x";
    spec.flags = ED_FIND_REGEX;
    CHECK(edfind_start(&spec, NULL, NULL, err, (int)sizeof err) == NULL && err[0]);

    fx_path(p, L"tree\\jn");
    RemoveDirectoryW(p);
}

TEST(folder_search_cancel) {
    fx_dir(L"slow");
    char *line = malloc(1101);
    memset(line, 'a', 1100);
    line[1100] = '\n';
    for (int i = 0; i < 20; i++) {
        wchar_t rel[64];
        _snwprintf(rel, 64, L"slow\\f%02d.txt", i);
        wchar_t p[MAX_PATH * 2];
        fx_path(p, rel);
        HANDLE h = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        DWORD w;
        for (int k = 0; k < 100; k++) WriteFile(h, line, 1101, &w, NULL);
        CloseHandle(h);
    }
    free(line);
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"slow");
    EdFindSpec spec = { p, "(a+)+[^a]", ED_FIND_REGEX, false };   /* each line stops at a limit */
    char err[256];
    EdFind *f = edfind_start(&spec, NULL, NULL, err, (int)sizeof err);
    CHECK(f != NULL);
    if (!f) return;
    Sleep(150);
    EdFindProgress pr;
    edfind_progress(f, &pr);
    CHECK(!pr.done);
    DWORD t0 = GetTickCount();
    edfind_cancel(f);
    CHECK(edfind_wait(f, 5000));
    DWORD took = GetTickCount() - t0;
    edfind_progress(f, &pr);
    printf("  the worker ended %lu ms after cancel; %d files, %d lines stopped at a limit\n", took, pr.files, pr.slow_lines);
    CHECK(pr.done && pr.cancelled && pr.slow_lines > 0 && pr.matches == 0);
    edfind_free(f);
}

/* ---- folder replace -------------------------------------------------------------------------------------------- */

TEST(folder_replace) {
    fx_dir(L"rep");
    const char mixed[] = "\xEF\xBB\xBF" "foo=1\r\nbar\nfoo=22\rx foo=3\n\nend foo=4";
    CHECK(write_bytes(L"rep\\mixed.txt", mixed, sizeof mixed - 1));
    CHECK(write_bytes(L"rep\\changed.txt", "foo=5\n", 6));
    CHECK(write_bytes(L"rep\\open.txt", "foo=6\n", 6));
    CHECK(write_bytes(L"rep\\none.txt", "nothing here\n", 13));

    wchar_t dir[MAX_PATH * 2];
    fx_path(dir, L"rep");
    EdFindSpec spec = { dir, "foo=(\\d+)", ED_FIND_REGEX, false };
    char err[256];
    EdFind *f = edfind_start(&spec, NULL, NULL, err, (int)sizeof err);
    CHECK(f && edfind_wait(f, 20000));
    if (!f) return;
    EdFindProgress pr;
    edfind_progress(f, &pr);
    CHECK(pr.files == 4 && pr.files_with_matches == 3 && pr.matches == 6);
    EdReplaceFile files[8];
    int n = 0;
    for (int i = 0; i < pr.files_with_matches && n < 8; i++) {
        const EdFindFile *file = edfind_file(f, i);
        files[n++] = (EdReplaceFile){ file->path, file->size, file->written, file->hash };
    }
    /* A change after the search, and a file that is open with changes. */
    Sleep(20);
    CHECK(write_bytes(L"rep\\changed.txt", "foo=55\n", 7));
    wchar_t open_path[MAX_PATH * 2];
    fx_path(open_path, L"rep\\OPEN.txt");   /* another case of the same name */
    const PlatChar *open_list[] = { open_path };
    EdReplaceSpec rs = { "foo=(\\d+)", ED_FIND_REGEX, "foo:[$1]", files, n, open_list, 1 };
    EdReplace *r = edreplace_start(&rs, NULL, NULL, err, (int)sizeof err);
    CHECK(r != NULL);
    if (r) {
        CHECK(edreplace_wait(r, 20000) && edreplace_finished(r) && edreplace_done_count(r) == n);
        for (int i = 0; i < n; i++) {
            EdReplaceResult res = edreplace_result(r, i);
            const wchar_t *leaf = wcsrchr(files[i].path, L'\\') + 1;
            if (!wcscmp(leaf, L"mixed.txt")) CHECK(res.outcome == ED_REPL_REPLACED && res.count == 4);
            else if (!wcscmp(leaf, L"changed.txt")) CHECK(res.outcome == ED_REPL_SKIP_CHANGED);
            else if (!wcscmp(leaf, L"open.txt")) CHECK(res.outcome == ED_REPL_SKIP_OPEN);
            else CHECK(!"an unexpected file");
        }
    }
    edreplace_free(r);
    edfind_free(f);
    const char want[] = "\xEF\xBB\xBF" "foo:[1]\r\nbar\nfoo:[22]\rx foo:[3]\n\nend foo:[4]";
    CHECK(same_bytes(L"rep\\mixed.txt", want, sizeof want - 1));
    CHECK(same_bytes(L"rep\\changed.txt", "foo=55\n", 7));
    CHECK(same_bytes(L"rep\\open.txt", "foo=6\n", 6));
    CHECK(same_bytes(L"rep\\none.txt", "nothing here\n", 13));
    /* no temporary file stays */
    wchar_t pat[MAX_PATH * 2];
    fx_path(pat, L"rep\\*.tmp");
    WIN32_FIND_DATAW fd;
    HANDLE fh = FindFirstFileW(pat, &fd);
    CHECK(fh == INVALID_HANDLE_VALUE);
    if (fh != INVALID_HANDLE_VALUE) FindClose(fh);
}

/* A folder replace without ED_FIND_REGEX writes the replacement as literal text. */
TEST(folder_replace_literal) {
    fx_dir(L"lit");
    CHECK(write_bytes(L"lit\\a.txt", "home=C:\\old\n", 12));
    wchar_t dir[MAX_PATH * 2];
    fx_path(dir, L"lit");
    EdFindSpec spec = { dir, "C:\\old", 0, false };
    char err[256];
    EdFind *f = edfind_start(&spec, NULL, NULL, err, (int)sizeof err);
    CHECK(f && edfind_wait(f, 20000));
    if (!f) return;
    EdFindProgress pr;
    edfind_progress(f, &pr);
    CHECK(pr.files_with_matches == 1 && pr.matches == 1);
    const EdFindFile *file = edfind_file(f, 0);
    CHECK(file != NULL);
    if (!file) { edfind_free(f); return; }
    EdReplaceFile files[1] = { { file->path, file->size, file->written, file->hash } };
    EdReplaceSpec rs = { "C:\\old", 0, "C:\\Users\\new $1 $$", files, 1, NULL, 0 };
    EdReplace *r = edreplace_start(&rs, NULL, NULL, err, (int)sizeof err);
    CHECK(r != NULL);
    if (r) {
        CHECK(edreplace_wait(r, 20000) && edreplace_finished(r));
        EdReplaceResult res = edreplace_result(r, 0);
        CHECK(res.outcome == ED_REPL_REPLACED && res.count == 1);
    }
    edreplace_free(r);
    edfind_free(f);
    const char want[] = "home=C:\\Users\\new $1 $$\n";
    CHECK(same_bytes(L"lit\\a.txt", want, sizeof want - 1));
}

int main(void) {
    fx_begin(L"edsearch");
    RUN(literal_queries);
    RUN(utf8_text);
    RUN(groups_in_replacement);
    RUN(empty_matches);
    RUN(invalid_pattern);
    RUN(slow_pattern_stops);
    RUN(folder_search_counts);
    RUN(folder_search_cancel);
    RUN(folder_replace);
    RUN(folder_replace_literal);
    fx_end();
    return TEST_EXIT();
}
