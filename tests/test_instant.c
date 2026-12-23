/* Instant files (src/instant.c, plat/plat_instant.h): the jobs run with the real backend of the system in a disposable
 * folder. A second process (this program with --read) reads the files as other programs do. */
#include "instant.h"
#include "plat/plat_file.h"
#include "plat/plat_instant.h"
#include "plat/plat_proc.h"
#include "plat/plat_time.h"
#include "test.h"
#include "util.h"
#include <stdlib.h>

#define KB 1024u
#ifdef _WIN32
#define HERE_WHEN_STOPPED true              /* an item without its bytes stays in the folder when no helper runs */
#else
#define HERE_WHEN_STOPPED false
#endif
#define RECALL (PLAT_ATTR_RECALL_ON_DATA_ACCESS | PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_OPEN)

static wchar_t state[MAX_PATH * 2], self[MAX_PATH * 2];

/* A file with bytes that depend on the seed and the place. */
static uint8_t byte_at(uint32_t seed, uint64_t i) { return (uint8_t)((i * 31 + (i >> 9) * 7 + (i >> 17)) ^ seed); }
static void make(const wchar_t *rel, uint32_t seed, uint32_t size) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    PlatFile *f = plat_file_open(p, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
    CHECK(f != NULL);
    uint8_t *b = malloc(size + 1u);
    for (uint32_t i = 0; i < size; i++) b[i] = byte_at(seed, i);
    CHECK(f && plat_file_write_all(f, b, size));
    if (f) plat_file_close(f);
    free(b);
}
static bool same_bytes(const wchar_t *path, uint32_t seed, uint32_t size) {
    PlatFile *f = plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    if (!f) return false;
    uint8_t *b = malloc(size + 1u);
    uint32_t got = 0, all = 0;
    while (all <= size && plat_file_read(f, b + all, size + 1 - all, &got) && got) all += got;
    plat_file_close(f);
    bool ok = all == size;
    for (uint32_t i = 0; ok && i < size; i++) ok = b[i] == byte_at(seed, i);
    free(b);
    return ok;
}
static bool made(const wchar_t *rel, uint32_t seed, uint32_t size) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    PlatStat st;
    return plat_stat(p, &st) && st.size == size && !(st.attrs & (RECALL | PLAT_ATTR_REPARSE_POINT)) && same_bytes(p, seed, size);
}
static bool there(const wchar_t *rel) { wchar_t p[MAX_PATH * 2]; fx_path(p, rel); return plat_attrs(p) != PLAT_ATTR_INVALID; }
static bool waits(const wchar_t *rel) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    return plat_instant_waits(p);
}

/* Another program reads the file. */
static PlatProc *reader(const wchar_t *rel, uint32_t seed, uint32_t size, const wchar_t *mode) {
    wchar_t p[MAX_PATH * 2], cmd[MAX_PATH * 6], num[2][32];
    fx_path(p, rel);
    int n = 0;
    swprintf(num[0], 32, L"%u", seed);
    swprintf(num[1], 32, L"%u", size);
    win_arg_append(cmd, countof(cmd), &n, self);
    win_arg_append(cmd, countof(cmd), &n, mode);
    win_arg_append(cmd, countof(cmd), &n, p);
    win_arg_append(cmd, countof(cmd), &n, num[0]);
    win_arg_append(cmd, countof(cmd), &n, num[1]);
    PlatProcSpec s = { .exe = self, .cmdline = cmd, .flags = PLAT_PROC_NO_WINDOW };
    return plat_proc_start(&s);
}
static bool other_reads(const wchar_t *rel, uint32_t seed, uint32_t size) {
    PlatProc *p = reader(rel, seed, size, L"--read");
    uint32_t code = 99;
    if (p) { plat_wait(p, 60000); plat_proc_exit_code(p, &code); plat_proc_free(p); }
    return code == 0;
}

typedef struct Serve { InstantOptions o; PlatAtomic quit; PlatThread *t; } Serve;
static unsigned serve(void *a) { Serve *s = a; return (unsigned)instant_serve(state, &s->o); }
static void serve_start(Serve *s, uint32_t limit_kb) {
    memset(s, 0, sizeof *s);
    s->o = (InstantOptions){ .limit_kb = limit_kb, .idle_ms = 200, .quit = &s->quit };
    s->t = plat_thread_start(serve, s);
}
static void serve_end(Serve *s, bool quit) {
    if (quit) plat_atomic_set(&s->quit, 1);
    CHECK(plat_thread_join(s->t, 60000));
    plat_thread_free(s->t);
}

static uint64_t submit(const wchar_t *const *rel, int n, const wchar_t *dest) {
    static wchar_t from[8][MAX_PATH * 2];
    const wchar_t *list[8];
    wchar_t to[MAX_PATH * 2];
    for (int i = 0; i < n; i++) { fx_path(from[i], rel[i]); list[i] = from[i]; }
    fx_path(to, dest);
    PlatErr why = 0;
    InstantPlan *p = instant_scan(list, n, to, NULL, &why);
    if (!p) { printf("  scan refused: %u\n", why); return 0; }
    uint64_t id = 0;
    CHECK(instant_submit(p, state, &id));
    instant_plan_free(p);
    return id;
}
static bool broken;
static InstantStatus until(uint64_t id, InstantState s, uint32_t ms) {
    InstantStatus st = { 0 };
    for (uint64_t end = plat_ticks_ms() + ms; !broken && plat_ticks_ms() < end; plat_sleep(10))
        if (instant_status(state, id, &st) && (st.state == (uint32_t)s || instant_ended(st.state))) break;
    if (st.state == INSTANT_NONE) broken = true;   /* no helper: do not wait again */
    return st;
}
static bool ended_as(uint64_t id, InstantState s) {
    InstantStatus st = until(id, INSTANT_DONE, 30000);
    if (st.state != (uint32_t)s) printf("  state %u, error %u, failed %u %ls\n", st.state, st.error, st.failed, st.failed_name);
    return st.state == (uint32_t)s;
}

static void tree(void) {
    fx_dir(L"src"); fx_dir(L"src\\trip"); fx_dir(L"src\\trip\\day 1"); fx_dir(L"src\\trip\\day 1\\raw"); fx_dir(L"src\\trip\\none");
    make(L"src\\trip\\a.jpg", 1, 300 * KB + 17);
    make(L"src\\trip\\b.txt", 2, 5);
    make(L"src\\trip\\empty.txt", 0, 0);
    make(L"src\\trip\\day 1\\clip.mp4", 3, 6 * KB * KB + 3);
    make(L"src\\trip\\day 1\\raw\\x.exe", 4, 700 * KB);
    make(L"src\\trip\\day 1\\raw\\last.bin", 5, 2 * KB * KB);
}

TEST(finds_the_items) {
    tree();
    fx_dir(L"out");
    wchar_t from[MAX_PATH * 2], to[MAX_PATH * 2];
    const wchar_t *list[] = { from };
    PlatErr why;
    fx_path(from, L"src\\trip"); fx_path(to, L"out");
    InstantPlan *p = instant_scan(list, 1, to, NULL, &why);
    CHECK(p != NULL);
    if (p) {
        InstantTotals t = instant_totals(p);
        CHECK(t.files == 6 && t.folders == 3);
        CHECK(t.bytes == 300 * KB + 17 + 5 + 6 * KB * KB + 3 + 700 * KB + 2 * KB * KB);
        CHECK(!instant_worth(&t));
        instant_plan_free(p);
    }
    InstantTotals usb = { .bytes = 64u << 20, .files = 1, .slow_source = true };
    CHECK(instant_worth(&usb));
    /* a folder into itself, a name that is there, a source that is not there */
    fx_path(to, L"src\\trip\\none");
    CHECK(!instant_scan(list, 1, to, NULL, &why) && why == PLAT_ERR_CIRCULAR_DEPENDENCY);
    fx_path(to, L"src");
    CHECK(!instant_scan(list, 1, to, NULL, &why) && why == PLAT_ERR_ALREADY_EXISTS);
    fx_path(from, L"src\\nothing");
    fx_path(to, L"out");
    CHECK(!instant_scan(list, 1, to, NULL, &why) && why == PLAT_ERR_FILE_NOT_FOUND);
}

TEST(folder_is_ready_at_once) {
    tree();
    fx_dir(L"out");
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"src\\trip\\a.jpg");
    plat_set_attrs(p, PLAT_ATTR_READONLY);
#ifdef _WIN32
    fx_file(L"src\\trip\\day 1\\raw\\x.exe:Zone.Identifier", "[ZoneTransfer]\r\nZoneId=3\r\n");
#endif
    const wchar_t *list[] = { L"src\\trip" };
    uint64_t id = submit(list, 1, L"out");
    CHECK(id != 0);
    Serve s;
    serve_start(&s, 2048);
    InstantStatus st = until(id, INSTANT_COPYING, 10000);
    CHECK(st.state == INSTANT_COPYING);
    CHECK(there(L"out\\trip\\none") && there(L"out\\trip\\empty.txt"));
    CHECK(waits(L"out\\trip\\day 1\\raw\\last.bin"));
    PlatStat ps;
    fx_path(p, L"out\\trip\\day 1\\clip.mp4");
    CHECK(plat_stat(p, &ps) && ps.size == 6 * KB * KB + 3);
#ifdef _WIN32
    fx_path(p, L"out\\trip\\day 1\\raw\\x.exe");
    CHECK(plat_zone_id(p) == 3);
#endif
    CHECK(other_reads(L"out\\trip\\day 1\\raw\\last.bin", 5, 2 * KB * KB));   /* the last item, before its turn */
    CHECK(instant_status(state, id, &st) && !instant_ended(st.state));
    CHECK(ended_as(id, INSTANT_DONE));
    serve_end(&s, false);
    CHECK(made(L"out\\trip\\a.jpg", 1, 300 * KB + 17));
    CHECK(made(L"out\\trip\\b.txt", 2, 5));
    CHECK(made(L"out\\trip\\empty.txt", 0, 0));
    CHECK(made(L"out\\trip\\day 1\\clip.mp4", 3, 6 * KB * KB + 3));
    CHECK(made(L"out\\trip\\day 1\\raw\\x.exe", 4, 700 * KB));
    CHECK(made(L"out\\trip\\day 1\\raw\\last.bin", 5, 2 * KB * KB));
    PlatStat a, b;
    fx_path(p, L"src\\trip\\a.jpg"); CHECK(plat_stat(p, &a));
    fx_path(p, L"out\\trip\\a.jpg"); CHECK(plat_stat(p, &b));
    CHECK(a.written == b.written && (b.attrs & PLAT_ATTR_READONLY));
    fx_path(p, L"src\\trip\\day 1\\raw\\x.exe"); CHECK(plat_stat(p, &a));
    fx_path(p, L"out\\trip\\day 1\\raw\\x.exe"); CHECK(plat_stat(p, &b));
    CHECK(a.written == b.written);
#ifdef _WIN32
    CHECK(plat_zone_id(p) == 3);
#endif
    fx_path(p, L"out");
    CHECK(plat_instant_can(p, false) == PLAT_ERR_SUCCESS);
    CHECK(instant_status(state, id, &st) && st.bytes == st.total && st.files == st.files_total && st.files == 6 && !st.failed);
    InstantItems it;
    CHECK(instant_items(state, id, &it));
    fx_path(p, L"out\\trip");
    CHECK(it.n == 1 && !wcscmp(it.to[0], p));
    instant_items_free(&it);
    CHECK(instant_forget(state, id));
    CHECK(instant_jobs(state, &id, 1) == 0);
}

TEST(loose_files_leave_the_others_alone) {
    tree();
    fx_dir(L"out");
    make(L"out\\mine.txt", 9, 1000);
    make(L"src\\one.iso", 6, 3 * KB * KB);
    const wchar_t *list[] = { L"src\\one.iso", L"src\\trip" };
    uint64_t id = submit(list, 2, L"out");
    Serve s;
    serve_start(&s, 4096);
    CHECK(until(id, INSTANT_COPYING, 10000).state == INSTANT_COPYING);
    CHECK(waits(L"out\\one.iso") || made(L"out\\one.iso", 6, 3 * KB * KB));
    make(L"out\\new.txt", 8, 100);   /* the user works in the folder */
    CHECK(ended_as(id, INSTANT_DONE));
    serve_end(&s, false);
    CHECK(made(L"out\\one.iso", 6, 3 * KB * KB) && made(L"out\\trip\\day 1\\clip.mp4", 3, 6 * KB * KB + 3));
    CHECK(made(L"out\\mine.txt", 9, 1000) && made(L"out\\new.txt", 8, 100));
}

TEST(continues_after_an_end_of_the_helper) {
    tree();
    fx_dir(L"out");
    const wchar_t *list[] = { L"src\\trip" };
    uint64_t id = submit(list, 1, L"out");
    Serve s;
    serve_start(&s, 1024);
    CHECK(until(id, INSTANT_COPYING, 10000).state == INSTANT_COPYING);
    plat_sleep(500);
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"out\\trip\\day 1\\raw\\x.exe");
    CHECK(plat_delete_file(p));              /* the user deletes an item that is not complete */
    serve_end(&s, true);
    InstantStatus st;
    CHECK(instant_status(state, id, &st) && !instant_ended(st.state));
    CHECK(there(L"out\\trip\\day 1\\raw\\last.bin") == HERE_WHEN_STOPPED && waits(L"out\\trip\\day 1\\raw\\last.bin") == HERE_WHEN_STOPPED);
    wchar_t q[MAX_PATH * 2];
    fx_path(p, L"out\\trip"); fx_path(q, L"out\\renamed");
    CHECK(plat_move(p, q, 0));               /* no helper runs now */
    serve_start(&s, 0);
    CHECK(ended_as(id, INSTANT_DONE));
    serve_end(&s, false);
    CHECK(made(L"out\\renamed\\day 1\\clip.mp4", 3, 6 * KB * KB + 3) && made(L"out\\renamed\\day 1\\raw\\last.bin", 5, 2 * KB * KB));
    CHECK(!there(L"out\\renamed\\day 1\\raw\\x.exe") && !there(L"out\\trip"));
}

TEST(stop_keeps_only_complete_files) {
    tree();
    fx_dir(L"out");
    const wchar_t *list[] = { L"src\\trip" };
    uint64_t id = submit(list, 1, L"out");
    Serve s;
    serve_start(&s, 1024);
    CHECK(until(id, INSTANT_COPYING, 10000).state == INSTANT_COPYING);
    plat_sleep(700);
    CHECK(instant_stop(state, id));
    CHECK(ended_as(id, INSTANT_STOPPED));
    serve_end(&s, false);
    CHECK(made(L"out\\trip\\a.jpg", 1, 300 * KB + 17));
    CHECK(!there(L"out\\trip\\day 1\\clip.mp4") && !there(L"out\\trip\\day 1\\raw\\last.bin"));
    CHECK(there(L"src\\trip\\day 1\\clip.mp4"));
}

TEST(changes_of_the_source_and_the_target) {
    tree();
    fx_dir(L"out");
    make(L"src\\trip\\day 1\\raw\\gone.bin", 7, 400 * KB);
    const wchar_t *list[] = { L"src\\trip" };
    uint64_t id = submit(list, 1, L"out");
    wchar_t p[MAX_PATH * 2], q[MAX_PATH * 2];
    fx_path(p, L"src\\trip\\day 1\\raw\\gone.bin");
    CHECK(plat_delete_file(p));
    make(L"src\\trip\\day 1\\raw\\last.bin", 11, 900 * KB);         /* a new version, before its turn */
    Serve s;
    serve_start(&s, 1500);
    CHECK(until(id, INSTANT_COPYING, 10000).state == INSTANT_COPYING);
    fx_path(p, L"out\\trip\\day 1\\raw\\x.exe"); fx_path(q, L"out\\trip\\none\\moved.exe");
    CHECK(plat_move(p, q, 0));
    CHECK(ended_as(id, INSTANT_DONE));
    serve_end(&s, false);
    CHECK(made(L"out\\trip\\none\\moved.exe", 4, 700 * KB));
    CHECK(made(L"out\\trip\\day 1\\raw\\last.bin", 11, 900 * KB));
    CHECK(made(L"out\\trip\\day 1\\clip.mp4", 3, 6 * KB * KB + 3));
    CHECK(!there(L"out\\trip\\day 1\\raw\\gone.bin"));
    InstantStatus st;
    CHECK(instant_status(state, id, &st) && st.failed == 1 && !wcscmp(st.failed_name, L"gone.bin"));
}

TEST(the_source_gets_a_new_name) {
    tree();
    fx_dir(L"out");
    const wchar_t *list[] = { L"src\\trip" };
    uint64_t id = submit(list, 1, L"out");
    wchar_t p[MAX_PATH * 2], q[MAX_PATH * 2];
    fx_path(p, L"src\\trip"); fx_path(q, L"src\\old trip");
    CHECK(plat_move(p, q, 0));
    Serve s;
    serve_start(&s, 0);
    CHECK(ended_as(id, INSTANT_DONE));
    serve_end(&s, false);
    InstantStatus st;
    CHECK(instant_status(state, id, &st) && !st.failed);
    CHECK(made(L"out\\trip\\day 1\\clip.mp4", 3, 6 * KB * KB + 3) && made(L"out\\trip\\a.jpg", 1, 300 * KB + 17));
}

TEST(a_program_keeps_a_file_open) {
    tree();
    fx_dir(L"out");
    const wchar_t *list[] = { L"src\\trip" };
    uint64_t id = submit(list, 1, L"out");
    Serve s;
    serve_start(&s, 4096);
    CHECK(until(id, INSTANT_COPYING, 10000).state == INSTANT_COPYING);
    PlatProc *r = reader(L"out\\trip\\day 1\\raw\\last.bin", 5, 2 * KB * KB, L"--hold");
    CHECK(ended_as(id, INSTANT_DONE));
    uint32_t code = 99;
    if (r) { plat_wait(r, 60000); plat_proc_exit_code(r, &code); plat_proc_free(r); }
    CHECK(code == 0);
    serve_end(&s, false);
    CHECK(made(L"out\\trip\\day 1\\raw\\last.bin", 5, 2 * KB * KB));
}

#ifndef _WIN32
#include <sys/stat.h>
/* What only Linux has: a named pipe, a source in a folder that an earlier job still fills, folders beside loose files. */
static void the_linux_cases(void) {
    tree();
    fx_dir(L"out");
    wchar_t p[MAX_PATH * 2];
    char u[MAX_PATH * 4];
    fx_path(p, L"src/trip/day 1/pipe");
    snprintf(u, sizeof u, "%ls", p);
    CHECK(!mkfifo(u, 0600));
    wchar_t from[MAX_PATH * 2], to[MAX_PATH * 2];
    fx_path(from, L"src/trip");
    fx_path(to, L"out");
    PlatErr why = 0;
    const wchar_t *one[] = { from };
    InstantPlan *plan = instant_scan(one, 1, to, NULL, &why);
    CHECK(!plan && why == PLAT_ERR_NOT_SUPPORTED);
    CHECK(!remove(u));
    Serve s;
    serve_start(&s, 500);
    fx_dir(L"out2");
    make(L"src/loose.bin", 77, 700 * KB);
    uint64_t id = submit((const wchar_t *const[]){ L"src/trip", L"src/loose.bin" }, 2, L"out");
    CHECK(until(id, INSTANT_COPYING, 5000).state == INSTANT_COPYING);
    CHECK(waits(L"out/loose.bin") && waits(L"out/trip/day 1/raw/last.bin"));
    fx_path(from, L"out/trip");
    fx_path(to, L"out2");
    why = 0;
    CHECK(!(plan = instant_scan(one, 1, to, NULL, &why)) && why == PLAT_ERR_NOT_SUPPORTED);
    fx_path(from, L"out");
    why = 0;
    CHECK(!(plan = instant_scan(one, 1, to, NULL, &why)) && why == PLAT_ERR_NOT_SUPPORTED);
    serve_end(&s, true);
    serve_start(&s, 0);
    CHECK(ended_as(id, INSTANT_DONE) && !waits(L"out/loose.bin") && !waits(L"out/trip/day 1/raw/last.bin"));
    fx_path(p, L"out/loose.bin");
    snprintf(u, sizeof u, "%ls", p);
    struct stat st;
    CHECK(!lstat(u, &st) && S_ISREG(st.st_mode) && same_bytes(p, 77, 700 * KB));
    serve_end(&s, true);
}
#endif

/* For the scripts in tools/: "--submit <state folder> <target folder> <source>..." writes a job for ConquerorInstant, and
 * "--status <state folder>" prints the jobs. */
static int script(int argc) {
    int n;
    wchar_t **a = plat_args(&n);
    if (!a || n != argc) return 2;
    if (!wcscmp(a[1], L"--submit") && argc > 4) {
        PlatErr why = 0;
        uint64_t id = 0;
        InstantPlan *p = instant_scan((const wchar_t *const *)a + 4, argc - 4, a[3], NULL, &why);
        if (!p || !instant_submit(p, a[2], &id)) { printf("refused %u\n", why); return 1; }
        printf("%016llx\n", (unsigned long long)id);
        return 0;
    }
    if (!wcscmp(a[1], L"--status") && argc == 3) {
        uint64_t ids[64];
        n = instant_jobs(a[2], ids, 64);
        for (int i = 0; i < n; i++) {
            InstantStatus st = { 0 };
            instant_status(a[2], ids[i], &st);
            printf("%016llx state %u error %u bytes %llu/%llu files %u/%u failed %u\n", (unsigned long long)ids[i], st.state, st.error,
                   (unsigned long long)st.bytes, (unsigned long long)st.total, st.files, st.files_total, st.failed);
        }
        return 0;
    }
    return 2;
}

TEST(the_setup_can_end_it) {
    tree();
    fx_dir(L"out");
    CHECK(instant_unended(state) == 0 && instant_stop_all(state, NULL, 1000) == 0);
    CHECK(instant_end_helper(state, 100));                   /* no helper runs */
    const wchar_t *top = L"src\\trip";
    uint64_t id = submit(&top, 1, L"out");
    CHECK(id != 0 && instant_unended(state) == 1);
    Serve s;
    serve_start(&s, 1500);
    until(id, INSTANT_COPYING, 10000);
    CHECK(waits(L"out\\trip\\day 1\\clip.mp4"));
    CHECK(instant_end_helper(state, 20000));                 /* an update: the job stays */
    serve_end(&s, false);
    CHECK(instant_unended(state) == 1);
    CHECK(!there(L"state\\instant\\end"));
    serve_start(&s, 1500);                                   /* the next helper continues */
    plat_sleep(500);
    CHECK(instant_stop_all(state, NULL, 20000) == 0);        /* a removal, while a helper runs */
    serve_end(&s, false);
    CHECK(instant_unended(state) == 0 && ended_as(id, INSTANT_STOPPED));
    CHECK(!waits(L"out\\trip\\day 1\\clip.mp4"));
    CHECK(!there(L"out\\trip\\day 1\\clip.mp4") || made(L"out\\trip\\day 1\\clip.mp4", 3, 6 * KB * KB + 3));
    CHECK(made(L"src\\trip\\day 1\\clip.mp4", 3, 6 * KB * KB + 3));

    fx_dir(L"out2");
    id = submit(&top, 1, L"out2");
    CHECK(id != 0 && instant_stop_all(state, NULL, 20000) == 0);   /* a removal without a helper */
    CHECK(ended_as(id, INSTANT_STOPPED) && !waits(L"out2\\trip\\a.jpg"));
}

int main(int argc, char **argv) {
    if (argc > 2 && (!strcmp(argv[1], "--submit") || !strcmp(argv[1], "--status"))) return script(argc);
    if (argc == 5) {                          /* the other program */
        int n;
        wchar_t **a = plat_args(&n);
        uint32_t seed = (uint32_t)wcstoul(a[3], NULL, 10), size = (uint32_t)wcstoul(a[4], NULL, 10);
        if (!wcscmp(a[1], L"--read")) {
            bool same = same_bytes(a[2], seed, size);
            plat_args_free(a);
            return same ? 0 : 1;
        }
        PlatFile *f = plat_file_open(a[2], PLAT_OPEN_READ | PLAT_SHARE_READ);   /* no share of a delete or a write */
        plat_args_free(a);
        if (!f) return 2;
        plat_sleep(6000);
        uint8_t b[4096];
        uint32_t got = 0;
        bool ok = plat_file_read_at(f, size - 4096, b, sizeof b, &got) && got == sizeof b && b[0] == byte_at(seed, size - 4096);
        plat_file_close(f);
        return ok ? 0 : 1;
    }
    plat_exe_path(self, countof(self));
    static void (*const all[])(void) = { finds_the_items, folder_is_ready_at_once, loose_files_leave_the_others_alone,
                                         continues_after_an_end_of_the_helper, stop_keeps_only_complete_files,
                                         changes_of_the_source_and_the_target, the_source_gets_a_new_name, a_program_keeps_a_file_open,
                                         the_setup_can_end_it,
#ifndef _WIN32
                                         the_linux_cases,
#endif
    };
    static const char *const names[] = { "finds_the_items", "folder_is_ready_at_once", "loose_files_leave_the_others_alone",
                                         "continues_after_an_end_of_the_helper", "stop_keeps_only_complete_files",
                                         "changes_of_the_source_and_the_target", "the_source_gets_a_new_name", "a_program_keeps_a_file_open",
                                         "the_setup_can_end_it", "the_linux_cases" };
    for (int i = 0; i < countof(all); i++) {
        if (argc == 2 && strcmp(argv[1], names[i])) continue;
        broken = false;
        fx_begin(L"instant");
        fx_path(state, L"state");
        fx_dir(L"state");
        wchar_t probe[MAX_PATH * 2];
        fx_path(probe, L"state");
        if (plat_instant_can(probe, true) != PLAT_ERR_SUCCESS) { printf("this folder cannot hold instant files\n"); fx_end(); return 77; }
        uint64_t t = plat_ticks_ms();
        printf("%s\n", names[i]);
        all[i]();
        printf("  %llu ms\n", (unsigned long long)(plat_ticks_ms() - t));
        fx_end();
    }
    return TEST_EXIT();
}
