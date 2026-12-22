/* test_instant_fs.c: what a program can do in a folder whose files still wait for their bytes (src/plat/linux/instant.c).
 * The test is the source of the files: it can stop its reads, let them fail and count them. Each group runs also alone:
 * test_instant_fs <name>. The fixture is in $TMPDIR. */
#include "test.h"
#include "linux.h"
#include "plat/plat_instant.h"

#include <dirent.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <sys/xattr.h>

#ifndef RENAME_NOREPLACE                 /* musl */
#define RENAME_NOREPLACE 1
#endif

#define KB 1024u
#define MB (1024u * 1024u)
#define ID 0xC0FFEE1234ull

typedef struct Item { const wchar_t *rel; uint32_t size; } Item;
static const Item ITEMS[] = {                /* folders first, size 0 with a name that ends with '/' */
    { L"sub/", 0 }, { L"sub/deep/", 0 }, { L"empty/", 0 },
    { L"a.bin", 3 * MB + 77 }, { L"b.txt", 5000 }, { L"none", 0 },
    { L"sub/c.bin", 6 * MB }, { L"sub/deep/d.txt", 9000 }, { L"sub/deep/e.txt", 70 * KB }, { L"Größe 日本.txt", 1234 },
};
enum { SUB, DEEP, EMPTY, A, B, NONE, C, D, E, NAME, COUNT };

static char root[4096], src[4096];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t change = PTHREAD_COND_INITIALIZER;
static bool stopped;                         /* the reads wait */
static PlatErr failure;
static uint64_t bytes_read[COUNT];
static int removed[COUNT];
static wchar_t moved[COUNT][256];
static PlatInstant *fs;

static uint8_t byte_at(uint32_t item, uint64_t i) { return (uint8_t)((i * 31 + (i >> 9) * 7 + (i >> 17)) ^ (item * 37 + 5)); }

static PlatErr on_read(void *u, uint32_t item, uint64_t off, void *buf, uint32_t n, bool urgent) {
    (void)u; (void)urgent;
    pthread_mutex_lock(&lock);
    while (stopped) pthread_cond_wait(&change, &lock);
    PlatErr e = failure;
    if (!e) bytes_read[item] += n;
    pthread_mutex_unlock(&lock);
    for (uint32_t i = 0; !e && i < n; i++) ((uint8_t *)buf)[i] = byte_at(item, off + i);
    return e;
}
static bool on_from(void *u, uint32_t item, PlatChar *out, int cap) {
    (void)u;
    wchar_t *w = px_wide(src);
    _snwprintf(out, (size_t)cap, L"%ls/%u", w, item);
    free(w);
    return true;
}
static void on_moved(void *u, uint32_t item, const PlatChar *rel) { (void)u; pthread_mutex_lock(&lock); wcsncpy(moved[item], rel, 255); pthread_mutex_unlock(&lock); }
static void on_removed(void *u, uint32_t item) { (void)u; pthread_mutex_lock(&lock); removed[item]++; pthread_mutex_unlock(&lock); }

static const char *at(const char *rel) {
    static _Thread_local char s[8][4096];
    static _Thread_local int k;
    k = (k + 1) & 7;
    snprintf(s[k], sizeof s[k], "%s/%s", root, rel);
    return s[k];
}
static bool there(const char *rel) { struct stat st; return !lstat(at(rel), &st); }
static bool waits(const char *rel) { char c; return getxattr(at(rel), "user.conqueror.waits", &c, 1) == 1; }
static uint64_t size_of(const char *rel) { struct stat st; return lstat(at(rel), &st) ? UINT64_MAX : (uint64_t)st.st_size; }
static bool bytes_ok(int fd, uint32_t item, uint64_t from, uint64_t n) {
    uint8_t *b = malloc(64 * KB);
    bool ok = b != NULL;
    while (ok && n) {
        ssize_t k = pread(fd, b, n < 64 * KB ? n : 64 * KB, (off_t)from);
        if (k <= 0) ok = false;
        for (ssize_t i = 0; ok && i < k; i++) ok = b[i] == byte_at(item, from + (uint64_t)i);
        from += (uint64_t)(k > 0 ? k : 0);
        n -= (uint64_t)(k > 0 ? k : 0);
    }
    free(b);
    return ok;
}
static bool file_ok(const char *rel, uint32_t item) {
    int fd = open(at(rel), O_RDONLY | O_CLOEXEC);
    bool ok = fd >= 0 && size_of(rel) == ITEMS[item].size && bytes_ok(fd, item, 0, ITEMS[item].size);
    if (fd >= 0) close(fd);
    return ok;
}
static int put(const char *rel, int flags, const char *text) {
    int fd = open(at(rel), O_WRONLY | O_CLOEXEC | flags, 0644);
    if (fd < 0) return errno;
    int e = write(fd, text, strlen(text)) == (ssize_t)strlen(text) ? 0 : errno;
    return close(fd) ? errno : e;
}
static bool text_is(const char *rel, const char *text) {
    char b[256];
    int fd = open(at(rel), O_RDONLY | O_CLOEXEC);
    ssize_t n = fd >= 0 ? read(fd, b, sizeof b) : -1;
    if (fd >= 0) close(fd);
    return n == (ssize_t)strlen(text) && !memcmp(b, text, (size_t)n);
}
static int removed_of(int i) { pthread_mutex_lock(&lock); int n = removed[i]; pthread_mutex_unlock(&lock); return n; }
static bool moved_to(int i, const wchar_t *rel) { pthread_mutex_lock(&lock); bool ok = !wcscmp(moved[i], rel); pthread_mutex_unlock(&lock); return ok; }
static uint64_t read_of(int i) { pthread_mutex_lock(&lock); uint64_t n = bytes_read[i]; pthread_mutex_unlock(&lock); return n; }
static void stop(bool on) { pthread_mutex_lock(&lock); stopped = on; pthread_cond_broadcast(&change); pthread_mutex_unlock(&lock); }
static void fail(PlatErr e) { pthread_mutex_lock(&lock); failure = e; pthread_mutex_unlock(&lock); }
static bool mounted(void) {
    char line[8192];
    FILE *f = fopen("/proc/self/mountinfo", "re");
    bool yes = false;
    while (f && fgets(line, sizeof line, f)) yes |= strstr(line, root) != NULL;
    if (f) fclose(f);
    return yes;
}
static int sh(const char *cmd) {             /* the command runs in the root */
    char all[8192];
    snprintf(all, sizeof all, "cd '%s' && %s", root, cmd);
    int r = system(all);
    return WIFEXITED(r) ? WEXITSTATUS(r) : 255;
}

static bool open_fs(PlatInstantStart start, bool new_root, const char *done) {
    PlatInstantItem it[COUNT] = { 0 };
    wchar_t rel[COUNT][64];
    for (uint32_t i = 0; i < COUNT; i++) {
        size_t n = wcslen(ITEMS[i].rel);
        bool dir = ITEMS[i].rel[n - 1] == '/';
        wcscpy(rel[i], ITEMS[i].rel);
        if (dir) rel[i][n - 1] = 0;
        it[i] = (PlatInstantItem){ .rel = rel[i], .attrs = dir ? PLAT_ATTR_DIRECTORY : PLAT_ATTR_NORMAL, .size = ITEMS[i].size,
                                   .created = px_filetime(1600000000, 0), .written = px_filetime(1600000000 + (time_t)i, 500), .done = done && done[i] == '1' };
        if (!new_root && (dir || wcschr(ITEMS[i].rel, '/'))) it[i].done = true;      /* loose files only */
        if (!new_root && dir) it[i].attrs = PLAT_ATTR_NORMAL;
    }
    wchar_t *w = px_wide(root);
    fs = plat_instant_open(w, ID, it, COUNT, start, new_root, &(PlatInstantHost){ NULL, on_read, on_from, on_moved, on_removed });
    if (!fs) printf("  open: error %u\n", plat_last_error());
    free(w);
    return fs != NULL;
}
static void begin(bool new_root) {
    char *r = px_u8(fixture_root);
    snprintf(root, sizeof root, "%s/new folder", r);
    snprintf(src, sizeof src, "%s/src", r);
    free(r);
    mkdir(root, 0755);
    mkdir(src, 0755);
    for (int i = 0; i < COUNT; i++) {        /* the modes and attributes of the items */
        char p[4200];
        snprintf(p, sizeof p, "%s/%d", src, i);
        if (i <= EMPTY) { mkdir(p, i == EMPTY ? 0700 : 0755); continue; }
        int fd = open(p, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
        fchmod(fd, i == B ? 0755 : i == E ? 0444 : 0640);
        fsetxattr(fd, "user.note", "hi", 2, 0);
        close(fd);
    }
    memset(bytes_read, 0, sizeof bytes_read);
    memset(removed, 0, sizeof removed);
    memset(moved, 0, sizeof moved);
    stopped = false;
    failure = 0;
    CHECK(open_fs(PLAT_INSTANT_NEW, new_root, NULL));
}
/* The ordinary end: each item that is left gets its bytes, and the folder is an ordinary folder. */
static void finish(void) {
    uint32_t left[COUNT];
    int n = plat_instant_left(fs, left, COUNT);
    CHECK(n >= 0);
    for (int i = 0; i < n; i++) CHECK(plat_instant_fill(fs, left[i]) == PLAT_ERR_SUCCESS);
    CHECK(plat_instant_settle(fs) == PLAT_ERR_SUCCESS);
    plat_instant_close(fs);
    fs = NULL;
    CHECK(!mounted());
    char hidden[64];
    snprintf(hidden, sizeof hidden, ".conqueror-%016llx", ID);
    CHECK(!there(hidden));
}

/* ---- the groups ---- */

static void names_and_sizes_are_there(void) {
    begin(true);
    stop(true);
    struct stat a, b;
    CHECK(size_of("a.bin") == ITEMS[A].size && size_of("sub/deep/d.txt") == 9000 && size_of("none") == 0 && size_of("Größe 日本.txt") == 1234);
    CHECK(waits("a.bin") && !waits("none") && !waits("sub"));
    CHECK(!stat(at("b.txt"), &a) && (a.st_mode & 07777) == 0755 && a.st_uid == getuid() && a.st_mtim.tv_sec == 1600000000 + B);
    CHECK(!stat(at("empty"), &b) && (b.st_mode & 0777) == 0700);
    char names[1024] = "";
    int n = 0;
    DIR *d = opendir(root);
    for (struct dirent *e; d && (e = readdir(d)); n++) {
        strcat(strcat(names, e->d_name), "|");
        if (!strcmp(e->d_name, "a.bin")) CHECK(e->d_type == DT_REG);
        if (!strcmp(e->d_name, "sub")) CHECK(e->d_type == DT_DIR);
    }
    if (d) closedir(d);
    CHECK(n == 8 && strstr(names, "Größe 日本.txt") && !strstr(names, "conqueror"));
    CHECK(sh("test $(find . -type f | wc -l) = 7 && test $(du -sb a.bin | cut -f1) = 3145805") == 0);
    CHECK(sh("ls .conqueror-000000c0ffee1234 2>/dev/null") != 0 && sh("mkdir .conqueror-000000c0ffee1234 2>/dev/null") != 0);
    for (int i = 0; i < COUNT; i++) CHECK(read_of(i) == 0);
    stop(false);
    CHECK(plat_instant_fill(fs, B) == PLAT_ERR_SUCCESS && !waits("b.txt"));
    struct stat now;
    CHECK(!stat(at("b.txt"), &now) && now.st_ino == a.st_ino && now.st_mode == a.st_mode && now.st_mtim.tv_sec == a.st_mtim.tv_sec);
    finish();
    char v[8];
    CHECK(file_ok("a.bin", A) && file_ok("sub/c.bin", C) && file_ok("sub/deep/e.txt", E) && file_ok("Größe 日本.txt", NAME) && size_of("none") == 0);
    CHECK(!stat(at("sub/deep/e.txt"), &now) && (now.st_mode & 0777) == 0444 && now.st_mtim.tv_sec == 1600000000 + E);
    CHECK(getxattr(at("a.bin"), "user.note", v, sizeof v) == 2 && getxattr(at("a.bin"), "user.conqueror.waits", v, sizeof v) < 0);
}

static void reads_get_only_what_they_need(void) {
    begin(true);
    int fd = open(at("sub/c.bin"), O_RDONLY | O_CLOEXEC);
    CHECK(fd >= 0 && bytes_ok(fd, C, 5 * MB + 3, 4000));
    CHECK(read_of(C) >= 4000 && read_of(C) <= 2 * MB);
    uint8_t *m = mmap(NULL, 6 * MB, PROT_READ, MAP_PRIVATE, fd, 0);
    CHECK(m != MAP_FAILED && m[2 * MB + 5] == byte_at(C, 2 * MB + 5) && m[10] == byte_at(C, 10));
    if (m != MAP_FAILED) munmap(m, 6 * MB);
    CHECK(waits("sub/c.bin"));
    close(fd);
    fd = open(at("a.bin"), O_RDONLY | O_CLOEXEC | O_DIRECT);        /* a program that goes past the cache */
    void *raw = NULL;
    CHECK(fd >= 0 && !posix_memalign(&raw, 4096, 8192) && pread(fd, raw, 8192, 4096) == 8192 && ((uint8_t *)raw)[1] == byte_at(A, 4097));
    free(raw);
    char past[10];
    CHECK(pread(fd, past, 10, ITEMS[A].size) == 0);
    close(fd);
    /* the source fails, and then it works again */
    fail(PLAT_ERR_NOT_READY);
    fd = open(at("sub/deep/d.txt"), O_RDONLY | O_CLOEXEC);
    CHECK(pread(fd, past, 10, 0) < 0 && errno == EIO);
    CHECK(plat_instant_fill(fs, D) == PLAT_ERR_NOT_READY && waits("sub/deep/d.txt"));
    fail(0);
    CHECK(pread(fd, past, 10, 0) == 10 && (uint8_t)past[3] == byte_at(D, 3));
    close(fd);
    finish();
    for (int i = A; i < COUNT; i++) CHECK(read_of(i) == ITEMS[i].size);       /* each byte came once */
}

static void changes_go_to_complete_files(void) {
    begin(true);
    char b[16];
    CHECK(put("b.txt", O_APPEND, "END") == 0 && !waits("b.txt") && size_of("b.txt") == 5003);
    int fd = open(at("b.txt"), O_RDWR | O_CLOEXEC);
    CHECK(fd >= 0 && bytes_ok(fd, B, 0, 5000) && pread(fd, b, 16, 5000) == 3 && !memcmp(b, "END", 3));
    CHECK(pwrite(fd, "xyz", 3, 100) == 3 && bytes_ok(fd, B, 0, 100) && pread(fd, b, 3, 100) == 3 && !memcmp(b, "xyz", 3) && bytes_ok(fd, B, 103, 4897));
    close(fd);
    CHECK(put("a.bin", O_TRUNC, "short") == 0 && text_is("a.bin", "short") && read_of(A) == 0);       /* no byte of the old text is needed */
    CHECK(truncate(at("sub/deep/d.txt"), 100) == 0 && size_of("sub/deep/d.txt") == 100 && !waits("sub/deep/d.txt"));
    fd = open(at("sub/deep/d.txt"), O_RDONLY | O_CLOEXEC);
    CHECK(bytes_ok(fd, D, 0, 100));
    close(fd);
    /* a file that is open for a read when another program changes it */
    fd = open(at("sub/c.bin"), O_RDONLY | O_CLOEXEC);
    CHECK(bytes_ok(fd, C, 0, 1000) && put("sub/c.bin", 0, "Hello") == 0);
    CHECK(pread(fd, b, 5, 0) == 5 && !memcmp(b, "Hello", 5) && bytes_ok(fd, C, 5, 6 * MB - 5));
    close(fd);
    /* mode and time without the bytes */
    struct timespec t[2] = { { .tv_sec = 1000 }, { .tv_sec = 2000 } };
    struct stat st;
    CHECK(!chmod(at("Größe 日本.txt"), 0600) && !utimensat(AT_FDCWD, at("Größe 日本.txt"), t, 0) && waits("Größe 日本.txt"));
    finish();
    CHECK(!stat(at("Größe 日本.txt"), &st) && (st.st_mode & 0777) == 0600 && st.st_mtim.tv_sec == 2000 && file_ok("Größe 日本.txt", NAME));
    CHECK(text_is("a.bin", "short") && size_of("b.txt") == 5003 && size_of("sub/c.bin") == 6 * MB);
}

static void names_can_change(void) {
    begin(true);
    CHECK(!rename(at("b.txt"), at("sub/b2.txt")) && waits("sub/b2.txt") && !there("b.txt") && moved_to(B, L"sub/b2.txt"));
    CHECK(!rename(at("sub"), at("other")) && !there("sub") && file_ok("other/deep/d.txt", D) && waits("other/c.bin"));
    CHECK(moved_to(C, L"other/c.bin") && moved_to(D, L"other/deep/d.txt") && moved_to(B, L"other/b2.txt"));
    /* as an editor that saves: a new file takes the name of an item that waits */
    CHECK(!put("t.tmp", O_CREAT | O_EXCL, "mine") && !rename(at("t.tmp"), at("a.bin")) && text_is("a.bin", "mine") && removed_of(A) == 1);
    CHECK(!put("old", O_CREAT, "old") && !rename(at("other/deep/e.txt"), at("old")) && waits("old") && file_ok("old", E));
    CHECK(syscall(SYS_renameat2, AT_FDCWD, at("old"), AT_FDCWD, at("Größe 日本.txt"), RENAME_NOREPLACE) < 0 && errno == EEXIST);
    CHECK(rename(at("old"), at("empty")) < 0 && errno == EISDIR);
    CHECK(rename(at("empty"), at("old")) < 0 && errno == ENOTDIR);
    CHECK(rename(at("empty"), at("other")) < 0 && errno == ENOTEMPTY);
    CHECK(put("old", O_CREAT | O_EXCL, "x") == EEXIST && mkdir(at("old"), 0700) < 0 && errno == EEXIST);
    /* out of the folder: mv copies the bytes and deletes the item */
    CHECK(sh("mv 'Größe 日本.txt' ../out.txt") == 0 && removed_of(NAME) == 1 && sh("test $(stat -c %s ../out.txt) = 1234") == 0);
    CHECK(sh("cp -a other ../copy && diff -r other ../copy") == 0);
    finish();
    CHECK(file_ok("other/c.bin", C) && file_ok("other/b2.txt", B) && file_ok("old", E) && text_is("a.bin", "mine") && !there("Größe 日本.txt"));
}

static void items_can_go(void) {
    begin(true);
    int fd = open(at("a.bin"), O_RDONLY | O_CLOEXEC);
    struct stat st;
    CHECK(!unlink(at("a.bin")) && !there("a.bin") && removed_of(A) == 1);
    CHECK(bytes_ok(fd, A, 0, ITEMS[A].size) && !fstat(fd, &st) && st.st_size == ITEMS[A].size);       /* it stays for this program */
    close(fd);
    fd = open(at("b.txt"), O_RDWR | O_CLOEXEC);
    CHECK(!unlink(at("b.txt")) && pwrite(fd, "zz", 2, 0) == 2 && bytes_ok(fd, B, 2, 4998) && !there("b.txt"));
    close(fd);
    CHECK(rmdir(at("sub/deep")) < 0 && errno == ENOTEMPTY);
    CHECK(!rmdir(at("empty")) && unlink(at("sub")) < 0 && unlink(at("nothing")) < 0 && errno == ENOENT);
    CHECK(sh("rm -rf sub") == 0 && !there("sub") && removed_of(C) == 1 && removed_of(D) == 1 && removed_of(E) == 1);
    CHECK(plat_instant_fill(fs, C) == PLAT_ERR_FILE_NOT_FOUND);
    CHECK(!put("a.bin", O_CREAT | O_EXCL, "again") && text_is("a.bin", "again"));
    uint32_t left[4];
    CHECK(plat_instant_left(fs, left, 4) == 1 && left[0] == NAME);
    finish();
    CHECK(text_is("a.bin", "again") && file_ok("Größe 日本.txt", NAME) && !there("sub") && !there("b.txt"));
}

static void new_items_can_come(void) {
    begin(true);
    mode_t was = umask(027);
    CHECK(!mkdir(at("sub/n"), 0777) && !put("sub/n/f", O_CREAT | O_EXCL, "text") && text_is("sub/n/f", "text"));
    struct stat st;
    CHECK(!stat(at("sub/n"), &st) && (st.st_mode & 0777) == 0750 && !stat(at("sub/n/f"), &st) && (st.st_mode & 0777) == 0640);
    umask(was);
    char b[64];
    CHECK(!symlink("n/f", at("sub/l")) && readlink(at("sub/l"), b, 64) == 3 && !memcmp(b, "n/f", 3) && text_is("sub/l", "text"));
    CHECK(!link(at("sub/n/f"), at("hard")) && !stat(at("hard"), &st) && st.st_nlink == 2);
    CHECK(link(at("a.bin"), at("hard2")) < 0 && errno == EPERM);
    CHECK(!mkfifo(at("pipe"), 0600) && !lstat(at("pipe"), &st) && S_ISFIFO(st.st_mode));
    CHECK(!setxattr(at("hard"), "user.x", "1", 1, 0) && getxattr(at("hard"), "user.x", b, 8) == 1 && listxattr(at("hard"), b, 64) == 7 && !removexattr(at("hard"), "user.x"));
    CHECK(setxattr(at("a.bin"), "user.x", "1", 1, 0) < 0 && listxattr(at("a.bin"), b, 64) == 0);
    int fd = open(at("room"), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    CHECK(!fallocate(fd, 0, 0, 100000) && !fstat(fd, &st) && st.st_size == 100000 && !fsync(fd) && !ftruncate(fd, 10) && !fstat(fd, &st) && st.st_size == 10);
    close(fd);
    CHECK(sh("test $(df --output=target . | tail -1 | wc -l) = 1 && echo '#!/bin/sh\nexit 7' > run && chmod +x run && { ./run; test $? = 7; }") == 0);
    CHECK(sh("mkdir many && for i in $(seq 300); do : > many/$i; done && test $(ls many | wc -l) = 300 && rm -r many") == 0);
    CHECK(sh("if command -v git >/dev/null; then git init -q g && cd g && echo a > a && git add a && git -c user.name=t -c user.email=t@t commit -qm a && git status --porcelain && git fsck 2>/dev/null; fi") == 0);
    finish();
    CHECK(text_is("sub/n/f", "text") && text_is("hard", "text") && text_is("sub/l", "text") && size_of("room") == 10 && file_ok("a.bin", A));
}

static uint32_t next(uint32_t *x) { *x ^= *x << 13; *x ^= *x >> 17; return *x ^= *x << 5; }
static PlatAtomic bad;
static void problem(const char *what, const char *rel) { printf("  %s %s: %s\n", what, rel, strerror(errno)); plat_atomic_inc(&bad); }
static void *read_much(void *arg) {
    uint32_t x = (uint32_t)(uintptr_t)arg * 7919 + 1;
    static const struct { const char *rel; int i; } f[] = { { "a.bin", A }, { "sub/c.bin", C }, { "sub/deep/e.txt", E }, { "b.txt", B } };
    for (int k = 0; k < 60; k++) {
        int w = (int)(next(&x) & 3);
        int fd = open(at(f[w].rel), O_RDONLY | O_CLOEXEC);
        uint64_t size = ITEMS[f[w].i].size, from = next(&x) % size, n = next(&x) % (300 * KB) + 1;
        if (from + n > size) n = size - from;
        errno = 0;
        if (fd < 0 || !bytes_ok(fd, (uint32_t)f[w].i, from, n)) problem("read", f[w].rel);
        if (fd >= 0) close(fd);
        struct stat st = { 0 };
        if (stat(at(f[w].rel), &st) || (uint64_t)st.st_size != size) problem("stat", f[w].rel);
    }
    return NULL;
}
static void *fill_all(void *arg) {
    (void)arg;
    for (uint32_t i = A; i < COUNT; i++) if (plat_instant_fill(fs, i) != PLAT_ERR_SUCCESS) problem("fill", "");
    return NULL;
}
static void *make_much(void *arg) {
    char a[64], b[64];
    for (int k = 0; k < 60; k++) {
        snprintf(a, sizeof a, "sub/new %d-%d", (int)(uintptr_t)arg, k);
        snprintf(b, sizeof b, "empty/new %d-%d", (int)(uintptr_t)arg, k);
        if (put(a, O_CREAT | O_EXCL, "data")) problem("make", a);
        else if (rename(at(a), at(b))) problem("rename", a);
        else if (!text_is(b, "data")) problem("text", b);
        else if (unlink(at(b)) || there(b)) problem("unlink", b);
    }
    return NULL;
}
static void many_programs_at_once(void) {
    for (int round = 0; round < 4; round++) {
        begin(true);
        pthread_t t[12];
        for (int i = 0; i < 12; i++) pthread_create(&t[i], NULL, i == 0 ? fill_all : i < 4 ? make_much : read_much, (void *)(uintptr_t)(i + round * 12));
        for (int i = 0; i < 12; i++) pthread_join(t[i], NULL);
        CHECK(plat_atomic_get(&bad) == 0);
        finish();
        CHECK(file_ok("a.bin", A) && file_ok("sub/c.bin", C));
        for (int i = A; i < COUNT; i++) CHECK(read_of(i) == ITEMS[i].size);
        CHECK(sh("rm -rf ./* .c* 2>/dev/null; test -z \"$(ls -A)\"") == 0);
    }
}

static void a_file_stays_open_at_the_end(void) {
    begin(true);
    int a = open(at("a.bin"), O_RDONLY | O_CLOEXEC), n = open(at("log"), O_RDWR | O_CREAT | O_CLOEXEC, 0644), dir = open(at("sub"), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    CHECK(write(n, "one", 3) == 3);
    finish();
    CHECK(plat_instant_in_use());
    CHECK(bytes_ok(a, A, 0, ITEMS[A].size) && write(n, "two", 3) == 3 && text_is("log", "onetwo"));
    int fd = openat(dir, "c.bin", O_RDONLY | O_CLOEXEC);
    CHECK(fd >= 0 && bytes_ok(fd, C, 0, 100));
    close(fd);
    close(a);
    close(n);
    close(dir);
    for (int i = 0; i < 100 && plat_instant_in_use(); i++) usleep(20000);
    CHECK(!plat_instant_in_use());
}

static void a_stop_keeps_the_bytes(void) {
    begin(true);
    int fd = open(at("sub/c.bin"), O_RDONLY | O_CLOEXEC);
    CHECK(bytes_ok(fd, C, 0, 2 * MB));
    CHECK(plat_instant_fill(fs, B) == PLAT_ERR_SUCCESS);
    uint64_t got = read_of(C);
    plat_instant_close(fs);                  /* the end of the helper, with a file open */
    CHECK(!mounted() && !there("sub/c.bin") && !there("a.bin") && file_ok("b.txt", B));       /* only complete files */
    char c;
    CHECK(pread(fd, &c, 1, 5 * MB) < 0 && errno == EIO);
    close(fd);
    rename(at("sub/deep"), at("sub/moved"));
    CHECK(open_fs(PLAT_INSTANT_READY, true, "0000010000") && waits("sub/c.bin") && !waits("b.txt"));
    CHECK(removed_of(D) == 1 && removed_of(E) == 1 && read_of(C) == got && file_ok("sub/c.bin", C) && read_of(C) == ITEMS[C].size);
    finish();
    CHECK(file_ok("sub/c.bin", C) && file_ok("a.bin", A) && file_ok("b.txt", B));
}

static void a_kill_leaves_only_complete_files(void) {
#ifdef __SANITIZE_THREAD__
    return;                                  /* it cannot follow a fork */
#endif
    begin(true);
    CHECK(sh("rm -rf ./*") == 0);
    finish();
    int ready[2], r;
    char c = 0;
    CHECK(!pipe(ready));
    pid_t pid = fork();
    if (!pid) {
        c = open_fs(PLAT_INSTANT_NEW, true, NULL) && plat_instant_fill(fs, B) == PLAT_ERR_SUCCESS;
        if (write(ready[1], &c, 1) != 1) _exit(1);
        for (;;) pause();
    }
    CHECK(read(ready[0], &c, 1) == 1 && c);
    close(ready[0]);
    close(ready[1]);
    int fd = open(at("sub/c.bin"), O_RDONLY | O_CLOEXEC);
    CHECK(bytes_ok(fd, C, 0, 1 * MB));
    kill(pid, SIGKILL);
    waitpid(pid, &r, 0);
    CHECK(WIFSIGNALED(r) && pread(fd, &c, 1, 5 * MB) < 0);
    close(fd);
    wchar_t *w = px_wide(root);
    for (int i = 0; i < 50 && mounted(); i++) usleep(20000);
    printf("  mount after the kill: %s\n", mounted() ? "still there" : "away");
    plat_instant_recover(w, ID);
    free(w);
    CHECK(!mounted() && file_ok("b.txt", B) && !there("a.bin") && !there("sub/c.bin") && there("sub/deep"));
    CHECK(open_fs(PLAT_INSTANT_PARTIAL, true, NULL) && waits("sub/c.bin") && !waits("b.txt"));
    finish();
    CHECK(file_ok("sub/c.bin", C) && file_ok("a.bin", A) && size_of("none") == 0);
}

static void loose_files_have_links(void) {
    char *r = px_u8(fixture_root);
    snprintf(root, sizeof root, "%s/new folder", r);
    free(r);
    mkdir(root, 0755);
    CHECK(!put("mine", O_CREAT, "mine"));
    begin(false);
    struct stat st;
    char to[256];
    CHECK(text_is("mine", "mine") && !stat(at("a.bin"), &st) && S_ISREG(st.st_mode) && (uint64_t)st.st_size == ITEMS[A].size && readlink(at("a.bin"), to, 256) > 0);
    int fd = open(at("a.bin"), O_RDONLY | O_CLOEXEC);
    CHECK(bytes_ok(fd, A, 3 * MB, 50));
    CHECK(!unlink(at("b.txt")) && !rename(at("a.bin"), at("a2.bin")));
    uint32_t left[4];
    int n = plat_instant_left(fs, left, 4);
    CHECK(n == 2 && left[0] == A && left[1] == NAME && !there("b.txt"));
    CHECK(plat_instant_fill(fs, B) == PLAT_ERR_FILE_NOT_FOUND);
    finish();
    CHECK(!lstat(at("a2.bin"), &st) && S_ISREG(st.st_mode) && file_ok("a2.bin", A) && file_ok("Größe 日本.txt", NAME) && !there("a.bin") && !there("b.txt"));
    CHECK(bytes_ok(fd, A, 0, ITEMS[A].size) && text_is("mine", "mine"));
    close(fd);
}

static void the_engine_can_change_items(void) {
    begin(true);
    PlatInstantItem now = { .rel = L"b.txt", .attrs = PLAT_ATTR_NORMAL, .size = 40, .written = px_filetime(1700000000, 0) };
    CHECK(size_of("b.txt") == 5000);
    int fd = open(at("b.txt"), O_RDONLY | O_CLOEXEC);
    CHECK(plat_instant_renew(fs, B, &now) == PLAT_ERR_SHARING_VIOLATION);
    close(fd);
    PlatErr e = PLAT_ERR_SHARING_VIOLATION;                 /* the kernel tells about a closed file a moment later */
    for (int i = 0; i < 100 && (e = plat_instant_renew(fs, B, &now)) == PLAT_ERR_SHARING_VIOLATION; i++) usleep(5000);
    CHECK(e == PLAT_ERR_SUCCESS && size_of("b.txt") == 40);
    now = (PlatInstantItem){ .rel = L"sub/deep/d.txt", .attrs = PLAT_ATTR_NORMAL, .size = 0, .written = px_filetime(1700000000, 0) };
    CHECK(size_of("sub/deep/d.txt") == 9000 && plat_instant_renew(fs, D, &now) == PLAT_ERR_SUCCESS && size_of("sub/deep/d.txt") == 0 && !waits("sub/deep/d.txt"));
    plat_instant_drop(fs, A);
    CHECK(!there("a.bin") && removed_of(A) == 0);
    finish();
    fd = open(at("b.txt"), O_RDONLY | O_CLOEXEC);
    CHECK(size_of("b.txt") == 40 && bytes_ok(fd, B, 0, 40) && !there("a.bin") && size_of("sub/deep/d.txt") == 0);
    close(fd);
}

int main(int argc, char **argv) {
    static const struct { const char *name; void (*run)(void); } all[] = {
#define G(f) { #f, f }
        G(names_and_sizes_are_there), G(reads_get_only_what_they_need), G(changes_go_to_complete_files), G(names_can_change), G(items_can_go),
        G(new_items_can_come), G(many_programs_at_once), G(a_file_stays_open_at_the_end), G(a_stop_keeps_the_bytes),
        G(a_kill_leaves_only_complete_files), G(loose_files_have_links), G(the_engine_can_change_items),
    };
    alarm(120);                              /* a call that waits for ever must not hold the test */
    for (int i = 0; i < (int)(sizeof all / sizeof *all); i++) {
        if (argc == 2 && strcmp(argv[1], all[i].name)) continue;
        fx_begin(L"instant-fs");
        if (plat_instant_can(fixture_root, true) != PLAT_ERR_SUCCESS) { printf("this folder cannot hold instant files\n"); fx_end(); return 77; }
        printf("%s\n", all[i].name);
        all[i].run();
        fx_end();
    }
    return TEST_EXIT();
}
