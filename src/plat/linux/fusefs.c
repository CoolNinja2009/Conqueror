/* fusefs.c: the mount of the file systems of Conqueror. See fusefs.h. */
#include "fusefs.h"

#include <sys/socket.h>
#include <sys/sysmacros.h>
#include <sys/uio.h>
#include <sys/wait.h>

extern char **environ;

void fuse_to_attr(const struct stat *s, struct fuse_attr *a) {
    memset(a, 0, sizeof *a);
    a->ino = s->st_ino;
    a->size = (uint64_t)s->st_size;
    a->blocks = (uint64_t)s->st_blocks;
    a->atime = (uint64_t)s->st_atim.tv_sec;  a->atimensec = (uint32_t)s->st_atim.tv_nsec;
    a->mtime = (uint64_t)s->st_mtim.tv_sec;  a->mtimensec = (uint32_t)s->st_mtim.tv_nsec;
    a->ctime = (uint64_t)s->st_ctim.tv_sec;  a->ctimensec = (uint32_t)s->st_ctim.tv_nsec;
    a->mode = s->st_mode;
    a->nlink = (uint32_t)s->st_nlink;
    a->uid = s->st_uid;
    a->gid = s->st_gid;
    a->rdev = (minor(s->st_rdev) & 0xFF) | major(s->st_rdev) << 8 | (minor(s->st_rdev) & ~0xFFu) << 12;
    a->blksize = (uint32_t)s->st_blksize;
}

bool fuse_program(char *out, int cap) { return px_find_program("fusermount3", out, cap) || px_find_program("fusermount", out, cap); }

bool fuse_unmount(const char *path) {
    char exe[PATH_MAX];
    if (!fuse_program(exe, sizeof exe)) return false;
    char *argv[] = { exe, (char *)(uintptr_t)"-u", (char *)(uintptr_t)"-z", (char *)(uintptr_t)"-q", (char *)(uintptr_t)"--",
                     (char *)(uintptr_t)path, NULL };
    return px_run(argv, NULL, 20000) == 0;
}

bool fuse_is_dead(const char *path) { struct stat st; return stat(path, &st) && (errno == ENOTCONN || errno == ECONNABORTED); }

static int take_fd(int sock) {
    char c, control[CMSG_SPACE(sizeof(int))];
    struct iovec v = { &c, 1 };
    struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1, .msg_control = control, .msg_controllen = sizeof control };
    ssize_t n;
    do n = recvmsg(sock, &m, MSG_CMSG_CLOEXEC); while (n < 0 && errno == EINTR);
    const struct cmsghdr *h = n > 0 ? CMSG_FIRSTHDR(&m) : NULL;
    int fd = -1;
    if (h && h->cmsg_type == SCM_RIGHTS) memcpy(&fd, CMSG_DATA(h), sizeof fd);
    return fd;
}

int fuse_mount(const char *exe, const char *path, bool watch, int *dev, int *comm) {
    int s[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, s)) return errno;
    char env[40], options[128];
    snprintf(env, sizeof env, "_FUSE_COMMFD=%d", s[0]);
    /* "none": desktops then do not show the folder as a drive */
    snprintf(options, sizeof options, "fsname=none,subtype=conqueror,default_permissions%s", watch ? ",auto_unmount" : "");
    size_t n = 0;
    while (environ[n]) n++;
    char **e = malloc((n + 2) * sizeof *e);
    if (!e) { close(s[0]); close(s[1]); return ENOMEM; }
    memcpy(e, environ, n * sizeof *e);
    e[n] = env;
    e[n + 1] = NULL;
    char *argv[] = { (char *)(uintptr_t)exe, (char *)(uintptr_t)"-o", options, (char *)(uintptr_t)"--", (char *)(uintptr_t)path, NULL };
    PxSpawn sp = { .argv = argv, .envp = e, .in = -1, .out = -1, .err = -1, .keep = { s[0], -1, -1, -1 }, .tty = -1 };
    pid_t pid = px_spawn(&sp);
    int err = pid < 0 ? errno : 0;
    free(e);
    close(s[0]);
    if (!err) {
        *dev = take_fd(s[1]);
        if (*dev < 0) err = EPERM;
        if (watch && !err) px_forget(pid);
        else while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
    }
    if (!err && watch) *comm = s[1];
    else close(s[1]);
    return err;
}
