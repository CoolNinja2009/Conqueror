/* file.c: files, identity and folder listing on POSIX systems (plat_file.h, plat_fsinfo.h).
 *
 * The attributes of an item come from its mode and its name: no write bit is READONLY, a name that starts with a dot is
 * HIDDEN, and a link is a REPARSE_POINT with the SYMLINK tag. A link to a folder is also a DIRECTORY, as on Windows. */
#include "posix.h"

#include <dirent.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <fnmatch.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/statvfs.h>
#ifdef __linux__
#include <sys/vfs.h>
#include <sys/xattr.h>
#endif

#include "../plat_fileop.h"

bool plat_reparse_is_name_surrogate(uint32_t tag) { return (tag & 0x20000000u) != 0; }

static const char *leaf_of(const char *path) {
    const char *s = strrchr(path, '/');
    return s && s[1] ? s + 1 : path;
}

/* ---- attributes ---- */

uint64_t px_index(const PxStat *s) {
    uint64_t h = s->created * 0x9E3779B97F4A7C15ull;
    return s->ino ^ (h >> 40 << 40);
}

/* The last error from errno. As on Windows, a missing folder of the path is a different error than a missing item. */
static bool px_missing(const char *path) {
    int e = errno;
    const char *slash = strrchr(path, '/');
    struct stat st;
    if (e == ENOENT && slash > path) {
        char *dir = strndup(path, (size_t)(slash - path));
        bool gone = dir && stat(dir, &st) && errno == ENOENT;
        free(dir);
        if (gone) return px_fail(PLAT_ERR_PATH_NOT_FOUND);
    }
    errno = e;
    return px_errno();
}

uint32_t plat_attrs(const PlatChar *path) {
    PxPath p;
    PxStat s;
    if (!px_path(&p, path)) return PLAT_ATTR_INVALID;
    bool ok = px_stat_at(AT_FDCWD, p.s, false, &s);
    if (!ok) px_missing(p.s);
    px_path_free(&p);
    return ok ? s.attrs : PLAT_ATTR_INVALID;
}

uint64_t plat_file_disk_size(const PlatChar *path, uint64_t size) {
    PxPath p;
    struct stat st;
    if (!px_path(&p, path)) return size;
    if (!lstat(p.s, &st) && (uint64_t)st.st_blocks * 512 < size) size = (uint64_t)st.st_blocks * 512;
    px_path_free(&p);
    return size;
}

bool plat_set_attrs(const PlatChar *path, uint32_t attrs) {
    PxPath p;
    struct stat st;
    if (!px_path(&p, path)) return false;
    bool ok = lstat(p.s, &st) == 0;
    if (ok && !S_ISLNK(st.st_mode)) {
        mode_t m = st.st_mode & 07777, now = m;
        /* a write bit comes back for the owner only: other users do not get more than before */
        if (attrs & PLAT_ATTR_READONLY) m &= (mode_t)~0222;
        else if (!(m & 0222)) m |= 0200;
        if (m != now) ok = chmod(p.s, m) == 0;
    }
    if (!ok) px_errno();
    px_path_free(&p);
    return ok;
}

bool plat_stat(const PlatChar *path, PlatStat *out) {
    PxPath p;
    PxStat s;
    if (!px_path(&p, path)) return false;
    bool ok = px_stat_at(AT_FDCWD, p.s, false, &s);
    if (!ok) px_errno();
    px_path_free(&p);
    if (ok) *out = (PlatStat){ s.attrs, s.size, s.created, s.accessed, s.written };
    return ok;
}

/* ---- open files ---- */

PlatFile *px_file(int fd, const char *path, uint32_t flags) {
    if (fd < 0) { px_errno(); return NULL; }
    PlatFile *f = calloc(1, sizeof *f);
    struct stat st;
    if (f) {
        f->fd = fd;
        f->flags = flags;
        f->cancel = -1;
        f->path = path ? strdup(path) : NULL;
        f->stream = fstat(fd, &st) == 0 && (S_ISFIFO(st.st_mode) || S_ISSOCK(st.st_mode) || (S_ISCHR(st.st_mode) && isatty(fd)));
        if (f->stream) f->cancel = px_signal_new();
        f->delete_on_close = (flags & PLAT_OPEN_DELETE_ON_CLOSE) != 0;
    }
    if (!f || (path && !f->path)) {
        close(fd);
        free(f);
        px_fail(PLAT_ERR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    return f;
}

PlatFile *plat_file_open(const PlatChar *path, uint32_t flags) {
    PxPath p;
    if (!px_path(&p, path)) return NULL;
    const char *name = strcmp(p.s, "NUL") ? p.s : "/dev/null";     /* the shared code uses the Windows name */
    bool data = (flags & (PLAT_OPEN_READ | PLAT_OPEN_WRITE | PLAT_OPEN_LIST)) != 0;
    bool make = (flags & (PLAT_CREATE_NEW | PLAT_CREATE_ALWAYS | PLAT_OPEN_ALWAYS)) != 0;
    int o = O_CLOEXEC | O_NOCTTY;
    if (flags & PLAT_OPEN_NO_FOLLOW) o |= O_NOFOLLOW;
#ifdef O_PATH
    if (!data && !make) o |= O_PATH;
#endif
    if (data && !(flags & PLAT_OPEN_WRITE)) o |= O_NONBLOCK;       /* a FIFO must not stop the caller */
    o |= !(flags & PLAT_OPEN_WRITE) ? O_RDONLY : (flags & PLAT_OPEN_READ) ? O_RDWR : O_WRONLY;
    if (flags & PLAT_CREATE_NEW) o |= O_CREAT | O_EXCL;
    if (flags & PLAT_CREATE_ALWAYS) o |= O_CREAT;                  /* emptied below, after the lock */
    if (flags & PLAT_OPEN_ALWAYS) o |= O_CREAT;
    if (flags & PLAT_OPEN_WRITE_THROUGH) o |= O_DSYNC;
    int fd;
    if ((flags & PLAT_OPEN_ASYNC) && !make) {                      /* the socket of a player */
        struct sockaddr_un a = { .sun_family = AF_UNIX };
        struct stat st;
        if (stat(name, &st) == 0 && S_ISSOCK(st.st_mode) && strlen(name) < sizeof a.sun_path) {
            strcpy(a.sun_path, name);
            PlatFile *f = NULL;
            fd = socket(AF_UNIX, SOCK_STREAM, 0);
            if (fd < 0 || fcntl(fd, F_SETFD, FD_CLOEXEC) || connect(fd, (struct sockaddr *)&a, sizeof a)) {
                int e = errno;
                if (fd >= 0) close(fd);
                px_fail(e == ECONNREFUSED ? PLAT_ERR_FILE_NOT_FOUND : e == EAGAIN ? PLAT_ERR_PIPE_BUSY : px_err_of(e));
            } else f = px_file(fd, NULL, flags);
            px_path_free(&p);
            return f;
        }
    }
    do fd = open(name, o, (flags & PLAT_NEW_TEMPORARY) ? 0600 : 0666); while (fd < 0 && errno == EINTR);
    /* another process has a lease on the file (a file that becomes a seed): it ends the lease while this open waits */
    if (fd < 0 && errno == EAGAIN && (o & O_NONBLOCK) && !stat(name, &(struct stat){ 0 }))
        do fd = open(name, o & ~O_NONBLOCK, 0666); while (fd < 0 && errno == EINTR);
    int e = fd < 0 ? errno : 0;
    struct stat st;
    if (fd >= 0 && fstat(fd, &st) == 0) {
        if (S_ISDIR(st.st_mode) && !(flags & PLAT_OPEN_DIR)) e = EACCES;
        else if (data && (S_ISFIFO(st.st_mode) || S_ISSOCK(st.st_mode)) && !(flags & PLAT_OPEN_ASYNC)) e = ENOTSUP;
        else if (S_ISREG(st.st_mode) && data) {
            /* An open that lets no other writer in: the other parts of Conqueror and its helpers get an error, as on
             * Windows. A reader that lets only readers in takes a shared lock. An open with PLAT_SHARE_WRITE takes none. */
            int lock = !(flags & PLAT_SHARE_ALL) || (flags & PLAT_OPEN_WRITE) ? LOCK_EX : LOCK_SH;
            if (!(flags & PLAT_SHARE_WRITE) && flock(fd, lock | LOCK_NB) && errno == EWOULDBLOCK) e = EBUSY;
            else if ((flags & PLAT_CREATE_ALWAYS) && st.st_size && ftruncate(fd, 0)) e = errno;
#if defined(POSIX_FADV_SEQUENTIAL)
            if (!e && (flags & PLAT_OPEN_SEQUENTIAL)) posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL);
#endif
        }
        if (!e && (o & O_NONBLOCK)) fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);
        if (!e && (flags & PLAT_OPEN_INHERIT)) fcntl(fd, F_SETFD, 0);
    }
    PlatFile *f = NULL;
    if (e) {
        if (fd >= 0) close(fd);
        errno = e;
        if (e == EEXIST) px_fail(PLAT_ERR_FILE_EXISTS);
        else if (e == ENOTDIR && (flags & PLAT_OPEN_DIR)) px_fail(PLAT_ERR_PATH_NOT_FOUND);
        else px_missing(name);
    } else f = px_file(fd, name, flags);
    px_path_free(&p);
    return f;
}

void plat_file_close(PlatFile *f) {
    if (!f) return;
    if (f->delete_on_close && f->path) { if (unlink(f->path) && errno != ENOENT) rmdir(f->path); }
    if (f->dir) closedir(f->dir);           /* it owns its own descriptor */
    close(f->fd);
    if (f->cancel >= 0) px_signal_close(f->cancel);
    free(f->path);
    free(f);
}

/* Waits until a stream has data or room. False when plat_file_cancel_io ended the wait. */
static bool ready(PlatFile *f, short events) {
    if (!f->stream || f->cancel < 0) return true;
    struct pollfd p[2] = { { f->fd, events, 0 }, { f->cancel, POLLIN, 0 } };
    while (poll(p, 2, -1) < 0) if (errno != EINTR) return px_errno();
    if (p[1].revents) {
        px_signal_clear(f->cancel);
        return px_fail(PLAT_ERR_OPERATION_ABORTED);
    }
    return true;
}

bool plat_file_read(PlatFile *f, void *buf, uint32_t n, uint32_t *got) {
    if (got) *got = 0;
    if (!f) return px_fail(PLAT_ERR_INVALID_HANDLE);
    if (!n) return true;
    ssize_t k;
    do {
        if (!ready(f, POLLIN)) return false;
        k = read(f->fd, buf, n > 0x40000000 ? 0x40000000 : n);
    } while (k < 0 && (errno == EINTR || (f->stream && errno == EAGAIN)));
    if (k < 0) {
        if (f->stream && errno == EIO) return px_fail(PLAT_ERR_BROKEN_PIPE);       /* the end of a terminal */
        return px_errno();
    }
    if (!k && f->stream) return px_fail(PLAT_ERR_BROKEN_PIPE);                     /* as Windows tells the end of a pipe */
    if (got) *got = (uint32_t)k;
    return true;
}

bool plat_file_write(PlatFile *f, const void *buf, uint32_t n, uint32_t *put) {
    if (put) *put = 0;
    if (!f) return px_fail(PLAT_ERR_INVALID_HANDLE);
    uint32_t done = 0;
    while (done < n) {
        if (!ready(f, POLLOUT)) return false;
        ssize_t k = write(f->fd, (const char *)buf + done, n - done > 0x40000000 ? 0x40000000 : n - done);
        if (k < 0) {
            if (errno == EINTR || errno == EAGAIN) continue;
            px_errno();
            if (put) *put = done;
            return false;
        }
        done += (uint32_t)k;
    }
    if (put) *put = done;
    return true;
}

bool plat_file_read_all(PlatFile *f, void *buf, size_t n) {
    uint8_t *p = buf;
    while (n) {
        uint32_t k;
        if (!plat_file_read(f, p, n > 0x40000000 ? 0x40000000 : (uint32_t)n, &k)) return false;
        if (!k) return px_fail(PLAT_ERR_HANDLE_EOF);
        p += k;
        n -= k;
    }
    return true;
}
bool plat_file_write_all(PlatFile *f, const void *buf, size_t n) {
    const uint8_t *p = buf;
    while (n) {
        uint32_t want = n > 0x40000000 ? 0x40000000 : (uint32_t)n;
        if (!plat_file_write(f, p, want, NULL)) return false;
        p += want;
        n -= want;
    }
    return true;
}

bool plat_file_size(PlatFile *f, uint64_t *size) {
    struct stat st;
    if (!f || fstat(f->fd, &st)) return f ? px_errno() : px_fail(PLAT_ERR_INVALID_HANDLE);
    *size = (uint64_t)st.st_size;
    return true;
}
bool plat_file_seek(PlatFile *f, int64_t offset, PlatSeek from, uint64_t *pos) {
    off_t r = lseek(f->fd, (off_t)offset, from == PLAT_SEEK_SET ? SEEK_SET : from == PLAT_SEEK_CUR ? SEEK_CUR : SEEK_END);
    if (r < 0) return px_errno();
    if (pos) *pos = (uint64_t)r;
    return true;
}
bool plat_file_flush(PlatFile *f) { return fsync(f->fd) == 0 || errno == EINVAL || errno == EROFS || px_errno(); }
bool plat_file_truncate(PlatFile *f) {
    off_t at = lseek(f->fd, 0, SEEK_CUR);
    return (at >= 0 && ftruncate(f->fd, at) == 0) || px_errno();
}

/* The system has no call to set the time when an item was made. */
bool plat_file_set_times(PlatFile *f, uint64_t created, uint64_t accessed, uint64_t written) {
    (void)created;
    struct timespec t[2] = { { 0, UTIME_OMIT }, { 0, UTIME_OMIT } };
    if (accessed) px_timespec(accessed, &t[0]);
    if (written) px_timespec(written, &t[1]);
    int r = futimens(f->fd, t);
    if (r && errno == EBADF && f->path)                      /* opened for the attributes only (O_PATH) */
        r = utimensat(AT_FDCWD, f->path, t, (f->flags & PLAT_OPEN_NO_FOLLOW) ? AT_SYMLINK_NOFOLLOW : 0);
    return r == 0 || px_errno();
}

void plat_file_cancel_io(PlatFile *f) { if (f && f->cancel >= 0) px_signal_set(f->cancel); }

/* True when the path of f is still the open item. */
static bool still_there(PlatFile *f) {
    struct stat a, b;
    return f->path && fstat(f->fd, &a) == 0 && lstat(f->path, &b) == 0 && a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}

bool plat_file_set_attrs(PlatFile *f, uint32_t attrs) {
    struct stat st;
    if (!f || fstat(f->fd, &st)) return px_errno(), false;
    mode_t m = st.st_mode & 07777, now = m;
    if (attrs & PLAT_ATTR_READONLY) m &= (mode_t)~0222;      /* as plat_set_attrs */
    else if (!(m & 0222)) m |= 0200;
    if (m != now && fchmod(f->fd, m)) return px_errno(), false;
    return true;
}

bool plat_file_rename(PlatFile *f, const PlatChar *new_path, bool replace) {
    PxPath to;
    if (!f || !still_there(f)) return px_fail(PLAT_ERR_FILE_NOT_FOUND);
    if (!px_path(&to, new_path)) return false;
    int e = replace ? (rename(f->path, to.s) ? errno : 0) : px_rename_new(f->path, to.s);
    if (!e) {
        char *n = strdup(to.s);
        if (n) { free(f->path); f->path = n; }
    }
    px_path_free(&to);
    return !e || px_fail(px_err_of(e));
}

bool plat_file_delete_on_close(PlatFile *f, bool del) {
    if (del && !still_there(f)) return px_fail(PLAT_ERR_FILE_NOT_FOUND);
    struct stat st;
    if (del && fstat(f->fd, &st) == 0 && S_ISDIR(st.st_mode)) {
        /* the caller expects an error now when the folder has items */
        DIR *d = opendir(f->path);
        int n = 0;
        while (d && n < 3 && readdir(d)) n++;
        if (d) closedir(d);
        if (n > 2) return px_fail(PLAT_ERR_DIR_NOT_EMPTY);
    }
    f->delete_on_close = del;
    return true;
}

bool plat_file_opened_path(PlatFile *f, PlatChar *out, int cap) { return plat_file_final_path(f, out, cap); }

bool plat_file_final_path(PlatFile *f, PlatChar *out, int cap) {
    char buf[PATH_MAX];
#ifdef __linux__
    char link[40];
    snprintf(link, sizeof link, "/proc/self/fd/%d", f->fd);
    ssize_t n = readlink(link, buf, sizeof buf - 1);
    if (n <= 0) return px_errno();
    buf[n] = 0;
    struct stat a, b;
    if (buf[0] != '/' || (fstat(f->fd, &a) == 0 && (lstat(buf, &b) || a.st_ino != b.st_ino))) return px_fail(PLAT_ERR_FILE_NOT_FOUND);
#else
    if (fcntl(f->fd, F_GETPATH, buf)) return px_errno();
#endif
    return px_wide_into(out, cap, buf) > 0;
}

/* ---- identity ---- */

static void fill_info(const PxStat *s, uint64_t volume, PlatFileInfo *out) {
    memset(out, 0, sizeof *out);
    uint64_t id = px_index(s);
    out->volume = volume;
    memcpy(out->id, &id, sizeof id);
    out->links = s->links;
    out->attrs = s->attrs;
    out->reparse_tag = s->tag;
    out->size = s->size;
    out->created = s->created;
    out->accessed = s->accessed;
    out->written = s->written;
}

bool plat_file_info(PlatFile *f, PlatFileInfo *out) {
    PxStat s;
    if (!f) return px_fail(PLAT_ERR_INVALID_HANDLE);
    if (!px_stat_fd(f->fd, &s)) return px_errno();
    if (f->path && leaf_of(f->path)[0] == '.') s.attrs |= PLAT_ATTR_HIDDEN;
    fill_info(&s, px_volume_id(s.dev, NULL, f->fd), out);
    return true;
}
bool plat_path_info(const PlatChar *path, bool no_follow, PlatFileInfo *out) {
    PxPath p;
    PxStat s;
    if (!px_path(&p, path)) return false;
    bool ok = no_follow ? px_stat_at(AT_FDCWD, p.s, false, &s) : px_stat_at(AT_FDCWD, p.s, true, &s);
    if (!ok) px_errno();
    else fill_info(&s, px_volume_id(s.dev, p.s, -1), out);
    px_path_free(&p);
    return ok;
}
bool plat_same_file(const PlatFileInfo *a, const PlatFileInfo *b) { return a->volume == b->volume && !memcmp(a->id, b->id, sizeof a->id); }

/* Linux opens a file by its id only for the administrator. The callers then use the names of the watch. */
bool plat_path_from_id(const PlatChar *on_volume, const uint8_t id[16], PlatChar *out, int cap) {
    (void)on_volume; (void)id; (void)out; (void)cap;
    return px_fail(PLAT_ERR_NOT_SUPPORTED);
}

static uint32_t short_volume(uint64_t v) { return (uint32_t)(v ^ v >> 32); }

bool plat_file_index(PlatFile *f, PlatFileIndex *out) {
    PlatFileInfo i;
    if (!plat_file_info(f, &i)) return false;
    memset(out, 0, sizeof *out);
    out->volume = short_volume(i.volume);
    memcpy(&out->index, i.id, sizeof out->index);
    out->attrs = i.attrs;
    out->size = i.size;
    out->written = i.written;
    return true;
}
bool plat_file_ids_stable(PlatFile *f) {
    struct statvfs v;
    if (!f) return false;
#ifdef __linux__
    struct statfs s;
    /* vfat (MSDOS_SUPER_MAGIC) and exfat */
    if (!fstatfs(f->fd, &s)) return (uint32_t)s.f_type != 0x4d44u && (uint32_t)s.f_type != 0x2011BAB0u;
#endif
    return !fstatvfs(f->fd, &v);
}
bool plat_fileop_index(PlatFile *f, uint64_t *volume, uint64_t *index, uint32_t *attrs) {
    PlatFileIndex i;
    if (!plat_file_index(f, &i)) return false;
    if (volume) *volume = i.volume;
    if (index) *index = i.index;
    if (attrs) *attrs = i.attrs;
    return true;
}
bool plat_file_id128(PlatFile *f, uint64_t *volume, uint8_t id[16]) {
    PlatFileInfo i;
    if (!plat_file_info(f, &i)) return false;
    *volume = i.volume;
    memcpy(id, i.id, 16);
    return true;
}
bool plat_file_attr_tag(PlatFile *f, uint32_t *attrs, uint32_t *tag) {
    PlatFileInfo i;
    if (!plat_file_info(f, &i)) return false;
    if (attrs) *attrs = i.attrs;
    if (tag) *tag = i.reparse_tag;
    return true;
}

/* The browsers of Linux write the address of a download to an extended attribute of the file. */
int plat_zone_id(const PlatChar *path) {
    int zone = -1;
#ifdef __linux__
    PxPath p;
    if (!px_path(&p, path)) return -1;
    if (getxattr(p.s, "user.xdg.origin.url", NULL, 0) > 0) zone = 3;
    px_path_free(&p);
#else
    (void)path;
#endif
    return zone;
}

/* ---- items by path ---- */

bool plat_delete_file(const PlatChar *path) {
    PxPath p;
    if (!px_path(&p, path)) return false;
    bool ok = unlink(p.s) == 0;
    if (!ok) px_errno();
    px_path_free(&p);
    return ok;
}
bool plat_make_private(const PlatChar *path) {
    PxPath p;
    if (!px_path(&p, path)) return false;
    bool ok = chmod(p.s, 0600) == 0;
    if (!ok) px_errno();
    px_path_free(&p);
    return ok;
}
bool plat_make_dir(const PlatChar *path) {
    PxPath p;
    if (!px_path(&p, path)) return false;
    bool ok = mkdir(p.s, 0777) == 0;
    if (!ok) px_fail(errno == ENOENT ? PLAT_ERR_PATH_NOT_FOUND : px_err_of(errno));
    px_path_free(&p);
    return ok;
}
bool plat_remove_dir(const PlatChar *path) {
    PxPath p;
    if (!px_path(&p, path)) return false;
    struct stat st;
    /* A link to a folder: the link goes away, as on Windows. */
    bool ok = rmdir(p.s) == 0 || (errno == ENOTDIR && lstat(p.s, &st) == 0 && S_ISLNK(st.st_mode) && stat(p.s, &st) == 0 &&
                                  S_ISDIR(st.st_mode) && unlink(p.s) == 0);
    if (!ok) px_fail(errno == EEXIST ? PLAT_ERR_DIR_NOT_EMPTY : px_err_of(errno));
    px_path_free(&p);
    return ok;
}

bool plat_move(const PlatChar *from, const PlatChar *to, uint32_t flags) {
    PxPath a, b;
    if (!px_path(&a, from)) return false;
    if (!px_path(&b, to)) { px_path_free(&a); return false; }
    int e = 0;
    if (flags & PLAT_MOVE_REPLACE) e = rename(a.s, b.s) ? errno : 0;
    else e = px_rename_new(a.s, b.s);
    if (e == EXDEV && (flags & PLAT_MOVE_COPY_ALLOWED)) {
        struct stat st;
        if (lstat(a.s, &st)) e = errno;
        else if (S_ISDIR(st.st_mode)) e = EXDEV;               /* only a file goes to another volume, as on Windows */
        else {
            e = px_copy_file(a.s, b.s, (flags & PLAT_MOVE_REPLACE) != 0, NULL, NULL, NULL);
            int fd = e ? -1 : open(b.s, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
            if (fd >= 0) { if (fsync(fd) && errno != EINVAL) e = errno; close(fd); }      /* the copy is on the disk first */
            if (!e && unlink(a.s)) { e = errno; unlink(b.s); }
        }
    }
    if (!e && (flags & PLAT_MOVE_WRITE_THROUGH)) {
        char *cut = strrchr(b.s, '/');
        if (cut) cut[cut == b.s] = 0;
        int d = open(cut ? b.s : ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (d >= 0) { fsync(d); close(d); }
    }
    px_path_free(&a);
    px_path_free(&b);
    return !e || px_fail(e == EXDEV ? 17u : px_err_of(e));     /* 17: ERROR_NOT_SAME_DEVICE */
}

int px_make_dirs(const char *path, mode_t mode) {
    if (mkdir(path, mode) == 0) return 0;
    if (errno != ENOENT) return errno;
    char *up = strdup(path);
    if (!up) return ENOMEM;
    size_t n = strlen(up);
    while (n > 1 && up[n - 1] == '/') up[--n] = 0;
    char *s = strrchr(up, '/');
    int e = ENOENT;
    if (s && s != up) {
        *s = 0;
        e = px_make_dirs(up, mode);
        if (e == EEXIST) e = 0;
        if (!e) e = mkdir(path, mode) ? errno : 0;
    }
    free(up);
    return e;
}
PlatErr plat_make_dirs(const PlatChar *path) {
    PxPath p;
    if (!px_path(&p, path)) return plat_last_error();
    int e = px_make_dirs(p.s, 0777);
    px_path_free(&p);
    return px_err_of(e);
}

/* Another volume is mounted on the open folder fd (st). */
static bool mounted_here(int fd, const struct stat *st) {
#if defined(__linux__) && defined(STATX_ATTR_MOUNT_ROOT)
    struct statx x;
    if (statx(fd, "", AT_EMPTY_PATH | AT_STATX_DONT_SYNC, STATX_TYPE, &x) == 0 && (x.stx_attributes_mask & STATX_ATTR_MOUNT_ROOT))
        return (x.stx_attributes & STATX_ATTR_MOUNT_ROOT) != 0;
#endif
    struct stat up;
    return fstatat(fd, "..", &up, 0) == 0 && up.st_dev != st->st_dev;
}

/* Deletes the item. It goes through no link and into no mounted volume: such a folder stays, with all its files (EBUSY). */
int px_delete_tree(int dirfd, const char *name) {
    struct stat st;
    if (fstatat(dirfd, name, &st, AT_SYMLINK_NOFOLLOW)) return errno;
    if (!S_ISDIR(st.st_mode)) return unlinkat(dirfd, name, 0) ? errno : 0;
    int fd = openat(dirfd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0 && errno == EACCES && fchmodat(dirfd, name, st.st_mode | 0700, 0) == 0)
        fd = openat(dirfd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return errno;
    if (mounted_here(fd, &st)) { close(fd); return EBUSY; }
    if ((st.st_mode & 0300) != 0300) fchmod(fd, st.st_mode | 0700);
    DIR *d = fdopendir(fd);
    if (!d) { int e = errno; close(fd); return e; }
    int first = 0;
    for (struct dirent *e; (e = readdir(d)) != NULL; ) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        int r = px_delete_tree(fd, e->d_name);
        if (r && !first) first = r;
    }
    closedir(d);
    if (unlinkat(dirfd, name, AT_REMOVEDIR) && !first) first = errno;
    return first;
}
void plat_delete_tree_quiet(const PlatChar *path) {
    PxPath p;
    if (!px_path(&p, path)) return;
    if (p.s[0] == '/' && p.s[1]) px_delete_tree(AT_FDCWD, p.s);
    px_path_free(&p);
}

/* The text of an absolute path with no "." and ".." parts and no double "/". */
int plat_full_path(const PlatChar *path, PlatChar *out, int cap) {
    if (!path || !path[0] || cap < 2) { px_fail(PLAT_ERR_INVALID_NAME); return 0; }
    int n = 0;
    if (path[0] != L'/') {
        n = plat_current_dir(out, cap);
        if (!n) return 0;
        if (n == 1) n = 0;
    }
    const wchar_t *p = path;
    bool slash = path[wcslen(path) - 1] == L'/';
    while (*p) {
        while (*p == L'/') p++;
        size_t k = wcscspn(p, L"/");
        if (!k) break;
        if (k == 1 && p[0] == L'.') {}
        else if (k == 2 && p[0] == L'.' && p[1] == L'.') { while (n > 0 && out[--n] != L'/') {} }
        else {
            if ((size_t)n + k + 2 > (size_t)cap) { px_fail(PLAT_ERR_INSUFFICIENT_BUFFER); return 0; }
            out[n++] = L'/';
            wmemcpy(out + n, p, k);
            n += (int)k;
        }
        p += k;
    }
    if (!n) out[n++] = L'/';
    else if (slash && n + 1 < cap) out[n++] = L'/';
    out[n] = 0;
    return n;
}

int plat_current_dir(PlatChar *out, int cap) {
    char buf[PATH_MAX];
    if (!getcwd(buf, sizeof buf)) { px_errno(); return 0; }
    return px_wide_into(out, cap, buf);
}

/* ---- folder listing ---- */

struct PlatDir {
    DIR *d;
    char *pattern;                    /* the last part of the path with PLAT_DIR_PATTERN, else NULL */
    PlatChar name[NAME_MAX + 2];
};

/* A pattern has only * and ?. For fnmatch a "[" starts a list of characters, so each one becomes "[[]". */
static char *pattern_of(const char *s) {
    char *out = malloc(strlen(s) * 3 + 1), *o = out;
    for (; out && *s; s++) { if (*s == '[') { memcpy(o, "[[]", 3); o += 3; } else *o++ = *s; }
    if (out) *o = 0;
    return out;
}

PlatDir *plat_dir_open(const PlatChar *path, uint32_t flags) {
    PxPath p;
    if (!px_path(&p, path)) return NULL;
    PlatDir *d = calloc(1, sizeof *d);
    if (!d) { px_path_free(&p); px_fail(PLAT_ERR_NOT_ENOUGH_MEMORY); return NULL; }
    const char *dir = p.s;
    if (flags & PLAT_DIR_PATTERN) {
        char *s = strrchr(p.s, '/');
        d->pattern = pattern_of(s ? s + 1 : p.s);
        if (!d->pattern) { px_path_free(&p); free(d); px_fail(PLAT_ERR_NOT_ENOUGH_MEMORY); return NULL; }
        if (s) s[s == p.s] = 0;       /* "/x" is in "/" */
        else dir = ".";
        if (!strcmp(d->pattern, "*.*")) d->pattern[1] = 0;
    }
    int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    d->d = fd >= 0 ? fdopendir(fd) : NULL;
    if (!d->d) {
        px_fail(errno == ENOTDIR ? PLAT_ERR_DIRECTORY : errno == ENOENT ? PLAT_ERR_PATH_NOT_FOUND : px_err_of(errno));
        if (fd >= 0) close(fd);
        free(d->pattern);
        free(d);
        d = NULL;
    }
    px_path_free(&p);
    return d;
}

/* The facts of one name in a folder. An item that went away between the two calls is left out. */
static bool entry_stat(DIR *d, const char *name, PxStat *s) {
    if (px_stat_at(dirfd(d), name, false, s)) return true;
    return false;
}

bool plat_dir_next(PlatDir *d, PlatDirEntry *out) {
    for (;;) {
        errno = 0;
        struct dirent *e = readdir(d->d);
        if (!e) return errno ? px_errno() : px_fail(PLAT_ERR_NO_MORE_FILES);
        if (d->pattern && fnmatch(d->pattern, e->d_name, FNM_NOESCAPE)) continue;
        PxStat s;
        if (!entry_stat(d->d, e->d_name, &s)) continue;
        int n = plat_utf8_to_utf16(e->d_name, -1, d->name, NAME_MAX + 1);
        if (n <= 0) continue;
        d->name[n] = 0;
        *out = (PlatDirEntry){ .name = d->name, .short_name = L"", .attrs = s.attrs, .reparse_tag = s.tag, .size = s.size,
                               .created = s.created, .accessed = s.accessed, .written = s.written };
        return true;
    }
}
void plat_dir_close(PlatDir *d) {
    if (!d) return;
    closedir(d->d);
    free(d->pattern);
    free(d);
}

/* One record in the buffer of plat_dir_read_ids: this head, then the name. next is 0 for the last one. */
typedef struct IdHead { uint32_t next, attrs; uint64_t size, written, id; int32_t len; uint32_t tag; } IdHead;

bool plat_dir_read_ids(PlatFile *f, void *buf, uint32_t size, bool restart) {
    if (!f) return px_fail(PLAT_ERR_INVALID_HANDLE);
    DIR *d = f->dir;
    if (!d) {
        int fd = openat(f->fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        d = fd >= 0 ? fdopendir(fd) : NULL;
        if (!d) { px_errno(); if (fd >= 0) close(fd); return false; }
        f->dir = d;
    } else if (restart) rewinddir(d);
    char *at = buf, *end = at + size;
    IdHead *last = NULL;
    for (;;) {
        /* a record needs less than this, so the next name always fits */
        if (at + sizeof(IdHead) + (NAME_MAX + 2) * sizeof(wchar_t) > end) break;
        errno = 0;
        struct dirent *e = readdir(d);
        if (!e) {
            if (errno && !last) return px_errno();
            break;
        }
        PxStat s;
        if (!entry_stat(d, e->d_name, &s)) continue;
        IdHead *h = (IdHead *)(void *)at;
        int n = plat_utf8_to_utf16(e->d_name, -1, (wchar_t *)(void *)(at + sizeof *h), NAME_MAX + 1);
        *h = (IdHead){ 0, s.attrs, s.size, s.written, px_index(&s), n, s.tag };
        if (last) last->next = (uint32_t)(at - (char *)last);
        last = h;
        at += (sizeof *h + (size_t)n * sizeof(wchar_t) + 7) & ~(size_t)7;
    }
    return last || px_fail(size < sizeof(IdHead) + (NAME_MAX + 2) * sizeof(wchar_t) ? PLAT_ERR_INSUFFICIENT_BUFFER : PLAT_ERR_NO_MORE_FILES);
}

bool plat_dir_next_id(const void *buf, size_t *pos, PlatDirIdEntry *out) {
    if (*pos == SIZE_MAX) return false;
    const IdHead *h = (const IdHead *)(const void *)((const char *)buf + *pos);
    *out = (PlatDirIdEntry){ (const wchar_t *)(const void *)(h + 1), h->len, h->attrs, h->size, h->written, h->id, h->tag };
    *pos = h->next ? *pos + h->next : SIZE_MAX;
    return true;
}

/* ---- volumes ---- */

bool plat_disk_space(const PlatChar *path, uint64_t *avail, uint64_t *total, uint64_t *free_bytes) {
    PxPath p;
    struct statvfs v;
    if (!px_path(&p, path)) return false;
    bool ok = statvfs(p.s, &v) == 0;
    if (!ok) px_errno();
    px_path_free(&p);
    if (!ok) return false;
    if (avail) *avail = (uint64_t)v.f_bavail * v.f_frsize;
    if (total) *total = (uint64_t)v.f_blocks * v.f_frsize;
    if (free_bytes) *free_bytes = (uint64_t)v.f_bfree * v.f_frsize;
    return true;
}
uint32_t plat_drive_mask(void) { return 0; }
uint32_t plat_quiet_errors_begin(void) { return 0; }
void plat_quiet_errors_end(uint32_t earlier) { (void)earlier; }
void plat_quiet_all_errors(void) {}
