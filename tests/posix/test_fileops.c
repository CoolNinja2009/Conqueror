/* test_fileops.c: copy, move and delete on two file systems: a process that is killed, a full disk, links, permissions and a
 * source that changes. The fixture is in $TMPDIR. The second folder is on the first other file system of the list below. */
#include "test.h"
#include "posix.h"
#include "plat/plat_fileop.h"

#include <dirent.h>
#include <sched.h>
#include <sys/mount.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <sys/xattr.h>

static char here[4096], other[4096];
static bool two_systems;

static const char *in(const char *dir, const char *rel) {
    static char s[8][4096];
    static int k;
    k = (k + 1) & 7;
    snprintf(s[k], sizeof s[k], "%s/%s", dir, rel);
    return s[k];
}
static bool there(const char *p) { struct stat st; return lstat(p, &st) == 0; }
static mode_t mode(const char *p) { struct stat st; return lstat(p, &st) ? 0 : st.st_mode & 07777; }

/* Bytes that depend on the seed, so two files are equal only when they are complete. */
static void fill(const char *p, unsigned seed, size_t size) {
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    static unsigned b[65536 / 4];
    unsigned x = seed * 2654435761u + 1;
    while (size) {
        for (size_t i = 0; i < sizeof b / 4; i++) b[i] = x = x * 1664525u + 1013904223u;
        size_t n = size < sizeof b ? size : sizeof b;
        if (write(fd, b, n) != (ssize_t)n) { CHECK(false); break; }
        size -= n;
    }
    close(fd);
}
static bool equal(const char *p, unsigned seed, size_t size) {
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    static unsigned b[65536 / 4], want[65536 / 4];
    unsigned x = seed * 2654435761u + 1;
    bool ok = fd >= 0;
    while (ok && size) {
        size_t n = size < sizeof b ? size : sizeof b;
        for (size_t i = 0; i < sizeof b / 4; i++) want[i] = x = x * 1664525u + 1013904223u;
        ok = read(fd, b, n) == (ssize_t)n && !memcmp(b, want, n);
        size -= n;
    }
    char c;
    ok = ok && read(fd, &c, 1) == 0;
    if (fd >= 0) close(fd);
    return ok;
}
/* Names in a folder. hidden: only the temporary files of a copy. */
static int count(const char *dir, bool hidden) {
    DIR *d = opendir(dir);
    int n = 0;
    for (struct dirent *e; d && (e = readdir(d)); ) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (!hidden || !strncmp(e->d_name, ".conqueror-", 11)) n++;
    }
    if (d) closedir(d);
    return n;
}

typedef struct Seen { PlatResult last; PlatAtomic cancel; uint32_t stop_at; const char *grow; } Seen;
static PlatResult after(void *u, const wchar_t *p, PlatResult hr, PlatFileOpMade *m) { (void)p; (void)m; ((Seen *)u)->last = hr; return 0; }
static void progress(void *u, uint32_t total, uint32_t done) {
    Seen *s = u;
    if (s->stop_at && done >= total / 100 * s->stop_at) s->cancel = 1;
    if (s->grow && done) {                             /* a program writes to the source during the move */
        int fd = open(s->grow, O_WRONLY | O_APPEND | O_CLOEXEC);
        if (fd >= 0) { CHECK(write(fd, "new", 3) == 3); close(fd); }
        s->grow = NULL;
    }
}
static PlatFileOpFigures last_figures;
static int named, wrong;
static void figures(void *u, const PlatFileOpFigures *f) {
    (void)u;
    named += f->file[0] != 0;
    wrong += f->bytes > f->bytes_total || f->files > f->files_total || f->done > f->size || wcschr(f->file, L'/') != NULL;
    last_figures = *f;
}
static uint32_t run(PlatFileOpKind kind, bool keep_both, const char *from, const char *dir, Seen *seen) {
    Seen none = { 0 };
    if (!seen) seen = &none;
    wchar_t *f = px_wide(from), *d = px_wide(dir);
    PlatFileOpItem it = { .path = f, .dir = d };
    PlatFileOpSink cb = { .user = seen, .cancel = &seen->cancel, .after = after, .progress = progress, .figures = figures };
    bool aborted = false;
    PlatResult r = plat_fileop_run(kind, false, keep_both, NULL, &it, 1, &cb, &aborted);
    free(f);
    free(d);
    return r ? plat_fileop_err_of(r) : 0;
}

enum { FILES = 60, SIZE = 1500000 };
static void make_tree(const char *dir) {
    CHECK(mkdir(dir, 0755) == 0);
    CHECK(mkdir(in(dir, "sub"), 0755) == 0);
    for (int i = 0; i < FILES; i++) { char n[32]; snprintf(n, sizeof n, i & 1 ? "sub/%d" : "%d", i); fill(in(dir, n), (unsigned)i, SIZE); }
}
static void remove_tree(const char *p) { wchar_t *w = px_wide(p); fx_remove_tree(w); free(w); }

/* A process copies or moves a folder, and it is killed at different moments. Each file is complete in the source or in the
 * target, and a file with its real name in the target is never a part of a file. */
static void killed(PlatFileOpKind kind, const char *target) {
    int left = 0, stops = 0;
    for (int round = 0; round < 12; round++) {
        const char *src = strdup(in(here, "tree")), *dst = strdup(in(target, "dst"));
        make_tree(src);
        CHECK(mkdir(dst, 0755) == 0);
        pid_t pid = fork();
        if (!pid) { run(kind, false, src, dst, NULL); _exit(0); }
        usleep((useconds_t)(500 + round * round * 700));
        kill(pid, SIGKILL);
        int st = 0;
        waitpid(pid, &st, 0);
        stops += WIFSIGNALED(st);
        int lost = 0, part = 0;
        for (int i = 0; i < FILES; i++) {
            char a[4096], b[4096];
            snprintf(a, sizeof a, i & 1 ? "%s/sub/%d" : "%s/%d", src, i);
            snprintf(b, sizeof b, i & 1 ? "%s/tree/sub/%d" : "%s/tree/%d", dst, i);
            bool s = equal(a, (unsigned)i, SIZE), t = equal(b, (unsigned)i, SIZE);
            lost += !s && !t;
            part += there(b) && !t;
            if (kind == PLAT_FILEOP_COPY) CHECK(s);
        }
        CHECK(lost == 0 && part == 0);
        left += count(in(dst, "tree"), true) + count(in(dst, "tree/sub"), true);
        remove_tree(src);
        remove_tree(dst);
        free((void *)src);
        free((void *)dst);
    }
    printf("  %d of 12 processes were killed in their work, %d temporary files stayed\n", stops, left);
    CHECK(stops > 0 && left == 0);
}
TEST(killed_copy) { killed(PLAT_FILEOP_COPY, here); }
TEST(killed_copy_to_other) { if (two_systems) killed(PLAT_FILEOP_COPY, other); }
TEST(killed_move_to_other) { if (two_systems) killed(PLAT_FILEOP_MOVE, other); }

TEST(cancelled_in_a_file) {
    fill(in(here, "big"), 7, 200u << 20);
    for (int k = 0; k < 2; k++) {
        Seen s = { .stop_at = 30 };
        uint32_t e = run(k ? PLAT_FILEOP_MOVE : PLAT_FILEOP_COPY, false, in(here, "big"), other, &s);
        CHECK(!two_systems || e == PLAT_ERR_CANCELLED);
        CHECK(equal(in(here, "big"), 7, 200u << 20) && !there(in(other, "big")) && count(other, true) == 0);
    }
    CHECK(run(PLAT_FILEOP_MOVE, false, in(here, "big"), other, NULL) == 0);
    CHECK(!there(in(here, "big")) && equal(in(other, "big"), 7, 200u << 20));
    unlink(in(other, "big"));
}

TEST(source_changes_in_a_move) {
    if (!two_systems) return;
    fill(in(here, "log"), 3, 4u << 20);
    Seen s = { .grow = in(here, "log") };
    uint32_t e = run(PLAT_FILEOP_MOVE, false, in(here, "log"), other, &s);
    struct stat a;
    CHECK(there(in(other, "log")));
    if (e) CHECK(lstat(in(here, "log"), &a) == 0 && a.st_size == (4 << 20) + 3);      /* the source with the new text stays */
    else CHECK(lstat(in(other, "log"), &a) == 0 && a.st_size == (4 << 20) + 3);       /* or the copy has it */
    unlink(in(here, "log"));
    unlink(in(other, "log"));
}

/* Links, a pipe, an empty folder, times, permissions and attributes. */
static void special(const char *target, PlatFileOpKind kind) {
    const char *src = strdup(in(here, "sp")), *dst = strdup(in(target, "spdst"));
    CHECK(mkdir(src, 0750) == 0 && mkdir(in(src, "empty"), 0700) == 0 && mkdir(dst, 0755) == 0);
    fill(in(src, "run me"), 1, 5000);
    CHECK(chmod(in(src, "run me"), 0751) == 0);
    bool attr = setxattr(in(src, "run me"), "user.note", "hello", 5, 0) == 0;
    struct timespec t[2] = { { 1000000000, 0 }, { 1234567890, 123456789 } };
    CHECK(utimensat(AT_FDCWD, in(src, "run me"), t, 0) == 0);
    CHECK(symlink("run me", in(src, "link")) == 0 && symlink("/no/such/place", in(src, "broken")) == 0 && symlink("..", in(src, "cycle")) == 0);
    CHECK(mkfifo(in(src, "pipe"), 0600) == 0);
    fill(in(src, "\xFF bad\n\xF0\x9F\x98\x80"), 2, 10);
    int fd = open(in(src, "sparse"), O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
    CHECK(fd >= 0 && pwrite(fd, "end", 3, 300 << 20) == 3);
    close(fd);
    CHECK(run(kind, false, src, dst, NULL) == 0);
    const char *made = strdup(in(dst, "sp"));
    char s[64] = "";
    struct stat st;
    CHECK(mode(made) == 0750 && mode(in(made, "empty")) == 0700 && equal(in(made, "run me"), 1, 5000) && mode(in(made, "run me")) == 0751);
    CHECK(lstat(in(made, "run me"), &st) == 0 && st.st_mtim.tv_sec == 1234567890 && st.st_mtim.tv_nsec == 123456789);
    if (attr) CHECK(getxattr(in(made, "run me"), "user.note", s, sizeof s) == 5 || errno == ENOTSUP);
    CHECK(readlink(in(made, "link"), s, sizeof s) == 6 && readlink(in(made, "broken"), s, sizeof s) == 14 && readlink(in(made, "cycle"), s, sizeof s) == 2);
    CHECK(lstat(in(made, "pipe"), &st) == 0 && S_ISFIFO(st.st_mode));
    CHECK(equal(in(made, "\xFF bad\n\xF0\x9F\x98\x80"), 2, 10));
    CHECK(lstat(in(made, "sparse"), &st) == 0 && st.st_size == (300 << 20) + 3 && st.st_blocks < 2000);
    CHECK(there(src) == (kind == PLAT_FILEOP_COPY));
    CHECK(count(made, false) == 8);
    remove_tree(src);
    remove_tree(dst);
    free((void *)src); free((void *)dst); free((void *)made);
}
TEST(special_items) {
    special(here, PLAT_FILEOP_COPY);
    special(here, PLAT_FILEOP_MOVE);
    special(other, PLAT_FILEOP_COPY);
    special(other, PLAT_FILEOP_MOVE);
}

TEST(no_permission) {
    if (!geteuid()) { printf("  root can read each file: skipped\n"); return; }
    const char *src = strdup(in(here, "np")), *dst = strdup(in(other, "npdst"));
    CHECK(mkdir(src, 0755) == 0 && mkdir(dst, 0755) == 0);
    fill(in(src, "a"), 1, 100); fill(in(src, "secret"), 2, 100); fill(in(src, "z"), 3, 100);
    CHECK(chmod(in(src, "secret"), 0) == 0);
    CHECK(run(PLAT_FILEOP_COPY, false, src, dst, NULL) == PLAT_ERR_ACCESS_DENIED);
    CHECK(equal(in(dst, "np/a"), 1, 100) && equal(in(dst, "np/z"), 3, 100) && !there(in(dst, "np/secret")));
    const PlatFileOpFigures *f = &last_figures;            /* the totals are without the file that failed */
    CHECK(f->files == 2 && f->files_total == 2 && f->bytes == 200 && f->bytes_total == 200 && f->failed == 1 && !wcscmp(f->failed_name, L"secret") && !f->file[0]);
    if (two_systems) {                                 /* a move takes the others and leaves this one */
        remove_tree(in(dst, "np"));
        CHECK(run(PLAT_FILEOP_MOVE, false, src, dst, NULL) == PLAT_ERR_ACCESS_DENIED);
        CHECK(there(in(src, "secret")) && equal(in(dst, "np/a"), 1, 100) && equal(in(dst, "np/z"), 3, 100));
    }
    CHECK(chmod(dst, 0555) == 0);
    fill(in(here, "one"), 9, 100);
    CHECK(run(PLAT_FILEOP_COPY, false, in(here, "one"), dst, NULL) == PLAT_ERR_ACCESS_DENIED);
    CHECK(run(PLAT_FILEOP_MOVE, false, in(here, "one"), dst, NULL) == PLAT_ERR_ACCESS_DENIED && equal(in(here, "one"), 9, 100));
    CHECK(chmod(dst, 0755) == 0);
    unlink(in(here, "one"));
    remove_tree(src);
    remove_tree(dst);
    free((void *)src); free((void *)dst);
}

TEST(names_that_are_taken) {
    const char *a = strdup(in(here, "ta")), *b = strdup(in(other, "tb"));
    CHECK(mkdir(a, 0755) == 0 && mkdir(b, 0755) == 0 && mkdir(in(a, "d"), 0755) == 0 && mkdir(in(b, "d"), 0755) == 0);
    fill(in(a, "f.tar.gz"), 1, 10); fill(in(b, "f.tar.gz"), 2, 20);
    fill(in(a, "d/same"), 3, 10); fill(in(b, "d/same"), 4, 20); fill(in(b, "d/only there"), 5, 10);
    CHECK(run(PLAT_FILEOP_COPY, true, in(a, "f.tar.gz"), b, NULL) == 0);
    CHECK(equal(in(b, "f.tar.gz"), 2, 20) && equal(in(b, "f (2).tar.gz"), 1, 10));
    CHECK(run(PLAT_FILEOP_MOVE, false, in(a, "f.tar.gz"), b, NULL) == 0 && equal(in(b, "f.tar.gz"), 1, 10) && !there(in(a, "f.tar.gz")));
    CHECK(run(PLAT_FILEOP_MOVE, false, in(a, "d"), b, NULL) == 0);
    CHECK(equal(in(b, "d/same"), 3, 10) && equal(in(b, "d/only there"), 5, 10) && !there(in(a, "d")));
    /* a name that is different only in its case is a different file */
    fill(in(a, "F.TAR.GZ"), 6, 10);
    CHECK(run(PLAT_FILEOP_COPY, false, in(a, "F.TAR.GZ"), b, NULL) == 0 && equal(in(b, "f.tar.gz"), 1, 10) && equal(in(b, "F.TAR.GZ"), 6, 10));
    /* a file never replaces a folder, and a folder never replaces a file */
    CHECK(mkdir(in(a, "x"), 0755) == 0);
    fill(in(b, "x"), 7, 10);
    CHECK(run(PLAT_FILEOP_COPY, false, in(a, "x"), b, NULL) != 0 && equal(in(b, "x"), 7, 10));
    CHECK(run(PLAT_FILEOP_COPY, false, in(b, "x"), a, NULL) != 0 && there(in(a, "x")));
    /* into itself, also by a link */
    CHECK(symlink("x", in(a, "to x")) == 0 && mkdir(in(a, "x/y"), 0755) == 0);
    CHECK(run(PLAT_FILEOP_COPY, false, in(a, "x"), in(a, "x/y"), NULL) != 0 && run(PLAT_FILEOP_MOVE, false, in(a, "x"), in(a, "to x/y"), NULL) != 0);
    CHECK(count(in(a, "x/y"), false) == 0);
    remove_tree(a);
    remove_tree(b);
    free((void *)a); free((void *)b);
}

/* A small file system in a namespace of the test: it needs no administrator. */
static bool map_id(const char *file, const char *text) {
    int fd = open(file, O_WRONLY | O_CLOEXEC);
    bool ok = fd >= 0 && write(fd, text, strlen(text)) == (ssize_t)strlen(text);
    if (fd >= 0) close(fd);
    return ok;
}
static int full_disk(void) {
    char users[64], groups[64];
    snprintf(users, sizeof users, "0 %u 1", (unsigned)getuid());
    snprintf(groups, sizeof groups, "0 %u 1", (unsigned)getgid());
    if (unshare(CLONE_NEWUSER | CLONE_NEWNS)) return 77;
    if (!map_id("/proc/self/setgroups", "deny") || !map_id("/proc/self/uid_map", users) || !map_id("/proc/self/gid_map", groups)) return 77;
    const char *small = strdup(in(here, "small"));
    if (mkdir(small, 0755) || mount("none", small, "tmpfs", 0, "size=6m")) return 77;
    const char *src = strdup(in(here, "fd"));
    mkdir(src, 0755);
    for (int i = 0; i < 10; i++) { char s[8]; snprintf(s, sizeof s, "%d", i); fill(in(src, s), (unsigned)i, 1000000); }
    fill(in(here, "large"), 50, 8000000);
    int bad = 0, line[16] = { 0 };
#define BAD(x) do { if (x) line[bad++ & 15] = __LINE__; } while (0)
    BAD(run(PLAT_FILEOP_COPY, false, in(here, "large"), small, NULL) != PLAT_ERR_DISK_FULL);
    BAD(count(small, false) != 0);
    BAD(run(PLAT_FILEOP_MOVE, false, in(here, "large"), small, NULL) != PLAT_ERR_DISK_FULL);
    BAD(count(small, false) != 0 || !equal(in(here, "large"), 50, 8000000));
    BAD(run(PLAT_FILEOP_MOVE, false, src, small, NULL) != PLAT_ERR_DISK_FULL);
    int moved = 0;
    for (int i = 0; i < 10; i++) {
        char s[32], t[32];
        snprintf(s, sizeof s, "%d", i);
        snprintf(t, sizeof t, "fd/%d", i);
        bool a = equal(in(src, s), (unsigned)i, 1000000), b = equal(in(small, t), (unsigned)i, 1000000);
        BAD(!a && !b);
        BAD(there(in(small, t)) && !b);
        moved += b && !a;
    }
    BAD(moved < 1 || moved > 6 || count(in(small, "fd"), true) != 0);
    /* a delete does not go into a mounted volume */
    const char *tree = strdup(in(here, "tree")), *disk = strdup(in(here, "tree/disk"));
    mkdir(tree, 0755); mkdir(disk, 0755);
    fill(in(tree, "plain"), 1, 1000);
    BAD(mount("none", disk, "tmpfs", 0, "size=1m") != 0);
    fill(in(disk, "kept"), 2, 1000);
    BAD(run(PLAT_FILEOP_DELETE, false, tree, NULL, NULL) == 0);
    BAD(run(PLAT_FILEOP_DELETE, false, disk, NULL, NULL) == 0);
    BAD(!equal(in(disk, "kept"), 2, 1000) || there(in(tree, "plain")));
    BAD(umount(disk) != 0);
    BAD(run(PLAT_FILEOP_DELETE, false, tree, NULL, NULL) != 0 || there(tree));
    printf("  the disk had space for %d of 10 files, %d errors\n", moved, bad);
    for (int i = 0; i < bad && i < 16; i++) printf("  line %d\n", line[i]);
    fflush(stdout);
    return bad ? 1 : 0;
}
TEST(disk_full) {
    fflush(stdout);
    pid_t pid = fork();
    if (!pid) _exit(full_disk());
    int st = 0;
    waitpid(pid, &st, 0);
    if (WIFEXITED(st) && WEXITSTATUS(st) == 77) printf("  this system permits no user namespace: skipped\n");
    else CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
}

int main(void) {
    fx_begin(L"fileops");
    snprintf(here, sizeof here, "%s", wx(fixture_root));
    struct stat a, b;
    CHECK(stat(here, &a) == 0);
    const char *const places[] = { getenv("CONQUEROR_OTHER_DIR"), "/dev/shm", "/var/tmp", getenv("HOME") };
    snprintf(other, sizeof other, "%s", in(here, "other"));
    for (int i = 0; i < 4 && !two_systems; i++) {
        if (!places[i] || stat(places[i], &b) || b.st_dev == a.st_dev || access(places[i], W_OK)) continue;
        snprintf(other, sizeof other, "%s/conqueror-fileops-%d", places[i], (int)getpid());
        two_systems = true;
    }
    CHECK(mkdir(other, 0700) == 0);
    printf("folders: %s and %s\n", here, other);
    RUN(killed_copy);
    RUN(killed_copy_to_other);
    RUN(killed_move_to_other);
    RUN(cancelled_in_a_file);
    RUN(source_changes_in_a_move);
    RUN(special_items);
    RUN(no_permission);
    RUN(names_that_are_taken);
    RUN(disk_full);
    CHECK(named > 0 && wrong == 0);
    remove_tree(other);
    fx_end();
    return TEST_EXIT();
}
