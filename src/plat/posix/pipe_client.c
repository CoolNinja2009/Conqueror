/* pipe_client.c: local sockets for the helpers and the players (plat_pipe_client.h, plat_player_ipc.h). A name is the path
 * of a socket in the runtime folder of the user, which no other user can open. */
#include "posix.h"

#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>

#include "../plat_pipe_client.h"
#include "../plat_player_ipc.h"

bool plat_pipe_name(const PlatChar *leaf, PlatChar *out, int cap) {
    char dir[PATH_MAX], path[PATH_MAX], *l = px_u8(leaf);
    bool ok = l && !strchr(l, '/') && px_runtime_dir(dir, sizeof dir);
    if (ok) ok = snprintf(path, sizeof path, "%s/%s", dir, l) < (int)sizeof ((struct sockaddr_un *)0)->sun_path - 5 || px_fail(PLAT_ERR_FILENAME_EXCED_RANGE);
    if (ok) ok = px_wide_into(out, cap, path) > 0;
    free(l);
    return ok;
}

static bool address(const PlatChar *name, struct sockaddr_un *a) {
    char *n = px_u8(name);
    memset(a, 0, sizeof *a);
    a->sun_family = AF_UNIX;
    bool ok = n && n[0] == '/' && strlen(n) < sizeof a->sun_path;
    if (ok) strcpy(a->sun_path, n);
    free(n);
    return ok || px_fail(PLAT_ERR_INVALID_NAME);
}

static int new_socket(void) {
#ifdef __linux__
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
#else
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd >= 0) fcntl(fd, F_SETFD, FD_CLOEXEC);
#endif
    if (fd < 0) px_errno();
    return fd;
}

/* The user and the process at the other end. */
static bool peer(int fd, uid_t *uid, pid_t *pid) {
#ifdef __linux__
    struct ucred who;
    socklen_t n = sizeof who;
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &who, &n)) return px_errno();
    *uid = who.uid;
    *pid = who.pid;
    return true;
#else
    gid_t g;
    socklen_t n = sizeof *pid;
    return getpeereid(fd, uid, &g) == 0 && getsockopt(fd, 0 /* SOL_LOCAL */, 2 /* LOCAL_PEERPID */, pid, &n) == 0;
#endif
}

/* The end of a wait: 1 ready, 0 time over, -1 cancelled or failed. */
static int wait_for(int fd, short what, int cancel, uint32_t ms) {
    uint64_t end = plat_ticks_ms() + ms;
    for (;;) {
        struct pollfd p[2] = { { fd, what, 0 }, { cancel, POLLIN, 0 } };
        int left = ms == PLAT_FOREVER ? -1 : (int)(end > plat_ticks_ms() ? end - plat_ticks_ms() : 0);
        int n = poll(p, cancel >= 0 ? 2 : 1, left);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return n;
        if (cancel >= 0 && p[1].revents) return -1;
        return 1;
    }
}

/* ---- the client and the server ---- */

struct PlatPipeClient { int fd, listener, cancel; char *path; };

bool plat_service_installed(const PlatChar *name) { (void)name; return false; }

static PlatPipeClient *client_new(void) {
    PlatPipeClient *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    c->fd = c->listener = -1;
    c->cancel = px_signal_new();
    if (c->cancel < 0) { free(c); return NULL; }
    return c;
}

PlatPipeClient *plat_pipe_client_open(const PlatChar *name, uint32_t wait_ms, bool allow_me, uint32_t *err) {
    struct sockaddr_un a;
    uint64_t end = plat_ticks_ms() + wait_ms;
    uint32_t e = 0;
    PlatPipeClient *c = NULL;
    int fd = address(name, &a) ? new_socket() : -1;
    if (fd < 0) e = plat_last_error();
    while (!e && connect(fd, (struct sockaddr *)&a, sizeof a)) {
        if (errno == EINTR) continue;
        if (errno == EAGAIN && plat_ticks_ms() < end) { plat_sleep(5); continue; }
        e = errno == ECONNREFUSED ? PLAT_ERR_FILE_NOT_FOUND : errno == EAGAIN ? PLAT_ERR_PIPE_BUSY : px_err_of(errno);
    }
    if (!e) {
        uid_t uid;
        pid_t pid;
        if (!peer(fd, &uid, &pid) || (uid != 0 && !(allow_me && uid == getuid()))) e = PLAT_ERR_ACCESS_DENIED;
        else if (!(c = client_new())) e = PLAT_ERR_NOT_ENOUGH_MEMORY;
    }
    if (e) { if (fd >= 0) close(fd); px_fail(e); }
    else c->fd = fd;
    if (err) *err = e;
    return c;
}

PlatPipeClient *plat_pipe_server_new(const PlatChar *name) {
    struct sockaddr_un a;
    if (!address(name, &a)) return NULL;
    int fd = new_socket();
    if (fd < 0) return NULL;
    /* a name that is left from a program that ended is free */
    int probe = new_socket();
    bool used = probe >= 0 && connect(probe, (struct sockaddr *)&a, sizeof a) == 0;
    if (probe >= 0) close(probe);
    PlatPipeClient *c = NULL;
    if (used) px_fail(PLAT_ERR_ACCESS_DENIED);
    else {
        unlink(a.sun_path);
        if (bind(fd, (struct sockaddr *)&a, sizeof a) || chmod(a.sun_path, 0600) || listen(fd, 1)) px_errno();
        else c = client_new();
    }
    if (!c) { close(fd); return NULL; }
    c->listener = fd;
    c->path = strdup(a.sun_path);
    return c;
}
bool plat_pipe_server_accept(PlatPipeClient *c, uint32_t ms) {
    if (!c || c->listener < 0 || wait_for(c->listener, POLLIN, c->cancel, ms) <= 0) return false;
    c->fd = accept(c->listener, NULL, NULL);
    if (c->fd < 0) return px_errno();
    fcntl(c->fd, F_SETFD, FD_CLOEXEC);
    close(c->listener);
    c->listener = -1;
    if (c->path) unlink(c->path);
    uid_t uid;
    pid_t pid;
    if (peer(c->fd, &uid, &pid) && uid == getuid()) return true;
    close(c->fd);
    c->fd = -1;
    return px_fail(PLAT_ERR_ACCESS_DENIED);
}

void plat_pipe_client_close(PlatPipeClient *c) {
    if (!c) return;
    if (c->fd >= 0) close(c->fd);
    if (c->listener >= 0) { close(c->listener); if (c->path) unlink(c->path); }
    px_signal_close(c->cancel);
    free(c->path);
    free(c);
}

bool plat_pipe_client_io(PlatPipeClient *c, void *data, uint32_t n, bool write, bool *broken) {
    char *p = data;
    if (*broken) return false;
    while (n) {
        if (c->fd < 0 || wait_for(c->fd, write ? POLLOUT : POLLIN, c->cancel, PLAT_FOREVER) <= 0) break;
        ssize_t k = write ? send(c->fd, p, n, MSG_DONTWAIT
#ifdef MSG_NOSIGNAL
                                 | MSG_NOSIGNAL
#endif
                                 ) : recv(c->fd, p, n, MSG_DONTWAIT);
        if (k < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (k <= 0) break;
        p += k;
        n -= (uint32_t)k;
    }
    if (n) *broken = true;
    return !n;
}
void plat_pipe_client_cancel(PlatPipeClient *c) { if (c) px_signal_set(c->cancel); }
bool plat_pipe_client_cancelled(PlatPipeClient *c) {
    struct pollfd p = { c ? c->cancel : -1, POLLIN, 0 };
    return c && poll(&p, 1, 0) > 0;
}
bool plat_pipe_client_server_pid(PlatPipeClient *c, uint32_t *pid) {
    uid_t uid;
    pid_t p;
    if (!c || c->fd < 0 || !peer(c->fd, &uid, &p)) return false;
    *pid = (uint32_t)p;
    return true;
}
bool plat_pipe_client_idle(PlatPipeClient *c) {
    struct pollfd p = { c ? c->fd : -1, POLLIN, 0 };
    return c && c->fd >= 0 && poll(&p, 1, 0) == 0;
}

/* ---- the socket of a player ---- */

bool plat_player_pipe_server(PlatFile *f, uint32_t *pid) {
    uid_t uid;
    pid_t p;
    if (!f || !peer(f->fd, &uid, &p) || uid != getuid()) return false;
    *pid = (uint32_t)p;
    return true;
}
void plat_player_pipe_wait(const PlatChar *name, uint32_t ms) { (void)name; plat_sleep(ms < 20 ? ms : 20); }
bool plat_player_pipe_write(PlatFile *f, PlatEvent *io, const void *data, uint32_t n) {
    const char *p = data;
    (void)io;
    while (n) {
        if (wait_for(f->fd, POLLOUT, -1, PLAT_FOREVER) <= 0) return false;
        ssize_t k = write(f->fd, p, n);
        if (k < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (k <= 0) return px_errno();
        p += k;
        n -= (uint32_t)k;
    }
    return true;
}
int plat_player_pipe_read(PlatFile *f, PlatEvent *io, PlatEvent *stop, void *buf, uint32_t cap) {
    (void)io;
    for (;;) {
        int w = wait_for(f->fd, POLLIN, stop ? ((PxWait *)(void *)stop)->fd : -1, PLAT_FOREVER);
        if (w <= 0) return -1;
        ssize_t n = read(f->fd, buf, cap);
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        return n > 0 ? (int)n : 0;
    }
}
/* A player gets the signal for an ordinary end: mpv then saves its state and leaves. */
void plat_player_close_windows(uint32_t pid) { if (pid > 1) kill((pid_t)pid, SIGTERM); }
bool plat_player_is_program(const PlatChar *path) {
    char *p = px_u8(path);
    struct stat st;
    bool ok = p && stat(p, &st) == 0 && S_ISREG(st.st_mode) && access(p, X_OK) == 0;
    free(p);
    return ok;
}
