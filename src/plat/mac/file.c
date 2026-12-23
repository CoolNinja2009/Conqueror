/* UTF-8 paths and native file identity on macOS. */
#include "../plat_file.h"
#include "../plat_time.h"
#include "../plat_sync.h"
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/attr.h>
#include <sys/stat.h>
#include <sys/mount.h>
#include <stdio.h>
#include <sys/vnode.h>
#include <unistd.h>

static _Thread_local PlatErr last;
uint32_t plat_process_id(void) { return (uint32_t)getpid(); }
PlatErr plat_last_error(void) { return last; }
void plat_set_last_error(PlatErr err) { last = err; }

static bool fail(int e) {
    switch (e) {
    case ENOENT: last = PLAT_ERR_FILE_NOT_FOUND; break;
    case ENOTDIR: last = PLAT_ERR_PATH_NOT_FOUND; break;
    case EACCES: case EPERM: last = PLAT_ERR_ACCESS_DENIED; break;
    case EEXIST: last = PLAT_ERR_ALREADY_EXISTS; break;
    case EINVAL: last = PLAT_ERR_INVALID_PARAMETER; break;
    case EBADF: last = PLAT_ERR_INVALID_HANDLE; break;
    case ENAMETOOLONG: last = PLAT_ERR_INSUFFICIENT_BUFFER; break;
    case ENOMEM: last = PLAT_ERR_NOT_ENOUGH_MEMORY; break;
    case EROFS: last = PLAT_ERR_WRITE_PROTECT; break;
    case ENOSPC: last = PLAT_ERR_DISK_FULL; break;
    case ELOOP: last = PLAT_ERR_CIRCULAR_DEPENDENCY; break;
    case ENOTSUP: last = PLAT_ERR_NOT_SUPPORTED; break;
    default: last = PLAT_ERR_GEN_FAILURE;
    }
    return false;
}

static uint64_t stamp(struct timespec t) {
    if (t.tv_sec < -11644473600LL) return 0;
    return (uint64_t)(t.tv_sec + 11644473600LL) * PLAT_FILETIME_PER_SECOND + t.tv_nsec / 100;
}
static uint32_t attrs(const char *name, bool dir, bool link, uint32_t flags) {
    uint32_t a = dir ? PLAT_ATTR_DIRECTORY : 0;
    if (link) a |= PLAT_ATTR_REPARSE_POINT;
    if ((flags & UF_HIDDEN) || (name[0] == '.' && strcmp(name,".") && strcmp(name,"..")))
        a |= PLAT_ATTR_HIDDEN;
    if (flags & (UF_IMMUTABLE | SF_IMMUTABLE)) a |= PLAT_ATTR_READONLY;
    return a ? a : PLAT_ATTR_NORMAL;
}

static bool info(const char *path, struct stat s, PlatFileInfo *out) {
    const char *base = strrchr(path, '/');
    *out = (PlatFileInfo){ .volume = (uint32_t)s.st_dev, .links = s.st_nlink,
        .attrs = attrs(base ? base+1 : path, S_ISDIR(s.st_mode), S_ISLNK(s.st_mode), s.st_flags),
        .reparse_tag = S_ISLNK(s.st_mode) ? PLAT_REPARSE_SYMLINK : 0,
        .size = S_ISDIR(s.st_mode) ? 0 : (uint64_t)s.st_size,
        .created = stamp(s.st_birthtimespec), .accessed = stamp(s.st_atimespec), .written = stamp(s.st_mtimespec) };
    memcpy(out->id, &s.st_ino, sizeof s.st_ino);
    return true;
}
bool plat_path_info(const char *path, bool no_follow, PlatFileInfo *out) {
    struct stat s;
    if ((no_follow ? lstat(path, &s) : stat(path, &s)) < 0) return fail(errno);
    return info(path, s, out);
}
bool plat_same_file(const PlatFileInfo *a, const PlatFileInfo *b) {
    return a->volume == b->volume && !memcmp(a->id, b->id, sizeof a->id);
}
bool plat_stat(const char *path, PlatStat *out) {
    PlatFileInfo i;
    if (!plat_path_info(path, true, &i)) return false;
    *out = (PlatStat){ i.attrs, i.size, i.created, i.accessed, i.written };
    return true;
}
uint32_t plat_attrs(const char *path) {
    PlatStat s;
    return plat_stat(path, &s) ? s.attrs : PLAT_ATTR_INVALID;
}
uint64_t plat_file_disk_size(const char *path, uint64_t size) {
    struct stat st;
    return !lstat(path, &st) && (uint64_t)st.st_blocks * 512 < size ? (uint64_t)st.st_blocks * 512 : size;
}
bool plat_make_dir(const char *path) { return mkdir(path, 0777) == 0 || fail(errno); }
bool plat_remove_dir(const char *path) { return rmdir(path) == 0 || fail(errno); }
bool plat_delete_file(const char *path) { return unlink(path) == 0 || fail(errno); }

struct PlatFile { int fd; };
PlatFile *plat_file_open(const char *path, uint32_t flags) {
    if (flags & (PLAT_OPEN_DELETE_ON_CLOSE | PLAT_OPEN_ASYNC | PLAT_NEW_HIDDEN)) {
        fail(ENOTSUP);
        return NULL;
    }
    int mode = (flags & PLAT_OPEN_WRITE) ? ((flags & PLAT_OPEN_READ) ? O_RDWR : O_WRONLY) : O_RDONLY;
    if (!(flags & PLAT_OPEN_INHERIT)) mode |= O_CLOEXEC;
    if (flags & PLAT_OPEN_NO_FOLLOW)
        mode |= (flags & (PLAT_OPEN_READ | PLAT_OPEN_WRITE)) ? O_NOFOLLOW : O_SYMLINK;
    if (flags & PLAT_CREATE_NEW) mode |= O_CREAT | O_EXCL;
    else if (flags & PLAT_CREATE_ALWAYS) mode |= O_CREAT | O_TRUNC;
    else if (flags & PLAT_OPEN_ALWAYS) mode |= O_CREAT;
    if (flags & PLAT_OPEN_WRITE_THROUGH) mode |= O_SYNC;
    PlatFile *f = malloc(sizeof *f);
    if (!f) { fail(ENOMEM); return NULL; }
    f->fd = open(path, mode, 0666);
    if (f->fd < 0) {
        fail(errno);
        free(f);
        return NULL;
    }
    return f;
}
void plat_file_close(PlatFile *f) {
    if (f) { close(f->fd); free(f); }
}
bool plat_file_final_path(PlatFile *f, char *out, int cap) {
    char buf[PATH_MAX];
    if (fcntl(f->fd, F_GETPATH, buf) < 0) return fail(errno);
    if (cap <= 0 || strlen(buf) >= (size_t)cap) return fail(ENAMETOOLONG);
    strcpy(out, buf);
    return true;
}
bool plat_file_info(PlatFile *f, PlatFileInfo *out) {
    struct stat s;
    char path[PATH_MAX];
    if (fstat(f->fd, &s) < 0) return fail(errno);
    if (fcntl(f->fd, F_GETPATH, path) < 0) path[0] = 0;
    return info(path, s, out);
}
bool plat_file_read(PlatFile *f, void *buf, uint32_t n, uint32_t *got) {
    ssize_t r;
    do r = read(f->fd, buf, n); while (r < 0 && errno == EINTR);
    if (got) *got = r > 0 ? (uint32_t)r : 0;
    return r >= 0 || fail(errno);
}
bool plat_file_write(PlatFile *f, const void *buf, uint32_t n, uint32_t *put) {
    ssize_t r;
    do r = write(f->fd, buf, n); while (r < 0 && errno == EINTR);
    if (put) *put = r > 0 ? (uint32_t)r : 0;
    return r >= 0 || fail(errno);
}
bool plat_file_read_at(PlatFile *f, uint64_t offset, void *buf, uint32_t n, uint32_t *got) {
    ssize_t r;
    do r = pread(f->fd, buf, n, (off_t)offset); while (r < 0 && errno == EINTR);
    if (got) *got = r > 0 ? (uint32_t)r : 0;
    return r >= 0 || fail(errno);
}
bool plat_file_read_all(PlatFile *f, void *buf, size_t n) {
    unsigned char *p = buf;
    while (n) {
        uint32_t got;
        if (!plat_file_read(f, p, n > INT_MAX ? INT_MAX : (uint32_t)n, &got)) return false;
        if (!got) { last = PLAT_ERR_HANDLE_EOF; return false; }
        p += got;
        n -= got;
    }
    return true;
}
bool plat_file_write_all(PlatFile *f, const void *buf, size_t n) {
    const unsigned char *p = buf;
    while (n) {
        uint32_t put;
        if (!plat_file_write(f, p, n > INT_MAX ? INT_MAX : (uint32_t)n, &put)) return false;
        if (!put) { last = PLAT_ERR_WRITE_FAULT; return false; }
        p += put;
        n -= put;
    }
    return true;
}
bool plat_file_size(PlatFile *f, uint64_t *size) {
    struct stat s;
    if (fstat(f->fd, &s) < 0) return fail(errno);
    *size = s.st_size;
    return true;
}
bool plat_file_seek(PlatFile *f, int64_t offset, PlatSeek from, uint64_t *pos) {
    off_t r = lseek(f->fd, offset, from == PLAT_SEEK_SET ? SEEK_SET : from == PLAT_SEEK_CUR ? SEEK_CUR : SEEK_END);
    if (r < 0) return fail(errno);
    if (pos) *pos = r;
    return true;
}
bool plat_file_flush(PlatFile *f) { return fsync(f->fd) == 0 || fail(errno); }
bool plat_file_truncate(PlatFile *f) {
    off_t pos = lseek(f->fd, 0, SEEK_CUR);
    return (pos >= 0 && !ftruncate(f->fd, pos)) || fail(errno);
}
bool plat_move(const char *from, const char *to, uint32_t flags) {
    return !renamex_np(from, to, flags & PLAT_MOVE_REPLACE ? 0 : RENAME_EXCL) || fail(errno);
}
bool plat_disk_space(const char *path, uint64_t *avail, uint64_t *total, uint64_t *free_bytes) {
    struct statfs v;
    if (statfs(path, &v)) return fail(errno);
    if (avail) *avail = v.f_bavail * v.f_bsize;
    if (total) *total = v.f_blocks * v.f_bsize;
    if (free_bytes) *free_bytes = v.f_bfree * v.f_bsize;
    return true;
}
bool plat_volume_root(const char *path, char *out, int cap) {
    struct statfs v;
    if (statfs(path, &v)) return fail(errno);
    if (cap <= 0 || strlen(v.f_mntonname) >= (size_t)cap) return fail(ENAMETOOLONG);
    strcpy(out, v.f_mntonname);
    return true;
}
int plat_current_dir(char *out, int cap) {
    if (cap > 0 && getcwd(out, (size_t)cap)) return (int)strlen(out);
    fail(cap <= 0 ? EINVAL : errno);
    return 0;
}

struct PlatDir {
    int fd, remaining;
    size_t offset;
    unsigned char data[65536];
};

PlatDir *plat_dir_open(const char *path, uint32_t flags) {
    if (flags & PLAT_DIR_PATTERN) { fail(ENOTSUP); return NULL; }
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) { fail(errno); return NULL; }
    PlatDir *d = calloc(1, sizeof *d);
    if (!d) { close(fd); fail(ENOMEM); return NULL; }
    d->fd = fd;
    return d;
}
void plat_dir_close(PlatDir *d) {
    if (d) { close(d->fd); free(d); }
}

/* The kernel packs attributes on four-byte boundaries in bitmap order. */
#pragma pack(push, 4)
typedef struct Record {
    uint32_t length;
    attribute_set_t returned;
    attrreference_t name;
    fsobj_type_t type;
    struct timespec created, modified, accessed;
    uint32_t flags;
    off_t size;
} Record;
#pragma pack(pop)

bool plat_dir_next(PlatDir *d, PlatDirEntry *out) {
    if (!d->remaining) {
        struct attrlist list = { .bitmapcount = ATTR_BIT_MAP_COUNT,
            .commonattr = ATTR_CMN_RETURNED_ATTRS | ATTR_CMN_NAME | ATTR_CMN_OBJTYPE |
                ATTR_CMN_CRTIME | ATTR_CMN_MODTIME | ATTR_CMN_ACCTIME | ATTR_CMN_FLAGS,
            .fileattr = ATTR_FILE_DATALENGTH };
        int n = getattrlistbulk(d->fd, &list, d->data, sizeof d->data, FSOPT_PACK_INVAL_ATTRS);
        if (n < 0) return fail(errno);
        if (!n) { last = PLAT_ERR_NO_MORE_FILES; return false; }
        d->remaining = n;
        d->offset = 0;
    }
    Record r;
    size_t left = sizeof d->data - d->offset;
    const unsigned char *p = d->data + d->offset;
    if (left < sizeof r) return fail(EIO);
    memcpy(&r, p, sizeof r);
    size_t start = offsetof(Record, name) + (int64_t)r.name.attr_dataoffset;
    if (r.length < sizeof r || r.length > left || start >= r.length ||
        !r.name.attr_length || r.name.attr_length > r.length-start ||
        p[start+r.name.attr_length-1] || !(r.returned.commonattr & ATTR_CMN_NAME) ||
        !(r.returned.commonattr & ATTR_CMN_OBJTYPE)) return fail(EIO);
    const char *name = (const char *)p + start;
    *out = (PlatDirEntry){ .name = name, .short_name = "",
        .attrs = attrs(name, r.type == VDIR, r.type == VLNK, r.flags),
        .reparse_tag = r.type == VLNK ? PLAT_REPARSE_SYMLINK : 0,
        .size = (r.returned.fileattr & ATTR_FILE_DATALENGTH) ? r.size : 0,
        .created = (r.returned.commonattr & ATTR_CMN_CRTIME) ? stamp(r.created) : 0,
        .written = (r.returned.commonattr & ATTR_CMN_MODTIME) ? stamp(r.modified) : 0,
        .accessed = (r.returned.commonattr & ATTR_CMN_ACCTIME) ? stamp(r.accessed) : 0 };
    d->offset += r.length;
    d->remaining--;
    return true;
}
