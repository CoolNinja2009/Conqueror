/* fileop.c: copy, move and delete with POSIX calls (plat_fileop.h).
 *
 * A copy writes to a temporary name in the target folder and takes the final name at the end, so a stopped copy leaves no
 * half file with a real name. A folder that comes onto a folder merges with it. The error of the first item that failed in
 * a folder becomes the error of the folder, and the source of a move stays when one of its items failed.
 *
 * A move to another file system is a copy first. The sources go away after the copies are on the disk (syncfs), and a source
 * that changed since its copy stays. */
#include "posix.h"

#include <dirent.h>
#include <sys/ioctl.h>
#include <sys/statvfs.h>
#include <sys/xattr.h>
#ifdef __linux__
#include <linux/fs.h>
#endif

#include "../plat_fileop.h"
#include "trash.h"

/* ---- one file ---- */

static PlatAtomic temp_number;
static void temp_name(const char *target, char *out, size_t cap) {
    const char *leaf = strrchr(target, '/');
    int dir = leaf ? (int)(leaf + 1 - target) : 0;
    snprintf(out, cap, "%.*s.conqueror-%d-%ld.tmp", dir, target, (int)getpid(), plat_atomic_inc(&temp_number));
}

/* A new file in the folder of target. Without a name (fd only, temp is empty) where the file system can: then a program that
 * is killed leaves nothing. px_give_name makes it visible. */
static int new_file(const char *target, char *temp, size_t cap) {
#ifdef O_TMPFILE
    char dir[PATH_MAX];
    const char *leaf = strrchr(target, '/');
    snprintf(dir, sizeof dir, "%.*s", leaf && leaf > target ? (int)(leaf - target) : 1, leaf ? target : ".");
    int fd = open(dir, O_TMPFILE | O_RDWR | O_CLOEXEC, 0600);
    if (fd >= 0 && access("/proc/self/fd", X_OK) == 0) { temp[0] = 0; return fd; }
    if (fd >= 0) close(fd);
#endif
    temp_name(target, temp, cap);
    return open(temp, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
}

static int give_name(int fd, char *temp, size_t cap, const char *to, bool replace) {
    if (!temp[0]) {
        char self[64];
        snprintf(self, sizeof self, "/proc/self/fd/%d", fd);
        if (!replace) return linkat(AT_FDCWD, self, AT_FDCWD, to, AT_SYMLINK_FOLLOW) ? errno : 0;
        temp_name(to, temp, cap);                      /* a link cannot replace a name */
        if (linkat(AT_FDCWD, self, AT_FDCWD, temp, AT_SYMLINK_FOLLOW)) { int e = errno; temp[0] = 0; return e; }
    }
    return replace ? (rename(temp, to) ? errno : 0) : px_rename_new(temp, to);
}

static void copy_attributes(int in, int out) {
#ifdef __linux__
    char names[4096], value[65536];
    ssize_t n = flistxattr(in, names, sizeof names);
    for (char *p = names; n > 0 && p < names + n; p += strlen(p) + 1) {
        if (!strncmp(p, "security.", 9) || !strncmp(p, "trusted.", 8)) continue;
        ssize_t k = fgetxattr(in, p, value, sizeof value);
        if (k >= 0 && fsetxattr(out, p, value, (size_t)k, 0)) {}
    }
#else
    (void)in; (void)out;
#endif
}

static void copy_stamp(int in, int out, const struct stat *st) {
    copy_attributes(in, out);
    fchmod(out, st->st_mode & 07777 & ~(mode_t)(geteuid() ? 06000 : 0));
#ifdef __APPLE__
    struct timespec t[2] = { st->st_atimespec, st->st_mtimespec };
#else
    struct timespec t[2] = { st->st_atim, st->st_mtim };
#endif
    futimens(out, t);
}

typedef void (*Bytes)(void *user, uint64_t n);

/* Copies a range with read and write. 0 or an errno value. *got: the bytes copied. */
static int copy_plain(int in, int out, uint64_t limit, PlatAtomic *cancel, Bytes on, void *user, uint64_t *got) {
    enum { STEP = 1 << 20 };
    char *b = malloc(STEP);
    if (!b) return ENOMEM;
    int e = 0;
    *got = 0;
    while (*got < limit) {
        if (cancel && *cancel) { e = ECANCELED; break; }
        size_t want = limit - *got < STEP ? (size_t)(limit - *got) : STEP;
        ssize_t n = read(in, b, want);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { if (n < 0) e = errno; break; }
        for (ssize_t w = 0; w < n; ) {
            ssize_t k = write(out, b + w, (size_t)(n - w));
            if (k < 0 && errno == EINTR) continue;
            if (k < 0) { e = errno; break; }
            w += k;
        }
        if (e) break;
        *got += (uint64_t)n;
        if (on) on(user, (uint64_t)n);
    }
    free(b);
    return e;
}

static int copy_bytes(int in, int out, uint64_t size, PlatAtomic *cancel, Bytes on, void *user) {
    uint64_t got;
#ifdef __linux__
    if (size && ioctl(out, FICLONE, in) == 0) {
        if (on) on(user, size);
        return 0;
    }
    if (size) {
        bool ranges = true;
        off_t at = 0;
        while ((uint64_t)at < size) {
            if (cancel && *cancel) return ECANCELED;
            off_t data = lseek(in, at, SEEK_DATA), hole;
            if (data < 0) {
                if (errno == ENXIO) { if (on) on(user, size - (uint64_t)at); at = (off_t)size; break; }   /* a hole to the end */
                data = at;
                hole = (off_t)size;
            } else if ((hole = lseek(in, data, SEEK_HOLE)) < 0) hole = (off_t)size;
            if (on && data > at) on(user, (uint64_t)(data - at));
            at = data;
            while (ranges && at < hole) {
                if (cancel && *cancel) return ECANCELED;
                off_t a = at, b = at;
                size_t want = (size_t)(hole - at) < (64u << 20) ? (size_t)(hole - at) : 64u << 20;
                ssize_t n = copy_file_range(in, &a, out, &b, want, 0);
                if (n < 0 && errno == EINTR) continue;
                if (n < 0 && (errno == ENOSPC || errno == EDQUOT || errno == EIO || errno == EFBIG)) return errno;
                if (n <= 0) { ranges = false; break; }
                at += n;
                if (on) on(user, (uint64_t)n);
            }
            if (at < hole) {
                if (lseek(in, at, SEEK_SET) < 0 || lseek(out, at, SEEK_SET) < 0) return errno;
                int e = copy_plain(in, out, (uint64_t)(hole - at), cancel, on, user, &got);
                if (e) return e;
                at += (off_t)got;
                if (!got) break;                        /* the file is shorter now */
            }
        }
        struct stat st;
        if (fstat(out, &st) == 0 && st.st_size < at && ftruncate(out, at)) return errno;
        /* the file can have grown */
        if (lseek(in, at, SEEK_SET) < 0 || lseek(out, at, SEEK_SET) < 0) return errno;
    }
#else
    (void)size;
#endif
    return copy_plain(in, out, UINT64_MAX, cancel, on, user, &got);
}

/* follow: from is a link, and the copy gets the bytes of its target. */
static int copy_file(const char *from, const char *to, bool replace, bool follow, PlatAtomic *cancel, Bytes on, void *user) {
    struct stat st;
    char temp[PATH_MAX];
    int e = 0;
    if (follow ? stat(from, &st) : lstat(from, &st)) return errno;
    if (!replace) {
        struct stat t;
        if (lstat(to, &t) == 0) return EEXIST;
    }
    if (!S_ISREG(st.st_mode)) temp_name(to, temp, sizeof temp);
    if (S_ISLNK(st.st_mode)) {
        char target[PATH_MAX];
        ssize_t n = readlink(from, target, sizeof target - 1);
        if (n < 0) return errno;
        target[n] = 0;
        if (symlink(target, temp)) return errno;
    } else if (S_ISFIFO(st.st_mode)) {
        if (mkfifo(temp, st.st_mode & 0777)) return errno;
    } else if (!S_ISREG(st.st_mode)) {
        return ENOTSUP;
    } else {
        int in = open(from, O_RDONLY | O_CLOEXEC | (follow ? 0 : O_NOFOLLOW));
        if (in < 0) return errno;
        int out = new_file(to, temp, sizeof temp);
        if (out < 0) { e = errno; close(in); return e; }
        if (fstat(in, &st)) e = errno;
        if (!e) e = copy_bytes(in, out, (uint64_t)st.st_size, cancel, on, user);
        if (!e) copy_stamp(in, out, &st);
        close(in);
        if (!e && !temp[0]) {                          /* a network file system can report an error here, and it has names */
            e = give_name(out, temp, sizeof temp, to, replace);
            if (e && temp[0]) unlink(temp);
            close(out);
            return e;
        }
        if (close(out) && !e) e = errno;
        if (e && !temp[0]) return e;
    }
    if (!e) e = replace ? (rename(temp, to) ? errno : 0) : px_rename_new(temp, to);
    if (e) unlink(temp);
    return e;
}

int px_copy_file(const char *from, const char *to, bool replace, PlatAtomic *cancel, Bytes on, void *user) {
    return copy_file(from, to, replace, false, cancel, on, user);
}

/* A copy of a seed is an ordinary file, as in Windows. A second link would only be a second name of the same file. */
static bool is_seed(int at, const char *name, const struct stat *s) {
#ifdef __linux__
    return S_ISLNK(s->st_mode) && lx_seed_link(at, name);
#else
    (void)at; (void)name; (void)s;
    return false;
#endif
}

/* ---- the engine ---- */

typedef struct Later { char *path; struct stat st; } Later;     /* a source that a copy replaces */
typedef struct Run {
    const PlatFileOpSink *cb;
    bool move, keep_both;
    uint64_t total, done, shown;                       /* bytes, and 4 KB for each item */
    uint64_t next_report;
    uint64_t copied, size_total, size, size_done;      /* without ITEM_COST; the last two: of the file that goes now */
    uint32_t files, files_total, failed;
    const char *file;                                  /* its path, or NULL */
    PlatChar failed_name[96];
    Later *later;
    size_t later_n, later_cap;
} Run;

struct PlatFileOpMade { const char *path; };
PlatChar *plat_fileop_made_path(PlatFileOpMade *made) { return made ? px_wide(made->path) : NULL; }

enum { ITEM_COST = 4096, SCALE = 1000000 };

static bool stopped(Run *r) { return r->cb->cancel && plat_atomic_get(r->cb->cancel); }

static void leaf_name(PlatChar out[96], const char *path) {
    const char *slash = strrchr(path, '/');
    PlatChar *w = px_wide(slash ? slash + 1 : path);
    if (w) wcsncpy(out, w, 95);
    free(w);
}

static void give_figures(Run *r) {
    if (!r->cb->figures || (!r->files_total && !r->failed)) return;
    PlatFileOpFigures f = { .bytes = r->copied < r->size_total ? r->copied : r->size_total, .bytes_total = r->size_total,
                            .files = r->files < r->files_total ? r->files : r->files_total, .files_total = r->files_total, .failed = r->failed };
    if (r->file) {
        leaf_name(f.file, r->file);
        f.size = r->size;
        f.done = r->size_done < r->size ? r->size_done : r->size;
    }
    wcscpy(f.failed_name, r->failed_name);
    r->cb->figures(r->cb->user, &f);
}

static void report(Run *r, bool now) {
    uint64_t t = plat_ticks_ms();
    if (!now && t < r->next_report) return;
    r->next_report = t + 40;
    uint64_t done = r->done < r->total ? r->done : r->total;
    give_figures(r);
    if (r->cb->progress) r->cb->progress(r->cb->user, SCALE, r->total ? (uint32_t)((double)done / (double)r->total * SCALE) : SCALE);
}
static void bytes(void *user, uint64_t n) { Run *r = user; r->done += n; r->copied += n; r->size_done += n; report(r, false); }

static void file_end(Run *r, int e) {
    if (!e) r->files++;
    else if (e != ECANCELED) {
        if (!r->failed++) leaf_name(r->failed_name, r->file);
        if (r->files_total) r->files_total--;
        r->size_total -= r->size < r->size_total ? r->size : r->size_total;
    }
    if (e) r->copied -= r->size_done;                  /* a part of a file does not stay */
    r->file = NULL;
}

static void measure(Run *r, int at, const char *name, int depth) {
    struct stat st;
    if (stopped(r) || depth > 512 || fstatat(at, name, &st, AT_SYMLINK_NOFOLLOW)) return;
    r->total += ITEM_COST;
    if (!r->move && is_seed(at, name, &st) && fstatat(at, name, &st, 0)) { r->files_total++; return; }
    if (S_ISREG(st.st_mode)) { r->total += (uint64_t)st.st_size; r->size_total += (uint64_t)st.st_size; }
    if (!S_ISDIR(st.st_mode)) { r->files_total++; return; }
    int fd = openat(at, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    DIR *d = fd >= 0 ? fdopendir(fd) : NULL;
    if (!d) { if (fd >= 0) close(fd); return; }
    for (struct dirent *e; (e = readdir(d)) != NULL; )
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) measure(r, dirfd(d), e->d_name, depth + 1);
    closedir(d);
}

static char *joined(const char *dir, const char *name) {
    size_t n = strlen(dir);
    char *p = malloc(n + strlen(name) + 2);
    if (p) sprintf(p, "%s%s%s", dir, n && dir[n - 1] == '/' ? "" : "/", name);
    return p;
}

/* "name (2).ext", as the shell of Windows names it. A folder keeps its dots at the start. */
static char *free_name(const char *target, bool dir) {
    const char *leaf = strrchr(target, '/') + 1, *dot = dir ? NULL : strrchr(leaf, '.');
    if (dot && (dot == leaf || !dot[1])) dot = NULL;
    if (dot && dot - leaf > 4 && !strncmp(dot - 4, ".tar", 4)) dot -= 4;
    size_t n = strlen(target), stem = dot ? (size_t)(dot - target) : n;
    char *p = malloc(n + 24);
    for (int i = 2; p && i < 100000; i++) {
        struct stat st;
        sprintf(p, "%.*s (%d)%s", (int)stem, target, i, dot ? dot : "");
        if (lstat(p, &st) && errno == ENOENT) return p;
    }
    free(p);
    return NULL;
}

/* The sources of the finished copies go away, after the copies are on the disk. to: a path on the target file system. */
static int remove_sources(Run *r, const char *to) {
    int first = 0;
    if (!r->later_n) return 0;
#ifdef __linux__
    int fd = open(to, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) {
        char dir[PATH_MAX];
        snprintf(dir, sizeof dir, "%.*s", (int)(strrchr(to, '/') - to + 1), to);
        fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    }
    if (fd < 0 || syncfs(fd)) first = errno;
    if (fd >= 0) close(fd);
#else
    (void)to;
    sync();
#endif
    bool safe = !first;                                /* without that, each source stays */
    for (size_t i = 0; i < r->later_n; i++) {
        Later *l = &r->later[i];
        struct stat now;
        int e = 0;
        if (!safe) e = first;
        else if (S_ISDIR(l->st.st_mode)) e = rmdir(l->path) ? errno : 0;
        else if (lstat(l->path, &now)) e = errno;
        else if (now.st_ino != l->st.st_ino || now.st_size != l->st.st_size || now.st_mtime != l->st.st_mtime) e = EBUSY;
        else e = unlink(l->path) ? errno : 0;
        if (e && !first) first = e;
        free(l->path);
    }
    r->later_n = 0;
    return first;
}

static int remove_later(Run *r, const char *from, const struct stat *st, const char *to) {
    enum { MOST = 4096 };                              /* a long move gives its space back in parts */
    int e = r->later_n >= MOST ? remove_sources(r, to) : 0;
    if (r->later_n == r->later_cap) {
        size_t cap = r->later_cap ? r->later_cap * 2 : 64;
        Later *m = realloc(r->later, sizeof *m * cap);
        if (!m) return ENOMEM;
        r->later = m;
        r->later_cap = cap;
    }
    char *p = strdup(from);
    if (!p) return ENOMEM;
    r->later[r->later_n++] = (Later){ p, *st };
    return e;
}

static int transfer(Run *r, const char *from, const char *to, int depth);

/* The items of folder from go into folder to, which exists. */
static int transfer_items(Run *r, const char *from, const char *to, int depth) {
    DIR *d = opendir(from);
    if (!d) return errno;
    /* the names first: a move takes items out of the folder that is read */
    char **names = NULL;
    size_t n = 0, cap = 0;
    int first = 0;
    for (struct dirent *e; (e = readdir(d)) != NULL; ) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (n == cap) {
            char **m = realloc(names, sizeof *m * (cap = cap ? cap * 2 : 64));
            if (!m) { first = ENOMEM; break; }
            names = m;
        }
        if (!(names[n] = strdup(e->d_name))) { first = ENOMEM; break; }
        n++;
    }
    closedir(d);
    for (size_t i = 0; i < n; i++) {
        if (first != ECANCELED && !stopped(r)) {
            char *a = joined(from, names[i]), *b = joined(to, names[i]);
            int e = a && b ? transfer(r, a, b, depth + 1) : ENOMEM;
            if (e && (!first || e == ECANCELED)) first = e;
            free(a);
            free(b);
        } else first = ECANCELED;
        free(names[i]);
    }
    free(names);
    return first;
}

static bool same_item(const struct stat *a, const struct stat *b) { return a->st_dev == b->st_dev && a->st_ino == b->st_ino; }

/* Copies or moves one item to the name to. What is there is replaced, and folders merge. 0 or an errno value. */
static int transfer(Run *r, const char *from, const char *to, int depth) {
    struct stat s, t;
    if (stopped(r)) return ECANCELED;
    if (depth > 512) return ELOOP;
    if (lstat(from, &s)) return errno;
    bool there = lstat(to, &t) == 0;
    if (there && S_ISDIR(s.st_mode) != S_ISDIR(t.st_mode)) {
        struct stat f;                                 /* a link to a folder takes the items as a folder does */
        if (!(S_ISDIR(s.st_mode) && stat(to, &f) == 0 && S_ISDIR(f.st_mode))) return S_ISDIR(s.st_mode) ? ENOTDIR : EISDIR;
    }
    if (r->move) {
        if (there && same_item(&s, &t)) {              /* the same item under two names, or by two ways */
            char a[PATH_MAX], b[PATH_MAX];
            if (S_ISDIR(s.st_mode)) return 0;
            const char *la = strrchr(from, '/'), *lb = strrchr(to, '/');
            snprintf(a, sizeof a, "%.*s", (int)(la - from + 1), from);
            snprintf(b, sizeof b, "%.*s", (int)(lb - to + 1), to);
            struct stat pa, pb;
            if (stat(a, &pa) == 0 && stat(b, &pb) == 0 && same_item(&pa, &pb) && !strcasecmp(la, lb)) return 0;
            return unlink(from) ? errno : 0;
        }
        int e = !there ? px_rename_new(from, to) : S_ISDIR(s.st_mode) ? EXDEV : rename(from, to) ? errno : 0;
        if (!e) { r->done += ITEM_COST; report(r, false); return 0; }
        if (e == EEXIST) return transfer(r, from, to, depth + 1);
        if (e != EXDEV && e != EINVAL) return e;
        if (e == EINVAL && S_ISDIR(s.st_mode)) return e;
    }
    if (!S_ISDIR(s.st_mode)) {
        r->file = from;
        r->size = S_ISREG(s.st_mode) ? (uint64_t)s.st_size : 0;
        r->size_done = 0;
        int e = copy_file(from, to, there, !r->move && is_seed(AT_FDCWD, from, &s), r->cb->cancel, bytes, r);
        file_end(r, e);
        r->done += ITEM_COST;
        report(r, false);
        if (!e && r->move) e = remove_later(r, from, &s, to);
        return e;
    }
    bool made = false;
    if (!there) {
        if (mkdir(to, 0700)) return errno;
        made = true;
    }
    int e = transfer_items(r, from, to, depth);
    if (made) {
        int in = open(from, O_RDONLY | O_DIRECTORY | O_CLOEXEC), out = open(to, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (in >= 0 && out >= 0) copy_stamp(in, out, &s);
        else chmod(to, s.st_mode & 0777);
        if (in >= 0) close(in);
        if (out >= 0) close(out);
    }
    r->done += ITEM_COST;
    report(r, false);
    if (!e && r->move) e = remove_later(r, from, &s, to);
    return e;
}

/* A path that no delete and no move can have, whatever the caller says: "/", the home folder and a mounted volume. Each
 * spelling of such a path counts, thus the test is on the folder and not on its name. */
bool px_protected(const char *path) {
    struct stat st, at;
    if (!path || !path[0]) return true;
    if (lstat(path, &st) || !S_ISDIR(st.st_mode)) return false;
    if (stat("/", &at) == 0 && same_item(&st, &at)) return true;
    const char *home = getenv("HOME");
    if (home && home[0] == '/' && stat(home, &at) == 0 && same_item(&st, &at)) return true;
    return px_is_mount(path);
}

/* The folder dir is the folder path or in it, also by a link. */
static bool in_itself(const char *path, const char *dir) {
    char a[PATH_MAX], b[PATH_MAX];
    struct stat st;
    if (lstat(path, &st) || !S_ISDIR(st.st_mode) || !realpath(path, a) || !realpath(dir, b)) return false;
    size_t n = strlen(a);
    return !strncmp(a, b, n) && (!b[n] || b[n] == '/');
}

static PlatResult result_of(int e) {
    return !e ? 0 : e == ECANCELED ? PLAT_RESULT_CANCELLED : PLAT_RESULT_FROM_ERR(px_err_of(e));
}

static PlatResult one(Run *r, PlatFileOpKind kind, bool recycle, const PlatFileOpItem *it, char **made) {
    PxPath p, dir, name;
    PlatResult res;
    *made = NULL;
    if (!px_path(&p, it->path)) return PLAT_RESULT_FROM_ERR(plat_last_error());
    size_t n = strlen(p.s);
    while (n > 1 && p.s[n - 1] == '/') p.s[--n] = 0;
    if (kind != PLAT_FILEOP_COPY && px_protected(p.s)) { px_path_free(&p); return result_of(EACCES); }
    if (kind == PLAT_FILEOP_DELETE) {
        int e = recycle ? px_trash(p.s, r->cb->cancel, bytes, r, made) : px_delete_tree(AT_FDCWD, p.s);
        px_path_free(&p);
        return result_of(e);
    }
    if (!px_path(&dir, it->dir)) { px_path_free(&p); return PLAT_RESULT_FROM_ERR(plat_last_error()); }
    if (!px_path(&name, it->name && it->name[0] ? it->name : L".")) { px_path_free(&p); px_path_free(&dir); return PLAT_RESULT_FROM_ERR(plat_last_error()); }
    const char *leaf = strrchr(p.s, '/');
    char *to = joined(dir.s, it->name && it->name[0] ? name.s : leaf ? leaf + 1 : p.s);
    struct stat st, d;
    int e = !to ? ENOMEM : stat(dir.s, &d) ? errno : !S_ISDIR(d.st_mode) ? ENOTDIR : in_itself(p.s, dir.s) ? EINVAL : lstat(p.s, &st) ? errno : 0;
    if (!e && r->keep_both) {
        struct stat t;
        if (lstat(to, &t) == 0) {
            char *f = free_name(to, S_ISDIR(st.st_mode));
            free(to);
            if (!(to = f)) e = EEXIST;
        }
    }
    if (!e) {
        e = transfer(r, p.s, to, 0);
        int k = remove_sources(r, to);
        if (!e) e = k;
    }
    res = result_of(e);
    if (!e) *made = to;
    else free(to);
    px_path_free(&p);
    px_path_free(&dir);
    px_path_free(&name);
    return res;
}

PlatResult plat_fileop_run(PlatFileOpKind kind, bool recycle, bool keep_both, void *owner, const PlatFileOpItem *items,
                           int count, const PlatFileOpSink *cb, bool *aborted) {
    (void)owner;
    Run r = { .cb = cb, .move = kind == PLAT_FILEOP_MOVE, .keep_both = keep_both };
    PlatResult all = 0;
    for (int i = 0; i < count; i++) {
        if (items[i].skip) continue;
        PxPath p;
        PlatResult q = 0;
        if (!px_path(&p, items[i].path)) q = PLAT_RESULT_FROM_ERR(plat_last_error());
        else {
            struct stat st;
            if (lstat(p.s, &st)) q = result_of(errno);
            else if (kind == PLAT_FILEOP_COPY) measure(&r, AT_FDCWD, p.s, 0);
            else if (kind == PLAT_FILEOP_MOVE) {
                PxPath d;
                struct stat t;
                if (px_path(&d, items[i].dir)) {
                    if (stat(d.s, &t) == 0 && t.st_dev == st.st_dev) r.total += ITEM_COST;
                    else measure(&r, AT_FDCWD, p.s, 0);
                    px_path_free(&d);
                }
            } else r.total += ITEM_COST;
            px_path_free(&p);
        }
        if (cb->queued) cb->queued(cb->user, i, q);
    }
    for (int i = 0; i < count && !stopped(&r); i++) {
        if (items[i].skip) continue;
        PlatResult q = cb->before ? cb->before(cb->user, items[i].path) : 0;
        char *made = NULL;
        uint64_t before = r.done;
        if (q == PLAT_RESULT_CANCELLED) { *aborted = true; break; }
        if (PLAT_SUCCEEDED(q)) q = one(&r, kind, recycle, &items[i], &made);
        if (kind == PLAT_FILEOP_DELETE) r.done = before + ITEM_COST;
        PlatFileOpMade m = { made };
        PlatResult next = cb->after ? cb->after(cb->user, items[i].path, q, made ? &m : NULL) : 0;
        free(made);
        report(&r, true);
        if (PLAT_FAILED(q) && q != PLAT_RESULT_CANCELLED && !all) all = q;
        if (next == PLAT_RESULT_CANCELLED) break;
    }
    free(r.later);
    if (stopped(&r)) *aborted = true;
    return stopped(&r) ? PLAT_RESULT_CANCELLED : all;
}

int px_copy_tree(const char *from, const char *to, PlatAtomic *cancel, Bytes on, void *user) {
    (void)on; (void)user;
    PlatFileOpSink cb = { .cancel = cancel };
    Run r = { .cb = &cb };
    struct stat st;
    if (lstat(to, &st) == 0) return EEXIST;
    int e = transfer(&r, from, to, 0);
    if (e) px_delete_tree(AT_FDCWD, to);
    return e;
}
