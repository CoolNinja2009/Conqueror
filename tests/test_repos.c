/* test_repos.c: the repositories of Home (repos.h): the files of git, the rows and their order, the scan, a removed
 * row, a deleted repository, a drive and a server that are not there, the saved visits, and the change mark of a real
 * git.exe (skipped without it). Fixtures only under fixture_root, with a state.db of their own. */
#include "test.h"
#include "repos.h"
#include "db.h"
#include "util.h"
#include "plat/plat.h"

#include <stdlib.h>

static void use_state_dir(const wchar_t *rel) {
    wchar_t dir[MAX_PATH * 2];
    fx_dir(rel);
    fx_path(dir, rel);
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", dir);
}

/* A repository without git.exe: the files that repos.c reads. */
static void fx_repo(const wchar_t *rel, const char *head) {
    wchar_t p[MAX_PATH];
    fx_dir(rel);
    _snwprintf(p, MAX_PATH, L"%ls\\.git", rel);
    fx_dir(p);
    _snwprintf(p, MAX_PATH, L"%ls\\.git\\HEAD", rel);
    fx_file(p, head);
    _snwprintf(p, MAX_PATH, L"%ls\\.git\\logs", rel);
    fx_dir(p);
    _snwprintf(p, MAX_PATH, L"%ls\\.git\\logs\\HEAD", rel);
    fx_file(p, "x\n");
}

/* The log of HEAD was written days ago. */
static void fx_age(const wchar_t *rel, int days) {
    wchar_t p[MAX_PATH], full[MAX_PATH * 2];
    _snwprintf(p, MAX_PATH, L"%ls\\.git\\logs\\HEAD", rel);
    fx_path(full, p);
    PlatFile *f = plat_file_open(full, PLAT_OPEN_WRITE | PLAT_SHARE_ALL);
    CHECK(f != NULL);
    if (!f) return;
    CHECK(plat_file_set_times(f, 0, 0, plat_time_now() - (uint64_t)days * 864000000000ull));
    plat_file_close(f);
}

static void visit(const wchar_t *rel) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    repos_visit(p);
}

static void settle(void) {
    for (int i = 0; i < 1000 && !repos_settled(); i++) Sleep(10);
    CHECK(repos_settled());
}

/* Home opens, and the check ends. */
static const RepoRow *look(bool git, int *n) {
    repos_look(true, 6, git, NULL, 0);
    settle();
    return repos_rows(n);
}

static int row_of(const wchar_t *rel) {
    wchar_t p[MAX_PATH * 2];
    int n;
    fx_path(p, rel);
    const RepoRow *r = repos_rows(&n);
    for (int i = 0; i < n; i++) if (!plat_path_cmp(r[i].root, p)) return i;
    return -1;
}

static void open_state(const wchar_t *rel) {
    use_state_dir(rel);
    CHECK(db_open() == DB_OK);
    repos_init(NULL);
}

static void close_state(void) {
    repos_quit();
    db_close();
}

TEST(head_files) {
    char b[64];
    CHECK(repos_parse_head("ref: refs/heads/main\n", b, sizeof b) && !strcmp(b, "main"));
    CHECK(repos_parse_head("ref: refs/heads/feature/a b\r\n", b, sizeof b) && !strcmp(b, "feature/a b"));
    CHECK(repos_parse_head("ref: refs/remotes/origin/x", b, sizeof b) && !strcmp(b, "refs/remotes/origin/x"));
    CHECK(repos_parse_head("0123456789abcdef0123456789abcdef01234567\n", b, sizeof b) && !strcmp(b, "detached at 0123456"));
    CHECK(repos_parse_head("ref: refs/heads/.invalid\n", b, sizeof b) && !b[0]);   /* reftable */
    CHECK(!repos_parse_head("", b, sizeof b) && !repos_parse_head("ref: \n", b, sizeof b));
    CHECK(!repos_parse_head("hello\n", b, sizeof b) && !repos_parse_head("0123\n", b, sizeof b));
}

TEST(git_files) {
    wchar_t out[MAX_PATH * 2], want[MAX_PATH * 2];
    fx_path(want, L"main\\.git\\worktrees\\w");
    wchar_t root[MAX_PATH * 2];
    fx_path(root, L"w");
    CHECK(repos_parse_gitfile("gitdir: ../main/.git/worktrees/w\n", root, out, countof(out)));
    CHECK_WSTR(out, want);
    char text[MAX_PATH * 4], u8[MAX_PATH * 3];
    u8_from_w(u8, sizeof u8, want, -1);
    for (char *c = u8; *c; c++) if (*c == PLAT_SEPC) *c = '/';   /* git writes full paths with / on each system */
    snprintf(text, sizeof text, "gitdir: %s\r\n", u8);
    CHECK(repos_parse_gitfile(text, root, out, countof(out)));
    CHECK_WSTR(out, want);
    CHECK(!repos_parse_gitfile("gitdir:\n", root, out, countof(out)));
    CHECK(!repos_parse_gitfile("nothing", root, out, countof(out)));
    fx_path(root, L"Conqueror-0123456789-55");
    CHECK(repos_is_commit_copy(root));
    fx_path(root, L"Conqueror-0123456789-55x");
    CHECK(!repos_is_commit_copy(root));
    fx_path(root, L"Conqueror");
    CHECK(!repos_is_commit_copy(root));
}

TEST(empty_list) {
    int n = -1;
    open_state(L"state_empty");
    look(false, &n);
    CHECK(n == 0);
    CHECK(repos_find("x") == NULL);
    fx_dir(L"plain");
    fx_dir(L"plain\\.git");      /* a .git folder without HEAD is not a repository */
    visit(L"plain");
    look(false, &n);
    CHECK(n == 0);
    close_state();
}

TEST(visit_scan_and_order) {
    fx_dir(L"src");
    fx_repo(L"src\\alpha", "ref: refs/heads/main\n");
    fx_repo(L"src\\beta", "ref: refs/heads/dev\n");
    fx_repo(L"src\\gamma", "0123456789abcdef0123456789abcdef01234567\n");
    fx_repo(L"src\\Conqueror-0123456789-7", "ref: refs/heads/main\n");
    fx_age(L"src\\alpha", 9);
    fx_age(L"src\\beta", 2);
    fx_age(L"src\\gamma", 5);
    fx_dir(L"src\\notes");
    fx_dir(L"src\\alpha\\lib");
    fx_dir(L"src\\alpha\\lib\\deep");
    /* a worktree next to them: only a visit adds it */
    fx_dir(L"src\\alpha\\.git\\worktrees");
    fx_dir(L"src\\alpha\\.git\\worktrees\\tree");
    fx_file(L"src\\alpha\\.git\\worktrees\\tree\\HEAD", "ref: refs/heads/topic\n");
    fx_dir(L"src\\tree");
    fx_file(L"src\\tree\\.git", "gitdir: ../alpha/.git/worktrees/tree\n");

    int n;
    open_state(L"state_scan");
    visit(L"src\\alpha\\lib\\deep");
    visit(L"src\\notes");                       /* not in a repository */
    visit(L"src\\Conqueror-0123456789-7");      /* a copy of "Open at commit" */
    settle();
    const RepoRow *r = repos_rows(&n);
    CHECK(n == 1 && row_of(L"src\\alpha") == 0);
    r = look(false, &n);                        /* the scan finds the two next to it */
    CHECK(n == 3);
    CHECK(row_of(L"src\\alpha") == 0);          /* used now */
    CHECK(row_of(L"src\\beta") == 1);           /* git: 2 days ago */
    CHECK(row_of(L"src\\gamma") == 2);
    if (n == 3) {
        CHECK(!strcmp(r[0].name, "alpha") && !strcmp(r[0].branch, "main") && r[0].changes == -1);
        CHECK(!strcmp(r[1].branch, "dev") && !strcmp(r[2].branch, "detached at 0123456"));
        CHECK(db_now() - r[0].at < 60000);
        CHECK(llabs((db_now() - r[1].at) - 2 * 86400000ll) < 60000);
    }
    visit(L"src\\tree");
    settle();
    r = repos_rows(&n);
    CHECK(n == 4 && row_of(L"src\\tree") == 0 && !strcmp(r[0].branch, "topic"));
    /* by name */
    r = repos_find("BETA");
    CHECK(r && !strcmp(r->name, "beta"));
    r = repos_find("gam");
    CHECK(r && !strcmp(r->name, "gamma"));
    r = repos_find("amm");
    CHECK(r && !strcmp(r->name, "gamma"));
    CHECK(repos_find("zz") == NULL);
    /* another branch */
    fx_file(L"src\\beta\\.git\\HEAD", "ref: refs/heads/next\n");
    r = look(false, &n);
    CHECK(row_of(L"src\\beta") >= 0 && !strcmp(r[row_of(L"src\\beta")].branch, "next"));
    close_state();
}

/* The temp folder is full of the copies and fixtures of other programs. A visit in it counts, but the scan does not go there. */
TEST(no_scan_of_the_temp_folder) {
    static const wchar_t *const names[] = { L"TMP", L"TEMP", L"TMPDIR" };
    wchar_t old[3][MAX_PATH * 2], tmp[MAX_PATH * 2];
    bool had[3];
    int n;
    fx_dir(L"tmp");
    fx_repo(L"tmp\\mine", "ref: refs/heads/main\n");
    fx_repo(L"tmp\\other", "ref: refs/heads/main\n");
    fx_path(tmp, L"tmp");
    for (int i = 0; i < 3; i++) {
        DWORD k = GetEnvironmentVariableW(names[i], old[i], MAX_PATH * 2);
        had[i] = k > 0 && k < MAX_PATH * 2;
        SetEnvironmentVariableW(names[i], tmp);
    }
    open_state(L"state_temp");
    visit(L"tmp\\mine");
    look(false, &n);
    CHECK(n == 1 && row_of(L"tmp\\mine") == 0);
    close_state();
    for (int i = 0; i < 3; i++) SetEnvironmentVariableW(names[i], had[i] ? old[i] : NULL);
}

TEST(remove_and_return) {
    int n;
    wchar_t root[MAX_PATH * 2], want[MAX_PATH * 2], p[MAX_PATH * 2];
    open_state(L"state_scan");                  /* the state of the test before: saved visits */
    look(false, &n);
    CHECK(n == 4 && row_of(L"src\\tree") == 0 && row_of(L"src\\alpha") == 1);
    fx_path(p, L"src\\alpha\\lib");
    fx_path(want, L"src\\alpha");
    CHECK(repos_remove(p, root, countof(root)));
    CHECK_WSTR(root, want);
    CHECK(row_of(L"src\\alpha") == -1);
    CHECK(!repos_remove(p, root, countof(root)));   /* not in the list now */
    repos_restore(want);
    CHECK(row_of(L"src\\alpha") == 1);
    CHECK(repos_remove(want, NULL, 0));
    fx_path(p, L"src\\gamma");                  /* never opened: the scan found it */
    CHECK(repos_remove(p, NULL, 0));
    const wchar_t *pins[1] = { want };
    repos_look(true, 6, false, pins, 1);        /* a pin and the scan do not bring it back */
    settle();
    CHECK(row_of(L"src\\alpha") == -1 && row_of(L"src\\gamma") == -1);
    CHECK(plat_attrs(want) != PLAT_ATTR_INVALID);   /* the files stay */
    close_state();

    open_state(L"state_scan");                  /* also after a restart */
    look(false, &n);
    CHECK(row_of(L"src\\alpha") == -1 && row_of(L"src\\gamma") == -1 && row_of(L"src\\beta") >= 0);
    Sleep(5);
    visit(L"src\\alpha");                       /* a visit does */
    settle();
    CHECK(row_of(L"src\\alpha") == 0);
    close_state();
    open_state(L"state_scan");
    look(false, &n);
    CHECK(row_of(L"src\\alpha") == 0 && row_of(L"src\\gamma") == -1);
    close_state();
}

TEST(deleted_and_missing_places) {
    int n;
    wchar_t p[MAX_PATH * 2], gone[] = L"?:\\code\\far";
    open_state(L"state_gone");
    fx_repo(L"old", "ref: refs/heads/main\n");
    visit(L"old");
    settle();
    CHECK(row_of(L"old") == 0);
    fx_path(p, L"old");
    fx_remove_tree(p);
    look(false, &n);
    CHECK(row_of(L"old") == -1);                /* no broken row */
    close_state();
    open_state(L"state_gone");
    look(false, &n);
    CHECK(row_of(L"old") == -1);
    fx_repo(L"old", "ref: refs/heads/back\n");  /* the folder comes back: the saved visit shows it */
    look(false, &n);
    CHECK(row_of(L"old") == 0);
#ifdef _WIN32
    /* a drive letter that is not in use, and a server that is not there: no row, and the rest works */
    for (wchar_t c = L'Z'; c > L'C'; c--) {
        gone[0] = c;
        if (plat_drive_type((wchar_t[]){ c, L':', L'\\', 0 }) == PLAT_DRIVE_NONE) break;
    }
    repos_visit(gone);
    repos_visit(L"\\\\127.0.0.1\\conqueror-no-such-share\\code");
    visit(L"old");
    uint64_t from = plat_ticks_ms();
    repos_look(true, 6, false, NULL, 0);
    repos_rows(&n);
    CHECK(plat_ticks_ms() - from < 1000);       /* the UI thread waited for none of them */
    settle();
    CHECK(row_of(L"old") == 0);
#else
    (void)gone;
#endif
    close_state();
}

static bool history_job(sqlite3 *db, void *ctx) {
    char sql[1024];
    snprintf(sql, sizeof sql, "INSERT INTO history (kind, norm, value, used_at) VALUES ('location', 'x', '%s', %lld)",
             (const char *)ctx, (long long)db_now() - 3600000);
    return sqlite3_exec(db, sql, NULL, NULL, NULL) == SQLITE_OK;
}

TEST(history_and_clear) {
    int n;
    wchar_t p[MAX_PATH * 2];
    char u8[MAX_PATH * 3];
    fx_dir(L"solo");
    fx_repo(L"solo\\one", "ref: refs/heads/main\n");
    fx_dir(L"solo\\one\\src");
    fx_age(L"solo\\one", 30);
    fx_path(p, L"solo\\one\\src");
    u8_from_w(u8, sizeof u8, p, -1);
    use_state_dir(L"state_hist");
    CHECK(db_open() == DB_OK);
    CHECK(db_call(history_job, u8));
    repos_init(NULL);                           /* the folders that were opened before this feature */
    settle();
    const RepoRow *r = repos_rows(&n);
    CHECK(n == 1 && row_of(L"solo\\one") == 0);
    if (n == 1) CHECK(llabs((db_now() - r[0].at) - 3600000ll) < 60000);
    repos_clear();
    repos_rows(&n);
    CHECK(n == 0);
    close_state();
}

static bool run_git(const wchar_t *root, const wchar_t *const *args, int argc) {
    GitOutput out = { 0 };
    char err[160];
    bool ok = git_exec(root, args, argc, 20000, 1 << 20, NULL, &out, err, sizeof err) && !out.code;
    git_output_free(&out);
    return ok;
}

/* Waits for the git status of the row. */
static int changes_of(const wchar_t *rel, int want) {
    int got = -2, n;
    for (int i = 0; i < 1000 && got != want; i++) {
        int k = row_of(rel);
        got = k >= 0 ? repos_rows(&n)[k].changes : -2;
        if (got != want) Sleep(10);
    }
    return got;
}

TEST(real_git) {
    git_init(NULL);
    if (!git_available()) { printf("  no git.exe: skipped\n"); return; }
    int n;
    wchar_t p[MAX_PATH * 2];
    fx_dir(L"real");
    fx_dir(L"real\\app");
    fx_path(p, L"real\\app");
    CHECK(run_git(p, (const wchar_t *const[]){ L"init", L"-q", L"-b", L"trunk" }, 4));
    fx_file(L"real\\app\\.gitignore", "*.tmp\n");
    fx_file(L"real\\app\\skip.tmp", "x");
    open_state(L"state_git");
    visit(L"real\\app");
    settle();
    look(true, &n);
    CHECK(changes_of(L"real\\app", 1) == 1);    /* .gitignore is new, skip.tmp does not count */
    const RepoRow *r = repos_rows(&n);
    CHECK(n == 1 && !strcmp(r[0].branch, "trunk") && r[0].state == GIT_UNTRACKED);
    CHECK(run_git(p, (const wchar_t *const[]){ L"add", L"." }, 2));
    CHECK(run_git(p, (const wchar_t *const[]){ L"-c", L"user.name=Test", L"-c", L"user.email=test@example.com", L"commit",
                                               L"-q", L"-m", L"first" }, 8));
    look(true, &n);
    CHECK(changes_of(L"real\\app", 0) == 0);
    close_state();
    git_quit();
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);           /* after a timeout, the log shows the test that did not end */
    fx_begin(L"repos");
    repos_set_intervals(0, 0, 0);
    RUN(head_files);
    RUN(git_files);
    RUN(empty_list);
    RUN(visit_scan_and_order);
    RUN(no_scan_of_the_temp_folder);
    RUN(remove_and_return);
    RUN(deleted_and_missing_places);
    RUN(history_and_clear);
    RUN(real_git);
    fx_end();
    return TEST_EXIT();
}
