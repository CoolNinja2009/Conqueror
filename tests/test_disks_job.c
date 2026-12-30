/* test-text: as it is
 * test_disks_job.c: the job client of the Disks view (src/disks_job.c) against tests/disks_stub.c, and the journal reader.
 * No test opens a session of the platform layer while the stub is set, and no test touches a disk. */
#include "test.h"

#include <stdlib.h>

#include "disks.h"
#include "plat/plat_sync.h"
#include "plat/plat_time.h"

static wchar_t stub[MAX_PATH * 2], logfile[MAX_PATH * 2];
static PlatAtomic wakes;
static void wake(void) { plat_atomic_inc(&wakes); }

static DiskPartInfo part = { .number = 3, .start = 1048576, .length = 1000000000, .kind = DISK_PART_DATA, .fs = "NTFS" };
static DiskInfo disk;

static DiskRequest request(DiskOp op) {
    DiskRequest r = { .op = op, .disk = &disk, .part = &part };
    strcpy(r.fs, "NTFS");
    strcpy(r.label, "Data");
    return r;
}

static void stub_mode(const char *mode) {
    wchar_t w[64] = {0};
    for (int i = 0; mode[i] && i < 63; i++) w[i] = (wchar_t)mode[i];
    SetEnvironmentVariableW(L"DISKS_STUB", w);
    /* one log for each case: the engine of the case before can still write its last lines */
    static int cases;
    wchar_t name[32];
    _snwprintf(name, 32, L"stub-log-%d.txt", ++cases);
    fx_path(logfile, name);
    SetEnvironmentVariableW(L"DISKS_STUB_LOG", logfile);
}

static char log_text[65536];
static const char *read_log(void) {
    log_text[0] = 0;
    FILE *f = _wfopen(logfile, L"rb");
    if (f) {
        size_t n = fread(log_text, 1, sizeof log_text - 1, f);
        log_text[n] = 0;
        fclose(f);
    }
    return log_text;
}

static int count(const char *text, const char *what) {
    int n = 0;
    for (const char *p = text; (p = strstr(p, what)) != NULL; p += strlen(what)) n++;
    return n;
}

static bool wait_log(const char *what) {
    uint64_t until = plat_ticks_ms() + 10000;
    while (!strstr(read_log(), what)) {
        if (plat_ticks_ms() > until) return false;
        plat_sleep(10);
    }
    return true;
}

static DiskJobView view;
static DiskJobState state_of(DisksJob *j) {
    disk_view_free(&view);
    disks_job_view(j, &view);
    return view.state;
}

static bool wait_state(DisksJob *j, DiskJobState want) {
    uint64_t until = plat_ticks_ms() + 10000;
    while (state_of(j) != want) {
        if (plat_ticks_ms() > until) {
            printf("  state %d, not %d (code %s, %s)\n", view.state, want, view.code, view.message ? view.message : "");
            return false;
        }
        plat_sleep(5);
    }
    return true;
}

static DisksJob *start(const char *mode) {
    stub_mode(mode);
    DisksJob *j = disks_job_new(wake);
    DiskRequest r = request(DISK_OP_FORMAT);
    CHECK(disks_job_plan(j, &r, NULL));
    return j;
}

/* A plan that fails: no apply can follow, and none goes out. */
static void plan_fails(const char *mode, const char *code) {
    DisksJob *j = start(mode);
    bool failed = wait_state(j, DISK_JOB_FAILED);
    CHECK(failed);
    if (!failed || strcmp(view.code, code)) printf("  mode %s: code %s\n", mode, view.code);
    CHECK(!strcmp(view.code, code));
    CHECK(!view.can_apply && view.plan == 0);
    CHECK(!disks_job_apply(j));
    plat_sleep(50);
    CHECK(count(read_log(), "\"req\":\"apply\"") == 0);
    CHECK(state_of(j) == DISK_JOB_FAILED);
    disks_job_free(j, 5000);
}

TEST(plan_and_apply) {
    DisksJob *j = start("ok");
    uint32_t rev = disks_job_revision(j);
    CHECK(!disks_job_apply(j));                 /* not before the plan */
    CHECK(wait_state(j, DISK_JOB_PLANNED));
    CHECK(disks_job_revision(j) != rev || view.state == DISK_JOB_PLANNED);
    CHECK(view.can_apply && view.plan == 7 && view.op == DISK_OP_FORMAT);
    CHECK(view.loses_data);                     /* a format loses data, whatever the engine says */
    CHECK(view.n_checks == 2 && view.checks[0].status == DISK_CHECK_OK && view.checks[1].status == DISK_CHECK_WARN);
    CHECK(view.n_checks == 2 && view.checks[1].detail && !strcmp(view.checks[1].detail, "low \"battery\""));
    CHECK(view.n_checks == 2 && view.checks[0].fix == NULL);
    CHECK(view.n_steps == 1 && view.steps[0].partition == 3 && view.steps[0].length == 1048576);
    CHECK(view.max == 20000000000000ull && view.min == 1048576);
    CHECK(view.warnings && !strcmp(view.warnings, "slow disk"));
    CHECK(!disks_job_busy(j));
    CHECK(disks_job_apply(j));
    CHECK(!disks_job_apply(j));                 /* one time */
    CHECK(wait_state(j, DISK_JOB_DONE));
    CHECK(!disks_job_apply(j) && !disks_job_stop(j) && !view.can_apply && view.plan == 0);
    CHECK(view.done == 50 && view.total == 100 && view.rate == 10 && view.step == 1 && !strcmp(view.phase, "format"));
    CHECK(view.warnings && strstr(view.warnings, "slow disk\nalmost"));
    const char *log = read_log();
    CHECK(count(log, "\"req\":\"apply\"") == 1 && count(log, "\"req\":\"plan\"") == 1);
    CHECK(strstr(log, "{\"v\":1,\"id\":2,\"req\":\"apply\",\"plan\":7}") != NULL);
    CHECK(plat_atomic_get(&wakes) > 0);

    /* the session stays open for the next plan */
    DiskRequest r = request(DISK_OP_LABEL);
    CHECK(disks_job_plan(j, &r, NULL));
    CHECK(wait_state(j, DISK_JOB_PLANNED));
    CHECK(!view.loses_data && view.op == DISK_OP_LABEL && view.warnings && !strstr(view.warnings, "almost"));
    CHECK(count(read_log(), "\"req\":\"plan\"") == 2);
    /* a new plan takes the old one back, at once */
    CHECK(disks_job_plan(j, &r, NULL));
    CHECK(!disks_job_apply(j));
    CHECK(wait_state(j, DISK_JOB_PLANNED));
    disks_job_free(j, 5000);
    CHECK(wait_log("\"req\":\"close\""));
    CHECK(count(read_log(), "\"req\":\"apply\"") == 1);
}

TEST(requests_that_are_not_valid) {
    stub_mode("ok");
    DisksJob *j = disks_job_new(NULL);
    DiskRequest r = request(DISK_OP_FORMAT);
    disk.system = true;
    CHECK(!disks_job_plan(j, &r, NULL));
    disk.system = false;
    strcpy(r.fs, "reiserfs");
    CHECK(!disks_job_plan(j, &r, NULL));
    CHECK(state_of(j) == DISK_JOB_IDLE && !disks_job_apply(j) && !disks_job_stop(j));
    DiskHealth h;
    CHECK(!disks_job_health_result(j, &h));
    disks_job_free(j, 0);
    CHECK(!read_log()[0]);                      /* no session started */
}

TEST(plans_that_must_not_apply) {
    static const struct { const char *mode; DiskJobState state; } cases[] = {
        { "check_fail", DISK_JOB_PLANNED }, { "check_status", DISK_JOB_PLANNED }, { "cant_apply", DISK_JOB_PLANNED },
    };
    for (int i = 0; i < 3; i++) {
        DisksJob *j = start(cases[i].mode);
        CHECK(wait_state(j, cases[i].state));
        CHECK(!view.can_apply);
        CHECK(!disks_job_apply(j));
        plat_sleep(50);
        CHECK(count(read_log(), "\"req\":\"apply\"") == 0);
        disks_job_free(j, 5000);
    }
    /* an unknown check that is `ok` stays in the view with its text, and does not stop the job */
    DisksJob *j = start("check_unknown_ok");
    CHECK(wait_state(j, DISK_JOB_PLANNED) && view.can_apply);
    CHECK(view.n_checks == 1 && !strcmp(view.checks[0].id, "a_new_check"));
    disks_job_free(j, 5000);
}

TEST(broken_plans) {
    plan_fails("unknown_event", "protocol");
    plan_fails("broken_plan", "protocol");
    plan_fails("not_event", "protocol");
    plan_fails("event_wrong_v", "protocol");
    plan_fails("no_id", "protocol");
    plan_fails("done_in_plan", "protocol");
    plan_fails("long_line", "protocol");
    plan_fails("plan_without_checks", "protocol");
    plan_fails("plan_number", "protocol");
    plan_fails("plan_other_op", "protocol");
    plan_fails("ready_wrong_v", "protocol");
    plan_fails("error_before_ready", "denied");
    plan_fails("end_before_ready", "engine");
    plan_fails("end_in_plan", "engine");
    plan_fails("error_plan", "identity");
    plan_fails("few_ops", "unsupported");
}

/* The list of the Windows engine is long, and its last words are repair and clone. */
TEST(all_operations_of_the_engine) {
    stub_mode("all_ops");
    DisksJob *j = disks_job_new(wake);
    DiskRequest r = request(DISK_OP_REPAIR);
    CHECK(disks_job_plan(j, &r, NULL));
    CHECK(wait_state(j, DISK_JOB_PLANNED));
    disks_job_free(j, 5000);
}

TEST(plan_taken_back) {
    static const struct { const char *mode, *code; } cases[] = {
        { "error_after_plan", "busy" }, { "error_later", "identity" }, { "end_after_plan", "engine" }, { "two_plans", "protocol" },
    };
    for (int i = 0; i < 4; i++) {
        DisksJob *j = start(cases[i].mode);
        CHECK(wait_state(j, DISK_JOB_FAILED));
        CHECK(!strcmp(view.code, cases[i].code) && !view.can_apply);
        CHECK(!disks_job_apply(j));
        CHECK(count(read_log(), "\"req\":\"apply\"") == 0);
        disks_job_free(j, 5000);
    }
    /* apply while the error is on its way: it must not go out, or the job must still not be done */
    DisksJob *j = start("error_later");
    CHECK(wait_state(j, DISK_JOB_PLANNED));
    CHECK(wait_log("error sent"));
    disks_job_apply(j);
    CHECK(wait_state(j, DISK_JOB_FAILED));
    CHECK(count(read_log(), "\"req\":\"apply\"") == 0);
    disks_job_free(j, 5000);
}

TEST(events_of_old_requests) {
    DisksJob *j = start("old_id");
    CHECK(wait_state(j, DISK_JOB_PLANNED) && view.can_apply && view.n_checks == 2);
    disks_job_free(j, 5000);
    j = start("second_plan_old_events");
    CHECK(wait_state(j, DISK_JOB_PLANNED));
    DiskRequest r = request(DISK_OP_FORMAT);
    CHECK(disks_job_plan(j, &r, NULL));
    CHECK(wait_state(j, DISK_JOB_PLANNED) && view.can_apply);
    disks_job_free(j, 5000);
}

static void job_ends(const char *mode, DiskJobState end, const char *code) {
    DisksJob *j = start(mode);
    CHECK(wait_state(j, DISK_JOB_PLANNED) && view.can_apply);
    CHECK(disks_job_apply(j));
    bool ok = wait_state(j, end);
    CHECK(ok);
    if (strcmp(view.code, code)) printf("  mode %s: code %s\n", mode, view.code);
    CHECK(!strcmp(view.code, code));
    CHECK(!disks_job_apply(j) && !disks_job_busy(j));
    CHECK(count(read_log(), "\"req\":\"apply\"") == 1);
    disks_job_free(j, 5000);
}

TEST(broken_jobs) {
    job_ends("job_error", DISK_JOB_FAILED, "io");
    job_ends("job_end", DISK_JOB_FAILED, "engine");
    job_ends("job_end_code", DISK_JOB_FAILED, "engine");
    job_ends("job_broken", DISK_JOB_FAILED, "protocol");
    job_ends("job_unknown", DISK_JOB_FAILED, "protocol");
    job_ends("job_wrong_v", DISK_JOB_FAILED, "protocol");
    job_ends("job_plan_again", DISK_JOB_FAILED, "protocol");
    job_ends("job_old_done", DISK_JOB_FAILED, "engine");
}

TEST(stop) {
    DisksJob *j = start("job_wait");
    CHECK(wait_state(j, DISK_JOB_PLANNED));
    CHECK(!disks_job_stop(j));                  /* nothing runs */
    CHECK(disks_job_apply(j) && disks_job_busy(j));
    DiskRequest r = request(DISK_OP_FORMAT);
    CHECK(!disks_job_plan(j, &r, NULL));        /* no new plan during a job */
    CHECK(!disks_job_health(j, &disk, NULL));
    CHECK(wait_log("\"req\":\"apply\""));
    CHECK(disks_job_stop(j));
    CHECK(!disks_job_stop(j));
    CHECK(wait_state(j, DISK_JOB_STOPPED) && view.resumable && !disks_job_apply(j));
    CHECK(count(read_log(), "\"req\":\"stop\"") == 1);
    disks_job_free(j, 5000);

    /* a broken line does not stop the engine; the user can, and the job stops */
    j = start("job_broken_wait");
    CHECK(wait_state(j, DISK_JOB_PLANNED) && disks_job_apply(j));
    CHECK(wait_log("\"req\":\"apply\""));
    plat_sleep(200);
    CHECK(state_of(j) == DISK_JOB_RUNNING && count(read_log(), "\"req\":\"stop\"") == 0);
    CHECK(disks_job_stop(j));
    CHECK(wait_state(j, DISK_JOB_STOPPED));
    disks_job_free(j, 5000);

    /* a stop during the plan */
    j = start("silent");
    CHECK(wait_log("\"req\":\"plan\""));
    CHECK(disks_job_stop(j) && state_of(j) == DISK_JOB_STOPPED);
    CHECK(!disks_job_apply(j));
    CHECK(wait_log("eof"));
    disks_job_free(j, 5000);
}

TEST(free_during_a_job) {
    for (int wait = 0; wait <= 1; wait++) {
        DisksJob *j = start("job_wait");
        CHECK(wait_state(j, DISK_JOB_PLANNED) && disks_job_apply(j));
        CHECK(wait_log("\"req\":\"apply\""));
        disks_job_free(j, wait ? 5000 : 0);
        CHECK(wait_log("\"req\":\"stop\""));
        CHECK(wait_log("eof"));
    }
    /* free right after apply or during the plan: whatever went out, a job that started also got its stop */
    for (int i = 0; i < 6; i++) {
        DisksJob *j = start("job_wait");
        if (i & 1) {
            CHECK(wait_state(j, DISK_JOB_PLANNED) && disks_job_apply(j));
        }
        disks_job_free(j, 5000);
        const char *log = read_log();
        CHECK(!strstr(log, "\"req\":\"apply\"") || strstr(log, "\"req\":\"stop\""));
    }
}

TEST(health) {
    stub_mode("ok");
    DisksJob *j = disks_job_new(wake);
    DiskHealth h;
    CHECK(disks_job_health(j, &disk, NULL));
    uint64_t until = plat_ticks_ms() + 10000;
    bool got = false;
    while (!(got = disks_job_health_result(j, &h)) && plat_ticks_ms() < until) plat_sleep(5);
    CHECK(got);
    CHECK(h.level == DISK_HEALTH_WATCH && h.detailed && !h.needs_admin && h.celsius == 41 && h.wear_percent == 7);
    CHECK(h.hours == 1234 && h.bad_sectors == 8 && h.media_errors == -1 && h.unsafe_stops == -1);
    CHECK(h.bytes_written == 20000000000000ll && !strcmp(h.reason, "8 bad sectors"));
    CHECK(!disks_job_health_result(j, &h));     /* one time */
    CHECK(state_of(j) == DISK_JOB_IDLE && !disks_job_apply(j));
    CHECK(strstr(read_log(), "\"req\":\"health\"") != NULL);
    disks_job_free(j, 5000);
    static const char *const bad[] = { "health_error", "health_bad", "health_end", "end_before_ready" };
    for (int i = 0; i < 4; i++) {
        stub_mode(bad[i]);
        j = disks_job_new(NULL);
        CHECK(disks_job_health(j, &disk, NULL));
        until = plat_ticks_ms() + 10000;
        while (!(got = disks_job_health_result(j, &h)) && plat_ticks_ms() < until) plat_sleep(5);
        CHECK(got && h.level == DISK_HEALTH_NONE && !h.detailed && h.celsius == -1);
        disks_job_free(j, 5000);
    }
}

TEST(resume) {
    stub_mode("ok");
    DisksJob *j = disks_job_new(NULL);
    DiskRequest r = { .op = DISK_OP_RESUME, .disk = &disk };
#ifdef _WIN32
    CHECK(disks_job_plan(j, &r, NULL));
    CHECK(wait_state(j, DISK_JOB_PLANNED) && disks_job_apply(j));
    CHECK(wait_state(j, DISK_JOB_DONE));
    CHECK(strstr(read_log(), "\"req\":\"resume\",\"plan\":7}") != NULL && !strstr(read_log(), "\"req\":\"apply\""));
#else
    CHECK(!disks_job_plan(j, &r, NULL));
#endif
    disks_job_free(j, 5000);
}

TEST(a_resize_without_a_size_gives_only_the_range) {
    stub_mode("ok");
    DisksJob *j = disks_job_new(NULL);
    DiskRequest r = request(DISK_OP_RESIZE);
    CHECK(disks_job_plan(j, &r, NULL));
    CHECK(wait_state(j, DISK_JOB_PLANNED));
    CHECK(!view.can_apply && view.max && !disks_job_apply(j));
    disks_job_free(j, 5000);
}

#ifdef DISKS_FAKE
TEST(administrator_prompt_refused) {
    SetEnvironmentVariableW(L"CONQUEROR_DISKS_STUB", NULL);
    DisksJob *j = disks_job_new(NULL);
    DiskRequest r = request(DISK_OP_FORMAT);
    CHECK(disks_job_plan(j, &r, NULL));
    CHECK(wait_state(j, DISK_JOB_FAILED) && !strcmp(view.code, "cancelled") && !disks_job_apply(j));
    disks_job_free(j, 5000);
    SetEnvironmentVariableW(L"CONQUEROR_DISKS_STUB", stub);
}
#endif

/* ---- the journal ------------------------------------------------------------------------------------------------ */

#define G1 "11111111-2222-3333-4444-555555555555"
#define G2 "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee"
#define MOVE_HEAD "disk=2\ndisk_guid=" G1 "\npart_id=" G2 "\norig_type=" G2 \
                  "\nold_start=1048576\nnew_start=2097152\nlength=4194304\n"
#define ALLOC_HEAD "kind=alloc\ndisk=1\ndisk_guid=" G1 "\nsize=1000\ntarget=" G2 "\ndonor=" G2 "\n"

static DiskLeft left;
static bool journal(const char *text) {
    fx_file(L"journal", text);
    return disks_left(&left);
}

TEST(journals) {
    wchar_t path[MAX_PATH * 2];
    fx_path(path, L"journal");
    SetEnvironmentVariableW(L"CONQUEROR_DISKS_JOURNAL", path);
    DeleteFileW(path);
    CHECK(!disks_left(&left));

    CHECK(journal(MOVE_HEAD "chunk=1048576\nphase=copy\ndone=1048576\nend\n"));
    CHECK(!left.unreadable && left.op == DISK_OP_RESUME && left.disk == 2 && !strcmp(left.disk_guid, G1));
    CHECK(left.done == 1048576 && left.total == 4194304);
    CHECK(journal(MOVE_HEAD "chunk=1048576\nphase=copy\ndone=0\nextents=0+1048576,2097152+1048576\nend\n"));
    CHECK(!left.unreadable && left.total == 2097152);
    CHECK(journal(ALLOC_HEAD "done=2\nsteps=3\ns0=shrink:2:x\ns1=move:3:x\ns2=extend:1:x\nend\n"));
    CHECK(!left.unreadable && left.op == DISK_OP_ALLOCATE && left.disk == 1 && left.done == 2 && left.total == 3);
    CHECK(journal(ALLOC_HEAD "done=1\nsteps=2\ns0=shrink:2:x\ns1=move:3:x\ninner=copy:1048576:512\nend\n"));
    CHECK(!left.unreadable && left.done == 1);
#define FILES_HEAD(kind) "kind=" kind "\ndisk=1\ndisk_guid=" G1 "\n"
    static const struct { const char *text; DiskOp op; } files[] = {
        { FILES_HEAD("split") "done=1\nsteps=2\ns0=resize:x:1\ns1=move:x:y:61:61\nend\n", DISK_OP_SPLIT },
        { FILES_HEAD("merge") "done=1\nsteps=2\ns0=move:x:y:61:61\ns1=delete:x\nend\n", DISK_OP_MERGE },
        { FILES_HEAD("recluster") "stage=61\nstage_id=1\nproof=0:x\nmoved=1:2\ndone=1\nsteps=2\ns0=stage:x\ns1=format:x:4096:\nend\n", DISK_OP_CLUSTER },
        { FILES_HEAD("fsconvert") "stage=61\ndone=1\nsteps=2\ns0=stage:x\ns1=restore:x\ndrops=0\nend\n", DISK_OP_CONVERT_FS },
    };
    for (int i = 0; i < 4; i++) {
        CHECK(journal(files[i].text) && !left.unreadable && left.op == files[i].op && left.disk == 1 && left.done == 1 && left.total == 2);
        char cut[512];
        snprintf(cut, sizeof cut, "%.*s", (int)strlen(files[i].text) - 1, files[i].text);
        CHECK(journal(cut) && left.unreadable && left.op == DISK_OP_RESUME);
    }

    static const char *const bad[] = {
        "", "garbage", "{\"a\":1}\n", MOVE_HEAD "chunk=1048576\nphase=copy\nend\n", MOVE_HEAD "chunk=0\nphase=copy\ndone=0\nend\n",
        MOVE_HEAD "chunk=1048576\nphase=other\ndone=0\nend\n", MOVE_HEAD "chunk=1048576\nphase=hide\ndone=4096\nend\n",
        MOVE_HEAD "chunk=1048576\nphase=copy\ndone=9999999\nend\n", MOVE_HEAD "chunk=1048576\nphase=copy\ndone=-1\nend\n",
        MOVE_HEAD "chunk=1048576\nphase=copy\ndone=0\nextents=5+5,1+1\nend\n",
        ALLOC_HEAD "done=4\nsteps=3\ns0=a:\ns1=b:\ns2=c:\nend\n", ALLOC_HEAD "done=0\nsteps=3\ns0=a:\nend\n",
        /* not whole, or a place that is not possible */
        MOVE_HEAD "chunk=1048576\nphase=copy\ndone=0\n", MOVE_HEAD "chunk=1048576\nphase=copy\ndone=0\nen", MOVE_HEAD "chunk=1048576\nphase=copy\ndone=0\nend\nx",
        ALLOC_HEAD "done=2\nsteps=3\ns0=shrink:2:x\ns1=move:3:x\ns2=extend:1:x\n", MOVE_HEAD "chunk=1048576\nphase=copy\ndone=100\nend\n",
        "disk=2\ndisk_guid=" G1 "\npart_id=" G2 "\norig_type=" G2 "\nold_start=1048576\nnew_start=9223372036854774784\nlength=4194304\nchunk=512\nphase=copy\ndone=0\nend\n",
        FILES_HEAD("split") "done=0\nsteps=1\ns0=x:\n", FILES_HEAD("split") "done=2\nsteps=1\ns0=x:\nend\n", FILES_HEAD("merge") "done=0\nsteps=2\ns0=x:\nend\n",
        FILES_HEAD("fsconvert") "done=0\nsteps=0\nend\n", FILES_HEAD("other") "done=0\nsteps=1\ns0=x:\nend\n", "kind=ntfs-shrink\ndisk_guid=" G1 "\n",
    };
    for (int i = 0; i < (int)(sizeof bad / sizeof bad[0]); i++) {
        bool there = journal(bad[i]);
        CHECK(there && left.unreadable);
        if (!there || !left.unreadable) printf("  journal %d\n", i);
    }
    CHECK(journal("kind=split\ndisk=1\ndisk_guid=" G1 "\n") && left.disk == 1 && !strcmp(left.disk_guid, G1));

    DeleteFileW(path);
    CreateDirectoryW(path, NULL);              /* there, but it cannot be read */
    CHECK(disks_left(&left) && left.unreadable && left.disk == -1);
    RemoveDirectoryW(path);
    CHECK(!disks_left(&left));
    SetEnvironmentVariableW(L"CONQUEROR_DISKS_JOURNAL", NULL);
}

int main(void) {
#ifndef CONQUEROR_DEV_TOOLS
    printf("this build has no test program for the disk engine\n");      /* a job would start the real helper */
    return 77;
#endif
    fx_begin(L"disks_job");
    GetModuleFileNameW(NULL, stub, MAX_PATH * 2);
    wchar_t *slash = wcsrchr(stub, FX_SEP[0]);
    if (slash) wcscpy(slash + 1, L"disks_stub" PLAT_EXE);
    SetEnvironmentVariableW(L"CONQUEROR_DISKS_STUB", stub);
    /* without the stub a job would ask for administrator rights: do not run */
    if (GetFileAttributesW(stub) == INVALID_FILE_ATTRIBUTES) {
        printf("disks_stub is missing\n");
        return 1;
    }
    disk.number = 4;
    strcpy(disk.path, "/dev/sdz");
    strcpy(disk.model, "Stub disk");
    strcpy(disk.serial, "STUB1234");
    strcpy(disk.guid, G1);
    disk.size = 2000000000;
    disk.sector = 512;
    disk.style = DISK_GPT;
    disk.parts = &part;
    disk.n_parts = 1;
    RUN(requests_that_are_not_valid);
    RUN(plan_and_apply);
    RUN(plans_that_must_not_apply);
    RUN(broken_plans);
    RUN(plan_taken_back);
    RUN(events_of_old_requests);
    RUN(broken_jobs);
    RUN(stop);
    RUN(free_during_a_job);
    RUN(health);
    RUN(resume);
    RUN(a_resize_without_a_size_gives_only_the_range);
#ifdef DISKS_FAKE
    RUN(administrator_prompt_refused);
#endif
    RUN(journals);
    disk_view_free(&view);
    fx_end();
    return TEST_EXIT();
}
