/* test_git.c: the git status parser, the folder states, a real run of git on a repository that the test makes
 * under %TEMP%, and the repositories of the UI (git.h). The parts that need git.exe are skipped without it. */
#include "test.h"
#include "git.h"
#include "plat/plat.h"
#include "util.h"

#include <stdlib.h>

TEST(parse) {
    static const char out[] =
        "# branch.oid 1234567890abcdef1234567890abcdef12345678\0"
        "# branch.head main\0"
        "# branch.upstream origin/main\0"
        "# branch.ab +2 -1\0"
        "1 .M N... 100644 100644 100644 abc abc src/main.c\0"
        "1 M. N... 100644 100644 100644 abc abc src/deep/x.h\0"
        "1 A. N... 000000 100644 100644 000 abc new file.txt\0"
        "1 .D N... 100644 100644 000000 abc abc docs/gone.md\0"
        "2 R. N... 100644 100644 100644 abc abc R100 renamed.txt\0old name.txt\0"
        "u UU N... 100644 100644 100644 100644 a b c both.txt\0"
        "? notes/\0"
        "? \xD1\x84\xD0\xB0\xD0\xB9\xD0\xBB.txt\0"
        "! build/\0"
        "! app.log\0";
    GitStatus *s = git_parse(out, (int)sizeof out - 1);
    CHECK(s != NULL);
    if (!s) return;
    CHECK(!strcmp(s->branch, "main") && !s->detached);
    CHECK(!strcmp(s->upstream, "origin/main"));
    CHECK(s->has_ab && s->ahead == 2 && s->behind == 1);
    CHECK(!strncmp(s->oid, "1234567", 7));
    CHECK(s->count == 10);
    CHECK(s->tracked_changes == 6 && s->staged == 3 && s->unstaged == 2 && s->conflicts == 1 && s->untracked == 2);
    CHECK(git_state(s, "src/main.c", false) == GIT_MODIFIED);
    CHECK(git_state(s, "src/deep/x.h", false) == GIT_MODIFIED);
    CHECK(git_state(s, "new file.txt", false) == GIT_ADDED);
    CHECK(git_state(s, "renamed.txt", false) == GIT_RENAMED);
    CHECK(git_state(s, "old name.txt", false) == GIT_CLEAN);   /* the old name of a rename is not an item */
    CHECK(git_state(s, "both.txt", false) == GIT_CONFLICT);
    CHECK(git_state(s, "\xD1\x84\xD0\xB0\xD0\xB9\xD0\xBB.txt", false) == GIT_UNTRACKED);
    CHECK(git_state(s, "app.log", false) == GIT_IGNORED);
    CHECK(git_state(s, "README.md", false) == GIT_CLEAN);
    /* folders */
    CHECK(git_state(s, "src", true) == GIT_MODIFIED);
    CHECK(git_state(s, "src/deep", true) == GIT_MODIFIED);
    CHECK(git_state(s, "docs", true) == GIT_MODIFIED);         /* a deleted item marks its folder */
    CHECK(git_state(s, "notes", true) == GIT_UNTRACKED);        /* git names the folder */
    CHECK(git_state(s, "notes/a/b.txt", false) == GIT_UNTRACKED);   /* and all below it */
    CHECK(git_state(s, "notes/a", true) == GIT_UNTRACKED);
    CHECK(git_state(s, "build", true) == GIT_IGNORED);
    CHECK(git_state(s, "build/obj/x.o", false) == GIT_IGNORED);
    CHECK(git_state(s, "res", true) == GIT_CLEAN);
    CHECK(git_state(s, "sr", true) == GIT_CLEAN);               /* a prefix of a name is not the folder */
    CHECK(git_state(s, "", true) == GIT_CONFLICT);               /* the root: the strongest of all */
    CHECK(!strcmp(git_state_word(GIT_MODIFIED), "Modified") && !strcmp(git_state_word(GIT_CLEAN), ""));
    CHECK(!strcmp(git_state_word(GIT_DELETED), "Modified"));
    git_status_free(s);

    /* detached, no commit, no upstream; a record that is cut */
    static const char det[] = "# branch.oid (initial)\0# branch.head (detached)\0" "1 .M N... 1";
    s = git_parse(det, (int)sizeof det - 1);
    CHECK(s && s->detached && !s->branch[0] && !s->oid[0] && !s->has_ab && s->count == 0);
    git_status_free(s);
    /* git add -N, also of a file that has a new name */
    static const char ita[] = "1 .A N... 000000 000000 100644 000 000 n.txt\0"
                              "2 .R N... 100644 100644 100644 abc abc R100 c.txt\0b.txt\0";
    s = git_parse(ita, (int)sizeof ita - 1);
    CHECK(s && s->count == 2 && s->unstaged == 2 && s->staged == 0);
    CHECK(git_state(s, "n.txt", false) == GIT_ADDED && git_state(s, "c.txt", false) == GIT_RENAMED);
    git_status_free(s);
    s = git_parse("", 0);
    CHECK(s && s->count == 0 && git_state(s, "", true) == GIT_CLEAN);
    git_status_free(s);
}

TEST(large_status) {
    const int sizes[] = { 100, 100000 };
    for (int i = 0; i < 2; i++) {
        int n = sizes[i], len = 0;
        char *buf = malloc((size_t)n * 100);
        CHECK(buf != NULL);
        if (!buf) return;
        for (int j = 0; j < n; j++)
            len += snprintf(buf + len, 100, "1 MM N... 1 1 1 a b src/%d/sub/file%d", j % 10, j) + 1;
        LARGE_INTEGER freq, start, parsed, end;
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&start);
        GitStatus *s = git_parse(buf, len);
        QueryPerformanceCounter(&parsed);
        CHECK(s && s->dir_count == 21 && s->staged == n && s->unstaged == n);
        int hits = 0;
        for (int j = 0; j < 100000; j++) hits += git_state(s, "", true) == GIT_MODIFIED;
        QueryPerformanceCounter(&end);
        CHECK(hits == 100000);
        printf("  %d records: parse %.3f ms, 100000 root lookups %.3f ms\n", n,
               (parsed.QuadPart - start.QuadPart) * 1000.0 / freq.QuadPart,
               (end.QuadPart - parsed.QuadPart) * 1000.0 / freq.QuadPart);
        git_status_free(s);
        free(buf);
    }
}

/* ---- a real repository ------------------------------------------------------------------------------------------- */

static bool have_git;

static int run_in(const wchar_t *dir, const wchar_t *args) {
    wchar_t cmd[4096];
    const wchar_t *cwd = NULL;
#ifdef _WIN32
    _snwprintf(cmd, 4096, L"cmd.exe /d /c \"cd /d \"%ls\" && git %ls >NUL 2>NUL\"", dir, args);
#else
    _snwprintf(cmd, 4096, L"git %ls", args);
    cwd = dir;
#endif
    STARTUPINFOW si = { sizeof si };
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, cwd, &si, &pi)) return -1;
    WaitForSingleObject(pi.hProcess, 60000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return (int)code;
}

#define ID L"-c user.name=Conqueror -c user.email=test@example.invalid -c commit.gpgsign=false"

static void make_repo(wchar_t *repo) {
    fx_dir(L"repo");
    fx_path(repo, L"repo");
    CHECK(run_in(repo, L"init -q -b main") == 0);
    fx_file(L"repo\\clean.txt", "clean\n");
    fx_file(L"repo\\tracked.txt", "one\n");
    fx_dir(L"repo\\sub");
    fx_file(L"repo\\sub\\inner.txt", "inner\n");
    fx_file(L"repo\\old.txt", "old\n");
    fx_file(L"repo\\gone.txt", "gone\n");
    fx_file(L"repo\\\x0444\x0430\x0439\x043B \x0441 \x043F\x0440\x043E\x0431\x0435\x043B\x043E\x043C.txt", "x\n");
    fx_file(L"repo\\.gitignore", "build/\n*.log\n");
    CHECK(run_in(repo, L"add -A") == 0);
    CHECK(run_in(repo, ID L" commit -q -m first") == 0);
    /* the changes */
    fx_file(L"repo\\tracked.txt", "one\ntwo\n");
    fx_file(L"repo\\sub\\inner.txt", "changed\n");
    fx_file(L"repo\\\x0444\x0430\x0439\x043B \x0441 \x043F\x0440\x043E\x0431\x0435\x043B\x043E\x043C.txt", "y\n");
    fx_file(L"repo\\staged.txt", "staged\n");
    CHECK(run_in(repo, L"add staged.txt") == 0);
    CHECK(run_in(repo, L"mv old.txt moved.txt") == 0);
    wchar_t gone[MAX_PATH * 2];
    fx_path(gone, L"repo\\gone.txt");
    DeleteFileW(gone);
    fx_file(L"repo\\new.txt", "new\n");
    fx_dir(L"repo\\newdir");
    fx_file(L"repo\\newdir\\a.txt", "a\n");
    fx_dir(L"repo\\build");
    fx_file(L"repo\\build\\out.o", "o\n");
    fx_file(L"repo\\app.log", "log\n");
}

TEST(real_repo) {
    wchar_t repo[MAX_PATH * 2];
    make_repo(repo);
    char err[200];
    GitStatus *s = git_run(git_exe(), repo, err, (int)sizeof err);
    CHECK(s != NULL);
    if (!s) { printf("  git_run: %s\n", err); return; }
    CHECK(!strcmp(s->branch, "main"));
    CHECK(!s->has_ab && !s->upstream[0]);
    CHECK(strlen(s->oid) == 40);
    CHECK(git_state(s, "tracked.txt", false) == GIT_MODIFIED);
    CHECK(git_state(s, "clean.txt", false) == GIT_CLEAN);
    CHECK(git_state(s, "staged.txt", false) == GIT_ADDED);
    CHECK(git_state(s, "moved.txt", false) == GIT_RENAMED);
    CHECK(git_state(s, "new.txt", false) == GIT_UNTRACKED);
    CHECK(git_state(s, "\xD1\x84\xD0\xB0\xD0\xB9\xD0\xBB \xD1\x81 \xD0\xBF\xD1\x80\xD0\xBE\xD0\xB1\xD0\xB5\xD0\xBB\xD0\xBE\xD0\xBC.txt",
                    false) == GIT_MODIFIED);
    CHECK(git_state(s, "sub", true) == GIT_MODIFIED);
    CHECK(git_state(s, "sub/inner.txt", false) == GIT_MODIFIED);
    CHECK(git_state(s, "newdir", true) == GIT_UNTRACKED);
    CHECK(git_state(s, "newdir/a.txt", false) == GIT_UNTRACKED);
    CHECK(git_state(s, "build", true) == GIT_IGNORED);
    CHECK(git_state(s, "app.log", false) == GIT_IGNORED);
    CHECK(git_state(s, ".gitignore", false) == GIT_CLEAN);
    git_status_free(s);

    /* a clone with a commit of its own: one ahead of its upstream */
    wchar_t clone[MAX_PATH * 2], args[MAX_PATH * 3];
    fx_path(clone, L"clone");
    _snwprintf(args, countof(args), L"clone -q \"%ls\" \"%ls\"", repo, clone);
    CHECK(run_in(fixture_root, args) == 0);
    fx_file(L"clone\\more.txt", "more\n");
    CHECK(run_in(clone, L"add more.txt") == 0);
    CHECK(run_in(clone, ID L" commit -q -m second") == 0);
    s = git_run(git_exe(), clone, err, (int)sizeof err);
    CHECK(s && !strcmp(s->branch, "main") && !strcmp(s->upstream, "origin/main") && s->has_ab && s->ahead == 1 &&
          s->behind == 0);
    git_status_free(s);

    /* a folder that is not a repository: git fails, no result */
    fx_dir(L"plain");
    wchar_t plain[MAX_PATH * 2];
    fx_path(plain, L"plain");
    s = git_run(git_exe(), plain, err, (int)sizeof err);
    /* %TEMP% can be inside a repository on some machines; then this check says nothing */
    wchar_t up[MAX_PATH * 2];
    _snwprintf(up, countof(up), L"%ls\\..\\.git", fixture_root);
    if (GetFileAttributesW(up) == INVALID_FILE_ATTRIBUTES) CHECK(s == NULL && err[0]);
    git_status_free(s);
}

static volatile LONG woken;
static void on_wake(void) { InterlockedIncrement(&woken); }

static const GitStatus *wait_result(const wchar_t *folder, char *rel, int cap) {
    const GitStatus *s = NULL;
    for (int i = 0; i < 1000 && !(s = git_folder(folder, rel, cap)); i++) { git_tick(); Sleep(10); }
    return s;
}

TEST(service) {
    wchar_t repo[MAX_PATH * 2], sub[MAX_PATH * 2], plain[MAX_PATH * 2], root[MAX_PATH * 2];
    fx_path(repo, L"repo");
    fx_path(sub, L"repo\\sub");
    fx_path(plain, L"plain");
    CHECK(git_root_of(sub, root, countof(root)) && !wcscmp(root, repo));
    CHECK(git_root_of(repo, root, countof(root)) && !wcscmp(root, repo));
    wchar_t up[MAX_PATH * 2];
    _snwprintf(up, countof(up), L"%ls\\..\\.git", fixture_root);
    if (GetFileAttributesW(up) == INVALID_FILE_ATTRIBUTES) {
        CHECK(!git_root_of(plain, root, countof(root)));
        char rel0[64];
        CHECK(git_folder(plain, rel0, sizeof rel0) == NULL);   /* no repository: nothing runs */
    }
    char rel[256];
    const GitStatus *s = wait_result(sub, rel, sizeof rel);
    CHECK(s != NULL);
    CHECK(!strcmp(rel, "sub"));
    CHECK(woken > 0);
    if (!s) return;
    CHECK(git_state(s, "sub/inner.txt", false) == GIT_MODIFIED);
    uint64_t rev = git_revision();
    /* a change in the work tree: the watch runs the status again */
    fx_file(L"repo\\sub\\later.txt", "later\n");
    const GitStatus *t = NULL;
    for (int i = 0; i < 1000; i++) {
        git_tick();
        t = git_folder(sub, rel, sizeof rel);
        if (git_revision() != rev && t && git_state(t, "sub/later.txt", false) == GIT_UNTRACKED) break;
        Sleep(10);
    }
    CHECK(t && git_state(t, "sub/later.txt", false) == GIT_UNTRACKED);
    /* a refresh asks again */
    rev = git_revision();
    git_refresh(repo);
    for (int i = 0; i < 1000 && git_revision() == rev; i++) { git_tick(); Sleep(10); }
    CHECK(git_revision() != rev);
    char relr[16] = "x";
    CHECK(git_folder(repo, relr, sizeof relr) && relr[0] == 0);
}

int main(void) {
    fx_begin(L"git");
    RUN(parse);
    RUN(large_status);
    git_init(on_wake);
    have_git = git_available();
    if (have_git) {
        RUN(real_repo);
        RUN(service);
    } else {
        printf("(no git.exe on the search path: the runs are skipped)\n");
    }
    git_quit();
    fx_end();
    return TEST_EXIT();
}
