/* safety.c: the programs that use a file, elevation with pkexec and its pipes (plat_safety.h). Linux has no system
 * snapshots that a user can list and no cloud pin state, so those functions find nothing. */
#include "linux.h"

#include <dirent.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <sys/wait.h>

#include "../plat_launch.h"
#include "../plat_safety.h"

/* ---- the programs that use a file ---- */

static ssize_t read_file(const char *path, char *b, size_t cap) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n = read(fd, b, cap - 1);
    close(fd);
    b[n > 0 ? n : 0] = 0;
    return n;
}

/* The start of a process, in ticks after the start of the system. 0: no such process. */
static uint64_t started_at(uint32_t pid) {
    char f[64], b[1024];
    snprintf(f, sizeof f, "/proc/%u/stat", pid);
    if (read_file(f, b, sizeof b) <= 0) return 0;
    char *s = strrchr(b, ')');
    unsigned long long t = 0;
    if (s) sscanf(s + 1, " %*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %*u %*u %*d %*d %*d %*d %*d %*d %llu", &t);
    return t;
}

typedef struct Target { char path[PATH_MAX]; size_t n; bool dir; } Target;

static bool uses(const char *link, const Target *t, int n) {
    for (int i = 0; i < n; i++) {
        if (strncmp(link, t[i].path, t[i].n)) continue;
        if (!link[t[i].n] || (t[i].dir && link[t[i].n] == '/')) return true;
        if (!strcmp(link + t[i].n, " (deleted)")) return true;
    }
    return false;
}

static bool process_uses(const char *pid, const Target *t, int n) {
    char p[300], link[PATH_MAX];
    static const char *const one[] = { "cwd", "exe", "root" };
    for (int i = 0; i < 3; i++) {
        snprintf(p, sizeof p, "/proc/%s/%s", pid, one[i]);
        ssize_t k = readlink(p, link, sizeof link - 1);
        if (k > 0) { link[k] = 0; if (uses(link, t, n)) return true; }
    }
    snprintf(p, sizeof p, "/proc/%s/fd", pid);
    DIR *d = opendir(p);
    bool yes = false;
    if (d) {
        for (struct dirent *e; !yes && (e = readdir(d)) != NULL; ) {
            ssize_t k = readlinkat(dirfd(d), e->d_name, link, sizeof link - 1);
            if (k > 0 && link[0] == '/') { link[k] = 0; yes = uses(link, t, n); }
        }
        closedir(d);
    }
    if (yes) return true;
    snprintf(p, sizeof p, "/proc/%s/maps", pid);
    FILE *f = fopen(p, "re");
    if (!f) return false;
    char line[PATH_MAX + 128];
    while (!yes && fgets(line, sizeof line, f)) {
        char *s = strchr(line, '/');
        if (!s) continue;
        s[strcspn(s, "\n")] = 0;
        yes = uses(s, t, n);
    }
    fclose(f);
    return yes;
}

int plat_lockers(const PlatChar *const *paths, int n, PlatLocker *out, int cap) {
    Target *t = calloc((size_t)(n > 0 ? n : 1), sizeof *t);
    int k = 0, found = 0;
    if (!t) { px_fail(PLAT_ERR_NOT_ENOUGH_MEMORY); return -1; }
    for (int i = 0; i < n; i++) {
        PxPath p;
        struct stat st;
        if (!px_path(&p, paths[i])) continue;
        if (realpath(p.s, t[k].path)) {
            t[k].n = strlen(t[k].path);
            t[k].dir = stat(p.s, &st) == 0 && S_ISDIR(st.st_mode);
            k++;
        }
        px_path_free(&p);
    }
    DIR *d = k ? opendir("/proc") : NULL;
    if (d) {
        for (struct dirent *e; (e = readdir(d)) != NULL; ) {
            if (e->d_name[0] < '0' || e->d_name[0] > '9' || !process_uses(e->d_name, t, k)) continue;
            if (found < cap) {
                PlatLocker *l = &out[found];
                memset(l, 0, sizeof *l);
                l->pid = (uint32_t)strtoul(e->d_name, NULL, 10);
                l->started = started_at(l->pid);
                l->self = l->pid == (uint32_t)getpid();
                char f[300], b[4096];
                struct stat st;
                snprintf(f, sizeof f, "/proc/%s", e->d_name);
                bool system = stat(f, &st) == 0 && st.st_uid != getuid();
                snprintf(f, sizeof f, "/proc/%s/comm", e->d_name);
                if (read_file(f, b, sizeof b) > 0) { b[strcspn(b, "\n")] = 0; snprintf(l->name, sizeof l->name, "%.200s", b); }
                snprintf(f, sizeof f, "/proc/%s/cmdline", e->d_name);
                if (read_file(f, b, sizeof b) > 0) {
                    /* the kernel cuts comm after 15 bytes */
                    const char *leaf = strrchr(b, '/');
                    leaf = leaf ? leaf + 1 : b;
                    if (strlen(l->name) == 15 && !strncmp(leaf, l->name, 15)) snprintf(l->name, sizeof l->name, "%.200s", leaf);
                }
                l->kind = l->pid == 1 ? PLAT_LOCKER_CRITICAL : system ? PLAT_LOCKER_SERVICE : PLAT_LOCKER_OTHER;
            }
            found++;
        }
        closedir(d);
    }
    free(t);
    return found;
}

bool plat_locker_front(uint32_t pid, uint64_t started) { (void)pid; (void)started; return false; }   /* no program can do this for another one */

uint32_t plat_locker_close(uint32_t pid, uint64_t started) {
    if (pid <= 1 || pid == (uint32_t)getpid()) return PLAT_ERR_INVALID_PARAMETER;
    int fd = (int)syscall(SYS_pidfd_open, (pid_t)pid, 0);
    if (fd < 0) return errno == ESRCH ? 0 : px_err_of(errno);
    uint32_t r = 0;
    if (started && started_at(pid) != started) { close(fd); return 0; }         /* another process has the number now */
    if (syscall(SYS_pidfd_send_signal, fd, SIGTERM, NULL, 0)) r = errno == ESRCH ? 0 : px_err_of(errno);
    else {
        struct pollfd p = { fd, POLLIN, 0 };
        if (poll(&p, 1, 30000) <= 0) r = 351;                                   /* ERROR_FAIL_SHUTDOWN: it is still there */
    }
    close(fd);
    return r;
}

int plat_apps_close(const char *const *names, int n, uint32_t wait_ms, PlatAtomic *stop) {
    uint64_t t0 = plat_ticks_ms();
    for (bool first = true;; first = false) {
        int left = 0;
        for (int i = 0; i < n; i++) {
            bool runs = false;
            DIR *d = opendir("/proc");
            struct dirent *e;
            while (d && (e = readdir(d)) != NULL) {
                if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
                char f[300], b[64];
                struct stat st;
                snprintf(f, sizeof f, "/proc/%s", e->d_name);
                if (stat(f, &st) || st.st_uid != getuid()) continue;
                snprintf(f, sizeof f, "/proc/%s/comm", e->d_name);
                if (read_file(f, b, sizeof b) <= 0) continue;
                b[strcspn(b, "\n")] = 0;
                /* the kernel cuts comm after 15 bytes */
                if (!b[0] || strncasecmp(b, names[i], 15) || (strlen(b) < 15 && strlen(b) != strlen(names[i]))) continue;
                pid_t pid = (pid_t)strtol(e->d_name, NULL, 10);
                if (pid <= 1 || pid == getpid()) continue;
                runs = true;
                if (first) kill(pid, SIGTERM);
            }
            if (d) closedir(d);
            left += runs;
        }
        if (!left || plat_ticks_ms() - t0 >= wait_ms || plat_atomic_get(stop)) return left;
        plat_sleep(150);
    }
}

/* ---- snapshots and the cloud: not here ---- */

int plat_snapshot_roots(const PlatChar *path, PlatChar *volume, int cap, PlatChar ***out) {
    *out = NULL;
    plat_volume_root(path, volume, cap);
    return 0;
}
uint32_t plat_copy_version(const PlatChar *from, const PlatChar *to) {
    PxPath a, b;
    if (!px_path(&a, from)) return plat_last_error();
    if (!px_path(&b, to)) { px_path_free(&a); return plat_last_error(); }
    int e = px_copy_file(a.s, b.s, false, NULL, NULL, NULL);
    px_path_free(&a);
    px_path_free(&b);
    return e ? px_err_of(e) : 0;
}
bool plat_cloud_root(const PlatChar *path) { (void)path; return false; }
uint32_t plat_cloud_pin(const PlatChar *path, bool keep) { (void)path; (void)keep; return PLAT_ERR_NOT_SUPPORTED; }

/* ---- the elevated helper ---- */

bool plat_is_elevated(void) { return geteuid() == 0; }

PlatProc *plat_start_elevated(const PlatChar *exe, const PlatChar *params, void *owner, bool plain, uint32_t *err) {
    (void)owner;
    size_t n = wcslen(exe) + (params ? wcslen(params) : 0) + 64;
    PlatChar *cl = malloc(n * sizeof *cl), tool[PATH_MAX];
    PlatProc *p = NULL;
    *err = 0;
    if (!cl) { *err = PLAT_ERR_NOT_ENOUGH_MEMORY; return NULL; }
    bool root = plain || geteuid() == 0;
    swprintf(cl, n, L"%ls\"%ls\"%ls%ls", root ? L"" : L"pkexec --disable-internal-agent ", exe, params && params[0] ? L" " : L"", params ? params : L"");
    if (!root && !plat_search_path(NULL, L"pkexec", NULL, tool, PATH_MAX)) *err = PLAT_ERR_NOT_SUPPORTED;
    else {
        PlatProcSpec s = { .exe = root ? exe : tool, .cmdline = cl };
        p = plat_proc_start(&s);
        if (!p) *err = plat_last_error();
    }
    free(cl);
    return p;
}

uint32_t plat_run_elevated(const PlatChar *exe, const PlatChar *params, void *owner, uint32_t *exit_code) {
    uint32_t e, code = 0;
    PlatProc *p = plat_start_elevated(exe, params, owner, false, &e);
    if (!p) return e;
    plat_wait(p, PLAT_FOREVER);
    if (!plat_proc_exit_code(p, &code)) e = PLAT_ERR_GEN_FAILURE;
    plat_proc_free(p);
    /* pkexec: 126 the user said no, 127 no rights or no program that can ask */
    if (!e && geteuid() && code == 126) return PLAT_ERR_CANCELLED;
    if (!e && geteuid() && code == 127) return PLAT_ERR_ACCESS_DENIED;
    if (exit_code) *exit_code = code;
    return e;
}

/* The pipe is a socket, and its name is a full path (plat_pipe_name). */
static bool socket_name(const PlatChar *name, struct sockaddr_un *a) {
    char *n = px_u8(name);
    memset(a, 0, sizeof *a);
    a->sun_family = AF_UNIX;
    bool ok = n && n[0] == '/' && strlen(n) < sizeof a->sun_path;
    if (ok) strcpy(a->sun_path, n);
    free(n);
    return ok || px_fail(PLAT_ERR_INVALID_NAME);
}

PlatFile *plat_admin_pipe(const PlatChar *name, bool host_reads) {
    struct sockaddr_un a;
    if (!socket_name(name, &a)) return NULL;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) { px_errno(); return NULL; }
    unlink(a.sun_path);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) || chmod(a.sun_path, 0600) || listen(fd, 1)) { px_errno(); close(fd); return NULL; }
    PlatFile *f = px_file(fd, a.sun_path, host_reads ? PLAT_OPEN_READ : PLAT_OPEN_WRITE);
    if (f) f->delete_on_close = true;                  /* the name of the socket */
    return f;
}
int plat_admin_pipe_ready(PlatFile *f, uint32_t pid) {
    if (!f) return -1;
    int listening = 0;
    socklen_t n = sizeof listening;
    if (getsockopt(f->fd, SOL_SOCKET, SO_ACCEPTCONN, &listening, &n)) return -1;
    if (listening) {
        int c = accept4(f->fd, NULL, NULL, SOCK_CLOEXEC);
        if (c < 0) return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR ? 0 : -1;
        dup3(c, f->fd, O_CLOEXEC);
        close(c);
    }
    struct ucred who;
    n = sizeof who;
    if (getsockopt(f->fd, SOL_SOCKET, SO_PEERCRED, &who, &n)) return -1;
    return who.pid == (pid_t)pid && (who.uid == 0 || who.uid == getuid()) ? 1 : -1;
}
PlatFile *plat_admin_pipe_open(const PlatChar *name, bool host_reads) {
    struct sockaddr_un a;
    if (!socket_name(name, &a)) return NULL;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof a)) { px_errno(); if (fd >= 0) close(fd); return NULL; }
    struct ucred who;
    socklen_t n = sizeof who;
    const char *u = geteuid() == 0 ? getenv("PKEXEC_UID") : NULL;
    uid_t user = u && *u ? (uid_t)strtoul(u, NULL, 10) : getuid();
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &who, &n) || who.uid != user) { close(fd); px_fail(PLAT_ERR_ACCESS_DENIED); return NULL; }
    return px_file(fd, NULL, host_reads ? PLAT_OPEN_WRITE : PLAT_OPEN_READ);
}
