/* proc.c: processes, pipes, libraries and the environment on POSIX systems (plat_proc.h, plat_launch.h, plat_worker.h).
 *
 * A child gets its standard files and the descriptors that the call names, and no others. A process that must end with
 * Conqueror has its own process group. On Linux it also gets a signal when Conqueror ends for any reason: the kernel
 * sends that signal when the thread that started the child ends, so one thread that lives as long as the process starts
 * these children. */
#include "posix.h"

#include <dirent.h>
#include <dlfcn.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#ifdef __linux__
#include <sys/prctl.h>
#include <sys/syscall.h>
#endif

#include "../plat_launch.h"
#include "../plat_worker.h"

extern char **environ;

/* ---- the command line ---- */

/* The rules of CommandLineToArgvW: backslashes count only before a quote. */
char **px_argv(const wchar_t *cl, int *argc) {
    char *s = px_u8(cl);
    if (!s) return NULL;
    size_t n = strlen(s);
    char **v = malloc((n / 2 + 2) * sizeof *v + n + 1);
    if (!v) { free(s); px_fail(PLAT_ERR_NOT_ENOUGH_MEMORY); return NULL; }
    char *o = (char *)(v + n / 2 + 2);
    int k = 0;
    const char *p = s;
    while (*p) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        v[k++] = o;
        bool quoted = false;
        for (; *p && (quoted || (*p != ' ' && *p != '\t')); ) {
            int slashes = 0;
            while (*p == '\\') { p++; slashes++; }
            if (*p == '"') {
                for (int i = 0; i < slashes / 2; i++) *o++ = '\\';
                if (slashes & 1) *o++ = '"';
                else if (quoted && p[1] == '"') { *o++ = '"'; p++; }
                else quoted = !quoted;
                p++;
                continue;
            }
            for (int i = 0; i < slashes; i++) *o++ = '\\';
            if (slashes) continue;
            *o++ = *p++;
        }
        *o++ = 0;
    }
    v[k] = NULL;
    if (argc) *argc = k;
    free(s);
    return v;
}

/* The shared code names some programs with ".exe". Here the name has no extension. */
static bool program_file(const char *path, char *out, int cap) {
    struct stat st;
    if (snprintf(out, (size_t)cap, "%s", path) >= cap) return false;
    if (stat(out, &st) == 0) return S_ISREG(st.st_mode) && access(out, X_OK) == 0;
    size_t n = strlen(out);
    if (n > 4 && !strcasecmp(out + n - 4, ".exe")) {
        out[n - 4] = 0;
        return stat(out, &st) == 0 && S_ISREG(st.st_mode) && access(out, X_OK) == 0;
    }
    return false;
}

int px_find_program(const char *name, char *out, int cap) {
    if (!name || !name[0]) return 0;
    if (strchr(name, '/')) return program_file(name, out, cap) ? (int)strlen(out) : 0;
    const char *path = getenv("PATH");
    if (!path || !*path) path = "/usr/local/bin:/usr/bin:/bin";
    while (*path) {
        size_t n = strcspn(path, ":");
        char full[PATH_MAX];
        if (n && path[0] == '/' && snprintf(full, sizeof full, "%.*s/%s", (int)n, path, name) < (int)sizeof full &&
            program_file(full, out, cap))
            return (int)strlen(out);
        path += n;
        while (*path == ':') path++;
    }
    return 0;
}

/* ---- the start ---- */

static void child_files(const PxSpawn *s) {
    int std[3] = { s->in, s->out, s->err };
    /* first out of the way of 0, 1 and 2 */
    for (int i = 0; i < 3; i++) if (std[i] >= 0 && std[i] <= 2 && std[i] != i) std[i] = fcntl(std[i], F_DUPFD, 3);
    for (int i = 0; i < 3; i++) {
        if (std[i] == -2) continue;
        if (std[i] == -1) std[i] = open("/dev/null", i ? O_WRONLY : O_RDONLY);
        if (std[i] == i) fcntl(i, F_SETFD, 0);
        else if (std[i] >= 0) dup2(std[i], i);
    }
}

static pid_t spawn_now(const PxSpawn *s) {
    int report[2];
#ifdef __linux__
    if (pipe2(report, O_CLOEXEC)) return -1;
#else
    if (pipe(report)) return -1;
    fcntl(report[0], F_SETFD, FD_CLOEXEC);
    fcntl(report[1], F_SETFD, FD_CLOEXEC);
#endif
    pid_t me = getpid();
    sigset_t all, old;
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, &old);
    pid_t pid = fork();
    if (pid == 0) {
        struct sigaction d = { .sa_handler = SIG_DFL };
        for (int i = 1; i < 32; i++) sigaction(i, &d, NULL);
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        if (s->session || s->tty >= 0) setsid();
        else setpgid(0, 0);
#ifdef __linux__
        if (s->with_us) {
            prctl(PR_SET_PDEATHSIG, SIGKILL);
            if (getppid() != me) _exit(127);
        }
        /* all descriptors close at the exec, then the ones of the child stay open */
        syscall(SYS_close_range, 3u, ~0u, 4u /* CLOSE_RANGE_CLOEXEC */);
#endif
        if (s->tty >= 0) {
            ioctl(s->tty, TIOCSCTTY, 0);
            dup2(s->tty, 0);
            dup2(s->tty, 1);
            dup2(s->tty, 2);
        } else child_files(s);
        for (int i = 0; i < 4; i++) if (s->keep[i] > 2) fcntl(s->keep[i], F_SETFD, 0);
        if (s->low_priority) setpriority(PRIO_PROCESS, 0, 10);
        if (!s->cwd || chdir(s->cwd) == 0) execve(s->exe, s->argv, s->envp ? s->envp : environ);
        int e = errno;
        ssize_t k = write(report[1], &e, sizeof e);
        (void)k;
        _exit(127);
    }
    int e = pid < 0 ? errno : 0;
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    close(report[1]);
    if (pid > 0) {
        ssize_t k;
        while ((k = read(report[0], &e, sizeof e)) < 0 && errno == EINTR) {}
        if (k == (ssize_t)sizeof e) { waitpid(pid, NULL, 0); pid = -1; }
        else e = 0;
    }
    close(report[0]);
    errno = e;
    return pid;
}

/* The thread that starts the children with with_us. */
static PlatLock ask_lock = PLAT_LOCK_INIT;
static PlatCond ask_cond = PLAT_COND_INIT, done_cond = PLAT_COND_INIT;
static struct { const PxSpawn *spec; pid_t pid; int err; int state; } ask;    /* state: 0 free, 1 asked, 2 done */
static bool starter;

static unsigned start_children(void *arg) {
    (void)arg;
    plat_lock(&ask_lock);
    for (;;) {
        while (ask.state != 1) plat_cond_wait(&ask_cond, &ask_lock, PLAT_FOREVER);
        ask.pid = spawn_now(ask.spec);
        ask.err = errno;
        ask.state = 2;
        plat_cond_wake_all(&done_cond);
    }
    return 0;
}

pid_t px_spawn(const PxSpawn *spec) {
    PxSpawn s = *spec;
    char exe[PATH_MAX];
    const char *name = s.exe ? s.exe : s.argv[0];
    if (!px_find_program(name, exe, sizeof exe)) {
        struct stat st;
        errno = strchr(name, '/') && stat(name, &st) == 0 ? EACCES : ENOENT;
        return -1;
    }
    s.exe = exe;
    if (!s.with_us) return spawn_now(&s);
    plat_lock(&ask_lock);
    if (!starter && !plat_thread_detach(start_children, NULL)) { plat_unlock(&ask_lock); return spawn_now(&s); }
    starter = true;
    while (ask.state) plat_cond_wait(&done_cond, &ask_lock, PLAT_FOREVER);
    ask.spec = &s;
    ask.state = 1;
    plat_cond_wake(&ask_cond);
    while (ask.state != 2) plat_cond_wait(&done_cond, &ask_lock, PLAT_FOREVER);
    pid_t pid = ask.pid;
    int e = ask.err;
    ask.state = 0;
    plat_cond_wake_all(&done_cond);
    plat_unlock(&ask_lock);
    errno = e;
    return pid;
}

int px_run(char *const *argv, char **out, int timeout_ms) {
    int p[2] = { -1, -1 };
    if (out) {
        *out = NULL;
        if (pipe(p)) return -1;
        fcntl(p[0], F_SETFD, FD_CLOEXEC);
        fcntl(p[1], F_SETFD, FD_CLOEXEC);
    }
    PxSpawn s = { .argv = argv, .in = -1, .out = p[1], .err = -1, .keep = { -1, -1, -1, -1 }, .with_us = true, .tty = -1 };
    pid_t pid = px_spawn(&s);
    if (p[1] >= 0) close(p[1]);
    if (pid < 0) { if (p[0] >= 0) close(p[0]); return -1; }
    uint64_t end = plat_ticks_ms() + (uint64_t)timeout_ms;
    size_t n = 0, cap = 0;
    char *b = NULL;
    while (out) {
        uint64_t now = plat_ticks_ms();
        struct pollfd f = { p[0], POLLIN, 0 };
        if (now >= end || poll(&f, 1, (int)(end - now)) <= 0) break;
        if (n + 4096 > cap) {
            char *m = realloc(b, (cap = cap ? cap * 2 : 8192) + 1);
            if (!m) break;
            b = m;
        }
        ssize_t k = read(p[0], b + n, cap - n);
        if (k <= 0) break;
        n += (size_t)k;
    }
    if (p[0] >= 0) close(p[0]);
    int st = 0;
    bool ended = false;
    for (;;) {
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid || (r < 0 && errno != EINTR)) { ended = r == pid; break; }
        if (plat_ticks_ms() >= end) { kill(-pid, SIGKILL); kill(pid, SIGKILL); waitpid(pid, &st, 0); break; }
        plat_sleep(2);
    }
    if (out && b) { b[n] = 0; *out = b; }
    return ended && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

/* ---- process objects ---- */

struct PlatProc {
    PxWait w;                                  /* a pidfd: it is ready when the process ended */
    pid_t pid;
    bool with_us, ended;
    uint32_t code, kill_code;
    bool killed;
    PlatLock lock;
};

/* Children that nobody waits for any more. They are read later, so that no dead process stays in the list of the system. */
static PlatLock orphan_lock = PLAT_LOCK_INIT;
static pid_t *orphans;
static int orphan_n, orphan_cap;

static void reap(pid_t add) {
    plat_lock(&orphan_lock);
    int n = 0;
    for (int i = 0; i < orphan_n; i++) if (waitpid(orphans[i], NULL, WNOHANG) == 0) orphans[n++] = orphans[i];
    orphan_n = n;
    if (add > 0 && waitpid(add, NULL, WNOHANG) == 0) {
        if (orphan_n == orphan_cap) {
            pid_t *m = realloc(orphans, sizeof *m * (size_t)(orphan_cap = orphan_cap ? orphan_cap * 2 : 16));
            if (m) orphans = m;
            else orphan_cap = orphan_n;
        }
        if (orphan_n < orphan_cap) orphans[orphan_n++] = add;
    }
    plat_unlock(&orphan_lock);
}

void px_forget(pid_t pid) { reap(pid); }

static PlatProc *object(pid_t pid, bool with_us) {
    PlatProc *p = calloc(1, sizeof *p);
    if (!p) { kill(pid, SIGKILL); reap(pid); px_fail(PLAT_ERR_NOT_ENOUGH_MEMORY); return NULL; }
    p->pid = pid;
    p->with_us = with_us;
#ifdef __linux__
    p->w.fd = (int)syscall(SYS_pidfd_open, pid, 0);
#else
    p->w.fd = -1;
#endif
    if (p->w.fd < 0) { px_errno(); kill(pid, SIGKILL); reap(pid); free(p); return NULL; }
    fcntl(p->w.fd, F_SETFD, FD_CLOEXEC);
    return p;
}

/* "A=B\0C=D\0\0" as an envp in one allocation. */
static char **env_of(const wchar_t *block) {
    size_t n = 0, chars = 0;
    for (const wchar_t *p = block; *p; p += wcslen(p) + 1) { n++; chars += wcslen(p) + 1; }
    char **v = malloc((n + 1) * sizeof *v + chars * 4);
    if (!v) return NULL;
    char *o = (char *)(v + n + 1), *end = o + chars * 4;
    size_t k = 0;
    for (const wchar_t *p = block; *p; p += wcslen(p) + 1) {
        int m = plat_utf16_to_utf8(p, -1, o, (int)(end - o));
        v[k++] = o;
        o[m] = 0;
        o += m + 1;
    }
    v[k] = NULL;
    return v;
}

int px_terminal(const char **out) {
    static const struct { const char *name, *arg; } T[] = {
        { "xdg-terminal-exec", NULL }, { "gnome-terminal", "--" }, { "kgx", "--" }, { "ptyxis", "--" }, { "konsole", "-e" },
        { "xfce4-terminal", "-x" }, { "kitty", NULL }, { "alacritty", "-e" }, { "foot", NULL }, { "wezterm", "-e" }, { "ghostty", "-e" },
        { "tilix", "-e" }, { "terminator", "-x" }, { "mate-terminal", "-x" }, { "lxterminal", "-e" }, { "qterminal", "-e" },
        { "x-terminal-emulator", "-e" }, { "st", "-e" }, { "urxvt", "-e" }, { "xterm", "-e" },
    };
    static char own[PATH_MAX], found[PATH_MAX];
    const char *t = getenv("TERMINAL");
    if (t && *t && px_find_program(t, own, sizeof own)) {
        const char *leaf = strrchr(own, '/');
        out[0] = own;
        for (size_t i = 0; i < sizeof T / sizeof T[0]; i++)
            if (!strcmp(leaf ? leaf + 1 : own, T[i].name)) { out[1] = T[i].arg; return T[i].arg ? 2 : 1; }
        out[1] = "-e";
        return 2;
    }
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++)
        if (px_find_program(T[i].name, found, sizeof found)) { out[0] = found; out[1] = T[i].arg; return T[i].arg ? 2 : 1; }
    return 0;
}

static PlatProc *proc_start(const PlatProcSpec *spec, bool *refused) {
    if (refused) *refused = false;
    reap(0);
    int argc = 0;
    char **argv = px_argv(spec->cmdline ? spec->cmdline : spec->exe, &argc), *exe = px_u8(spec->exe), *cwd = px_u8(spec->cwd);
    char **env = spec->env ? env_of(spec->env) : NULL;
    const char **words = NULL;
    PlatProc *p = NULL;
    bool with_us = (spec->flags & PLAT_PROC_KILL_ON_CLOSE) != 0, inherit = (spec->flags & PLAT_PROC_INHERIT) != 0;
    if (!argv || !argc) { px_fail(PLAT_ERR_INVALID_PARAMETER); goto end; }
    if ((spec->flags & PLAT_PROC_NEW_CONSOLE) != 0) {
        const char *t[2];
        int n = px_terminal(t);
        if (!n) { px_fail(PLAT_ERR_FILE_NOT_FOUND); goto end; }
        words = malloc(((size_t)argc + 3) * sizeof *words);
        if (!words) goto end;
        for (int i = 0; i < n; i++) words[i] = t[i];
        for (int i = 0; i <= argc; i++) words[n + i] = argv[i];
        if (exe) words[n] = exe;
    }
    PxSpawn s = { .exe = words ? words[0] : exe, .argv = words ? (char *const *)(const void *)words : argv, .envp = env, .cwd = cwd,
                  .in = inherit && spec->std_in ? spec->std_in->fd : -1, .out = inherit && spec->std_out ? spec->std_out->fd : -1,
                  .err = inherit && spec->std_err ? spec->std_err->fd : -1, .keep = { -1, -1, -1, -1 },
                  .low_priority = (spec->flags & PLAT_PROC_LOW_PRIORITY) != 0, .with_us = with_us, .session = !with_us && !inherit, .tty = -1 };
    pid_t pid = px_spawn(&s);
    if (pid < 0) {
        if (refused) *refused = true;
        px_errno();
    } else p = object(pid, with_us);
end:;
    PlatErr e = plat_last_error();
    free(words);
    free(argv);
    free(exe);
    free(cwd);
    free(env);
    plat_set_last_error(e);
    return p;
}

PlatProc *plat_proc_start(const PlatProcSpec *spec) { return proc_start(spec, NULL); }
PlatProc *plat_launch_helper(const PlatProcSpec *spec, bool *create_failed) {
    PlatProcSpec s = *spec;
    s.flags |= PLAT_PROC_INHERIT;
    return proc_start(&s, create_failed);
}
void plat_proc_resume(PlatProc *p) { (void)p; }

/* Reads the exit code when the process ended. */
static bool settle(PlatProc *p) {
    plat_lock(&p->lock);
    if (!p->ended) {
        int st;
        pid_t r;
        while ((r = waitpid(p->pid, &st, WNOHANG)) < 0 && errno == EINTR) {}
        if (r == p->pid || (r < 0 && errno == ECHILD)) {
            p->ended = true;
            p->code = r < 0 ? 0 : WIFEXITED(st) ? (uint32_t)WEXITSTATUS(st) : p->killed ? p->kill_code : 128u + (uint32_t)WTERMSIG(st);
        }
    }
    bool ended = p->ended;
    plat_unlock(&p->lock);
    return ended;
}

bool plat_proc_exit_code(PlatProc *p, uint32_t *code) {
    if (!p || !settle(p)) return false;
    if (code) *code = p->code;
    return true;
}

void plat_proc_kill(PlatProc *p, uint32_t code) {
    if (!p || settle(p)) return;
    plat_lock(&p->lock);
    p->killed = true;
    p->kill_code = code;
    plat_unlock(&p->lock);
    if (p->with_us) kill(-p->pid, SIGKILL);
    kill(p->pid, SIGKILL);
}

/* The processes with parent pid, from /proc. */
static int children_of(pid_t pid, pid_t *out, int cap) {
    int n = 0;
#ifdef __linux__
    DIR *d = opendir("/proc");
    if (!d) return 0;
    for (struct dirent *e; n < cap && (e = readdir(d)) != NULL; ) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        char f[300], b[512];
        snprintf(f, sizeof f, "/proc/%s/stat", e->d_name);
        int fd = open(f, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        ssize_t k = read(fd, b, sizeof b - 1);
        close(fd);
        if (k <= 0) continue;
        b[k] = 0;
        char *s = strrchr(b, ')');
        int parent = 0;
        if (s && sscanf(s + 1, " %*c %d", &parent) == 1 && parent == pid) out[n++] = (pid_t)atoi(e->d_name);
    }
    closedir(d);
#else
    (void)pid; (void)out; (void)cap;
#endif
    return n;
}

static void kill_below(pid_t pid, int depth) {
    pid_t c[256];
    if (depth > 32) return;
    kill(pid, SIGSTOP);                        /* it must not start more children now */
    int n = children_of(pid, c, 256);
    for (int i = 0; i < n; i++) kill_below(c[i], depth + 1);
    kill(pid, SIGKILL);
}
void px_kill_tree(pid_t pid) { if (pid > 1) kill_below(pid, 0); }

void plat_proc_kill_tree(PlatProc *p, uint32_t code) {
    if (!p) return;
    if (!settle(p)) {
        plat_lock(&p->lock);
        p->killed = true;
        p->kill_code = code;
        plat_unlock(&p->lock);
        px_kill_tree(p->pid);
    }
    kill(-p->pid, SIGKILL);                    /* the group: children whose parent ended before */
}
bool plat_proc_kill_tree_id(uint32_t pid, uint32_t code) {
    (void)code;
    if (pid <= 1 || pid > 0x7FFFFFFFu || (pid_t)pid == getpid()) return px_fail(PLAT_ERR_INVALID_PARAMETER);
    if (kill((pid_t)pid, 0)) return px_errno();
    px_kill_tree((pid_t)pid);
    return true;
}

/* The program or its current folder: a Windows game in Proton or Wine runs as wine, in the folder of the game. */
bool plat_proc_runs_in(const PlatChar *dir) {
    char want[4096 * 4], link[300], path[4096];
    if (wcstombs(want, dir, sizeof want) == (size_t)-1) return false;
    want[sizeof want - 1] = 0;
    size_t k = strlen(want);
    while (k > 1 && want[k - 1] == '/') want[--k] = 0;
    DIR *d = k > 1 ? opendir("/proc") : NULL;
    bool found = false;
    for (struct dirent *e; d && !found && (e = readdir(d)) != NULL;) {
        if (e->d_name[0] < '1' || e->d_name[0] > '9') continue;
        for (int i = 0; i < 2 && !found; i++) {
            snprintf(link, sizeof link, "/proc/%s/%s", e->d_name, i ? "cwd" : "exe");
            ssize_t n = readlink(link, path, sizeof path - 1);
            if (n < (ssize_t)k) continue;
            path[n] = 0;
            found = !strncmp(path, want, k) && (path[k] == '/' || (i && !path[k]));
        }
    }
    if (d) closedir(d);
    return found;
}

/* Only setup asks this, and these systems have none. */
bool plat_proc_other_runs(const PlatChar *exe) { (void)exe; return false; }

/* Also the second argument: a script runs as its interpreter. */
bool plat_proc_runs(const PlatChar *exe) {
    char want[4096 * 4], link[300], path[4096 * 4];
    if (wcstombs(want, exe, sizeof want) == (size_t)-1) return false;
    want[sizeof want - 1] = 0;
    DIR *d = want[0] ? opendir("/proc") : NULL;
    bool found = false;
    for (struct dirent *e; d && !found && (e = readdir(d)) != NULL;) {
        if (e->d_name[0] < '1' || e->d_name[0] > '9') continue;
        snprintf(link, sizeof link, "/proc/%s/exe", e->d_name);
        ssize_t n = readlink(link, path, sizeof path - 1);
        if (n > 0) { path[n] = 0; found = !strcmp(path, want); }
        if (found) break;
        snprintf(link, sizeof link, "/proc/%s/cmdline", e->d_name);
        int fd = open(link, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        n = read(fd, path, sizeof path - 1);
        close(fd);
        if (n <= 0) continue;
        path[n] = 0;
        const size_t first = strlen(path) + 1;
        found = !strcmp(path, want) || (first < (size_t)n && !strcmp(path + first, want));
    }
    if (d) closedir(d);
    return found;
}

uint32_t plat_proc_id(PlatProc *p) { return p ? (uint32_t)p->pid : 0; }
void plat_proc_free(PlatProc *p) {
    if (!p) return;
    if (p->with_us) {
        if (!settle(p)) kill(p->pid, SIGKILL);
        kill(-p->pid, SIGKILL);
    }
    if (!settle(p)) reap(p->pid);
    close(p->w.fd);
    free(p);
}
void plat_proc_allow_foreground(uint32_t pid) { (void)pid; }

/* A program that links a library of a window system opens a window. The names of the libraries are near the start of the
 * file. */
bool plat_exe_is_console(const PlatChar *path) {
    static const char *const W[] = { "libX11.so", "libxcb.so", "libwayland-client.so", "libgtk-", "libgdk-", "libQt5Gui", "libQt6Gui", "libSDL2",
                                     "libSDL3", "libGL.so", "libEGL.so", "libglfw", "libvulkan.so" };
    PxPath p;
    if (!px_path(&p, path)) return false;
    int fd = open(p.s, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    px_path_free(&p);
    if (fd < 0) return false;
    enum { HEAD = 1 << 20 };
    char *b = malloc(HEAD);
    ssize_t n = b ? pread(fd, b, HEAD, 0) : -1;
    close(fd);
    bool ok = n > 4 && !memcmp(b, "\177ELF", 4);
    for (size_t i = 0; ok && i < sizeof W / sizeof W[0]; i++) if (memmem(b, (size_t)n, W[i], strlen(W[i]))) ok = false;
    free(b);
    return ok;
}

/* ---- pipes ---- */

bool plat_pipe(PlatFile **read_end, PlatFile **write_end, uint32_t size, bool inherit_read, bool inherit_write) {
    (void)inherit_read; (void)inherit_write;   /* the start of a child names what it gets */
    int p[2];
    *read_end = *write_end = NULL;
#ifdef __linux__
    if (pipe2(p, O_CLOEXEC)) return px_errno();
    if (size > 65536) fcntl(p[1], F_SETPIPE_SZ, (int)size);
#else
    if (pipe(p)) return px_errno();
    fcntl(p[0], F_SETFD, FD_CLOEXEC);
    fcntl(p[1], F_SETFD, FD_CLOEXEC);
#endif
    *read_end = px_file(p[0], NULL, PLAT_OPEN_READ);
    *write_end = px_file(p[1], NULL, PLAT_OPEN_WRITE);
    if (*read_end && *write_end) return true;
    plat_file_close(*read_end);
    plat_file_close(*write_end);
    *read_end = *write_end = NULL;
    return px_fail(PLAT_ERR_NOT_ENOUGH_MEMORY);
}
bool plat_pipe_available(PlatFile *f, uint32_t *bytes) {
    int n = 0;
    if (!f || ioctl(f->fd, FIONREAD, &n)) return f ? px_errno() : px_fail(PLAT_ERR_INVALID_HANDLE);
    if (!n) {
        struct pollfd p = { f->fd, POLLIN, 0 };
        if (poll(&p, 1, 0) > 0 && (p.revents & (POLLHUP | POLLERR)) && !(p.revents & POLLIN)) return px_fail(PLAT_ERR_BROKEN_PIPE);
        if (p.revents & POLLIN) ioctl(f->fd, FIONREAD, &n);
        if (!n && (p.revents & POLLHUP)) return px_fail(PLAT_ERR_BROKEN_PIPE);
    }
    if (bytes) *bytes = (uint32_t)n;
    return true;
}
bool plat_file_set_inherit(PlatFile *f, bool inherit) { (void)inherit; return f != NULL; }

/* ---- the helper with two pipe ends ---- */

uint64_t plat_worker_pipe_id(PlatFile *f) { return f ? (uint64_t)f->fd : 0; }
PlatFile *plat_worker_pipe_open(uint64_t id) {
    if (id < 3 || id > 0xFFFF || fcntl((int)id, F_GETFD) < 0) { px_fail(PLAT_ERR_INVALID_HANDLE); return NULL; }
    fcntl((int)id, F_SETFD, FD_CLOEXEC);
    return px_file((int)id, NULL, PLAT_OPEN_READ | PLAT_OPEN_WRITE);
}
PlatProc *plat_worker_start(const PlatChar *exe, PlatChar *cmdline, PlatFile *child_in, PlatFile *child_out) {
    if (!child_in || !child_out) { px_fail(PLAT_ERR_INVALID_HANDLE); return NULL; }
    char **argv = px_argv(cmdline, NULL), *e = px_u8(exe);
    PlatProc *p = NULL;
    if (argv && e) {
        PxSpawn s = { .exe = e, .argv = argv, .in = -1, .out = -1, .err = -2, .keep = { child_in->fd, child_out->fd, -1, -1 }, .with_us = true, .tty = -1 };
        pid_t pid = px_spawn(&s);
        if (pid < 0) px_errno();
        else p = object(pid, true);
    }
    PlatErr err = plat_last_error();
    free(argv);
    free(e);
    plat_set_last_error(err);
    return p;
}

bool plat_worker_limit(uint64_t memory) {
#ifdef __linux__
    struct rlimit r = { (rlim_t)memory, (rlim_t)memory };      /* private memory that can be written, not address space */
    return setrlimit(RLIMIT_DATA, &r) == 0;
#else
    (void)memory;
    return true;
#endif
}

/* ---- libraries ---- */

struct PlatLib { void *h; };
PlatLib *plat_lib_open(const PlatChar *path, uint32_t flags) {
    (void)flags;
    char *p = px_u8(path);
    PlatLib *l = p ? calloc(1, sizeof *l) : NULL;
    if (l && !(l->h = dlopen(p, RTLD_NOW | RTLD_LOCAL))) { free(l); l = NULL; px_fail(PLAT_ERR_MOD_NOT_FOUND); }
    free(p);
    return l;
}
/* Without a load: a library such as libmpv brings more than one hundred others. The cache of the linker has the names. */
bool plat_lib_present(const PlatChar *name) {
    static const char *const dirs[] = { "/usr/lib", "/usr/lib64", "/usr/local/lib", "/lib", "/lib64" };
    char *n = px_u8(name), p[PATH_MAX];
    bool there = false;
    for (size_t i = 0; n && !there && i < sizeof dirs / sizeof *dirs; i++) {
        snprintf(p, sizeof p, "%s/%s", dirs[i], n);
        there = access(p, R_OK) == 0;
    }
    FILE *f = n && !there ? fopen("/etc/ld.so.cache", "rb") : NULL;
    if (f) {
        char b[65536 + 256];
        size_t have = 0, k = strlen(n) + 1, got;
        while (!there && (got = fread(b + have, 1, sizeof b - have, f)) > 0) {
            have += got;
            there = memmem(b, have, n, k) != NULL;
            size_t keep = have < k ? have : k;
            memmove(b, b + have - keep, keep);
            have = keep;
        }
        fclose(f);
    }
    free(n);
    return there;
}
void *plat_lib_symbol(PlatLib *l, const char *name) {
    void *s = l ? dlsym(l->h, name) : NULL;
    if (!s) px_fail(PLAT_ERR_PROC_NOT_FOUND);
    return s;
}
void plat_lib_close(PlatLib *l) { if (l) { dlclose(l->h); free(l); } }
void plat_lib_safe_search(void) {}

/* ---- the program and its environment ---- */

int plat_exe_path(PlatChar *out, int cap) {
#ifdef __linux__
    char b[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", b, sizeof b - 1);
    if (n <= 0) { px_errno(); return 0; }
    b[n] = 0;
    if (n > 10 && !strcmp(b + n - 10, " (deleted)")) b[n - 10] = 0;      /* a new version took its place */
    return px_wide_into(out, cap, b);
#else
    (void)out; (void)cap;
    return 0;
#endif
}
int plat_temp_dir(PlatChar *out, int cap) {
    const char *t = getenv("TMPDIR");
    char b[PATH_MAX];
    if (!t || t[0] != '/') t = "/tmp";
    size_t n = strlen(t);
    snprintf(b, sizeof b, "%s%s", t, n && t[n - 1] == '/' ? "" : "/");
    return px_wide_into(out, cap, b);
}
int plat_system_dir(PlatChar *out, int cap) { return px_wide_into(out, cap, "/usr/bin"); }
int plat_os_dir(PlatChar *out, int cap) { return px_wide_into(out, cap, "/usr"); }

static PlatLock env_lock = PLAT_LOCK_INIT;
int plat_env_get(const PlatChar *name, PlatChar *out, int cap) {
    char *n = px_u8(name);
    if (cap > 0) out[0] = 0;
    plat_lock(&env_lock);
    const char *v = n ? getenv(n) : NULL;
    int k = v ? plat_utf8_to_utf16(v, -1, NULL, 0) : 0;
    if (k >= cap) k++;                                    /* the size that the buffer needs, as Windows gives it */
    else if (v) k = px_wide_into(out, cap, v);
    plat_unlock(&env_lock);
    if (!v) px_fail(PLAT_ERR_FILE_NOT_FOUND);
    free(n);
    return k;
}
bool plat_env_set(const PlatChar *name, const PlatChar *value) {
    char *n = px_u8(name), *v = value ? px_u8(value) : NULL;
    plat_lock(&env_lock);
    bool ok = n && (value ? v && setenv(n, v, 1) == 0 : unsetenv(n) == 0);
    plat_unlock(&env_lock);
    free(n);
    free(v);
    return ok || px_errno();
}

/* %NAME% as on Windows, $NAME and ${NAME} as in a shell, and "~" at the start. A name that has no value stays as it is. */
int plat_env_expand(const PlatChar *text, PlatChar *out, int cap) {
    if (cap <= 0) return 0;
    int n = 0;
    const wchar_t *p = text;
    out[0] = 0;
    if (p[0] == L'~' && (!p[1] || p[1] == L'/')) {
        n = px_wide_into(out, cap, px_home());
        p++;
    }
    while (*p) {
        const wchar_t *a = NULL, *next = NULL;
        size_t k = 0;
        if (*p == L'%') {
            a = p + 1;
            const wchar_t *e = wcschr(a, L'%');
            if (e && e > a) { k = (size_t)(e - a); next = e + 1; }
        } else if (*p == L'$') {
            bool brace = p[1] == L'{';
            a = p + 1 + brace;
            while ((a[k] >= L'a' && a[k] <= L'z') || (a[k] >= L'A' && a[k] <= L'Z') || a[k] == L'_' || (k && a[k] >= L'0' && a[k] <= L'9')) k++;
            if (brace && a[k] != L'}') k = 0;
            next = a + k + brace;
        }
        bool done = false;
        if (k && k < 256) {
            char name[1100];
            int m = plat_utf16_to_utf8(a, (int)k, name, sizeof name - 1);
            name[m] = 0;
            plat_lock(&env_lock);
            const char *v = m ? getenv(name) : NULL;
            if (!v && *p == L'%') {                       /* the Windows names that people type */
                v = !strcasecmp(name, "USERPROFILE") || !strcasecmp(name, "HOMEPATH") ? px_home() : !strcasecmp(name, "USERNAME") ? getenv("USER")
                  : !strcasecmp(name, "TEMP") || !strcasecmp(name, "TMP") ? (getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp") : NULL;
            }
            if (v) {
                int w = plat_utf8_to_utf16(v, -1, NULL, 0);
                if (n + w >= cap) { plat_unlock(&env_lock); px_fail(PLAT_ERR_INSUFFICIENT_BUFFER); return 0; }
                n += plat_utf8_to_utf16(v, -1, out + n, cap - n);
                p = next;
                done = true;
            }
            plat_unlock(&env_lock);
        }
        if (done) continue;
        if (n + 1 >= cap) { px_fail(PLAT_ERR_INSUFFICIENT_BUFFER); return 0; }
        out[n++] = *p++;
    }
    out[n] = 0;
    return n;
}

PlatChar *plat_env_block(void) {
    size_t n = 1;
    plat_lock(&env_lock);
    for (char **e = environ; e && *e; e++) n += strlen(*e) + 1;
    PlatChar *b = malloc((n + 1) * sizeof *b), *o = b;
    if (b) {
        for (char **e = environ; e && *e; e++) {
            if (!**e) continue;
            o += plat_utf8_to_utf16(*e, -1, o, (int)(b + n - o));
            *o++ = 0;
        }
        *o++ = 0;
        *o = 0;
    }
    plat_unlock(&env_lock);
    return b;
}
void plat_env_block_free(PlatChar *b) { free(b); }

int plat_search_path(const PlatChar *dir, const PlatChar *name, const PlatChar *ext, PlatChar *out, int cap) {
    char *d = dir ? px_u8(dir) : NULL, *n = px_u8(name), full[PATH_MAX], found[PATH_MAX];
    (void)ext;                                            /* a program has no extension here */
    int k = 0;
    if (cap > 0) out[0] = 0;
    if (n && d) {
        for (const char *s = d; *s && !k; s += *s == ':') {          /* one folder, or a list as in PATH */
            int one = (int)strcspn(s, ":");
            if (one && snprintf(full, sizeof full, "%.*s/%s", one, s, n) < (int)sizeof full) k = px_find_program(full, found, sizeof found);
            s += one;
        }
    } else if (n) k = px_find_program(n, found, sizeof found);
    if (k) k = px_wide_into(out, cap, found);
    else px_fail(PLAT_ERR_FILE_NOT_FOUND);
    free(d);
    free(n);
    return k;
}

int plat_cpu_count(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int)n : 1;
}

PlatChar **plat_args(int *argc) {
    *argc = 0;
#ifdef __linux__
    FILE *f = fopen("/proc/self/cmdline", "re");
    if (!f) return NULL;
    size_t n = 0, cap = 4096;
    char *b = malloc(cap);
    for (size_t k; b && (k = fread(b + n, 1, cap - n, f)) > 0; ) {
        n += k;
        if (n == cap) { char *m = realloc(b, cap *= 2); if (!m) break; b = m; }
    }
    fclose(f);
    if (!b) return NULL;
    int count = 0;
    for (size_t i = 0; i < n; i++) if (!b[i]) count++;
    PlatChar **v = calloc((size_t)count + 1, sizeof *v);
    for (size_t i = 0; v && i < n && *argc < count; i += strlen(b + i) + 1) v[(*argc)++] = px_wide(b + i);
    free(b);
    return v;
#else
    return NULL;
#endif
}
void plat_args_free(PlatChar **v) {
    if (!v) return;
    for (int i = 0; v[i]; i++) free(v[i]);
    free(v);
}

/* ---- there is no registry ---- */

bool plat_reg_string(PlatRegRoot root, const PlatChar *key, const PlatChar *value, bool expand, PlatChar *out, int cap) {
    (void)root; (void)key; (void)value; (void)expand;
    if (cap > 0) out[0] = 0;
    return px_fail(PLAT_ERR_FILE_NOT_FOUND);
}
bool plat_reg_dword(PlatRegRoot root, const PlatChar *key, const PlatChar *value, uint32_t *out) { (void)root; (void)key; (void)value; (void)out; return px_fail(PLAT_ERR_FILE_NOT_FOUND); }
bool plat_reg_key_exists(PlatRegRoot root, const PlatChar *key) { (void)root; (void)key; return false; }
bool plat_reg_subkeys(PlatRegRoot root, const PlatChar *key, PlatRegKeyFn fn, void *user) { (void)root; (void)key; (void)fn; (void)user; return false; }
bool plat_reg_values(PlatRegRoot root, const PlatChar *key, PlatRegValueFn fn, void *user) { (void)root; (void)key; (void)fn; (void)user; return false; }
