/* test_clean_run.c: the run object of clean.h.
 *
 * Part 1 uses tests/clean_stub.c in the place of ravager.exe: the stop of a clean (the program is not killed: it sees
 * the end of its standard input), the end of a clean that stays until the UI takes it, a run with no done line, a
 * wrong version, a bad_data_dir error, a slow scan that is stopped, a queue that is stopped, dry_ready after a queue,
 * the release at quit, and a data folder that is wanted and cannot be made.
 *
 * Part 2 runs the real ravager.exe: a scan of a small fixture project, a dry run of its marked items, the list of
 * excluded paths (from a feedback.jsonl that the test puts in the data folder of the fixture), a stop of a scan, a
 * start while a run works and a program that is not there. Part 2 is skipped (exit code 77 when part 1 has no
 * failure) when no ravager.exe is found.
 *
 * SAFETY: clean_run_clean starts only the stub, which moves nothing. The real ravager.exe gets no clean without
 * --dry-run and no feedback with a decision. CONQUEROR_STATE_DIR is a folder of the fixture, so RAVAGER_DATA_DIR is a
 * folder of the fixture too. The scan of the PC (for the stop) only reads, and its lines stay in memory. */
#include "test.h"
#include "plat/plat_base.h"
#include "clean.h"
#include "fs.h"

#include <stdlib.h>

static volatile LONG wakes;
static void on_wake(void) { InterlockedIncrement(&wakes); }

/* Waits until the run is idle. False after ms. */
static bool wait_idle(CleanRun *r, DWORD ms) {
    DWORD start = GetTickCount();
    while (clean_run_busy(r)) {
        if (GetTickCount() - start > ms) return false;
        Sleep(20);
    }
    return true;
}

static int count_lists(const wchar_t *dir) {
    wchar_t pat[MAX_PATH * 2];
    _snwprintf(pat, MAX_PATH * 2, L"%ls\\run-*.jsonl", dir);
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return 0;
    int n = 0;
    do n++; while (FindNextFileW(f, &fd));
    FindClose(f);
    return n;
}

static wchar_t ravager[32768];
static CleanPoll poll_buf;

/* ---- part 1: the stub ---- */

static wchar_t stub[MAX_PATH * 2], marker[MAX_PATH * 2];

static void stub_mode(const wchar_t *mode) { SetEnvironmentVariableW(L"CLEAN_STUB", mode && *mode ? mode : NULL); }

/* The number of lines of the marker file that are equal to text. */
static int marker_count(const char *text) {
    FILE *f = _wfopen(marker, L"rb");
    if (!f) return 0;
    char line[256];
    int n = 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strcmp(line, text)) n++;
    }
    fclose(f);
    return n;
}

static CleanRun *stub_run(void) {
    DeleteFileW(marker);
    CleanRun *r = clean_run_new(on_wake);
    if (r) clean_run_set_exe(r, stub);
    return r;
}

/* Waits until the model has n results (the clean of the stub then waits for its standard input). */
static bool wait_results(CleanRun *r, int n, DWORD ms) {
    DWORD start = GetTickCount();
    for (;;) {
        CleanModel *m = clean_run_lock(r);
        int have = m->n_results;
        clean_run_unlock(r);
        if (have >= n) return true;
        if (GetTickCount() - start > ms) return false;
        Sleep(20);
    }
}

/* A scan and a dry run of the stub: two marked items, dry_ready. */
static bool stub_scan_dry(CleanRun *r) {
    stub_mode(NULL);
    CHECK(clean_run_scan(r, NULL));
    CHECK(wait_idle(r, 10000));
    clean_run_poll(r, &poll_buf);
    CHECK(poll_buf.last == CLEAN_RUN_SCAN && poll_buf.result == CLEAN_RES_OK);
    CleanModel *m = clean_run_lock(r);
    bool two = m->n_items == 2 && m->n_marked == 2;   /* safe items get the mark when they arrive */
    clean_run_unlock(r);
    CHECK(two);
    CHECK(clean_run_dry(r));
    CHECK(wait_idle(r, 10000));
    clean_run_poll(r, &poll_buf);
    CHECK(poll_buf.last == CLEAN_RUN_DRY && poll_buf.result == CLEAN_RES_OK && poll_buf.dry_ready);
    return two && poll_buf.dry_ready;
}

/* The name of an app that the user removed goes to the scan, the dry run and the clean, so all three find the same items. */
TEST(stub_removed) {
    CleanRun *r = stub_run();
    CHECK(r != NULL);
    if (!r) return;
    CHECK(!clean_run_set_removed(r, "--delete-safe"));   /* a name is never an option */
    CHECK(!clean_run_set_removed(r, "7z") && !clean_run_set_removed(r, "-- C#"));   /* Ravager refuses them */
    CHECK(clean_removed_ok("\xC3\x9C\xC3\x96\xC3\x84") && clean_removed_ok("7-Zip") && !clean_removed_ok(""));
    CHECK(clean_run_set_removed(r, "My App 2"));
    if (stub_scan_dry(r)) {
        CHECK(clean_run_clean(r));
        CHECK(wait_results(r, 1, 10000));
        CHECK(!clean_run_set_removed(r, NULL));          /* not during a run */
        clean_run_stop(r);
        CHECK(wait_idle(r, 10000));
        clean_run_clean_handled(r);
    }
    CHECK(marker_count("removed scan My App 2") == 1 && marker_count("removed clean My App 2") == 2);
    CHECK(clean_run_set_removed(r, NULL));
    CHECK(clean_run_scan(r, NULL));
    CHECK(wait_idle(r, 10000));
    CHECK(marker_count("removed scan My App 2") == 1);
    clean_run_free(r);
}

TEST(stub_stop_clean) {
    CleanRun *r = stub_run();
    CHECK(r != NULL);
    if (!r) return;
    if (!stub_scan_dry(r)) { clean_run_free(r); return; }

    /* a queue and a list after the dry run keep dry_ready */
    CleanJob keep = { CLEAN_RUN_FEEDBACK, "keep", "C:\\stub\\x" };
    CHECK(clean_run_queue(r, &keep, 1));
    CHECK(wait_idle(r, 10000));
    clean_run_poll(r, &poll_buf);
    CHECK(poll_buf.last == CLEAN_RUN_FEEDBACK && poll_buf.result == CLEAN_RES_OK && poll_buf.dry_ready);
    CHECK(marker_count("feedback keep") == 1);
    CHECK(clean_run_list(r));
    CHECK(wait_idle(r, 10000));
    clean_run_poll(r, &poll_buf);
    CHECK(poll_buf.last == CLEAN_RUN_LIST && poll_buf.dry_ready);
    printf("  dry_ready after a feedback queue and a list: %d\n", poll_buf.dry_ready);

    /* the clean: the stub moves s1 (it only prints the line) and waits for the end of its standard input */
    CHECK(clean_run_clean(r));
    CHECK(wait_results(r, 1, 10000));
    CHECK(clean_run_busy(r) && !clean_run_clean_ended(r));
    DWORD t0 = GetTickCount();
    clean_run_stop(r);
    CHECK(wait_idle(r, 10000));
    DWORD took = GetTickCount() - t0;
    CHECK(clean_run_clean_ended(r));   /* set before the run is idle */
    clean_run_poll(r, &poll_buf);
    printf("  stopped clean: result %d after %lu ms, the stub saw the end of its input: %d\n", poll_buf.result,
           (unsigned long)took, marker_count("eof"));
    CHECK(poll_buf.last == CLEAN_RUN_CLEAN && poll_buf.result == CLEAN_RES_STOPPED && !poll_buf.dry_ready);
    CHECK(marker_count("eof") == 1);   /* not killed: it wrote the marker after the end of its input */
    CleanModel *m = clean_run_lock(r);
    CHECK(m->clean_done && m->stopped && m->n_results == 2);
    CHECK(m->n_results == 2 && m->results[0].outcome == CLEAN_CLEANED && m->results[0].bin_path &&
          m->results[1].outcome == CLEAN_KEPT && m->results[1].why && !strcmp(m->results[1].why, "cancelled"));
    clean_run_unlock(r);

    /* while the end of the clean is not taken: no scan, dry run or clean starts, a queue can run */
    long e = poll_buf.ended;
    CHECK(!clean_run_scan(r, NULL));
    CHECK(!clean_run_dry(r));
    CHECK(!clean_run_clean(r));
    clean_run_poll(r, &poll_buf);
    CHECK(poll_buf.ended == e && !clean_run_busy(r));
    CHECK(clean_run_queue(r, &keep, 1));
    CHECK(wait_idle(r, 10000));
    clean_run_poll(r, &poll_buf);
    CHECK(poll_buf.last == CLEAN_RUN_FEEDBACK && clean_run_clean_ended(r));
    CleanRunResult res = CLEAN_RES_NONE;
    char err[CLEAN_ERR_CAP];
    CHECK(clean_run_take_clean_end(r, &res, err, sizeof err));
    CHECK(res == CLEAN_RES_STOPPED);
    m = clean_run_lock(r);
    CHECK(m->n_results == 2);   /* the queue kept the results of the clean */
    clean_run_unlock(r);
    clean_run_clean_handled(r);
    CHECK(!clean_run_clean_ended(r) && !clean_run_take_clean_end(r, &res, err, sizeof err));
    CHECK(clean_run_scan(r, NULL));
    CHECK(wait_idle(r, 10000));
    clean_run_free(r);
}

TEST(stub_failures) {
    CleanRun *r = stub_run();
    CHECK(r != NULL);
    if (!r) return;
    /* no done line */
    stub_mode(L"nodone");
    CHECK(clean_run_scan(r, NULL));
    CHECK(wait_idle(r, 10000));
    clean_run_poll(r, &poll_buf);
    printf("  no done line: result %d, error \"%s\"\n", poll_buf.result, poll_buf.error);
    CHECK(poll_buf.last == CLEAN_RUN_SCAN && poll_buf.result == CLEAN_RES_FAILED && poll_buf.error[0]);
    /* a wrong version */
    stub_mode(L"wrongver");
    CHECK(clean_run_scan(r, NULL));
    CHECK(wait_idle(r, 10000));
    clean_run_poll(r, &poll_buf);
    printf("  wrong version: result %d\n", poll_buf.result);
    CHECK(poll_buf.result == CLEAN_RES_WRONG_VERSION);
    /* bad_data_dir */
    stub_mode(L"baddata");
    CHECK(clean_run_scan(r, NULL));
    CHECK(wait_idle(r, 10000));
    clean_run_poll(r, &poll_buf);
    printf("  bad_data_dir: result %d, error \"%s\"\n", poll_buf.result, poll_buf.error);
    CHECK(poll_buf.result == CLEAN_RES_FAILED && poll_buf.exit_code == 1);
    CleanModel *m = clean_run_lock(r);
    CHECK(m->error_line && !strcmp(m->error_why, "bad_data_dir") && !m->run_stopped);
    clean_run_unlock(r);
    /* a slow scan that is stopped: STOPPED, never OK */
    stub_mode(L"slow");
    CHECK(clean_run_scan(r, NULL));
    Sleep(300);
    DWORD t0 = GetTickCount();
    clean_run_stop(r);
    CHECK(wait_idle(r, 5000));
    DWORD took = GetTickCount() - t0;
    clean_run_poll(r, &poll_buf);
    printf("  slow scan stop: result %d after %lu ms\n", poll_buf.result, (unsigned long)took);
    CHECK(poll_buf.result == CLEAN_RES_STOPPED && took < 3000);
    stub_mode(NULL);
    clean_run_free(r);
}

TEST(stub_queue_stop) {
    CleanRun *r = stub_run();
    CHECK(r != NULL);
    if (!r) return;
    stub_mode(L"slowqueue");
    CleanJob jobs[3] = { { CLEAN_RUN_FEEDBACK, "keep", "C:\\stub\\a" }, { CLEAN_RUN_FEEDBACK, "keep", "C:\\stub\\b" },
                         { CLEAN_RUN_FEEDBACK, "keep", "C:\\stub\\c" } };
    CHECK(clean_run_queue(r, jobs, 3));
    Sleep(150);
    clean_run_stop(r);
    CHECK(wait_idle(r, 10000));
    clean_run_poll(r, &poll_buf);
    printf("  stopped queue: result %d, %d of 3 jobs done, %d feedback runs\n", poll_buf.result, poll_buf.jobs_done,
           marker_count("feedback keep"));
    CHECK(poll_buf.last == CLEAN_RUN_FEEDBACK && poll_buf.result == CLEAN_RES_STOPPED);
    CHECK(poll_buf.jobs_done == 1 && marker_count("feedback keep") == 1);   /* the job in work completes */
    stub_mode(NULL);
    clean_run_free(r);
}

TEST(stub_quit) {
    CleanRun *r = stub_run();
    CHECK(r != NULL);
    if (!r) return;
    if (!stub_scan_dry(r)) { clean_run_free(r); return; }
    CHECK(clean_run_clean(r));
    CHECK(wait_results(r, 1, 10000));
    DWORD t0 = GetTickCount();
    clean_run_free(r);   /* the pipe closes: the stub completes */
    DWORD took = GetTickCount() - t0;
    printf("  free during a clean: %lu ms, the stub saw the end of its input: %d\n", (unsigned long)took,
           marker_count("eof"));
    CHECK(took < 10000);
    CHECK(marker_count("eof") == 1);
}

/* CONQUEROR_STATE_DIR is set, and the data folder cannot be made from it: the run fails with a text, and no program
 * starts (it never falls back to the data folder of Ravager). */
TEST(stub_data_dir_not_made) {
    wchar_t old[MAX_PATH * 2];
    GetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", old, MAX_PATH * 2);
    enum { LONG_N = 32760 };   /* the join with the folder "ravager" does not fit in a path */
    wchar_t *v = malloc(sizeof *v * (LONG_N + 1));
    if (!v) return;
    for (int i = 0; i < LONG_N; i++) v[i] = L'a';
    v[LONG_N] = 0;
    CHECK(SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", v));
    free(v);
    wchar_t *data = malloc(sizeof *data * 32768);
    bool wanted = false;
    bool made = data && clean_data_dir(data, 32768, &wanted);
    printf("  long CONQUEROR_STATE_DIR: made %d, wanted %d, length %d\n", made, wanted, made ? (int)wcslen(data) : 0);
    CHECK(!made && wanted);
    free(data);
    CleanRun *r = stub_run();
    CHECK(r != NULL);
    if (r) {
        CHECK(!clean_run_scan(r, NULL));
        clean_run_poll(r, &poll_buf);
        printf("  data folder not made: result %d, error \"%s\"\n", poll_buf.result, poll_buf.error);
        CHECK(poll_buf.result == CLEAN_RES_FAILED && strstr(poll_buf.error, "CONQUEROR_STATE_DIR") != NULL);
        clean_run_free(r);
    }
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", old);
    /* not set: not wanted */
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", NULL);
    wchar_t d2[MAX_PATH];
    wanted = true;
    CHECK(!clean_data_dir(d2, MAX_PATH, &wanted) && !wanted);
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", old);
}

/* ---- part 2: the real ravager.exe ---- */

TEST(not_found) {
    CleanRun *r = clean_run_new(on_wake);
    CHECK(r != NULL);
    if (!r) return;
    clean_run_set_exe(r, L"C:\\no such folder\\ravager" PLAT_EXE);
    CHECK(!clean_run_scan(r, NULL));
    clean_run_poll(r, &poll_buf);
    CHECK(poll_buf.state == CLEAN_IDLE && poll_buf.ended == 1);
    CHECK(poll_buf.last == CLEAN_RUN_SCAN && poll_buf.result == CLEAN_RES_NOT_FOUND);
    CHECK(!clean_run_list(r));
    clean_run_poll(r, &poll_buf);
    CHECK(poll_buf.ended == 2 && poll_buf.result == CLEAN_RES_NOT_FOUND);
    /* a queue with a bad job never starts */
    CleanJob bad = { CLEAN_RUN_FEEDBACK, "delete", "C:\\x" };
    clean_run_set_exe(r, ravager);
    CHECK(!clean_run_queue(r, &bad, 1));
    CleanJob rel = { CLEAN_RUN_UNFOLD, NULL, "-x" };
    CHECK(!clean_run_queue(r, &rel, 1));
    /* a dry run with no marked item and a clean with no dry run never start */
    CHECK(!clean_run_dry(r));
    CHECK(!clean_run_clean(r));
    clean_run_poll(r, &poll_buf);
    CHECK(poll_buf.ended == 2);
    clean_run_free(r);
}

TEST(scan_and_dry_run) {
    fx_dir(L"proj");
    fx_dir(L"proj\\src");
    fx_dir(L"proj\\target");
    fx_dir(L"proj\\target\\debug");
    fx_file(L"proj\\Cargo.toml", "[package]\nname = \"fx\"\nversion = \"0.1.0\"\nedition = \"2021\"\n");
    fx_file(L"proj\\src\\main.rs", "fn main() {}\n");
    char big[4096];
    memset(big, 'x', sizeof big - 1);
    big[sizeof big - 1] = 0;
    fx_file(L"proj\\target\\debug\\fx.exe", big);
    fx_file(L"proj\\target\\debug\\fx.d", big);
    wchar_t proj[MAX_PATH * 2];
    fx_path(proj, L"proj");
    char proj8[MAX_PATH * 4];
    WideCharToMultiByte(CP_UTF8, 0, proj, -1, proj8, sizeof proj8, NULL, NULL);

    CleanRun *r = clean_run_new(on_wake);
    CHECK(r != NULL);
    if (!r) return;
    clean_run_set_exe(r, ravager);
    LONG w0 = wakes;
    CHECK(clean_run_scan(r, proj8));
    CHECK(clean_run_busy(r));
    CHECK(!clean_run_scan(r, proj8));   /* one run at a time */
    CHECK(!clean_run_list(r));
    CHECK(wait_idle(r, 120000));
    clean_run_poll(r, &poll_buf);
    printf("  scan: result %d, exit code %d, error \"%s\"\n", poll_buf.result, poll_buf.exit_code, poll_buf.error);
    CHECK(poll_buf.last == CLEAN_RUN_SCAN && poll_buf.result == CLEAN_RES_OK);
    CHECK(poll_buf.exit_code == 0 || poll_buf.exit_code == 2);
    CHECK(wakes > w0);
    int marked = 0;
    CleanModel *m = clean_run_lock(r);
    CHECK(m->hello && !m->wrong_version && m->scan_done && m->bad_lines == 0);
    printf("  scan: hello %s (rules %s), done with %d candidates, %d items, %d marked\n", m->tool_version,
           m->rules_version, m->done_candidates, m->n_items, m->n_marked);
    CHECK(m->done_candidates == m->n_items);
    for (int i = 0; i < m->n_items; i++)
        printf("  candidate: group %s, category %s, rule %s\n", m->items[i]->group == CLEAN_SAFE ? "safe" : "review",
               m->items[i]->category, m->items[i]->rule);
    /* a review item has no mark at the start: mark it, so the dry run (with --review) has an item. A dry run
     * changes nothing on the disk. */
    if (m->n_marked == 0) clean_mark_group(m, CLEAN_REVIEW, true);
    marked = m->n_marked;
    clean_run_unlock(r);

    /* the data folder of the child is a folder of the fixture */
    wchar_t data[MAX_PATH * 2], want[MAX_PATH * 2];
    bool wanted = false;
    CHECK(clean_data_dir(data, MAX_PATH * 2, &wanted) && wanted);
    fx_path(want, L"state\\ravager");
    CHECK_WSTR(data, want);
    CHECK(GetFileAttributesW(want) != INVALID_FILE_ATTRIBUTES);

    if (marked > 0) {
        CHECK(clean_run_dry(r));
        CHECK(wait_idle(r, 120000));
        clean_run_poll(r, &poll_buf);
        printf("  dry run: result %d, exit code %d, error \"%s\"\n", poll_buf.result, poll_buf.exit_code, poll_buf.error);
        CHECK(poll_buf.last == CLEAN_RUN_DRY && poll_buf.result == CLEAN_RES_OK && poll_buf.dry_ready);
        m = clean_run_lock(r);
        CHECK(m->hello && m->clean_done && m->dry_run && !m->run_stopped);
        CHECK(m->n_results == marked);
        int other = 0;
        for (int i = 0; i < m->n_results; i++)
            if (m->results[i].outcome != CLEAN_WOULD_CLEAN && m->results[i].outcome != CLEAN_KEPT) other++;
        CHECK(other == 0 && m->done_would_clean + m->done_kept == marked);
        printf("  dry run: done with %d would_clean, %d kept\n", m->done_would_clean, m->done_kept);
        clean_run_unlock(r);
        /* nothing was moved: the files are still there */
        wchar_t p[MAX_PATH * 2];
        fx_path(p, L"proj\\target\\debug\\fx.exe");
        CHECK(GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES);
    } else {
        printf("  dry run: skipped, the scan gave no marked item (a new project can be too new)\n");
    }
    /* the file of --from is gone after the run */
    wchar_t lists[MAX_PATH * 2];
    fx_path(lists, L"state\\clean");
    CHECK(count_lists(lists) == 0);

    /* the list of excluded paths reads the data folder of the fixture: the child has RAVAGER_DATA_DIR when it lists
     * the exclusion that the test puts in <fixture>\\state\\ravager\\feedback.jsonl (DESIGN.md of Ravager, 9.5) */
    char line[MAX_PATH * 8], esc[MAX_PATH * 8];
    size_t k = 0;
    for (const char *c = proj8; *c && k + 2 < sizeof esc; c++) {
        /* test-text: off (a JSON escape, not a path) */
        if (*c == '\\' || *c == '"') esc[k++] = '\\';
        /* test-text: on */
        esc[k++] = *c;
    }
    esc[k] = 0;
    snprintf(line, sizeof line, "{\"v\":1,\"time\":\"2026-12-20T00:00:00Z\",\"decision\":\"keep-always\",\"path\":\"%s\"}\n", esc);
    wchar_t fb[MAX_PATH * 2];
    fx_path(fb, L"state\\ravager\\feedback.jsonl");
    FILE *f = _wfopen(fb, L"wb");
    CHECK(f != NULL);
    if (f) { fputs(line, f); fclose(f); }
    CHECK(clean_run_list(r));
    CHECK(wait_idle(r, 60000));
    clean_run_poll(r, &poll_buf);
    printf("  list: result %d, exit code %d, error \"%s\"\n", poll_buf.result, poll_buf.exit_code, poll_buf.error);
    CHECK(poll_buf.last == CLEAN_RUN_LIST && poll_buf.result == CLEAN_RES_OK && poll_buf.exit_code == 0);
    CHECK(poll_buf.jobs_done == 0 || poll_buf.jobs_done == 1);
    m = clean_run_lock(r);
    printf("  list: %d excluded paths\n", m->n_excludes);
    CHECK(m->n_excludes == 1 && m->excludes[0].path && _stricmp(m->excludes[0].path, proj8) == 0);
    /* the list run does not change the items of the scan */
    CHECK(m->scan_done);
    clean_run_unlock(r);
    clean_run_free(r);
}

TEST(stop_scan) {
    CleanRun *r = clean_run_new(on_wake);
    CHECK(r != NULL);
    if (!r) return;
    clean_run_set_exe(r, ravager);
    CHECK(clean_run_scan(r, NULL));   /* the PC: long enough to stop it; it only reads */
    Sleep(400);
    DWORD t0 = GetTickCount();
    clean_run_stop(r);
    clean_run_poll(r, &poll_buf);
    CHECK(poll_buf.state == CLEAN_IDLE || poll_buf.stopping);
    CHECK(wait_idle(r, 5000));
    DWORD took = GetTickCount() - t0;
    clean_run_poll(r, &poll_buf);
    printf("  stop: result %d after %lu ms\n", poll_buf.result, (unsigned long)took);
    CHECK(poll_buf.result == CLEAN_RES_STOPPED);   /* OK would mean that the stop did nothing */
    CHECK(took < 3000);
    /* the free of a run in work ends quickly too (a scan is killed) */
    CHECK(clean_run_scan(r, NULL));
    Sleep(200);
    t0 = GetTickCount();
    clean_run_free(r);
    took = GetTickCount() - t0;
    printf("  free during a scan: %lu ms\n", (unsigned long)took);
    CHECK(took < 3000);
}

/* The clean with administrator rights, with no prompt: a copy of ConquerorAdmin.exe that has the stub next to it as
 * ravager.exe. The output and the cancel go through the pipes of plat_admin_pipe. */
#ifdef _WIN32
TEST(stub_admin_clean) {
    wchar_t here[MAX_PATH * 2], admin[MAX_PATH * 2], rav[MAX_PATH * 2];
    wcscpy(here, stub);
    wchar_t *slash = wcsrchr(here, L'\\');
    if (slash) wcscpy(slash + 1, L"ConquerorAdmin" PLAT_EXE);
    fx_dir(L"adm");
    fx_path(admin, L"adm\\ConquerorAdmin" PLAT_EXE);
    fx_path(rav, L"adm\\ravager" PLAT_EXE);
    CHECK(CopyFileW(here, admin, FALSE) && CopyFileW(stub, rav, FALSE));
    DeleteFileW(marker);
    stub_mode(L"admin");
    CleanRun *r = clean_run_new(on_wake);
    CHECK(r != NULL);
    if (!r) return;
    clean_run_set_exe(r, stub);
    clean_run_set_admin(r, admin, true);
    CHECK(clean_run_scan(r, NULL) && wait_idle(r, 10000));
    CHECK(!clean_run_clean_admin(r, NULL));   /* no dry run yet */
    CHECK(clean_run_dry(r) && wait_idle(r, 10000));
    CleanModel *m = clean_run_lock(r);
    uint64_t bytes = 0;
    CHECK(clean_confirmed_count(m, NULL) == 1 && clean_admin_count(m, &bytes, NULL) == 1 && bytes == 100);
    clean_run_unlock(r);
    CHECK(clean_run_clean_admin(r, NULL));
    for (int i = 0; i < 300; i++) {   /* the stub gives s1, then it waits for the cancel */
        m = clean_run_lock(r);
        int n = m->n_results;
        clean_run_unlock(r);
        if (n) break;
        Sleep(20);
    }
    clean_run_stop(r);
    CHECK(wait_idle(r, 10000));
    clean_run_poll(r, &poll_buf);
    printf("  admin clean: result %d, exit code %d, error \"%s\"\n", poll_buf.result, poll_buf.exit_code, poll_buf.error);
    CHECK(poll_buf.result == CLEAN_RES_STOPPED && poll_buf.exit_code == 3);
    m = clean_run_lock(r);
    CHECK(m->clean_done && m->n_results == 2 && m->done_cleaned == 1);
    clean_run_unlock(r);
    clean_run_clean_handled(r);
    char text[256] = "";
    FILE *f = _wfopen(marker, L"rb");
    if (f) { size_t n = fread(text, 1, sizeof text - 1, f); text[n] = 0; fclose(f); }
    CHECK(strstr(text, "lines 2 data yes") != NULL && strstr(text, "eof") != NULL);
    /* a helper that ends with no pipe gives an error, not a hang: the stub is not the helper */
    CHECK(clean_run_scan(r, NULL) && wait_idle(r, 10000));
    CHECK(clean_run_dry(r) && wait_idle(r, 10000));
    clean_run_set_admin(r, stub, true);
    CHECK(clean_run_clean_admin(r, NULL) && wait_idle(r, 10000));
    clean_run_poll(r, &poll_buf);
    CHECK(poll_buf.result == CLEAN_RES_FAILED && poll_buf.error[0]);
    clean_run_free(r);
    stub_mode(NULL);
}
#endif

#ifdef _MSC_VER
/* Windows gives the exit code before the process is at its end: the lines after that must arrive too. */
TEST(stub_late_exit) {
    CleanRun *r = stub_run();
    stub_mode(L"lateexit");
    CHECK(r && clean_run_scan(r, NULL) && wait_idle(r, 10000));
    clean_run_poll(r, &poll_buf);
    CHECK(poll_buf.result == CLEAN_RES_OK);
    clean_run_free(r);
    stub_mode(NULL);
}
#endif

/* A program that writes all its lines at its end and is gone at once: no line may be lost. */
static void stub_at_once(void) {
    wchar_t dir[MAX_PATH * 2], file[MAX_PATH * 2 + 8];
    _snwprintf(dir, MAX_PATH * 2, L"%ls.d", marker);
    CreateDirectoryW(dir, NULL);
    _snwprintf(file, MAX_PATH * 2 + 8, L"%ls\\scan", dir);
    FILE *f = _wfopen(file, L"wb");
    CHECK(f != NULL);
    if (!f) return;
    fputs("{\"v\":1,\"type\":\"hello\",\"tool\":\"ravager\",\"version\":\"0\",\"rules\":\"x\"}\n"
          "{\"v\":1,\"type\":\"candidate\",\"id\":\"a\",\"path\":\"C:\\\\stub\\\\a\",\"kind\":\"dir\",\"size\":1,\"group\":\"safe\",\"category\":\"build\",\"blocked_by\":[]}\n"
          "{\"v\":1,\"type\":\"done\",\"candidates\":1,\"skipped\":0}\n", f);
    fclose(f);
    SetEnvironmentVariableW(L"CLEAN_STUB_DIR", dir);
    stub_mode(L"files");
    CleanRun *r = stub_run();
    int bad = 0;
    for (int i = 0; r && i < 60; i++) {
        bool ok = clean_run_scan(r, NULL) && wait_idle(r, 20000);
        clean_run_poll(r, &poll_buf);
        CleanModel *m = clean_run_lock(r);
        ok = ok && poll_buf.result == CLEAN_RES_OK && m->n_items == 1;
        clean_run_unlock(r);
        if (!ok && !bad++) printf("  run %d: result %d, exit %d, %s\n", i, (int)poll_buf.result, poll_buf.exit_code, poll_buf.error);
    }
    CHECK(bad == 0);
    if (bad) printf("  %d of 60 runs lost their lines\n", bad);
    clean_run_free(r);
    stub_mode(NULL);
    SetEnvironmentVariableW(L"CLEAN_STUB_DIR", NULL);
    DeleteFileW(file);
    RemoveDirectoryW(dir);
}

int main(void) {
    fx_begin(L"clean_run");
    wchar_t state[MAX_PATH * 2];
    fx_path(state, L"state");
    CreateDirectoryW(state, NULL);
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", state);   /* RAVAGER_DATA_DIR goes to the fixture */
    SetEnvironmentVariableW(L"RAVAGER_DATA_DIR", NULL);
    /* the stub is next to this test program */
    GetModuleFileNameW(NULL, stub, MAX_PATH * 2);
    wchar_t *slash = wcsrchr(stub, L'\\');
    if (slash) wcscpy(slash + 1, L"clean_stub" PLAT_EXE);
    fx_path(marker, L"stub-mark.txt");
    SetEnvironmentVariableW(L"CLEAN_STUB_MARK", marker);
    CHECK(GetFileAttributesW(stub) != INVALID_FILE_ATTRIBUTES);
    RUN(stub_removed);
    RUN(stub_stop_clean);
    RUN(stub_failures);
    RUN(stub_at_once);
#ifdef _MSC_VER
    RUN(stub_late_exit);
#endif
    RUN(stub_queue_stop);
    RUN(stub_quit);
#ifdef _WIN32
    RUN(stub_admin_clean);
#endif
    RUN(stub_data_dir_not_made);
    if (!fs_find_tool(L"CONQUEROR_RAVAGER", L"ravager" PLAT_EXE, ravager, 32768)) {
        printf("ravager.exe was not found: part 2 skipped\n");
        fx_end();
        int e = TEST_EXIT();
        return e ? e : 77;
    }
    RUN(not_found);
    RUN(scan_and_dry_run);
    RUN(stop_scan);
    fx_end();
    return TEST_EXIT();
}
