/* system.c: the Linux calls that src/plat/posix/ needs: futex, eventfd, statx, the identity of a volume, a rename with no
 * replace, and the folders of the XDG base directory specification. */
#include "../posix/posix.h"

#include <dirent.h>
#include <linux/futex.h>
#include <pwd.h>
#include <sys/eventfd.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/vfs.h>
#include <time.h>

#ifndef STATX_ATTR_COMPRESSED      /* musl has statx, but not all its flags */
#define STATX_ATTR_COMPRESSED 0x4
#define STATX_ATTR_ENCRYPTED 0x800
#endif

/* ---- waits ---- */

bool px_word_wait(uint32_t *word, uint32_t value, uint32_t ms) {
    struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000 };
    long r = syscall(SYS_futex, word, FUTEX_WAIT_PRIVATE, value, ms == PLAT_FOREVER ? NULL : &t, NULL, 0);
    return r == 0 || errno != ETIMEDOUT;
}
void px_word_wake(uint32_t *word, int n) { syscall(SYS_futex, word, FUTEX_WAKE_PRIVATE, n, NULL, NULL, 0); }

int px_signal_new(void) { return eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK); }
void px_signal_set(int fd) { uint64_t one = 1; ssize_t k = write(fd, &one, sizeof one); (void)k; }
void px_signal_clear(int fd) { char b[64]; ssize_t k = read(fd, b, sizeof b); (void)k; }
void px_signal_close(int fd) { if (fd >= 0) close(fd); }

/* ---- facts of an item ---- */

static void fill(const struct statx *x, const char *leaf, PxStat *o) {
    memset(o, 0, sizeof *o);
    o->mode = x->stx_mode;
    o->links = x->stx_nlink;
    o->size = S_ISDIR(x->stx_mode) || S_ISLNK(x->stx_mode) ? 0 : x->stx_size;
    o->created = px_filetime(x->stx_btime.tv_sec, x->stx_btime.tv_nsec);
    if (!(x->stx_mask & STATX_BTIME)) o->created = 0;
    o->accessed = px_filetime(x->stx_atime.tv_sec, x->stx_atime.tv_nsec);
    o->written = px_filetime(x->stx_mtime.tv_sec, x->stx_mtime.tv_nsec);
    o->dev = makedev(x->stx_dev_major, x->stx_dev_minor);
    o->rdev = makedev(x->stx_rdev_major, x->stx_rdev_minor);
    o->ino = x->stx_ino;
    if (S_ISDIR(x->stx_mode)) o->attrs |= PLAT_ATTR_DIRECTORY;
    if (S_ISLNK(x->stx_mode)) { o->attrs |= PLAT_ATTR_REPARSE_POINT; o->tag = PLAT_REPARSE_SYMLINK; }
    else if (!(x->stx_mode & 0222)) o->attrs |= PLAT_ATTR_READONLY;
    if (x->stx_attributes & STATX_ATTR_COMPRESSED) o->attrs |= PLAT_ATTR_COMPRESSED;
    if (x->stx_attributes & STATX_ATTR_ENCRYPTED) o->attrs |= PLAT_ATTR_ENCRYPTED;
    if (leaf && leaf[0] == '.' && strcmp(leaf, ".") && strcmp(leaf, "..")) o->attrs |= PLAT_ATTR_HIDDEN;
}

enum { WANT = STATX_BASIC_STATS | STATX_BTIME };

/* A seed is a link to ".../seeds/mnt/<seed>-<size>-<written>-<mode>-<hash>/<name>" (seed.c). Its size is in the link, so a list does not
 * wait for the program that gives the bytes. The mark tells thumbnails and searches that a read brings the whole file back. */
static bool is_seed(int dirfd, const char *name, uint64_t *size) {
    char to[PATH_MAX];
    const ssize_t n = readlinkat(dirfd, name, to, sizeof to - 1);
    if (n < 80) return false;
    to[n] = 0;
    const char *id = strstr(to, "/seeds/mnt/");
    if (!id) return false;
    id += 11;
    if (strspn(id, "0123456789abcdef-") < 70) return false;
    const char *second = strchr(id, '-');
    char *end = NULL;
    *size = second ? strtoull(second + 1, &end, 16) : 0;
    return *size && *end == '-';
}

bool px_stat_at(int dirfd, const char *name, bool follow, PxStat *out) {
    struct statx x;
    if (statx(dirfd, name, (follow ? 0 : AT_SYMLINK_NOFOLLOW) | AT_NO_AUTOMOUNT, WANT, &x)) return false;
    const char *leaf = strrchr(name, '/');
    leaf = leaf && leaf[1] ? leaf + 1 : name;
    fill(&x, leaf, out);
    if (!follow && S_ISLNK(x.stx_mode)) {
        struct statx to;
        uint64_t size;
        if (is_seed(dirfd, name, &size)) { out->size = size; out->attrs |= PLAT_ATTR_RECALL_ON_DATA_ACCESS; }
        else if (statx(dirfd, name, AT_NO_AUTOMOUNT, STATX_TYPE | STATX_SIZE, &to) == 0) {
            if (S_ISDIR(to.stx_mode)) out->attrs |= PLAT_ATTR_DIRECTORY;
            else out->size = to.stx_size;              /* the list shows the size of the file that opens */
        }
    }
    if (!out->attrs) out->attrs = PLAT_ATTR_NORMAL;
    return true;
}

bool px_stat_fd(int fd, PxStat *out) {
    struct statx x;
    if (statx(fd, "", AT_EMPTY_PATH, WANT, &x)) return false;
    fill(&x, NULL, out);
    if (S_ISLNK(x.stx_mode)) {
        struct statx to;
        char link[40];
        /* the target of the link: its text is relative to its folder, so the system resolves it from the name */
        snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
        char path[PATH_MAX];
        ssize_t n = readlink(link, path, sizeof path - 1);
        if (n > 0) {
            path[n] = 0;
            if (statx(AT_FDCWD, path, 0, STATX_TYPE, &to) == 0 && S_ISDIR(to.stx_mode)) out->attrs |= PLAT_ATTR_DIRECTORY;
        }
    }
    if (!out->attrs) out->attrs = PLAT_ATTR_NORMAL;
    return true;
}

/* ---- the identity of a volume ----
 *
 * The device number of a disk can change with each start of the computer, and the watch history and the tags stay in the
 * database. So the identity is the UUID of the file system from /dev/disk/by-uuid. A file system with no disk of its own
 * (btrfs, tmpfs, network) gives its own id through statfs. */

static uint64_t hash_text(const char *s) {
    uint64_t h = 0xCBF29CE484222325ull;
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 0x100000001B3ull;
    return h ? h : 1;
}

static uint64_t uuid_of(dev_t dev) {
    DIR *d = opendir("/dev/disk/by-uuid");
    uint64_t r = 0;
    if (!d) return 0;
    for (struct dirent *e; !r && (e = readdir(d)) != NULL; ) {
        struct stat st;
        if (e->d_name[0] != '.' && fstatat(dirfd(d), e->d_name, &st, 0) == 0 && S_ISBLK(st.st_mode) && st.st_rdev == dev)
            r = hash_text(e->d_name);
    }
    closedir(d);
    return r;
}

uint64_t px_volume_id(uint64_t dev, const char *path, int fd) {
    static PlatLock lock = PLAT_LOCK_INIT;
    static struct { uint64_t dev, id, until; } known[32];
    static int next;
    uint64_t now = plat_ticks_ms(), id = 0;
    plat_lock(&lock);
    for (int i = 0; i < 32; i++) if (known[i].until > now && known[i].dev == dev) id = known[i].id;
    plat_unlock(&lock);
    if (id) return id;
    id = uuid_of((dev_t)dev);
    if (!id) {
        struct statfs f;
        if (fd >= 0 ? !fstatfs(fd, &f) : path && !statfs(path, &f)) {
            uint64_t v = 0;
            memcpy(&v, &f.f_fsid, sizeof v < sizeof f.f_fsid ? sizeof v : sizeof f.f_fsid);
            id = v;
        }
    }
    if (!id) id = dev ? dev : 1;
    plat_lock(&lock);
    known[next].dev = dev;
    known[next].id = id;
    known[next].until = now + 10000;           /* another stick can get the same number */
    next = (next + 1) % 32;
    plat_unlock(&lock);
    return id;
}

#ifndef RENAME_NOREPLACE
#define RENAME_NOREPLACE 1
#endif
/* A file system that ignores the case (FAT, exFAT) says that "Photo" is there when "photo" gets this name. Two names of one item in one
 * folder are this case, so the item gets the new name through a temporary one. EEXIST: it is a different item. */
static int rename_case(const char *from, const char *to) {
    static unsigned count;
    char temp[PATH_MAX];
    struct stat a, b;
    const char *x = strrchr(from, '/'), *y = strrchr(to, '/');
    const size_t n = x ? (size_t)(x - from) + 1 : 0;
    if (n != (y ? (size_t)(y - to) + 1 : 0) || strncmp(from, to, n) || !strcmp(from, to)) return EEXIST;
    if (lstat(from, &a) || lstat(to, &b) || a.st_dev != b.st_dev || a.st_ino != b.st_ino || (!S_ISDIR(a.st_mode) && a.st_nlink != 1)) return EEXIST;
    if (snprintf(temp, sizeof temp, "%.*s.conqueror-%ld-%u.tmp", (int)n, from, (long)getpid(), __atomic_fetch_add(&count, 1, __ATOMIC_RELAXED)) >= (int)sizeof temp) return ENAMETOOLONG;
    if (!lstat(temp, &b)) return EEXIST;
    if (rename(from, temp)) return errno;
    if (syscall(SYS_renameat2, AT_FDCWD, temp, AT_FDCWD, to, RENAME_NOREPLACE) == 0) return 0;
    int e = errno;
    if (e == EINVAL || e == ENOSYS || e == ENOTSUP) e = !lstat(to, &b) ? EEXIST : rename(temp, to) ? errno : 0;
    if (e && rename(temp, from)) return errno;
    return e;
}

int px_rename_new(const char *from, const char *to) {
    if (syscall(SYS_renameat2, AT_FDCWD, from, AT_FDCWD, to, RENAME_NOREPLACE) == 0) return 0;
    if (errno == EEXIST) return rename_case(from, to);
    if (errno != EINVAL && errno != ENOSYS && errno != ENOTSUP) return errno;
    /* The file system does not know the flag (some network and FUSE file systems). For a file, link makes the new name
     * only when it is free. */
    struct stat a, b;
    if (lstat(from, &a)) return errno;
    if (!S_ISDIR(a.st_mode) && link(from, to) == 0) {
        if (unlink(from) == 0) return 0;
        int e = errno;
        unlink(to);
        return e;
    }
    if ((!S_ISDIR(a.st_mode) && errno == EEXIST) || lstat(to, &b) == 0) return rename_case(from, to);
    return rename(from, to) ? errno : 0;
}

/* ---- folders ---- */

const char *px_home(void) {
    static char home[PATH_MAX];
    if (home[0]) return home;
    const char *h = getenv("HOME");
    if (!h || h[0] != '/') {
        struct passwd *p = getpwuid(getuid());
        h = p && p->pw_dir && p->pw_dir[0] == '/' ? p->pw_dir : "/";
    }
    snprintf(home, sizeof home, "%s", h);
    return home;
}

void px_xdg(const char *name, const char *fallback, char *out, size_t cap) {
    const char *v = getenv(name);
    if (v && v[0] == '/') snprintf(out, cap, "%s", v);
    else snprintf(out, cap, "%s/%s", px_home(), fallback);
}

bool px_runtime_dir(char *out, size_t cap) {
    const char *r = getenv("XDG_RUNTIME_DIR");
    struct stat st;
    if (r && r[0] == '/' && stat(r, &st) == 0 && st.st_uid == getuid()) snprintf(out, cap, "%s/conqueror", r);
    else snprintf(out, cap, "/tmp/conqueror-%u", (unsigned)getuid());
    if (mkdir(out, 0700) && errno != EEXIST) return px_errno();
    /* a folder that another user made is not safe */
    if (lstat(out, &st) || !S_ISDIR(st.st_mode) || st.st_uid != getuid()) return px_fail(PLAT_ERR_ACCESS_DENIED);
    if ((st.st_mode & 077) && chmod(out, 0700)) return px_errno();
    return true;
}
