/* test_seeds.c: seeds with the catalogue, the sources and the service, on the real system part. The service runs on a thread of this
 * process, and the other programs are this test in a new process.
 *
 *   test_seeds [name]             all tests, or one
 *   test_seeds --add <state>      for tools/test_seeds.py: adds the jobs of the standard input, one in each line, with tabs:
 *                                 shrink <path> (copy|link <place>, or archive <place> <item>)... | back <path> | again <path> | check
 *   test_seeds --list <state>     the open jobs and the failed jobs, then the seeds: state, health, path */
#include "arc.h"
#include "miniz.h"
#include "ops.h"
#include "plat/plat_paths.h"
#include "plat/plat_fileop.h"
#include "plat/plat_proc.h"
#include "plat/plat_safety.h"
#include "plat/plat_time.h"
#include "seedfind.h"
#include "seedpack.h"
#include "seedserve.h"
#include "seedsrc.h"
#include "seedview.h"
#include "test.h"
#include "util.h"
#include <stdlib.h>
#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

#define MB (1024u * 1024u)
#define SIZE (9 * MB + 77)
#define LONG (MAX_PATH * 2)
static wchar_t self[LONG], state[LONG];
static SeedsDb *D;
static SeedServeOptions O;
static PlatAtomic quit;
static PlatThread *serving;

/* bytes that a ZIP makes a little smaller */
static uint8_t byte_at(uint64_t seed, uint64_t i) { const uint64_t x = (i / 3 + seed * 977) * 0x9E3779B97F4A7C15ull; return (uint8_t)((x >> 40) & (i & 4096 ? 0xFF : 0x0F)); }

static unsigned serve_thread(void *a) { (void)a; return (unsigned)seeds_serve(state, &O); }
static void serve_start(void) {
    plat_atomic_set(&quit, 0);
    O.quit = &quit;
    if (!O.keep_free) O.keep_free = 1;
    O.idle_ms = 60000;
    serving = plat_thread_start(serve_thread, NULL);
}
static void serve_stop(void) {
    if (!serving) return;
    plat_atomic_set(&quit, 1);
    seeds_wake(state);
    CHECK(plat_thread_join(serving, 60000));
    plat_thread_free(serving);
    serving = NULL;
}

static void at(wchar_t out[LONG], const wchar_t *rel) { fx_path(out, rel); }
static void make(const wchar_t *rel, uint64_t seed, uint32_t size) {
    wchar_t p[LONG];
    at(p, rel);
    PlatFile *f = plat_file_open(p, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
    uint8_t *b = malloc(size);
    for (uint32_t i = 0; b && i < size; i++) b[i] = byte_at(seed, i);
    CHECK(f && b && plat_file_write_all(f, b, size));
    free(b);
    if (f) plat_file_close(f);
}
static bool same(const wchar_t *path, uint64_t seed, uint32_t size) {
    PlatFile *f = plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    if (!f) return false;
    static uint8_t b[65536 + 13];
    uint32_t n = 0, got = 0;
    bool ok = true;
    while (ok && (ok = plat_file_read(f, b, sizeof b, &got)) && got) {
        for (uint32_t i = 0; ok && i < got; i++) if (b[i] != byte_at(seed, n + i)) { printf("  WRONG BYTE at %u\n", n + i); plat_file_close(f); exit(3); }
        n += got;
    }
    plat_file_close(f);
    return ok && n == size;
}
static uint64_t on_disk(const wchar_t *rel) {
    wchar_t path[LONG];
    at(path, rel);
#ifdef _WIN32
    DWORD high = 0, low = GetCompressedFileSizeW(path, &high);
    return low == INVALID_FILE_SIZE && GetLastError() ? ~0ull : ((uint64_t)high << 32) | low;
#else
    struct stat st;
    char u[2048];
    u8_from_w(u, sizeof u, path, -1);
    return lstat(u, &st) ? ~0ull : (uint64_t)st.st_blocks * 512;
#endif
}

/* ---- another program ---- */
static uint32_t other(const wchar_t *mode, const wchar_t *rel, const wchar_t *to, uint64_t seed) {
    wchar_t cmd[MAX_PATH * 6], a[LONG], b[LONG], num[32];
    int n = 0;
    uint32_t code = 99;
    at(a, rel);
    if (to) at(b, to); else wcscpy(b, L"-");
    swprintf(num, 32, L"%u", (uint32_t)seed);
    win_arg_append(cmd, countof(cmd), &n, self);
    win_arg_append(cmd, countof(cmd), &n, mode);
    win_arg_append(cmd, countof(cmd), &n, a);
    win_arg_append(cmd, countof(cmd), &n, b);
    win_arg_append(cmd, countof(cmd), &n, num);
    PlatProcSpec s = { .exe = self, .cmdline = cmd, .flags = PLAT_PROC_NO_WINDOW };
    PlatProc *p = plat_proc_start(&s);
    if (!p) return code;
    if (!plat_wait(p, 60000)) { printf("  the other program hangs\n"); plat_proc_kill(p, 9); plat_wait(p, 5000); }
    plat_proc_exit_code(p, &code);
    plat_proc_free(p);
    return code;
}
static int as_other(int argc, char **argv) {
    int n = 0;
    wchar_t **a = plat_args(&n);
    (void)argc;
    (void)argv;
    plat_quiet_all_errors();
    const uint64_t seed = wcstoul(a[4], NULL, 10);
    bool ok = false;
    if (!wcscmp(a[1], L"--read")) ok = same(a[2], seed, SIZE);
#ifdef _WIN32
    else if (!wcscmp(a[1], L"--copy")) ok = CopyFileW(a[2], a[3], FALSE) != 0;
#else
    else if (!wcscmp(a[1], L"--copy")) {
        char cmd[8192], u[2048], v[2048];
        u8_from_w(u, sizeof u, a[2], -1);
        u8_from_w(v, sizeof v, a[3], -1);
        snprintf(cmd, sizeof cmd, "cp '%s' '%s'", u, v);
        ok = system(cmd) == 0;
    }
#endif
    else if (!wcscmp(a[1], L"--move")) ok = plat_move(a[2], a[3], PLAT_MOVE_COPY_ALLOWED);
    else if (!wcscmp(a[1], L"--delete")) ok = plat_delete_file(a[2]);
    else if (!wcscmp(a[1], L"--change")) {
        PlatFile *f = plat_file_open(a[2], PLAT_OPEN_READ | PLAT_OPEN_WRITE | PLAT_SHARE_ALL);
        ok = f && plat_file_seek(f, 5 * MB, PLAT_SEEK_SET, NULL) && plat_file_write_all(f, "new", 3);
        if (f) plat_file_close(f);
    } else if (!wcscmp(a[1], L"--hold")) {
        PlatFile *f = plat_file_open(a[2], PLAT_OPEN_READ | PLAT_SHARE_ALL);
        plat_sleep(1500);
        ok = f != NULL;
        if (f) plat_file_close(f);
    }
    if (!ok) printf("  %ls: error %u\n", a[1], (unsigned)plat_last_error());
    plat_args_free(a);
    return ok ? 0 : 1;
}

/* ---- jobs ---- */
static SeedSrc copy_of(const wchar_t *rel) { wchar_t p[LONG]; at(p, rel); return (SeedSrc){ .kind = SEED_COPY, .place = w_dup(p) }; }
static SeedSrc in_archive(const wchar_t *rel, const wchar_t *item) { wchar_t p[LONG]; at(p, rel); return (SeedSrc){ .kind = SEED_ARCHIVE, .place = w_dup(p), .item = w_dup(item) }; }

static SeedJob done;       /* the last job after its end */
static bool wait_job(int64_t id) {
    for (uint64_t end = plat_ticks_ms() + 60000; plat_ticks_ms() < end; plat_sleep(20)) {
        SeedJob *j;
        int n;
        if (!seedsdb_jobs(D, &j, &n)) continue;
        for (int i = 0; i < n; i++) if (j[i].id == id && j[i].state >= JOB_DONE) { done = j[i]; done.path = done.to = NULL; done.src = NULL; seedjobs_free(j, n); return done.state == JOB_DONE; }
        seedjobs_free(j, n);
    }
    printf("  the job does not end\n");
    CHECK(false);
    return false;
}
static bool run_job(SeedJobKind kind, int64_t seed, const wchar_t *rel, const wchar_t *to, SeedSrc *src, int nsrc) {
    wchar_t p[LONG], q[LONG];
    if (rel) at(p, rel);
    if (to) at(q, to);
    SeedJob j = { .kind = kind, .seed = seed, .path = rel ? p : NULL, .to = to ? q : NULL, .src = src, .nsrc = nsrc, .group = seedsdb_group(D) };
    CHECK(seedsdb_job_add(D, &j));
    seedsrc_clear(src, nsrc);
    seeds_wake(state);
    const bool ok = wait_job(j.id);
    if (!ok) printf("  job %d: fault %d, error %u\n", kind, (int)done.fault, (unsigned)done.error);      /* some tests want this */
    return ok;
}
static bool shrink(const wchar_t *rel, SeedSrc src) { return run_job(JOB_SHRINK, 0, rel, NULL, &src, 1); }
static Seed *record(const wchar_t *rel) { wchar_t p[LONG]; at(p, rel); return seedsdb_at(D, p, true); }
static int state_of(const wchar_t *rel) { Seed *s = record(rel); const int st = s ? (int)s->state : -1; seeds_free(s, s ? 1 : 0); return st; }
static int64_t id_of(const wchar_t *rel) { Seed *s = record(rel); const int64_t id = s ? (int64_t)s->id.seed : 0; seeds_free(s, s ? 1 : 0); return id; }
static bool becomes(const wchar_t *rel, int st) {
    for (int i = 0; i < 400; i++) { if (state_of(rel) == st) return true; plat_sleep(20); }
    printf("  %ls stays in state %d, %llu bytes on the disk\n", rel, state_of(rel), (unsigned long long)on_disk(rel));
    SeedEvent *e;
    int n;
    if (seedsdb_events(D, 8, &e, &n)) { for (int i = 0; i < n; i++) printf("  event %d: %ls %s\n", (int)e[i].what, e[i].path, e[i].text ? e[i].text : ""); seedevents_free(e, n); }
    return false;
}
#define IS_SEED(rel) CHECK(state_of(rel) == SEED_ON && on_disk(rel) < 65536)

static void start_files(void) {
    fx_dir(L"a");
    fx_dir(L"b");
    make(L"a" FX_SEP L"one.bin", 1, SIZE);
    make(L"b" FX_SEP L"copy.bin", 1, SIZE);
}
#define ONE L"a" FX_SEP L"one.bin"
#define COPY L"b" FX_SEP L"copy.bin"

/* ---- the tests ---- */
TEST(a_file_becomes_a_seed_and_comes_back) {
    start_files();
    CHECK(shrink(ONE, copy_of(COPY)));
    CHECK(done.gained == SIZE);
    IS_SEED(ONE);
    CHECK(seeds_on_disk(state) == 1);
    wchar_t here[LONG];
    at(here, L"a");
    CHECK(!plat_cloud_root(here));                          /* no cloud marks for the files next to a seed */
    CHECK(other(L"--read", ONE, NULL, 1) == 0);
    CHECK(becomes(ONE, SEED_BACK));
    CHECK(on_disk(ONE) >= SIZE);
    Seed *s = record(ONE);
    CHECK(s && s->nsrc == 1 && s->src[0].state == SRC_OK && s->opens == 1 && s->program && strstr(s->program, "test_seeds"));
    seeds_free(s, s ? 1 : 0);
    SeedEvent *e;
    int n;
    bool read = seedsdb_events(D, 10, &e, &n);
    for (int i = 0; i < 100 && read && n < 3; i++) {        /* the event comes a moment after the state */
        seedevents_free(e, n);
        plat_sleep(20);
        read = seedsdb_events(D, 10, &e, &n);
    }
    CHECK(read && n == 3 && e[2].what == EVENT_SHRUNK && e[1].what == EVENT_OPENED && e[0].what == EVENT_CAME_BACK);
    seedevents_free(e, n);
    /* the user brings it back */
    CHECK(shrink(ONE, copy_of(COPY)));
    IS_SEED(ONE);
    CHECK(run_job(JOB_BACK, id_of(ONE), NULL, NULL, NULL, 0));
    CHECK(state_of(ONE) == SEED_BACK && other(L"--read", ONE, NULL, 1) == 0);
    /* again from the known sources */
    CHECK(run_job(JOB_AGAIN, id_of(ONE), NULL, NULL, NULL, 0));
    IS_SEED(ONE);
    CHECK(run_job(JOB_BACK_ALL, 0, NULL, NULL, NULL, 0));
    CHECK(state_of(ONE) == SEED_BACK && other(L"--read", ONE, NULL, 1) == 0);
}

static void zip_with(const wchar_t *rel, const char *item, uint64_t seed, int level) {
    mz_zip_archive z = { 0 };
    void *mem = NULL;
    size_t size = 0;
    uint8_t *b = malloc(SIZE);
    for (uint32_t i = 0; b && i < SIZE; i++) b[i] = byte_at(seed, i);
    CHECK(b && mz_zip_writer_init_heap(&z, 0, SIZE) && mz_zip_writer_add_mem(&z, "readme.txt", "hello", 5, 6) && mz_zip_writer_add_mem(&z, item, b, SIZE, (mz_uint)level) &&
          mz_zip_writer_finalize_heap_archive(&z, &mem, &size));
    wchar_t p[LONG];
    at(p, rel);
    PlatFile *f = plat_file_open(p, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
    CHECK(f && plat_file_write_all(f, mem, size));
    if (f) plat_file_close(f);
    mz_free(mem);
    mz_zip_writer_end(&z);
    free(b);
}
TEST(archives_are_sources) {
    start_files();
    for (int level = 0; level <= 6; level += 6) {
        zip_with(L"b" FX_SEP L"pack.zip", "in/one.bin", 1, level);
        CHECK(shrink(ONE, in_archive(L"b" FX_SEP L"pack.zip", L"in/one.bin")));
        IS_SEED(ONE);
        CHECK(other(L"--read", ONE, NULL, 1) == 0 && becomes(ONE, SEED_BACK));
        CHECK(!shrink(ONE, in_archive(L"b" FX_SEP L"pack.zip", L"in/two.bin")) && done.fault == FAULT_NOT_SAME);
        serve_stop();                                       /* the guard holds the archive */
        serve_start();
        wchar_t p[LONG];
        at(p, L"b" FX_SEP L"pack.zip");
        for (int i = 0; i < 100 && !plat_delete_file(p); i++) plat_sleep(20);
    }
    wchar_t one[LONG], pack[LONG];
    at(one, ONE);
    at(pack, L"b" FX_SEP L"pack.7z");
    const ArcSource in = { .disk = one, .name = L"one.bin" };
    ArcJob *j = arc_start(&(ArcRequest){ .op = ARC_OP_CREATE, .archive = pack, .kind = ARC_KIND_7Z, .level = 1, .sources = &in, .source_count = 1, .job_id = 7 }, NULL, NULL);
    ArcResult r = { 0 };
    while (j && !arc_finished(j, &r)) plat_sleep(10);
    arc_free(j);
    if (r.status != ARC_OK) { printf("  no 7z here (%d)\n", (int)r.status); return; }
    CHECK(shrink(ONE, in_archive(L"b" FX_SEP L"pack.7z", L"one.bin")));
    IS_SEED(ONE);
    CHECK(other(L"--read", ONE, NULL, 1) == 0 && becomes(ONE, SEED_BACK));
}

TEST(files_that_are_refused) {
    start_files();
    make(L"b" FX_SEP L"other.bin", 2, SIZE);
    make(L"b" FX_SEP L"short.bin", 1, SIZE - 1);
    make(L"a" FX_SEP L"small.bin", 1, 5000);
    make(L"b" FX_SEP L"small.bin", 1, 5000);
    CHECK(!run_job(JOB_SHRINK, 0, ONE, NULL, NULL, 0) && done.fault == FAULT_NO_SOURCE);
    CHECK(!shrink(ONE, copy_of(L"b" FX_SEP L"other.bin")) && done.fault == FAULT_NOT_SAME);
    CHECK(!shrink(ONE, copy_of(L"b" FX_SEP L"short.bin")) && done.fault == FAULT_NOT_SAME);
    CHECK(!shrink(ONE, copy_of(L"b" FX_SEP L"none.bin")) && done.fault == FAULT_NO_SOURCE);
    CHECK(!shrink(ONE, copy_of(ONE)) && done.fault == FAULT_NO_SOURCE);
    CHECK(!shrink(L"a" FX_SEP L"small.bin", copy_of(L"b" FX_SEP L"small.bin")) && done.fault == FAULT_SMALL);
    CHECK(!shrink(L"a" FX_SEP L"none.bin", copy_of(COPY)) && done.fault == FAULT_MISSING);
    CHECK(state_of(ONE) == -1 && on_disk(ONE) >= SIZE && other(L"--read", ONE, NULL, 1) == 0);
    CHECK(shrink(ONE, copy_of(COPY)));
    CHECK(!shrink(ONE, copy_of(COPY)) && done.fault == FAULT_PLACE && done.error == PLAT_SEED_IS_SEED);
    CHECK(!shrink(COPY, copy_of(L"b" FX_SEP L"none.bin")) && done.fault == FAULT_IS_SOURCE);       /* the only good source stays */
    make(L"a" FX_SEP L"two.bin", 1, SIZE);
    CHECK(!shrink(L"a" FX_SEP L"two.bin", copy_of(ONE)) && done.fault == FAULT_NO_SOURCE);          /* a seed is no source */
    IS_SEED(ONE);
    CHECK(other(L"--read", ONE, NULL, 1) == 0);
}

/* Changes bytes and keeps the size and the date. */
static void spoil(const wchar_t *rel, uint64_t from) {
    wchar_t p[LONG];
    PlatFileInfo i;
    at(p, rel);
    PlatFile *f = NULL;
    for (int k = 0; k < 100 && !f; k++) { f = plat_file_open(p, PLAT_OPEN_READ | PLAT_OPEN_WRITE | PLAT_SHARE_ALL); if (!f) plat_sleep(20); }
    CHECK(f && plat_file_info(f, &i) && plat_file_seek(f, (int64_t)from, PLAT_SEEK_SET, NULL) && plat_file_write_all(f, "spoiled", 7) && plat_file_set_times(f, 0, 0, i.written));
    if (f) plat_file_close(f);
}
static void no_guard(void) { SeedOptions o = seedsdb_options(D); o.guard = false; CHECK(seedsdb_set_options(D, &o)); }

TEST(a_program_never_gets_wrong_bytes) {
    no_guard();
    start_files();
    make(L"b" FX_SEP L"second.bin", 1, SIZE);
    CHECK(shrink(ONE, copy_of(COPY)));
    spoil(COPY, 5 * MB);
    CHECK(other(L"--read", ONE, NULL, 1) == 1);          /* an error, not the wrong bytes: exit code 3 */
    CHECK(state_of(ONE) == SEED_ON);
    Seed *s = record(ONE);
    CHECK(s && s->src[0].state == SRC_BAD && seed_health(s) == SEED_RISK);
    seeds_free(s, s ? 1 : 0);
    CHECK(!run_job(JOB_CHECK, 0, NULL, NULL, NULL, 0) && done.fault == FAULT_NOT_SAME);
    make(COPY, 1, SIZE);                                  /* the right bytes again */
    CHECK(run_job(JOB_CHECK, 0, NULL, NULL, NULL, 0));
    CHECK(other(L"--read", ONE, NULL, 1) == 0 && becomes(ONE, SEED_BACK));
    /* two sources with different damage: each one gives its good blocks */
    SeedSrc two[2] = { copy_of(COPY), copy_of(L"b" FX_SEP L"second.bin") };
    CHECK(run_job(JOB_SHRINK, 0, ONE, NULL, two, 2));
    s = record(ONE);
    CHECK(s && s->nsrc == 2 && seed_health(s) == SEED_SAFE);
    seeds_free(s, s ? 1 : 0);
    spoil(COPY, 5 * MB);
    spoil(L"b" FX_SEP L"second.bin", 100);
    CHECK(other(L"--read", ONE, NULL, 1) == 0 && becomes(ONE, SEED_BACK));
}

TEST(a_source_is_gone) {
    no_guard();
    start_files();
    make(L"b" FX_SEP L"second.bin", 1, SIZE);
    SeedSrc two[2] = { copy_of(COPY), copy_of(L"b" FX_SEP L"second.bin") };
    CHECK(run_job(JOB_SHRINK, 0, ONE, NULL, two, 2));
    wchar_t p[LONG];
    at(p, COPY);
    CHECK(plat_delete_file(p));
    CHECK(run_job(JOB_LOOK, 0, NULL, NULL, NULL, 0));
    Seed *s = record(ONE);
    CHECK(s && seed_health(s) == SEED_ONE && s->src[0].state == SRC_GONE);
    seeds_free(s, s ? 1 : 0);
    CHECK(other(L"--read", ONE, NULL, 1) == 0 && becomes(ONE, SEED_BACK));
    CHECK(run_job(JOB_AGAIN, id_of(ONE), NULL, NULL, NULL, 0));
    at(p, L"b" FX_SEP L"second.bin");
    CHECK(plat_delete_file(p));
    CHECK(other(L"--read", ONE, NULL, 1) == 1 && state_of(ONE) == SEED_ON);
    CHECK(!run_job(JOB_BACK, id_of(ONE), NULL, NULL, NULL, 0) && done.fault == FAULT_SYSTEM);
    IS_SEED(ONE);
#ifdef _WIN32
    /* a source with a new name is the same source */
    make(L"b" FX_SEP L"second.bin", 1, SIZE);
    make(COPY, 1, SIZE);
    CHECK(run_job(JOB_CHECK, 0, NULL, NULL, NULL, 0));
    CHECK(run_job(JOB_BACK, id_of(ONE), NULL, NULL, NULL, 0));
    CHECK(shrink(ONE, copy_of(COPY)));
    wchar_t q[LONG];
    at(p, COPY);
    at(q, L"b" FX_SEP L"renamed.bin");
    CHECK(plat_move(p, q, 0));
    CHECK(other(L"--read", ONE, NULL, 1) == 0 && becomes(ONE, SEED_BACK));
#endif
}

TEST(programs_copy_move_change_and_delete) {
    start_files();
    CHECK(shrink(ONE, copy_of(COPY)));
    CHECK(other(L"--copy", ONE, L"b" FX_SEP L"new.bin", 1) == 0 && other(L"--read", L"b" FX_SEP L"new.bin", NULL, 1) == 0);
    CHECK(becomes(ONE, SEED_BACK));
    CHECK(run_job(JOB_AGAIN, id_of(ONE), NULL, NULL, NULL, 0));
    CHECK(other(L"--move", ONE, L"a" FX_SEP L"moved.bin", 1) == 0);
#ifndef _WIN32
    CHECK(run_job(JOB_SEEN, 0, L"a" FX_SEP L"moved.bin", NULL, NULL, 0));       /* Conqueror tells it */
    CHECK(other(L"--move", L"a" FX_SEP L"moved.bin", L"b" FX_SEP L"far.bin", 1) == 0);
    CHECK(run_job(JOB_LOOK, 0, NULL, NULL, NULL, 0) && state_of(L"b" FX_SEP L"far.bin") == SEED_ON);      /* nobody tells it: the helper looks */
    CHECK(other(L"--move", L"b" FX_SEP L"far.bin", L"a" FX_SEP L"moved.bin", 1) == 0);
    CHECK(other(L"--read", L"a" FX_SEP L"moved.bin", NULL, 1) == 0 && becomes(L"a" FX_SEP L"moved.bin", SEED_BACK));       /* and at the end of a read */
    CHECK(run_job(JOB_AGAIN, id_of(L"a" FX_SEP L"moved.bin"), NULL, NULL, NULL, 0));
#endif
    CHECK(becomes(L"a" FX_SEP L"moved.bin", SEED_ON));
    IS_SEED(L"a" FX_SEP L"moved.bin");
    /* a folder with a new name */
    fx_dir(L"a" FX_SEP L"sub");
    CHECK(other(L"--move", L"a" FX_SEP L"moved.bin", L"a" FX_SEP L"sub" FX_SEP L"m.bin", 1) == 0);
    CHECK(run_job(JOB_SEEN, 0, L"a" FX_SEP L"sub", NULL, NULL, 0));
    CHECK(other(L"--move", L"a" FX_SEP L"sub", L"a" FX_SEP L"sub2", 1) == 0);
    CHECK(run_job(JOB_SEEN, 0, L"a" FX_SEP L"sub2", NULL, NULL, 0));
    CHECK(state_of(L"a" FX_SEP L"sub2" FX_SEP L"m.bin") == SEED_ON);
    CHECK(other(L"--change", L"a" FX_SEP L"sub2" FX_SEP L"m.bin", NULL, 1) == 0);
    CHECK(becomes(L"a" FX_SEP L"sub2" FX_SEP L"m.bin", SEED_BACK));
    CHECK(on_disk(L"a" FX_SEP L"sub2" FX_SEP L"m.bin") >= SIZE);
    /* the user deletes a seed and wants it back */
    make(L"a" FX_SEP L"two.bin", 1, SIZE);
    CHECK(shrink(L"a" FX_SEP L"two.bin", copy_of(COPY)));
    CHECK(other(L"--delete", L"a" FX_SEP L"two.bin", NULL, 1) == 0);
#ifdef _WIN32
    CHECK(becomes(L"a" FX_SEP L"two.bin", SEED_GONE));
#endif
    CHECK(run_job(JOB_MAKE, id_of(L"a" FX_SEP L"two.bin"), NULL, NULL, NULL, 0));
    IS_SEED(L"a" FX_SEP L"two.bin");
    CHECK(!run_job(JOB_MAKE, id_of(L"a" FX_SEP L"two.bin"), NULL, NULL, NULL, 0) && done.fault == FAULT_EXISTS);
    CHECK(other(L"--read", L"a" FX_SEP L"two.bin", NULL, 1) == 0);
    /* the same when its folder was deleted too */
    wchar_t with[LONG];
    fx_dir(L"a" FX_SEP L"with");
    at(with, L"a" FX_SEP L"with");
    make(L"a" FX_SEP L"with" FX_SEP L"three.bin", 1, SIZE);
    CHECK(shrink(L"a" FX_SEP L"with" FX_SEP L"three.bin", copy_of(COPY)));
    CHECK(other(L"--delete", L"a" FX_SEP L"with" FX_SEP L"three.bin", NULL, 1) == 0 && plat_remove_dir(with));
#ifdef _WIN32
    CHECK(becomes(L"a" FX_SEP L"with" FX_SEP L"three.bin", SEED_GONE));
#endif
    CHECK(run_job(JOB_MAKE, id_of(L"a" FX_SEP L"with" FX_SEP L"three.bin"), NULL, NULL, NULL, 0));
    IS_SEED(L"a" FX_SEP L"with" FX_SEP L"three.bin");
}

TEST(the_user_needs_a_source) {
    start_files();
    make(L"b" FX_SEP L"second.bin", 1, SIZE);
    SeedSrc two[2] = { copy_of(COPY), copy_of(L"b" FX_SEP L"second.bin") };
    CHECK(run_job(JOB_SHRINK, 0, ONE, NULL, two, 2));
    CHECK(run_job(JOB_FREE, 0, COPY, NULL, NULL, 0));
    IS_SEED(ONE);                                         /* the other source is good */
    Seed *s = record(ONE);
    CHECK(s && s->nsrc == 1);
    seeds_free(s, s ? 1 : 0);
    CHECK(other(L"--delete", COPY, NULL, 1) == 0);
#ifdef _WIN32
    plat_sleep(1500);
    CHECK(other(L"--delete", L"b" FX_SEP L"second.bin", NULL, 1) == 1);          /* the guard holds the last source */
#endif
    CHECK(run_job(JOB_FREE, 0, L"b", NULL, NULL, 0));     /* its folder */
    CHECK(state_of(ONE) == SEED_BACK && on_disk(ONE) >= SIZE);
    CHECK(other(L"--delete", L"b" FX_SEP L"second.bin", NULL, 1) == 0);
    CHECK(other(L"--read", ONE, NULL, 1) == 0);
}

TEST(a_new_start_continues) {
    start_files();
    make(L"a" FX_SEP L"two.bin", 1, SIZE);
    CHECK(shrink(ONE, copy_of(COPY)) && shrink(L"a" FX_SEP L"two.bin", copy_of(COPY)));
    serve_stop();
    CHECK(other(L"--read", ONE, NULL, 1) == 1);          /* no service: an error and no zeros */
    CHECK(seeds_end_helper(state, 1000));
    /* the end of a removal and the end of a return are not in the catalogue */
    CHECK(seedsdb_set_state(D, id_of(ONE), SEED_SHRINKING));
    serve_start();
    CHECK(becomes(ONE, SEED_ON) && other(L"--read", ONE, NULL, 1) == 0 && becomes(ONE, SEED_BACK));
    serve_stop();
    CHECK(seedsdb_set_state(D, id_of(ONE), SEED_ON));
    serve_start();
    CHECK(becomes(ONE, SEED_BACK));
    serve_stop();
    /* the catalogue is damaged: the copy has all */
    seedsdb_close(D);
    wchar_t p[LONG], q[LONG];
    static const wchar_t *const part[] = { L"-wal", L"-shm" };
    CHECK(seeds_dir(p, countof(p), state, L"seeds.db"));
    for (int i = 0; i < 2; i++) { swprintf(q, countof(q), L"%ls%ls", p, part[i]); plat_delete_file(q); }
    PlatFile *f = plat_file_open(p, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
    for (int i = 0; f && i < 2000; i++) CHECK(plat_file_write_all(f, "no database here", 16));
    if (f) plat_file_close(f);
    bool restored = false;
    D = seedsdb_open(state, true, &restored);
    CHECK(D && restored && state_of(L"a" FX_SEP L"two.bin") == SEED_ON);
    /* the command line brings all back, with its own service */
    plat_atomic_set(&quit, 0);
    const int left = seeds_bring_back(state, NULL, &O), still = seeds_on_disk(state);
    if (left || still) {
        SeedJob *jobs;
        int nj;
        printf("  %d jobs failed, %d seeds stay\n", left, still);
        if (seedsdb_jobs(D, &jobs, &nj)) { for (int i = 0; i < nj; i++) printf("  job %d: kind %d state %d fault %d error %u\n", i, jobs[i].kind, jobs[i].state, jobs[i].fault, jobs[i].error); seedjobs_free(jobs, nj); }
        SeedEvent *e;
        if (seedsdb_events(D, 6, &e, &nj)) { for (int i = 0; i < nj; i++) printf("  event %d: %ls %s\n", e[i].what, e[i].path, e[i].text ? e[i].text : ""); seedevents_free(e, nj); }
    }
    CHECK(!left && !still);
    CHECK(other(L"--read", L"a" FX_SEP L"two.bin", NULL, 1) == 0);
}

/* The file seeds.db is not there any more, but its copy is: no start may take the empty state for the truth. */
TEST(the_catalogue_is_lost) {
    static const wchar_t *const part[] = { L"", L"-wal", L"-shm" };
    start_files();
    CHECK(shrink(ONE, copy_of(COPY)));
    serve_stop();
    seedsdb_close(D);
    wchar_t p[LONG], q[LONG];
    bool restored = false;
    CHECK(seeds_dir(p, countof(p), state, L"seeds.db"));
    for (int turn = 0; turn < 3; turn++) {
        for (int i = 0; i < 3; i++) { swprintf(q, countof(q), L"%ls%ls", p, part[i]); if (turn < 2 || !i) plat_delete_file(q); }
        if (turn == 2) {                                  /* an old log stays, and a stop in the middle of an earlier restore */
            swprintf(q, countof(q), L"%ls-wal", p);
            for (int k = 0; k < 2; k++) {
                PlatFile *f = plat_file_open(q, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
                if (f) { plat_file_write_all(f, "old bytes", 9); plat_file_close(f); }
                swprintf(q, countof(q), L"%ls.new", p);
            }
        }
        if (turn == 0) { CHECK(seedsdb_exists(state) && seeds_on_disk(state) == 1); continue; }      /* the question of the setup program */
        D = seedsdb_open(state, turn == 1, &restored);
        CHECK(D && restored && state_of(ONE) == SEED_ON);
        seedsdb_close(D);
    }
    for (int i = 0; i < 3; i++) { swprintf(q, countof(q), L"%ls%ls", p, part[i]); plat_delete_file(q); }
    D = NULL;
    serve_start();                                        /* the helper is the first that sees it */
    D = seedsdb_open(state, false, NULL);
    CHECK(D != NULL);
    CHECK(D && becomes(ONE, SEED_ON));
    CHECK(D && run_job(JOB_LOOK, 0, NULL, NULL, NULL, 0));      /* the helper serves the folder now */
    CHECK(other(L"--read", ONE, NULL, 1) == 0);
    CHECK(D && becomes(ONE, SEED_BACK));
}

#ifndef _WIN32
/* Nobody tells that a seed is deleted or moved. Without a proof its source stays protected. */
TEST(a_seed_that_is_not_found) {
    start_files();
    make(L"a" FX_SEP L"two.bin", 1, SIZE);
    CHECK(shrink(ONE, copy_of(COPY)) && shrink(L"a" FX_SEP L"two.bin", copy_of(COPY)));
    fx_dir(L"a" FX_SEP L".hidden");
    CHECK(other(L"--move", ONE, L"a" FX_SEP L".hidden" FX_SEP L"x.bin", 1) == 0);
    CHECK(run_job(JOB_LOOK, 0, NULL, NULL, NULL, 0));
    Seed *s = record(ONE);
    CHECK(s && s->state == SEED_ON && seed_lost(s));
    const int64_t id = s ? (int64_t)s->id.seed : 0;
    seeds_free(s, s ? 1 : 0);
    CHECK(!run_job(JOB_SHRINK, 0, COPY, NULL, (SeedSrc[]){ copy_of(L"a" FX_SEP L"two.bin") }, 1) && done.fault == FAULT_IS_SOURCE);
    make(ONE, 2, SIZE);                                   /* a different file at its old place: the record stays */
    serve_stop();
    serve_start();
    CHECK(run_job(JOB_LOOK, 0, L"b", NULL, NULL, 0));     /* the start is complete */
    s = seedsdb_get(D, id);
    CHECK(s && s->state == SEED_ON && seed_lost(s) && s->nsrc == 1);
    seeds_free(s, s ? 1 : 0);
    CHECK(other(L"--read", L"a" FX_SEP L".hidden" FX_SEP L"x.bin", NULL, 1) == 0);         /* the seed itself is good */
    CHECK(run_job(JOB_SEEN, 0, L"a" FX_SEP L".hidden", NULL, NULL, 0));
    /* deleted for good in Conqueror */
    wchar_t p[LONG];
    at(p, L"a" FX_SEP L"two.bin");
    CHECK(plat_delete_file(p));
    CHECK(run_job(JOB_LOOK, 0, L"a" FX_SEP L"two.bin", L"a" FX_SEP L"two.bin", NULL, 0) && state_of(L"a" FX_SEP L"two.bin") == SEED_GONE);
    /* deleted by a program, a long time ago */
    make(L"a" FX_SEP L"three.bin", 1, SIZE);
    CHECK(shrink(L"a" FX_SEP L"three.bin", copy_of(COPY)));
    at(p, L"a" FX_SEP L"three.bin");
    CHECK(plat_delete_file(p) && run_job(JOB_LOOK, 0, NULL, NULL, NULL, 0) && state_of(L"a" FX_SEP L"three.bin") == SEED_ON);
    CHECK(seedsdb_set_lost(D, id_of(L"a" FX_SEP L"three.bin"), plat_time_now() - 31ull * 86400 * PLAT_FILETIME_PER_SECOND));
    CHECK(run_job(JOB_LOOK, 0, NULL, NULL, NULL, 0) && state_of(L"a" FX_SEP L"three.bin") == SEED_GONE);
}
#endif

/* A copy, a packed copy and a seed that programs see under two names. */
TEST(a_copy_has_the_bytes) {
    start_files();
    CHECK(shrink(ONE, copy_of(COPY)));
    wchar_t one[LONG], b[LONG], p[LONG], pack[LONG];
    at(one, ONE);
    at(b, L"b");
    const wchar_t *from[1] = { one }, *to[1] = { b };
    OpsJob *o = ops_transfer(from, to, NULL, 1, false, OPS_KEEP_BOTH, NULL, NULL);
    OpsResult r = { 0 };
    while (o && !ops_finished(o, &r)) plat_sleep(10);
    CHECK(o && r.done == 1);
    ops_free(o);
    PlatSeedId id;
    at(p, L"b" FX_SEP L"one.bin");
    CHECK(!plat_seed_read(p, &id) && on_disk(L"b" FX_SEP L"one.bin") >= SIZE && other(L"--read", L"b" FX_SEP L"one.bin", NULL, 1) == 0);
    CHECK(becomes(ONE, SEED_BACK));
    CHECK(run_job(JOB_AGAIN, id_of(ONE), NULL, NULL, NULL, 0));
    IS_SEED(ONE);
    wchar_t dir[LONG];
    at(dir, L"a");
    at(pack, L"b" FX_SEP L"folder.7z");
    const ArcSource in = { .disk = dir, .name = L"a" };
    ArcJob *j = arc_start(&(ArcRequest){ .op = ARC_OP_CREATE, .archive = pack, .kind = ARC_KIND_7Z, .level = 1, .sources = &in, .source_count = 1, .job_id = 8 }, NULL, NULL);
    ArcResult res = { 0 };
    while (j && !arc_finished(j, &res)) plat_sleep(10);
    arc_free(j);
    if (res.status != ARC_OK) printf("  no 7z here (%d)\n", (int)res.status);
    else {
        CHECK(becomes(ONE, SEED_BACK));                   /* 7-Zip read all of it */
        make(L"a" FX_SEP L"three.bin", 1, SIZE);
        CHECK(shrink(L"a" FX_SEP L"three.bin", in_archive(L"b" FX_SEP L"folder.7z", L"a/one.bin")) ||
              shrink(L"a" FX_SEP L"three.bin", in_archive(L"b" FX_SEP L"folder.7z", L"a\\one.bin")));      /* so its content is correct */
    }
#ifndef _WIN32
    /* a program copied the link itself: the file comes back at its first place, and a change through the second name has no place to go */
    make(L"a" FX_SEP L"four.bin", 1, SIZE);
    CHECK(shrink(L"a" FX_SEP L"four.bin", copy_of(COPY)));
    char cmd[8192], u[2048], v[2048];
    at(p, L"a" FX_SEP L"four.bin");
    u8_from_w(u, sizeof u, p, -1);
    at(p, L"a" FX_SEP L"second-name.bin");
    u8_from_w(v, sizeof v, p, -1);
    snprintf(cmd, sizeof cmd, "cp -a '%s' '%s'", u, v);
    CHECK(system(cmd) == 0 && other(L"--read", L"a" FX_SEP L"four.bin", NULL, 1) == 0 && becomes(L"a" FX_SEP L"four.bin", SEED_BACK));
    CHECK(other(L"--read", L"a" FX_SEP L"second-name.bin", NULL, 1) == 0);
    CHECK(other(L"--change", L"a" FX_SEP L"second-name.bin", NULL, 1) == 1);
    CHECK(other(L"--read", L"a" FX_SEP L"four.bin", NULL, 1) == 0);
    CHECK(other(L"--read", L"a" FX_SEP L"second-name.bin", NULL, 1) == 0);
    /* no second copy of the bytes stays in the folder of the shells */
    snprintf(cmd, sizeof cmd, "sleep 0.5; test \"$(du -sk \"$(dirname '%s')/../state/seeds/shell\" | cut -f1)\" -lt 4096", u);
    CHECK(system(cmd) == 0);
#endif
}

TEST(sources_that_do_not_last) {
    start_files();
    /* many sources that the user changes at the same time: each one stays free */
    wchar_t name[64];
    CHECK(run_job(JOB_LET_GO, 0, COPY, NULL, NULL, 0));
    for (int i = 0; i < 40; i++) {
        swprintf(name, countof(name), L"b" FX_SEP L"none-%d.bin", i);
        CHECK(run_job(JOB_LET_GO, 0, name, NULL, NULL, 0));
    }
    CHECK(!shrink(ONE, copy_of(COPY)) && done.fault == FAULT_NO_SOURCE);
    make(L"b" FX_SEP L"free.bin", 1, SIZE);
    CHECK(shrink(ONE, copy_of(L"b" FX_SEP L"free.bin")));
#ifdef _WIN32
    wchar_t temp[LONG];
    plat_temp_dir(temp, countof(temp));
    wcscat(temp, L"x.bin");
    CHECK(!seedsrc_lasts(temp, L"C:\\Films\\x.bin") && seedsrc_lasts(temp, temp) && seedsrc_lasts(L"C:\\Copy\\x.bin", temp) && seedsrc_lasts(L"C:\\Copy\\x.bin", L"C:\\Films\\x.bin"));
#else
    CHECK(!seedsrc_lasts(L"/tmp/x.bin", L"/home/x.bin") && !seedsrc_lasts(L"/dev/shm/x.bin", L"/home/x.bin") && !seedsrc_lasts(L"/var/tmp/x.bin", L"/home/x.bin"));
    CHECK(seedsrc_lasts(L"/home/copy/x.bin", L"/home/x.bin") && seedsrc_lasts(L"/home/copy/x.bin", L"/tmp/x.bin"));
#endif
}

TEST(it_shrinks_again) {
    start_files();
    serve_stop();
    O.again_ms = 1500;
    SeedOptions o = { .again_days = 7, .guard = true };
    CHECK(seedsdb_set_options(D, &o));
    serve_start();
    CHECK(shrink(ONE, copy_of(COPY)));
    CHECK(other(L"--read", ONE, NULL, 1) == 0 && becomes(ONE, SEED_BACK));
    CHECK(becomes(ONE, SEED_ON));
    IS_SEED(ONE);
    CHECK(other(L"--change", ONE, NULL, 1) == 0);
    CHECK(becomes(ONE, SEED_BACK));
    plat_sleep(2500);
    CHECK(state_of(ONE) == SEED_BACK && on_disk(ONE) >= SIZE);       /* a file with new bytes stays */
}

TEST(a_job_stops) {
    start_files();
    CHECK(shrink(ONE, copy_of(COPY)));
    SeedJob j = { .kind = JOB_BACK, .seed = id_of(ONE), .group = seedsdb_group(D) };
    CHECK(seedsdb_job_add(D, &j) && seedsdb_job_cancel(D, j.group));
    seeds_wake(state);
    CHECK(!wait_job(j.id) && done.state == JOB_CANCELLED);
    IS_SEED(ONE);
    O.keep_free = 1ull << 60;                              /* a full disk */
    CHECK(!run_job(JOB_BACK, id_of(ONE), NULL, NULL, NULL, 0) && done.fault == FAULT_NO_SPACE);
    CHECK(other(L"--read", ONE, NULL, 1) == 1);
    IS_SEED(ONE);
    O.keep_free = 1;
    CHECK(other(L"--read", ONE, NULL, 1) == 0);
}

/* A shrink that waits or works when the user brings all back must not make a seed after that. */
#define BIG (48 * MB)
#define BIG_COPY L"b" FX_SEP L"big.bin"
static const wchar_t *const waits[] = { L"a" FX_SEP L"0.bin", L"a" FX_SEP L"1.bin", L"a" FX_SEP L"2.bin", L"c" FX_SEP L"3.bin" };
static int64_t add_shrink(const wchar_t *rel) {
    wchar_t p[LONG];
    at(p, rel);
    SeedSrc src = copy_of(BIG_COPY);
    SeedJob j = { .kind = JOB_SHRINK, .path = p, .src = &src, .nsrc = 1, .group = seedsdb_group(D) };
    CHECK(seedsdb_job_add(D, &j));
    seedsrc_clear(&src, 1);
    return j.id;
}
static SeedJob job_now(int64_t id) {
    SeedJob *j, out = { 0 };
    int n;
    if (!seedsdb_jobs(D, &j, &n)) return out;
    for (int i = 0; i < n; i++) if (j[i].id == id) { out = j[i]; out.path = out.to = NULL; }
    seedjobs_free(j, n);
    return out;
}
static int bring_all(const wchar_t *rel) {
    wchar_t p[LONG];
    if (rel) at(p, rel);
    plat_atomic_set(&quit, 0);
    return seeds_bring_back(state, rel ? p : NULL, &O);
}
/* The service does all that still waits. No file is a seed after that, and each one has its bytes. */
static void stays_whole(const int64_t *id, int n) {
    if (!serving) serve_start();
    seeds_wake(state);
    for (int i = 0; i < n; i++) {
        wchar_t p[LONG];
        at(p, waits[i]);
        wait_job(id[i]);
        CHECK(done.state == JOB_CANCELLED || done.state == JOB_DONE);        /* a stop is no fault. The end of the first one can come before the stop */
        CHECK(on_disk(waits[i]) >= BIG && same(p, 1, BIG));
    }
    CHECK(seeds_on_disk(state) == 0);
}
TEST(bring_back_all_stops_the_shrinks) {
    int64_t id[countof(waits)];
    start_files();
    fx_dir(L"c");
    make(BIG_COPY, 1, BIG);
    for (int i = 0; i < countof(waits); i++) make(waits[i], 1, BIG);
    CHECK(shrink(ONE, copy_of(COPY)));
    /* one seed, one shrink that works, and the others wait */
    for (int i = 0; i < countof(waits); i++) id[i] = add_shrink(waits[i]);
    seeds_wake(state);
    for (int i = 0; i < 3000 && job_now(id[0]).state == JOB_WAITS; i++) plat_sleep(2);
    CHECK(bring_all(NULL) == 0 && seeds_on_disk(state) == 0);
    CHECK(job_now(id[3]).state == JOB_CANCELLED);
    stays_whole(id, countof(waits));
    CHECK(state_of(ONE) == SEED_BACK);
    /* no seed and no service, and one job is from a helper that was killed: the question of the setup program before an uninstall */
    serve_stop();
    for (int i = 0; i < countof(waits); i++) id[i] = add_shrink(waits[i]);
    SeedJob j = job_now(id[0]);
    j.state = JOB_WORKS;
    CHECK(seedsdb_job_set(D, &j));
    CHECK(bring_all(NULL) == 0 && seeds_on_disk(state) == 0);
    stays_whole(id, countof(waits));
    /* "Bring back all seeds" of the window stops the jobs before it, and not the ones after it */
    serve_stop();
    for (int i = 0; i < countof(waits); i++) id[i] = add_shrink(waits[i]);
    SeedJob all = { .kind = JOB_BACK_ALL, .group = seedsdb_group(D) };
    CHECK(seedsdb_job_add(D, &all));
    serve_start();
    CHECK(wait_job(all.id));
    stays_whole(id, countof(waits));
    CHECK(run_job(JOB_AGAIN, id_of(ONE), NULL, NULL, NULL, 0));
    IS_SEED(ONE);
}

/* With a path, only the jobs there stop. */
TEST(bring_back_a_folder_stops_its_shrinks) {
    int64_t id[countof(waits)];
    start_files();
    fx_dir(L"c");
    make(BIG_COPY, 1, BIG);
    for (int i = 0; i < countof(waits); i++) make(waits[i], 1, BIG);
    CHECK(shrink(ONE, copy_of(COPY)));
    for (int i = 0; i < countof(waits); i++) id[i] = add_shrink(waits[i]);
    seeds_wake(state);
    CHECK(bring_all(L"a") == 0);
    CHECK(state_of(ONE) == SEED_BACK);
    CHECK(wait_job(id[3]));
    IS_SEED(waits[3]);
    CHECK(seeds_on_disk(state) == 1);
    CHECK(bring_all(L"c") == 0);
    stays_whole(id, countof(waits));
}

static void write_text(const wchar_t *rel, const char *s) {
    wchar_t p[LONG];
    at(p, rel);
    PlatFile *f = plat_file_open(p, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
    CHECK(f && plat_file_write_all(f, s, strlen(s)));
    if (f) plat_file_close(f);
}
TEST(packets) {
    start_files();
    CHECK(shrink(ONE, copy_of(COPY)));
    Seed *s = record(ONE);
    int w, k;
    wchar_t p[LONG], dir[LONG];
    at(p, L"games.cqseeds");
    at(dir, L"a");
    CHECK(s && !seedpack_write(D, p, s, 1, dir, &w, &k) && w == 0 && k == 1 && plat_attrs(p) == PLAT_ATTR_INVALID);        /* no public address */
    SeedSrc *more = s ? realloc(s->src, 2 * sizeof *more) : NULL;
    if (!more) return;
    s->src = more;
    more[1] = (SeedSrc){ .kind = SEED_LINK, .place = w_dup(L"https://conqueror.invalid/one \"x\".bin") };
    s->nsrc = 2;
    CHECK(seedpack_write(D, p, s, 1, dir, &w, &k) && w == 1 && k == 0);
    SeedPack pack;
    CHECK(!seedpack_read(p, &pack));                      /* an address with a space */
    free(more[1].place);
    more[1].place = w_dup(L"https://conqueror.invalid/one.bin");
    CHECK(seedpack_write(D, p, s, 1, dir, &w, &k) && seedpack_read(p, &pack) && pack.n == 1 && pack.item[0].count == 3 && !wcscmp(pack.item[0].name, L"one.bin") &&
          !memcmp(pack.item[0].id.sha, s->id.sha, 32) && pack.item[0].nsrc == 1);
    seedpack_free(&pack);
    Seed two[2] = { *s, *s };                              /* two folders, one name: the packet keeps both */
    wchar_t other_path[LONG], twice[LONG];
    at(other_path, L"b" FX_SEP L"one.bin");
    at(twice, L"twice.cqseeds");
    two[1].path = other_path;
    CHECK(seedpack_write(D, twice, two, 2, dir, &w, &k) && w == 2 && seedpack_read(twice, &pack) && pack.n == 2 && !wcscmp(pack.item[1].name, L"one (2).bin"));
    seedpack_free(&pack);
    CHECK(run_job(JOB_PLANT, 0, L"games.cqseeds", L"planted", NULL, 0));
    IS_SEED(L"planted" FX_SEP L"one.bin");
    CHECK(other(L"--read", L"planted" FX_SEP L"one.bin", NULL, 1) == 1);         /* no such server: an error and no zeros */
    IS_SEED(L"planted" FX_SEP L"one.bin");
    CHECK(!run_job(JOB_PLANT, 0, L"games.cqseeds", L"planted", NULL, 0));        /* the file is there */
    CHECK(other(L"--delete", L"planted" FX_SEP L"one.bin", NULL, 1) == 0);
    seeds_free(s, 1);
    /* packets that are not safe */
#ifdef _WIN32
    static const char *const name[] = { "../x.bin", "/x.bin", "a/../../x.bin", "C:/x.bin", "", "." };
#else
    static const char *const name[] = { "../x.bin", "/x.bin", "a/../../x.bin", "", "." };      /* "C:" is an ordinary name here */
#endif
    char sum[65], text[1024], blocks[129];
    memset(sum, 'a', 64);
    memset(blocks, 'b', 128);
    sum[64] = blocks[128] = 0;
    for (int i = 0; i < countof(name) + 5; i++) {
        const char *n = i < countof(name) ? name[i] : "ok.bin", *url = i == countof(name) ? "http://example.com/x" : i == countof(name) + 1 ? "file:///etc/passwd" : "https://example.com/x";
        snprintf(text, sizeof text, "{\"conqueror_seeds\":1,\"files\":[{\"name\":\"%s\",\"size\":\"%s\",\"written\":\"1\",\"sha256\":\"%s\",\"blocks\":\"%s\",\"links\":[\"%s\"]}]}", n,
                 i == countof(name) + 2 ? "99999999999999" : i == countof(name) + 4 ? "18014398517870592" : "8000000", sum, blocks, url);
        write_text(L"bad.cqseeds", text);
        at(p, L"bad.cqseeds");
        const bool ok = seedpack_read(p, &pack);
        if (ok) seedpack_free(&pack);
        if (ok != (i == countof(name) + 3)) printf("  packet %d: %s\n", i, n);
        CHECK(ok == (i == countof(name) + 3));
    }
}

/* The helper ends while it plants: the next one makes the other files. */
TEST(a_plant_continues) {
    enum { FILES = 150 };
    start_files();
    CHECK(shrink(ONE, copy_of(COPY)));
    Seed *s = record(ONE), many[FILES];
    if (!s) return;
    SeedSrc link = { .kind = SEED_LINK, .place = w_dup(L"https://conqueror.invalid/one.bin") }, *had = s->src;
    s->src = &link;
    const int nhad = s->nsrc;
    s->nsrc = 1;
    for (int i = 0; i < FILES; i++) many[i] = *s;
    wchar_t p[LONG], q[LONG];
    int w, k;
    at(p, L"many.cqseeds");
    at(q, L"many");
    CHECK(seedpack_write(D, p, many, FILES, NULL, &w, &k) && w == FILES);
    s->src = had;
    s->nsrc = nhad;
    seeds_free(s, 1);
    seedsrc_clear(&link, 1);
    SeedJob j = { .kind = JOB_PLANT, .path = p, .to = q, .group = seedsdb_group(D) };
    CHECK(seedsdb_job_add(D, &j));
    seeds_wake(state);
    at(q, L"many" FX_SEP L"one (5).bin");
    for (int i = 0; i < 4000 && plat_attrs(q) == PLAT_ATTR_INVALID; i++) plat_sleep(5);
    serve_stop();
    at(q, L"many" FX_SEP L"one (150).bin");
    if (plat_attrs(q) != PLAT_ATTR_INVALID) printf("  the plant was too fast for this test\n");
    serve_start();
    CHECK(wait_job(j.id) && done.fault == FAULT_NONE && done.gained == (uint64_t)FILES * SIZE);
    CHECK(plat_attrs(q) != PLAT_ATTR_INVALID);
}

TEST(it_finds_sources) {
    char out[2048];
    CHECK(seedsrc_link_from("https://example.com/a.iso", "", "a.iso", out, sizeof out) && !strcmp(out, "https://example.com/a.iso"));
    CHECK(!seedsrc_link_from("https://cdn.example.com/a.iso?X-Amz-Signature=1", "https://example.com/", "a.iso", out, sizeof out));
    CHECK(seedsrc_link_from("https://objects.githubusercontent.com/x?X-Amz-Signature=1&X-Amz-Date=2", "https://github.com/a/b/releases/tag/v1.0", "f 1.zip", out, sizeof out) &&
          !strcmp(out, "https://github.com/a/b/releases/download/v1.0/f%201.zip"));
    CHECK(seedsrc_link_from("https://cdn-lfs.hf.co/x?Signature=1", "https://huggingface.co/org/model/tree/main", "m.gguf", out, sizeof out) &&
          !strcmp(out, "https://huggingface.co/org/model/resolve/main/m.gguf"));
    CHECK(seedsrc_link_from("https://cdn-lfs.hf.co/x?Signature=1", "https://huggingface.co/org/model/blob/v2/sub/m.gguf", "m.gguf", out, sizeof out) &&
          !strcmp(out, "https://huggingface.co/org/model/resolve/v2/sub/m.gguf"));
    CHECK(!seedsrc_link_ok("http://example.com/a") && !seedsrc_link_ok("https://user:pass@example.com/a") && !seedsrc_link_ok("https://") && seedsrc_link_ok("http://127.0.0.1:80/a"));

    fx_dir(L"game");
    fx_dir(L"game" FX_SEP L"data");
    make(L"game" FX_SEP L"data" FX_SEP L"one.bin", 1, SIZE);
    make(L"game" FX_SEP L"data" FX_SEP L"twin.bin", 1, SIZE);
    make(L"game" FX_SEP L"data" FX_SEP L"alone.bin", 7, SIZE + 5);
    make(L"game" FX_SEP L"data" FX_SEP L"tiny.bin", 1, 100);
    make(L"wrong.bin", 9, SIZE);                          /* the same size, other bytes */
    zip_with(L"pack.zip", "data/one.bin", 1, 1);
    wchar_t p[LONG];
    SeedWant *want = NULL;
    int n = 0, files = 0;
    at(p, L"game");
    CHECK(seedfind_list(&want, &n, p, NULL) && n == 3);
    SeedFind f = { .want = want, .n = n };
    seedfind_near(&f);
    int with = 0;
    for (int i = 0; i < n; i++) {
        const wchar_t *leaf = path_leaf(want[i].path);
        with += want[i].nsrc > 0;
        for (int k = 0; k < want[i].nsrc; k++) CHECK(!wcsstr(want[i].src[k].place, L"wrong.bin"));
        if (!wcscmp(leaf, L"alone.bin")) CHECK(want[i].nsrc == 0);
        if (!wcscmp(leaf, L"one.bin")) CHECK(want[i].nsrc >= 1 && want[i].needed_by < 0);
    }
    /* the twin has no archive, but its double has one with the same bytes */
    const uint64_t gain = seedwants_gain(want, n, &files);
    if (with != 2 || files != 2 || gain != 2 * (uint64_t)SIZE)
        for (int i = 0; i < n; i++) printf("  %ls: refused %d, sources %d, needed by %d\n", path_leaf(want[i].path), want[i].no, want[i].nsrc, want[i].needed_by);
    CHECK(with == 2 && files == 2 && gain == 2 * (uint64_t)SIZE);
    for (int i = 0; i < n; i++) {
        if (!want[i].nsrc || want[i].needed_by >= 0) continue;
        SeedSrc src[SEEDS_SOURCES];
        for (int k = 0; k < want[i].nsrc; k++) CHECK(seedsrc_copy(&src[k], &want[i].src[k]));
        SeedJob j = { .kind = JOB_SHRINK, .path = want[i].path, .src = src, .nsrc = want[i].nsrc };
        CHECK(seedsdb_job_add(D, &j));
        seedsrc_clear(src, want[i].nsrc);
        seeds_wake(state);
        CHECK(wait_job(j.id));
    }
    seedwants_free(want, n);
    CHECK(other(L"--read", L"game" FX_SEP L"data" FX_SEP L"one.bin", NULL, 1) == 0 && other(L"--read", L"game" FX_SEP L"data" FX_SEP L"twin.bin", NULL, 1) == 0);
}

/* n equal files with no other copy: all but one can become seeds. */
TEST(equal_files_keep_one) {
    for (int count = 3; count <= 4; count++) {
        wchar_t dir[LONG], rel[64];
        const uint32_t size = SIZE + 4096u * (uint32_t)count;
        swprintf(rel, 64, L"equal%d", count);
        fx_dir(rel);
        at(dir, rel);
        for (int i = 0; i < count; i++) {
            swprintf(rel, 64, L"equal%d" FX_SEP L"%d.bin", count, i);
            make(rel, 20 + (uint64_t)count, size);
        }
        SeedWant *want = NULL;
        int n = 0, files = 0;
        CHECK(seedfind_list(&want, &n, dir, NULL) && n == count);
        SeedFind f = { .want = want, .n = n };
        seedfind_near(&f);
        CHECK(seedwants_gain(want, n, &files) == (uint64_t)(count - 1) * size && files == count - 1);
        for (int i = 0; i < n; i++)                        /* no seed has a source that becomes a seed too */
            for (int k = 0; want[i].needed_by < 0 && k < want[i].nsrc; k++)
                for (int m = 0; m < n; m++) if (seeds_same_path(want[m].path, want[i].src[k].place)) CHECK(want[m].needed_by >= 0);
        seedwants_free(want, n);
    }
}

/* The last bytes of a small file and the end of the job come at the same time: the job must not tell of an error. */
TEST(small_files_come_back) {
    enum { FILES = 12, ROUNDS = 6 };
    wchar_t rel[FILES][40], from[40], p[LONG];
    fx_dir(L"a");
    fx_dir(L"b");
    for (int i = 0; i < FILES; i++) {
        swprintf(rel[i], 40, L"a" FX_SEP L"small %d.bin", i);
        swprintf(from, 40, L"b" FX_SEP L"small %d.bin", i);
        make(rel[i], 40 + (uint64_t)i, MB + 5000 * (uint32_t)i);
        make(from, 40 + (uint64_t)i, MB + 5000 * (uint32_t)i);
        CHECK(shrink(rel[i], copy_of(from)));
    }
    for (int round = 0; round < ROUNDS; round++) {
        for (int pass = 0; pass < 2; pass++) {
            SeedJob j[FILES];
            const int64_t group = seedsdb_group(D);
            for (int i = 0; i < FILES; i++) {
                at(p, rel[i]);
                j[i] = (SeedJob){ .kind = pass ? JOB_AGAIN : JOB_BACK, .seed = id_of(rel[i]), .path = p, .group = group };
                CHECK(seedsdb_job_add(D, &j[i]));
            }
            seeds_wake(state);
            for (int i = 0; i < FILES; i++) {
                const bool ok = wait_job(j[i].id);
                if (!ok) printf("  round %d, file %d: fault %d, error %u\n", round, i, (int)done.fault, (unsigned)done.error);
                CHECK(ok);
            }
        }
    }
}

/* ---- the model of the window (seedview.h), with the service of this test ---- */
static const SeedView *view_until(bool (*good)(const SeedView *v)) {
    for (int i = 0; i < 500; i++) {
        const SeedView *v = seedview_now();
        if (v && good(v)) return v;
        plat_sleep(20);
    }
    const SeedView *v = seedview_now();
    for (int i = 0; v && i < v->n; i++) {
        printf("  %ls state %d\n", v->seed[i].path, (int)v->seed[i].state);
        for (int k = 0; k < v->seed[i].nsrc; k++) printf("    %ls state %d\n", v->seed[i].src[k].place, (int)v->seed[i].src[k].state);
    }
    for (int i = 0; v && i < v->nroot; i++) printf("  root %ls\n", v->root[i]);
    CHECK(false);
    return NULL;
}
static bool one_safe(const SeedView *v) { return v->count[SEED_SAFE] == 1 && v->n == 1 && v->seed[0].state == SEED_ON; }
static bool one_left(const SeedView *v) { return v->count[SEED_ONE] == 1; }
static bool is_back(const SeedView *v) { return v->n == 1 && v->seed[0].state == SEED_BACK; }
static bool moved_all(const SeedView *v) { return v->n == 1 && !wcscmp(path_leaf(v->seed[0].path), L"two.bin") && v->seed[0].nsrc == 2 && v->seed[0].src[0].state == SRC_OK && v->seed[0].src[1].state == SRC_GONE; }
#ifndef _WIN32
static bool at_risk(const SeedView *v) { return v->count[SEED_RISK] == 1; }
#endif
static wchar_t *moved_to(const wchar_t *rel) { static wchar_t p[LONG]; at(p, rel); return p; }

/* The delete of the app: where the item is now in the Recycle Bin, NULL when it is not there (free() it). */
static wchar_t *binned;
static PlatResult bin_before(void *user, const wchar_t *path) { (void)user; (void)path; return 0; }
static PlatResult bin_after(void *user, const wchar_t *path, PlatResult hr, PlatFileOpMade *made) {
    if (hr >= 0 && made && !wcscmp(path_leaf(path), path_leaf(user))) { free(binned); binned = plat_fileop_made_path(made); }
    return 0;
}
static void bin_queued(void *user, int i, PlatResult hr) { (void)user; (void)i; CHECK(hr >= 0); }
static void bin_progress(void *user, uint32_t total, uint32_t now) { (void)user; (void)total; (void)now; }
static wchar_t *recycle(const wchar_t *rel) {
    wchar_t p[LONG];
    bool aborted = false;
    PlatAtomic cancel = 0;
    at(p, rel);
    PlatFileOpItem it = { .path = p };
    PlatFileOpSink sink = { .user = p, .cancel = &cancel, .queued = bin_queued, .before = bin_before, .after = bin_after, .progress = bin_progress };
    free(binned);
    binned = NULL;
    plat_thread_os_begin(PLAT_APARTMENT_UI);
    CHECK(plat_fileop_run(PLAT_FILEOP_DELETE, true, false, NULL, &it, 1, &sink, &aborted) >= 0);
    plat_thread_os_end();
    CHECK(plat_attrs(p) == PLAT_ATTR_INVALID);
    return binned;
}
TEST(the_recycle_bin) {
    wchar_t p[LONG];
    start_files();
    CHECK(shrink(ONE, copy_of(COPY)));
    const int64_t id = id_of(ONE);
    const wchar_t *now = recycle(ONE);
    printf("  the seed is at %ls, state %d\n", now ? now : L"(no place)", state_of(ONE));
    at(p, ONE);
    if (now) CHECK(!plat_recycle_restore(now, p));
    else CHECK(run_job(JOB_MAKE, id, NULL, NULL, NULL, 0));
    IS_SEED(ONE);
    now = recycle(L"a");
    printf("  the folder is at %ls, state %d\n", now ? now : L"(no place)", state_of(ONE));
    at(p, L"a");
    if (now) CHECK(!plat_recycle_restore(now, p));
    printf("  the seed in it: %llu bytes on the disk, state %d\n", (unsigned long long)on_disk(ONE), state_of(ONE));
    CHECK(other(L"--read", ONE, NULL, 1) == 0);
}
TEST(the_window_follows) {
    start_files();
    make(L"b" FX_SEP L"second.bin", 1, SIZE);
    wchar_t one[LONG], copy[LONG], second[LONG], a[LONG], b[LONG], none[LONG], p[LONG];
    at(one, ONE); at(copy, COPY); at(second, L"b" FX_SEP L"second.bin"); at(a, L"a"); at(b, L"b"); at(none, L"else"); at(p, L"x.cqseeds");
    seedview_start(state, NULL, NULL);
    SeedSrc src[2] = { copy_of(COPY), copy_of(L"b" FX_SEP L"second.bin") };
    SeedJob j[2] = { { .kind = JOB_SHRINK, .path = one, .src = src, .nsrc = 2 }, { .kind = JOB_SHRINK, .path = none, .src = src, .nsrc = 1 } };
    const int64_t group = seedview_add(j, 2);
    seedsrc_clear(src, 2);
    CHECK(group && seedview_wait(group, 60000));
    const SeedView *v = view_until(one_safe);
    SeedGroup g;
    CHECK(v && seedview_group(v, group, &g) && g.jobs == 2 && g.ended == 2 && g.failed == 1 && g.gained == SIZE && g.bad && g.bad->fault != FAULT_NONE && g.kind == JOB_SHRINK);
    CHECK(!seedview_group(v, group + 1000, &g));
    IS_SEED(ONE);
    CHECK(seedview_at(v, one, false) && !seedview_at(v, copy, true) && v->bytes[SEED_SAFE] == SIZE);
#ifdef _WIN32
    CHECK(seedview_covers(v, a));
#endif
    CHECK(!seedview_covers(v, L"") && !seedview_covers(v, NULL));
    /* the questions before a delete */
    SeedUse u;
    SeedView old = *v;                                    /* the catalogue says that both are good, but one is not there any more */
    bool used[2];
    const wchar_t *both[] = { copy, second }, *all[] = { a, b }, *folder[] = { b };
    CHECK(seedview_uses(v, both, 1, &u, used) && u.seeds == 1 && !u.lost && used[0]);
    CHECK(seedview_uses(v, both, 2, &u, used) && u.lost == 1 && u.bytes == SIZE && u.first && used[0] && used[1]);
    CHECK(seedview_uses(v, folder, 1, &u, NULL) && u.lost == 1);
    CHECK(!seedview_uses(v, all, 2, &u, NULL));                          /* the seed goes too */
    SeedSrc *other_one = NULL;
    for (int i = 0; i < old.seed[0].nsrc; i++) if (!wcscmp(old.seed[0].src[i].place, second)) other_one = &old.seed[0].src[i];
    CHECK(other_one != NULL);
    if (other_one) {
        wchar_t *was = other_one->place;
        other_one->place = none;
        CHECK(other_one->state == SRC_OK && seedview_uses(&old, both, 1, &u, NULL) && u.lost == 1);
        other_one->place = was;
        other_one->file.written++;
        CHECK(seedview_uses(&old, both, 1, &u, NULL) && u.lost == 1);
        other_one->file.written--;
    }
#ifdef _WIN32
    {   /* a full drive goes (a format in Disks): the seed is on another drive, or on the same one */
        Seed lone = old.seed[0];
        SeedSrc from = lone.src[0];
        SeedView drive = old;
        const wchar_t *q[] = { L"Q:\\" }, *r[] = { L"R:\\" };
        lone.path = (wchar_t *)L"R:\\Films\\a.bin";
        from.kind = SEED_COPY;
        from.state = SRC_OK;
        from.place = (wchar_t *)L"Q:\\Copy\\a.bin";
        lone.src = &from;
        lone.nsrc = 1;
        drive.seed = &lone;
        drive.n = 1;
        CHECK(seedview_uses(&drive, q, 1, &u, NULL) && u.lost == 1 && u.first == &lone);
        CHECK(!seedview_uses(&drive, r, 1, &u, NULL));
        lone.path = (wchar_t *)L"Q:\\Films\\a.bin";
        CHECK(!seedview_uses(&drive, q, 1, &u, NULL));
        from.place = (wchar_t *)L"Q:\\a.bin";
        lone.path = (wchar_t *)L"R:\\a.bin";
        CHECK(seedview_uses(&drive, q, 1, &u, NULL) && u.lost == 1);
    }
#endif
    CHECK(seedview_touches(v, copy) && seedview_touches(v, a) && !seedview_touches(v, none));
    /* no link: no packet */
    const int64_t id = (int64_t)v->seed[0].id.seed;
    seedview_export(p, a, &id, 1);
    SeedExport x = { 0 };
    for (int i = 0; i < 500 && !seedview_exported(&x); i++) plat_sleep(20);
    CHECK(x.skipped == 1 && !x.written && plat_attrs(p) == PLAT_ATTR_INVALID);
    /* Conqueror moves a source and the seed, and tells it */
    CHECK(seedview_wait(seedview_add(&(SeedJob){ .kind = JOB_LET_GO, .path = second }, 1), 10000));
    CHECK(other(L"--delete", L"b" FX_SEP L"second.bin", NULL, 1) == 0);
    CHECK(seedview_wait(seedview_add(&(SeedJob){ .kind = JOB_LOOK }, 1), 10000));
    view_until(one_left);
    CHECK(seedview_wait(seedview_add(&(SeedJob){ .kind = JOB_LET_GO, .path = copy }, 1), 10000));
    fx_dir(L"c");
    CHECK(other(L"--move", COPY, L"c" FX_SEP L"copy.bin", 2) == 0);
    CHECK(seedview_wait(seedview_add(&(SeedJob){ .kind = JOB_SEEN, .path = moved_to(L"c" FX_SEP L"copy.bin"), .to = copy }, 1), 10000));
    CHECK(other(L"--move", ONE, L"a" FX_SEP L"two.bin", 2) == 0);
    CHECK(seedview_wait(seedview_add(&(SeedJob){ .kind = JOB_SEEN, .path = moved_to(L"a" FX_SEP L"two.bin"), .to = one }, 1), 10000));
    CHECK(seedview_wait(seedview_add(&(SeedJob){ .kind = JOB_LOOK }, 1), 10000));
    v = view_until(moved_all);
    CHECK(v && !wcscmp(v->seed[0].src[0].place, moved_to(L"c" FX_SEP L"copy.bin")));
    /* the settings */
    seedview_options((SeedOptions){ .again_days = 7, .guard = false });
    for (int i = 0; i < 500 && seedsdb_options(D).guard; i++) plat_sleep(20);
    CHECK(seedsdb_options(D).again_days == 7 && !seedsdb_options(D).guard);
    seeds_wake(state);
    plat_sleep(300);
    /* another program moves the source on its drive */
    const wchar_t *late = L"d.bin";
    wchar_t d[LONG];
    at(d, late);
    CHECK(seedview_wait(seedview_add(&(SeedJob){ .kind = JOB_LET_GO, .path = moved_to(L"c" FX_SEP L"copy.bin") }, 1), 10000));      /* the options need a moment */
    CHECK(other(L"--move", L"c" FX_SEP L"copy.bin", late, 2) == 0);
    CHECK(seedview_wait(seedview_add(&(SeedJob){ .kind = JOB_LOOK }, 1), 10000));
#ifdef _WIN32
    CHECK(view_until(one_left) != NULL);                                 /* the drive finds a file by its number */
#else
    CHECK(view_until(at_risk) != NULL);
#endif
    CHECK(other(L"--move", late, L"c" FX_SEP L"copy.bin", 2) == 0);
    CHECK(seedview_wait(seedview_add(&(SeedJob){ .kind = JOB_LOOK }, 1), 10000));
    view_until(one_left);
    CHECK(seedview_wait(seedview_add(&(SeedJob){ .kind = JOB_BACK, .seed = id }, 1), 60000));
    view_until(is_back);
    CHECK(other(L"--read", L"a" FX_SEP L"two.bin", NULL, 1) == 0);
    seedview_quit();
    CHECK(!seedview_now());
}

/* ---- for tools/test_seeds.py ---- */
static int add_jobs(void) {
    static char line[32768];
    int bad = 0;
    SeedsDb *d = seedsdb_open(state, true, NULL);
    if (!d) return 2;
    while (fgets(line, sizeof line, stdin)) {
        char *w[32];
        int n = 0;
        line[strcspn(line, "\r\n")] = 0;
        for (char *c = line; c && n < countof(w); n++) { w[n] = c; c = strchr(c, '\t'); if (c) *c++ = 0; }
        SeedSrc src[SEEDS_SOURCES] = { 0 };
        SeedJob j = { .src = src };
        wchar_t *path = n > 1 ? w_dup_u8(w[1]) : NULL;
        if (!strcmp(w[0], "check")) j.kind = JOB_CHECK;
        else if (path && !strcmp(w[0], "shrink")) {
            j.kind = JOB_SHRINK;
            j.path = path;
            for (int i = 2; i + 1 < n && j.nsrc < SEEDS_SOURCES; i += 2) {
                SeedSrc *s = &src[j.nsrc++];
                s->kind = !strcmp(w[i], "copy") ? SEED_COPY : !strcmp(w[i], "link") ? SEED_LINK : SEED_ARCHIVE;
                s->place = w_dup_u8(w[i + 1]);
                if (s->kind == SEED_ARCHIVE && i + 2 < n) s->item = w_dup_u8(w[++i + 1]);
                seedsrc_identify(s);                       /* a source that is away stays in the job: the helper decides */
            }
        } else if (path) {
            Seed *all;
            int k = 0;
            j.kind = !strcmp(w[0], "back") ? JOB_BACK : JOB_AGAIN;
            if (seedsdb_all(d, &all, &k)) {
                for (int i = 0; i < k; i++) if (seeds_same_path(all[i].path, path)) j.seed = (int64_t)all[i].id.seed;
                seeds_free(all, k);
            }
        }
        if (j.kind == JOB_CHECK || j.kind == JOB_SHRINK || j.seed) bad += !seedsdb_job_add(d, &j);
        seedsrc_clear(src, j.nsrc);
        free(path);
    }
    seedsdb_close(d);
    seeds_wake(state);
    return bad ? 1 : 0;
}

static int list_all(void) {
    SeedsDb *d = seedsdb_open(state, false, NULL);
    SeedJob *jobs;
    Seed *all;
    int n = 0, open = 0, failed = 0;
    if (!d || !seedsdb_jobs(d, &jobs, &n)) return 2;
    for (int i = 0; i < n; i++) { open += jobs[i].state < JOB_DONE; failed += jobs[i].state == JOB_FAILED; }
    printf("jobs\t%d\t%d\n", open, failed);
    for (int i = 0; i < n; i++) if (jobs[i].state == JOB_FAILED) printf("failed\t%d\t%d\t%u\n", (int)jobs[i].kind, (int)jobs[i].fault, (unsigned)jobs[i].error);
    seedjobs_free(jobs, n);
    if (!seedsdb_all(d, &all, &n)) return 2;
    for (int i = 0; i < n; i++) {
        static char u[LONG * 3];
        u8_from_w(u, sizeof u, all[i].path, -1);
        printf("seed\t%d\t%d\t%s\n", (int)all[i].state, (int)seed_health(&all[i]), u);
    }
    seeds_free(all, n);
    seedsdb_close(d);
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 5) return as_other(argc, argv);
    if (argc == 3 && (!strcmp(argv[1], "--add") || !strcmp(argv[1], "--list"))) {
        int k = 0;
        wchar_t **a = plat_args(&k);
        plat_quiet_all_errors();
        wcsncpy(state, a[2], countof(state) - 1);
        plat_args_free(a);
        return !strcmp(argv[1], "--add") ? add_jobs() : list_all();
    }
    setvbuf(stdout, NULL, _IONBF, 0);
    plat_exe_path(self, countof(self));
    static const struct { const char *name; void (*run)(void); } all[] = {
        { "a_file_becomes_a_seed_and_comes_back", a_file_becomes_a_seed_and_comes_back }, { "archives_are_sources", archives_are_sources },
        { "files_that_are_refused", files_that_are_refused }, { "a_program_never_gets_wrong_bytes", a_program_never_gets_wrong_bytes },
        { "a_source_is_gone", a_source_is_gone }, { "programs_copy_move_change_and_delete", programs_copy_move_change_and_delete },
        { "the_user_needs_a_source", the_user_needs_a_source }, { "a_new_start_continues", a_new_start_continues },
        { "the_catalogue_is_lost", the_catalogue_is_lost }, { "a_copy_has_the_bytes", a_copy_has_the_bytes },
        { "sources_that_do_not_last", sources_that_do_not_last },
#ifndef _WIN32
        { "a_seed_that_is_not_found", a_seed_that_is_not_found },
#endif
        { "it_shrinks_again", it_shrinks_again }, { "a_job_stops", a_job_stops },
        { "bring_back_all_stops_the_shrinks", bring_back_all_stops_the_shrinks },
        { "bring_back_a_folder_stops_its_shrinks", bring_back_a_folder_stops_its_shrinks },
        { "packets", packets }, { "a_plant_continues", a_plant_continues }, { "it_finds_sources", it_finds_sources },
        { "small_files_come_back", small_files_come_back }, { "the_recycle_bin", the_recycle_bin }, { "the_window_follows", the_window_follows },
    };
    for (int i = 0; i < countof(all); i++) {
        if (argc == 2 && strcmp(argv[1], all[i].name)) continue;
        fx_begin(L"seeds");
        fx_dir(L"state");
        at(state, L"probe");
        fx_dir(L"probe");
        if (plat_seed_can_be_in(state)) { printf("this folder cannot hold seeds\n"); fx_end(); return 77; }
        at(state, L"state");
        memset(&O, 0, sizeof O);
        D = seedsdb_open(state, true, NULL);
        const uint64_t t = plat_ticks_ms();
        printf("%s\n", all[i].name);
        CHECK(D != NULL);
        if (!D) { fx_end(); continue; }
        serve_start();
        all[i].run();
        serve_stop();
        /* no seed must stay: the fixture folder goes */
        plat_atomic_set(&quit, 0);
        CHECK(seeds_bring_back(state, NULL, &O) >= 0);
        seedsdb_close(D);
        D = NULL;
        printf("  %llu ms\n", (unsigned long long)(plat_ticks_ms() - t));
        fx_end();
    }
    return TEST_EXIT();
}
