/* posix.h: what the files of src/plat/posix/ and src/plat/linux/ share. Only these files include it. */
#ifndef CONQUEROR_PLAT_POSIX_H
#define CONQUEROR_PLAT_POSIX_H

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>

#include "../plat_compat.h"
#include "../plat.h"
#include "../plat_fsinfo.h"
#include "../plat_watch.h"

/* ---- text ---- */

/* A path as the system takes it: UTF-8, on the stack when it is short. px_path returns false when there is no memory
 * or the path is empty, with the last error set. */
typedef struct PxPath { char *s; char small[512]; } PxPath;
bool px_path(PxPath *p, const wchar_t *w);
void px_path_free(PxPath *p);
char    *px_u8(const wchar_t *w);              /* a new string (free) */
char    *px_u8n(const wchar_t *w, int n);
wchar_t *px_wide(const char *s);               /* a new string (free) */
wchar_t *px_widen(const char *s, int n);
/* s into out. Returns the length, 0 when it does not fit. */
int      px_wide_into(wchar_t *out, int cap, const char *s);

/* ---- errors ---- */

PlatErr px_err_of(int e);                      /* an errno value as a PLAT_ERR_ code */
bool    px_errno(void);                        /* the last error from errno; always false, for "return px_errno();" */
bool    px_fail(PlatErr e);                    /* the same with a code */

/* ---- objects that can be waited for ----
 *
 * Each such object starts with a PxWait. It is ready when fd has something to read. An automatic event is read when a
 * wait returns for it. */
typedef struct PxWait { int fd; bool automatic; } PxWait;
int  px_signal_new(void);                      /* a file descriptor that px_signal_set makes ready; -1 on failure */
void px_signal_set(int fd);
void px_signal_clear(int fd);
void px_signal_close(int fd);

struct PlatEvent { PxWait w; char *name; bool fifo; };   /* name: the FIFO of a named event; fifo: the end that only sets it */
struct PlatThread { PxWait w; struct PxThread *t; };

/* A wait for a 32-bit word that another thread changes (Linux: futex). False after ms milliseconds. */
bool px_word_wait(uint32_t *word, uint32_t value, uint32_t ms);
void px_word_wake(uint32_t *word, int n);

/* ---- files ---- */

struct PlatFile {
    int fd;
    uint32_t flags;                            /* PLAT_OPEN_ and PLAT_SHARE_ values of the open */
    char *path;                                /* the path of the open, NULL for a pipe */
    bool delete_on_close;
    bool stream;                               /* a pipe, a socket or a terminal: a read can wait for a long time */
    int cancel;                                /* a px_signal that ends a read which waits (stream only), else -1 */
    void *dir;                                 /* the DIR of plat_dir_read_ids */
};
PlatFile *px_file(int fd, const char *path, uint32_t flags);   /* takes fd; NULL and the last error on failure */

uint64_t px_filetime(int64_t sec, long nsec);
void     px_timespec(uint64_t filetime, struct timespec *out);
/* What the system tells about an item. follow: the item that a link points to. */
typedef struct PxStat {
    uint32_t attrs, tag;
    uint64_t size, created, accessed, written, dev, ino;
    uint32_t links, mode;
    dev_t rdev;
} PxStat;
bool px_stat_at(int dirfd, const char *name, bool follow, PxStat *out);   /* false: errno */
bool px_stat_fd(int fd, PxStat *out);
/* The 64-bit id of an item: the inode number, mixed with the time when the item was made. A file system gives the inode
 * number of a deleted file to a new file at once, and Conqueror keeps tags and watch history by this id. */
uint64_t px_index(const PxStat *s);
/* The identity of a volume that stays the same after a restart (when the file system has one). */
uint64_t px_volume_id(uint64_t dev, const char *path, int fd);
/* Deletes the item at path with all its items. It does not follow links. 0 or an errno value of the first failure. */
int px_delete_tree(int dirfd, const char *name);
/* "/", the home folder or a mounted volume, in any spelling: never deleted or moved. */
bool px_protected(const char *path);
bool px_is_mount(const char *path);
/* Renames without a replace. 0 or an errno value (EEXIST when the target is there). */
int px_rename_new(const char *from, const char *to);
/* A copy of one file with its mode, times and extended attributes. cancel can be NULL. on_bytes can be NULL.
 * 0 or an errno value (ECANCELED); the target is then not there. */
int px_copy_file(const char *from, const char *to, bool replace, PlatAtomic *cancel, void (*on_bytes)(void *user, uint64_t n),
                 void *user);

#ifdef __linux__
/* name in the folder at is the link of a seed (linux/seed.c). A copy of it must have the bytes. */
bool lx_seed_link(int at, const char *name);
#endif

/* The folder for sockets and FIFOs: $XDG_RUNTIME_DIR/conqueror, mode 0700. When there is no runtime folder, a private
 * folder in /tmp that belongs to the user. False on failure. */
bool px_runtime_dir(char *out, size_t cap);
/* The home folder of the user. */
const char *px_home(void);
/* $name when it is an absolute path, else the home folder and fallback. */
void px_xdg(const char *name, const char *fallback, char *out, size_t cap);
/* Makes a folder and the folders above it (mode 0777 with the umask). 0 or an errno value. */
int px_make_dirs(const char *path, mode_t mode);

/* ---- processes ---- */

/* The arguments in a command line with Windows quoting (util.h win_arg_append). NULL-terminated, one allocation. */
char **px_argv(const wchar_t *cmdline, int *argc);
/* The program for a name: the name itself when it has a "/", else the first match in PATH. 0 when there is none. */
int px_find_program(const char *name, char *out, int cap);
/* Ends pid and all processes below it, the deepest first. */
void px_kill_tree(pid_t pid);

typedef struct PxSpawn {
    const char *exe;                           /* NULL: argv[0] through PATH */
    char *const *argv;
    char *const *envp;                         /* NULL: this process's environment */
    const char *cwd;
    int in, out, err;                          /* -1: /dev/null, -2: this process's own */
    int keep[4];                               /* more descriptors that the child gets with the same number, else -1 */
    bool low_priority;
    bool with_us;                              /* the child ends when Conqueror ends */
    bool session;                              /* its own session, so it lives on when Conqueror ends */
    int tty;                                   /* the terminal of the child (a new session), else -1 */
} PxSpawn;
/* Starts a program. -1 and errno when it cannot start. */
pid_t px_spawn(const PxSpawn *s);
/* A child that nobody waits for: it is read later, so that no dead process stays. */
void px_forget(pid_t pid);
/* The terminal program of the desktop and the word before a command, in out[0] and out[1]. Returns 1 or 2, 0: none. */
int px_terminal(const char **out);
/* Runs a program to its end, with its output in *out (UTF-8, free) when out is not NULL. Returns the exit code, -1. */
int px_run(char *const *argv, char **out, int timeout_ms);

#endif
