/* test_seed_sys.c: the system part of seeds (src/plat/plat_seed.h) without the catalogue. The test is the host and makes the bytes
 * from a number. The other program is this test in a new process, because the systems treat the host itself in a different way.
 *
 *   test_seed_sys [name]     all tests, or one
 *   test_seed_sys slow       a source that needs 75 seconds before its first byte */
#include "plat/plat_proc.h"
#include "plat/plat_seed.h"
#include "plat/plat_sync.h"
#include "plat/plat_time.h"
#include "plat/plat_paths.h"
#include "test.h"
#include "util.h"
#include <stdlib.h>

#define MB (1024u * 1024u)
#define SIZE (9 * MB + 77)
#ifdef _WIN32
#define FOLLOW false                    /* a seed is a file with a mark */
#else
#define FOLLOW true                     /* a seed is a link */
#endif
static wchar_t self[MAX_PATH * 2], state[MAX_PATH * 2];
static PlatSeeds *S;

static uint8_t byte_at(uint64_t seed, uint64_t i) { return (uint8_t)((i * 31 + (i >> 9) * 7 + (i >> 17)) ^ seed); }

/* ---- the host ---- */
static struct {
    PlatLock lock;
    int gives, finishes, moves, removes;
    uint32_t delay_ms, order;           /* order 1: the blocks from the last to the first */
    bool fail;
    uint32_t fail_after;                /* the first block that fails */
    wchar_t to[MAX_PATH * 2], program[96], at[8][MAX_PATH * 2];
    PlatSeedId done;
    uint64_t placed;                    /* Linux: the seed that the system part put at its place before a change */
} H = { .lock = PLAT_LOCK_INIT };

static PlatErr give(void *u, const PlatSeedId *id, const PlatSeedAsk *ask) {
    static const PlatErr bad = PLAT_ERR_NOT_FOUND;
    (void)u;
    plat_lock(&H.lock);
    H.gives++;
    wcscpy(H.program, ask->program);
    plat_unlock(&H.lock);
    if (H.delay_ms) plat_sleep(H.delay_ms);
    if (H.fail) return bad;
    uint8_t *b = malloc(PLAT_SEED_BLOCK);
    uint32_t sent = 0;
    const uint32_t blocks = (uint32_t)((id->size + PLAT_SEED_BLOCK - 1) / PLAT_SEED_BLOCK);
    for (int64_t n; b && (n = ask->next(ask->to)) >= 0;) {
        if (H.fail_after && (uint32_t)n >= H.fail_after) { free(b); return bad; }
        if (H.order) n = (int64_t)(blocks - 1 - sent);
        const uint64_t at = (uint64_t)n * PLAT_SEED_BLOCK;
        const uint32_t len = (uint32_t)(id->size - at < PLAT_SEED_BLOCK ? id->size - at : PLAT_SEED_BLOCK);
        for (uint32_t i = 0; i < len; i++) b[i] = byte_at(id->seed, at + i);
        if (!ask->put(ask->to, (uint32_t)n, b, len)) break;
        sent++;
    }
    free(b);
    return PLAT_ERR_SUCCESS;
}
static void finish(void *u, const PlatSeedId *id, const wchar_t *path) {
    (void)u;
    PlatSeedId is;
    const bool placed = path && path[0] && !plat_seed_read(path, &is) && plat_attrs(path) != PLAT_ATTR_INVALID;
    plat_lock(&H.lock);
    H.finishes++;
    H.done = *id;
    if (placed) H.placed = id->seed;
    plat_unlock(&H.lock);
}
static void moved(void *u, const PlatSeedId *id, const wchar_t *to) { (void)u; (void)id; plat_lock(&H.lock); H.moves++; wcscpy(H.to, to); plat_unlock(&H.lock); }
static void removed(void *u, const PlatSeedId *id) { (void)u; (void)id; plat_lock(&H.lock); H.removes++; plat_unlock(&H.lock); }
static bool where(void *u, const PlatSeedId *id, wchar_t *out, int cap) {
    (void)u;
    if (id->seed >= 8 || !H.at[id->seed][0]) return false;
    wcsncpy(out, H.at[id->seed], (size_t)cap);
    return true;
}
static const PlatSeedHost host = { .give = give, .finish = finish, .moved = moved, .removed = removed, .where = where };

/* ---- files ---- */
static void make(const wchar_t *rel, uint64_t seed, uint32_t size) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    PlatFile *f = plat_file_open(p, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
    uint8_t *b = malloc(size);
    for (uint32_t i = 0; b && i < size; i++) b[i] = byte_at(seed, i);
    CHECK(f && b && plat_file_write_all(f, b, size));
    free(b);
    if (f) plat_file_close(f);
}
static bool same(const wchar_t *path, uint64_t seed, uint32_t size) {
    PlatFile *f = plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    if (!f) { printf("  open: error %u\n", plat_last_error()); return false; }
    static uint8_t b[65536 + 13];
    uint32_t at = 0, got = 0;
    bool ok = true;
    while (ok && (ok = plat_file_read(f, b, sizeof b, &got)) && got) {
        for (uint32_t i = 0; ok && i < got; i++) if (b[i] != byte_at(seed, at + i)) { printf("  wrong byte at %u\n", at + i); ok = false; }
        at += got;
    }
    if (!ok) printf("  read at %u: error %u\n", at, plat_last_error());
    plat_file_close(f);
    return ok && at == size;
}
static uint64_t on_disk(const wchar_t *path) {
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
static bool there(const wchar_t *rel) { wchar_t p[MAX_PATH * 2]; fx_path(p, rel); return plat_attrs(p) != PLAT_ATTR_INVALID; }

static PlatProc *start(const wchar_t *mode, const wchar_t *a, const wchar_t *b, uint64_t seed, uint32_t size) {
    wchar_t cmd[MAX_PATH * 6], num[2][32];
    int n = 0;
    swprintf(num[0], 32, L"%u", (uint32_t)seed);
    swprintf(num[1], 32, L"%u", size);
    win_arg_append(cmd, countof(cmd), &n, self);
    win_arg_append(cmd, countof(cmd), &n, mode);
    win_arg_append(cmd, countof(cmd), &n, a);
    win_arg_append(cmd, countof(cmd), &n, b ? b : L"-");
    win_arg_append(cmd, countof(cmd), &n, num[0]);
    win_arg_append(cmd, countof(cmd), &n, num[1]);
    PlatProcSpec s = { .exe = self, .cmdline = cmd, .flags = PLAT_PROC_NO_WINDOW };
    return plat_proc_start(&s);
}
static bool good(PlatProc *p) {
    uint32_t code = 99;
    if (p) { if (!plat_wait(p, 120000)) { printf("  the other program hangs\n"); plat_proc_kill(p, 9); } plat_proc_exit_code(p, &code); plat_proc_free(p); }
    return code == 0;
}
static bool other(const wchar_t *mode, const wchar_t *rel, const wchar_t *to, uint64_t seed, uint32_t size) {
    wchar_t p[MAX_PATH * 2], q[MAX_PATH * 2];
    fx_path(p, rel);
    if (to) fx_path(q, to);
    return good(start(mode, p, to ? q : NULL, seed, size));
}

/* A file becomes a seed. */
static PlatSeedId shrink(const wchar_t *rel, uint64_t seed, uint32_t size) {
    wchar_t p[MAX_PATH * 2], dir[MAX_PATH * 2], root[MAX_PATH * 2];
    PlatSeedId id = { .seed = seed, .size = size };
    PlatFileInfo i = { 0 };
    id.sha[0] = (uint8_t)seed;
    make(rel, seed, size);
    fx_path(p, rel);
    if (seed < 8) wcscpy(H.at[seed], p);
    path_parent(p, dir, countof(dir));
    CHECK(plat_seed_can(p) == PLAT_SEED_YES);
    CHECK(plat_seeds_root_for(S, dir, root, countof(root)));
    CHECK(plat_seeds_attach(S, root) == PLAT_ERR_SUCCESS);
    PlatSeedLock *l = plat_seed_lock(p);
    CHECK(l != NULL);
    if (!l) { printf("  lock: %u\n", plat_last_error()); return id; }
    uint8_t b[64];
    CHECK(plat_seed_lock_read(l, 5 * MB, b, sizeof b) && b[3] == byte_at(seed, 5 * MB + 3));
    CHECK(plat_seed_lock_info(l, &i) && i.size == size);
    id.written = i.written;
#ifndef _WIN32
    struct stat st;
    char u[2048];
    u8_from_w(u, sizeof u, p, -1);
    CHECK(stat(u, &st) == 0);
    id.mode = st.st_mode & 07777;
#endif
    PlatErr e = plat_seeds_shrink(S, l, &id);
    if (e) printf("  shrink: %u\n", e);
    CHECK(e == PLAT_ERR_SUCCESS);
    plat_seed_unlock(l);
    CHECK(on_disk(p) < 65536);
    CHECK(plat_seed_can(p) == PLAT_SEED_IS_SEED);
    PlatFileInfo now;
    memset(&now, 0, sizeof now);
    if (!plat_path_info(p, FOLLOW, &now)) printf("  info: %u\n", plat_last_error());
    if (now.size != size || now.written != i.written) printf("  size %llu, date %llu and %llu\n", (unsigned long long)now.size, (unsigned long long)now.written, (unsigned long long)i.written);
    CHECK(now.size == size && now.written == i.written);
    PlatSeedId is;
    CHECK(plat_seed_read(p, &is) && is.seed == seed && is.size == size && is.written == i.written && !memcmp(is.sha, id.sha, 32));
    return id;
}
static bool ends(const wchar_t *rel, const PlatSeedId *id) {           /* the seed is an ordinary file again */
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    PlatErr e = PLAT_ERR_NOT_READY;
    for (int i = 0; i < 100 && (e = plat_seeds_finish(S, p, id)) != PLAT_ERR_SUCCESS; i++) {
        plat_lock(&H.lock);
        const bool placed = H.placed == id->seed;
        plat_unlock(&H.lock);
        if (placed) { e = PLAT_ERR_SUCCESS; break; }
        plat_sleep(20);
    }
    PlatSeedId is;
    if (e) printf("  finish: %u\n", e);
    return !e && !plat_seed_read(p, &is) && plat_seed_can(p) == PLAT_SEED_YES;
}

/* ---- the tests ---- */
TEST(a_program_reads_a_seed) {
    fx_dir(L"a");
    PlatSeedId id = shrink(L"a\\one.bin", 1, SIZE);
    CHECK(other(L"--read", L"a\\one.bin", NULL, 1, SIZE));
    CHECK(H.gives == 1 && H.finishes >= 1);
    CHECK(wcsstr(H.program, L"test_seed_sys") != NULL);
    CHECK(ends(L"a\\one.bin", &id));
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"a\\one.bin");
    PlatFileInfo i;
    CHECK(plat_path_info(p, false, &i) && i.written == id.written && i.size == SIZE && on_disk(p) >= SIZE);
    H.gives = 0;
    CHECK(other(L"--read", L"a\\one.bin", NULL, 1, SIZE) && !H.gives);
}
TEST(the_host_brings_it_back) {
    fx_dir(L"a");
    PlatSeedId id = shrink(L"a\\one.bin", 2, SIZE);
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"a\\one.bin");
    CHECK(plat_seeds_fill(S, p, &id) == PLAT_ERR_SUCCESS);
    CHECK(ends(L"a\\one.bin", &id) && same(p, 2, SIZE));
    CHECK(plat_seeds_fill(S, p, &id) == PLAT_ERR_SUCCESS);       /* again: nothing to do */
}
TEST(blocks_come_in_any_order) {
    fx_dir(L"a");
    H.order = 1;
    PlatSeedId id = shrink(L"a\\one.bin", 3, SIZE);
    CHECK(other(L"--read", L"a\\one.bin", NULL, 3, SIZE));
    CHECK(ends(L"a\\one.bin", &id));
}
TEST(a_source_fails) {
    fx_dir(L"a");
    PlatSeedId id = shrink(L"a\\one.bin", 4, SIZE);
    H.fail = true;
    uint64_t t = plat_ticks_ms();
    CHECK(!other(L"--read", L"a\\one.bin", NULL, 4, SIZE));
    CHECK(plat_ticks_ms() - t < 5000);
    H.fail = false;
    H.fail_after = 1;                                             /* a part of the bytes, then an error */
    CHECK(!other(L"--read", L"a\\one.bin", NULL, 4, SIZE));
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"a\\one.bin");
    CHECK(plat_seeds_finish(S, p, &id) == PLAT_ERR_NOT_READY);
    CHECK(plat_seeds_fill(S, p, &id) != PLAT_ERR_SUCCESS);
    H.fail_after = 0;
    CHECK(other(L"--read", L"a\\one.bin", NULL, 4, SIZE));
    CHECK(ends(L"a\\one.bin", &id));
}
TEST(programs_copy_move_rename_and_delete) {
    fx_dir(L"a");
    fx_dir(L"a\\b");
    fx_dir(L"out");
    PlatSeedId id = shrink(L"a\\one.bin", 1, SIZE);
    CHECK(other(L"--copy", L"a\\one.bin", L"out\\copy.bin", 1, SIZE));
    CHECK(other(L"--read", L"out\\copy.bin", NULL, 1, SIZE));
    CHECK(ends(L"a\\one.bin", &id));
    id = shrink(L"a\\two.bin", 2, SIZE);                          /* a new name in the folder: it stays a seed */
    H.gives = 0;
    CHECK(other(L"--move", L"a\\two.bin", L"a\\b\\new.bin", 2, SIZE) && !H.gives);
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"a\\b\\new.bin");
    CHECK(on_disk(p) < 65536);
#ifdef _WIN32
    for (int i = 0; i < 100 && !H.moves; i++) plat_sleep(20);
    CHECK(H.moves == 1 && !_wcsicmp(H.to, p));
    if (H.moves != 1 || _wcsicmp(H.to, p)) printf("  %d %ls\n", H.moves, H.to);
#endif
    wcscpy(H.at[2], p);
    CHECK(other(L"--read", L"a\\b\\new.bin", NULL, 2, SIZE));
    CHECK(ends(L"a\\b\\new.bin", &id));
    id = shrink(L"a\\three.bin", 3, SIZE);
    CHECK(other(L"--delete", L"a\\three.bin", NULL, 3, SIZE) && !there(L"a\\three.bin"));
#ifdef _WIN32
    for (int i = 0; i < 100 && !H.removes; i++) plat_sleep(20);
    CHECK(H.removes == 1);
#endif
    /* a folder of the root gets a new name: the seed in it still works */
    id = shrink(L"a\\b\\four.bin", 4, SIZE);
    wchar_t from[MAX_PATH * 2], to[MAX_PATH * 2];
    fx_path(from, L"a\\b");
    fx_path(to, L"a\\c");
    CHECK(good(start(L"--move", from, to, 4, SIZE)));
    fx_path(H.at[4], L"a\\c\\four.bin");
    CHECK(other(L"--read", L"a\\c\\four.bin", NULL, 4, SIZE));
    CHECK(ends(L"a\\c\\four.bin", &id));
}
TEST(a_program_changes_a_seed) {
    fx_dir(L"a");
    wchar_t p[MAX_PATH * 2];
    PlatSeedId id = shrink(L"a\\one.bin", 1, SIZE);
    CHECK(other(L"--append", L"a\\one.bin", NULL, 1, SIZE));
    CHECK(ends(L"a\\one.bin", &id));
    fx_path(p, L"a\\one.bin");
    CHECK(same(p, 1, SIZE + 4));                                  /* the old bytes and the new ones */
    id = shrink(L"a\\two.bin", 2, SIZE);
    CHECK(other(L"--empty", L"a\\two.bin", NULL, 5, 1000));       /* new contents in the place of the old ones */
    CHECK(ends(L"a\\two.bin", &id));
    fx_path(p, L"a\\two.bin");
    CHECK(same(p, 5, 1000));
}
TEST(many_programs_read_one_seed) {
    fx_dir(L"a");
    PlatSeedId id = shrink(L"a\\one.bin", 1, 40 * MB);
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"a\\one.bin");
    PlatProc *q[6];
    for (int i = 0; i < 6; i++) q[i] = start(L"--read", p, NULL, 1, 40 * MB);
    CHECK(plat_seeds_fill(S, p, &id) == PLAT_ERR_SUCCESS);
    for (int i = 0; i < 6; i++) CHECK(good(q[i]));
    CHECK(ends(L"a\\one.bin", &id));
}
TEST(a_program_has_the_file_open) {
    fx_dir(L"a");
    make(L"a\\one.bin", 1, SIZE);
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"a\\one.bin");
    PlatProc *h = start(L"--hold", p, NULL, 1, SIZE);
    plat_sleep(700);
    PlatSeedLock *l = plat_seed_lock(p);
    CHECK(l == NULL);
    plat_seed_unlock(l);
    CHECK(good(h));
    l = plat_seed_lock(p);                                        /* a program opens it during the hash: the lock ends */
    CHECK(l != NULL);
    h = start(L"--read", p, NULL, 1, SIZE);
    uint8_t b[16];
    bool lost = false;
    for (int i = 0; i < 300 && !lost; i++) { lost = l && !plat_seed_lock_read(l, 0, b, sizeof b); plat_sleep(10); }
    CHECK(lost);
    PlatSeedId id = { .seed = 1, .size = SIZE };
    CHECK(l && plat_seeds_shrink(S, l, &id) == PLAT_ERR_SHARING_VIOLATION);
    plat_seed_unlock(l);
    CHECK(good(h));
    CHECK(plat_seed_can(p) == PLAT_SEED_YES);
}
TEST(without_the_host_nothing_is_wrong) {
    fx_dir(L"a");
    PlatSeedId id = shrink(L"a\\one.bin", 1, SIZE);
    wchar_t p[MAX_PATH * 2], root[MAX_PATH * 2], dir[MAX_PATH * 2];
    fx_path(p, L"a\\one.bin");
    fx_path(dir, L"a");
    CHECK(plat_seeds_root_for(S, dir, root, countof(root)));
#ifdef _WIN32
    CHECK(!plat_seeds_release(S, root));                          /* a seed is in it */
#endif
    plat_seeds_close(S);
    uint64_t t = plat_ticks_ms();
    CHECK(!other(L"--read", L"a\\one.bin", NULL, 1, SIZE));
    CHECK(plat_ticks_ms() - t < 5000);
    PlatSeedId is;
    CHECK(plat_seed_read(p, &is) && is.seed == 1);                /* the seed says what it is */
    S = plat_seeds_open(state, &host);
    CHECK(S && plat_seeds_attach(S, root) == PLAT_ERR_SUCCESS);
    CHECK(other(L"--read", L"a\\one.bin", NULL, 1, SIZE));
    CHECK(ends(L"a\\one.bin", &id));
    CHECK(plat_seeds_release(S, root));
    CHECK(same(p, 1, SIZE));
}
TEST(a_new_seed_without_a_file) {
    wchar_t p[MAX_PATH * 2], dir[MAX_PATH * 2], root[MAX_PATH * 2];
    fx_dir(L"a");
    fx_path(dir, L"a");
    fx_path(p, L"a\\new.bin");
    CHECK(plat_seed_can_be_in(dir) == PLAT_SEED_YES);
    CHECK(plat_seeds_root_for(S, dir, root, countof(root)) && plat_seeds_attach(S, root) == PLAT_ERR_SUCCESS);
    PlatSeedId id = { .seed = 6, .size = SIZE, .written = 132000000000000000ull, .mode = 0644 };
    wcscpy(H.at[6], p);
    CHECK(plat_seeds_make(S, p, &id) == PLAT_ERR_SUCCESS);
    CHECK(plat_seeds_make(S, p, &id) != PLAT_ERR_SUCCESS);
    CHECK(on_disk(p) < 65536);
    CHECK(other(L"--read", L"a\\new.bin", NULL, 6, SIZE));
    CHECK(ends(L"a\\new.bin", &id));
    PlatFileInfo i;
    CHECK(plat_path_info(p, false, &i) && i.written == id.written);
}
TEST(places_that_are_refused) {
    wchar_t p[MAX_PATH * 2], q[MAX_PATH * 2];
    fx_dir(L"a");
    make(L"a\\one.bin", 1, 2 * MB);
    fx_path(p, L"a\\one.bin");
    fx_path(q, L"a\\two.bin");
#ifdef _WIN32
    CHECK(CreateHardLinkW(q, p, NULL));
    CHECK(plat_seed_can(p) == PLAT_SEED_NO_LINKS);
    DeleteFileW(q);
    SetFileAttributesW(p, FILE_ATTRIBUTE_READONLY);
    CHECK(plat_seed_can(p) == PLAT_SEED_NO_ATTRS);
    SetFileAttributesW(p, FILE_ATTRIBUTE_NORMAL);
    CHECK(plat_seed_can_be_in(L"C:\\Windows\\System32") == PLAT_SEED_NO_PLACE);
    CHECK(plat_seed_can_be_in(L"C:\\") == PLAT_SEED_NO_PLACE);
    CHECK(plat_seed_can(L"C:\\Windows\\explorer.exe") != PLAT_SEED_YES);
    /* other programs can still make hard links between ordinary files in a root */
    PlatSeedId id = shrink(L"a\\seed.bin", 2, 6 * MB);
    CHECK(CreateHardLinkW(q, p, NULL));
    fx_path(q, L"a\\seed.bin");
    CHECK(plat_seeds_fill(S, q, &id) == PLAT_ERR_SUCCESS);
#else
    char u[2048], v[2048];
    u8_from_w(u, sizeof u, p, -1);
    u8_from_w(v, sizeof v, q, -1);
    CHECK(link(u, v) == 0);
    CHECK(plat_seed_can(p) == PLAT_SEED_NO_LINKS);
    unlink(v);
    CHECK(plat_seed_can_be_in(L"/usr/bin") == PLAT_SEED_NO_PLACE);
    CHECK(plat_seed_can_be_in(L"/proc") != PLAT_SEED_YES);
#endif
    fx_path(q, L"a");
    CHECK(plat_seed_can(q) == PLAT_SEED_NO_FILE);
    fx_path(q, L"nothing.bin");
    CHECK(plat_seed_can(q) == PLAT_SEED_NO_FILE);
}
static void slow(void) {
    fx_dir(L"a");
    PlatSeedId id = shrink(L"a\\one.bin", 1, SIZE);
    H.delay_ms = 75000;
    uint64_t t = plat_ticks_ms();
    CHECK(other(L"--read", L"a\\one.bin", NULL, 1, SIZE));
    printf("  %llu ms\n", (unsigned long long)(plat_ticks_ms() - t));
    CHECK(ends(L"a\\one.bin", &id));
}

/* ---- the other program ---- */
static int as_other(void) {
    int n;
    wchar_t **a = plat_args(&n);
    const uint64_t seed = wcstoul(a[4], NULL, 10);
    const uint32_t size = (uint32_t)wcstoul(a[5], NULL, 10);
    bool ok = false;
    if (!wcscmp(a[1], L"--read")) ok = same(a[2], seed, size);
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
    else if (!wcscmp(a[1], L"--move")) ok = plat_move(a[2], a[3], 0);
    else if (!wcscmp(a[1], L"--delete")) ok = plat_delete_file(a[2]);
    else if (!wcscmp(a[1], L"--append")) {
        PlatFile *f = plat_file_open(a[2], PLAT_OPEN_WRITE | PLAT_SHARE_ALL);
        uint8_t b[4];
        for (int i = 0; i < 4; i++) b[i] = byte_at(seed, size + (uint32_t)i);
        ok = f && plat_file_seek(f, 0, PLAT_SEEK_END, NULL) && plat_file_write_all(f, b, 4);
        if (f) plat_file_close(f);
    } else if (!wcscmp(a[1], L"--empty")) {
        PlatFile *f = plat_file_open(a[2], PLAT_OPEN_WRITE | PLAT_SHARE_ALL | PLAT_CREATE_ALWAYS);
        ok = f != NULL;
        for (uint32_t i = 0; ok && i < size; i++) { const uint8_t b = byte_at(seed, i); ok = plat_file_write_all(f, &b, 1); }
        if (f) plat_file_close(f);
    } else if (!wcscmp(a[1], L"--hold")) {
        PlatFile *f = plat_file_open(a[2], PLAT_OPEN_READ | PLAT_SHARE_ALL);
        plat_sleep(2000);
        ok = f != NULL;
        if (f) plat_file_close(f);
    }
    if (!ok) printf("  %ls: error %u\n", a[1], plat_last_error());
    plat_args_free(a);
    return ok ? 0 : 1;
}

int main(int argc, char **argv) {
    if (argc == 6) return as_other();
    setvbuf(stdout, NULL, _IONBF, 0);
    plat_exe_path(self, countof(self));
    static const struct { const char *name; void (*run)(void); } all[] = {
        { "a_program_reads_a_seed", a_program_reads_a_seed }, { "the_host_brings_it_back", the_host_brings_it_back },
        { "blocks_come_in_any_order", blocks_come_in_any_order }, { "a_source_fails", a_source_fails },
        { "programs_copy_move_rename_and_delete", programs_copy_move_rename_and_delete }, { "a_program_changes_a_seed", a_program_changes_a_seed },
        { "many_programs_read_one_seed", many_programs_read_one_seed }, { "a_program_has_the_file_open", a_program_has_the_file_open },
        { "without_the_host_nothing_is_wrong", without_the_host_nothing_is_wrong }, { "a_new_seed_without_a_file", a_new_seed_without_a_file },
        { "places_that_are_refused", places_that_are_refused }, { "slow", slow },
    };
    for (int i = 0; i < countof(all); i++) {
        if (argc == 2 ? strcmp(argv[1], all[i].name) : !strcmp(all[i].name, "slow")) continue;
        fx_begin(L"seed-sys");
        fx_dir(L"state");
        fx_dir(L"probe");
        fx_path(state, L"probe");
        const PlatSeedNo no = plat_seed_can_be_in(state);
        if (no) { printf("this folder cannot hold seeds (%d)\n", no); fx_end(); return 77; }
        fx_path(state, L"state");
        memset(&H, 0, sizeof H);                 /* no thread uses it now */
        S = plat_seeds_open(state, &host);
        const uint64_t t = plat_ticks_ms();
        printf("%s\n", all[i].name);
        CHECK(S != NULL);
        if (S) all[i].run();
        /* the registration of a root with a seed must not end: bring the fixture to an ordinary folder first */
        wchar_t dir[MAX_PATH * 2], root[MAX_PATH * 2];
        fx_path(dir, L"a");
        if (S && plat_seeds_root_for(S, dir, root, countof(root))) {
            fx_remove_tree(dir);
            CreateDirectoryW(dir, NULL);
            plat_seeds_release(S, root);
        }
        plat_seeds_close(S);
        printf("  %llu ms\n", (unsigned long long)(plat_ticks_ms() - t));
        fx_end();
    }
    return TEST_EXIT();
}
