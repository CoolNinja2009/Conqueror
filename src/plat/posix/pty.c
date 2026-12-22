/* pty.c: a program in a pseudo terminal on POSIX systems (plat_pty.h). */
#include "posix.h"

#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>

#include "../plat_pty.h"

struct PlatPty { int master, stop; pid_t pid; bool ended, closed; uint32_t code; PlatLock lock; };

bool plat_pty_supported(void) { return true; }

PlatPty *plat_pty_start(const PlatChar *cmdline, const PlatChar *cwd, int cols, int rows) {
    PlatPty *p = calloc(1, sizeof *p);
    char **argv = px_argv(cmdline, NULL), *dir = px_u8(cwd), name[128];
    int slave = -1;
    if (!p || !argv || !argv[0]) { free(p); free(argv); free(dir); px_fail(PLAT_ERR_NOT_ENOUGH_MEMORY); return NULL; }
    p->stop = -1;
    p->master = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (p->master < 0 || grantpt(p->master) || unlockpt(p->master) || ptsname_r(p->master, name, sizeof name) ||
        (slave = open(name, O_RDWR | O_NOCTTY | O_CLOEXEC)) < 0 || (p->stop = px_signal_new()) < 0) goto fail;
    struct winsize ws = { .ws_col = (unsigned short)cols, .ws_row = (unsigned short)rows };
    ioctl(p->master, TIOCSWINSZ, &ws);
    struct termios t;
    if (tcgetattr(slave, &t) == 0) {
#ifdef IUTF8
        t.c_iflag |= IUTF8;
#endif
        t.c_cc[VERASE] = 0x7F;
        tcsetattr(slave, TCSANOW, &t);
    }
    /* the kind of terminal that the model draws (src/term.c) */
    extern char **environ;
    int n = 0;
    while (environ[n]) n++;
    char **env = malloc(((size_t)n + 4) * sizeof *env);
    if (!env) goto fail;
    int k = 0;
    for (int i = 0; i < n; i++)
        if (strncmp(environ[i], "TERM=", 5) && strncmp(environ[i], "COLORTERM=", 10) && strncmp(environ[i], "LINES=", 6) && strncmp(environ[i], "COLUMNS=", 8))
            env[k++] = environ[i];
    env[k++] = "TERM=xterm-256color";
    env[k++] = "COLORTERM=truecolor";
    env[k] = NULL;
    PxSpawn s = { .argv = argv, .envp = env, .cwd = dir, .in = -2, .out = -2, .err = -2, .keep = { -1, -1, -1, -1 }, .with_us = true, .tty = slave };
    p->pid = px_spawn(&s);
    free(env);
    if (p->pid < 0) goto fail;
    close(slave);
    free(argv);
    free(dir);
    return p;
fail:
    px_errno();
    if (slave >= 0) close(slave);
    if (p->master >= 0) close(p->master);
    if (p->stop >= 0) px_signal_close(p->stop);
    free(p);
    free(argv);
    free(dir);
    return NULL;
}

int plat_pty_read(PlatPty *p, void *buf, int cap) {
    for (;;) {
        struct pollfd f[2] = { { p->master, POLLIN, 0 }, { p->stop, POLLIN, 0 } };
        if (poll(f, 2, -1) < 0) { if (errno == EINTR) continue; return -1; }
        if (f[1].revents) return 0;
        ssize_t n = read(p->master, buf, (size_t)cap);
        if (n > 0) return (int)n;
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        return 0;                                      /* EIO: no program has the terminal open */
    }
}

bool plat_pty_write(PlatPty *p, const void *data, int n) {
    const char *d = data;
    if (p->closed) return px_fail(PLAT_ERR_BROKEN_PIPE);
    while (n > 0) {
        ssize_t k = write(p->master, d, (size_t)n);
        if (k < 0) { if (errno == EINTR || errno == EAGAIN) continue; return px_errno(); }
        d += k;
        n -= (int)k;
    }
    return true;
}

bool plat_pty_resize(PlatPty *p, int cols, int rows) {
    struct winsize ws = { .ws_col = (unsigned short)cols, .ws_row = (unsigned short)rows };
    return ioctl(p->master, TIOCSWINSZ, &ws) == 0 || px_errno();
}

bool plat_pty_exited(PlatPty *p, uint32_t *code) {
    plat_lock(&p->lock);
    int st;
    if (!p->ended && waitpid(p->pid, &st, WNOHANG) == p->pid) {
        p->ended = true;
        p->code = WIFEXITED(st) ? (uint32_t)WEXITSTATUS(st) : 128u + (uint32_t)WTERMSIG(st);
    }
    bool e = p->ended;
    if (e && code) *code = p->code;
    plat_unlock(&p->lock);
    return e;
}
uint32_t plat_pty_pid(PlatPty *p) { return (uint32_t)p->pid; }

void plat_pty_close(PlatPty *p) {
    uint32_t c;
    if (!plat_pty_exited(p, &c)) {
        kill(-p->pid, SIGHUP);                         /* as when a terminal window closes */
        for (int i = 0; i < 20 && !plat_pty_exited(p, &c); i++) plat_sleep(5);
        if (!plat_pty_exited(p, &c)) { px_kill_tree(p->pid); kill(-p->pid, SIGKILL); }
        for (int i = 0; i < 200 && !plat_pty_exited(p, &c); i++) plat_sleep(5);
    }
    p->closed = true;
    px_signal_set(p->stop);
}
void plat_pty_free(PlatPty *p) {
    if (!p) return;
    close(p->master);
    px_signal_close(p->stop);
    free(p);
}
