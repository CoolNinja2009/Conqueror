/* seed.c: files without their bytes, with FUSE (plat_seed.h).
 *
 * - A seed is a symbolic link to <state folder>/seeds/mnt/<identity>/<name>. One FUSE file system is mounted on "mnt". The identity is
 *   the text of PlatSeedId, so the link tells what the seed is, also without the helper. Without the helper the link leads nowhere: a
 *   program gets "No such file" and never zeros.
 * - The first file itself stays, without its bytes, in a folder "shell" on the same disk (its bytes are holes). So its permissions,
 *   its attributes and its number are the same when it comes back: a rename puts it in the place of the link.
 * - A program gets each block when this block is there. One thread for each open seed asks the host and reads a little ahead. When
 *   all blocks are there, the host calls plat_seeds_finish. When all programs close the file before that, the bytes go again.
 *
 * Locks, in this order: PlatSeeds.lock (the table), File.lock, PlatSeeds.places (the list of shell folders). No lock is held during a call of the host. */
#include "fusefs.h"

#include <dirent.h>
#include <linux/fs.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/uio.h>
#include <sys/vfs.h>
#include <sys/xattr.h>
#include <signal.h>

#include "../plat_seed.h"

#define MAX_IO (1u << 20)
#define IN_SIZE (MAX_IO + 8192)
#define MAX_THREADS 24
#define AHEAD 4u                        /* the blocks that come before a program asks for them */
#define IDLE_S 20                       /* the host waits so long for the next wish of a program */
#define KEY_CAP 160
#define FILE_BIT 1u                     /* a node: the address of a File, with this bit for the file and without it for its folder */
#define TEMP ".conqueror-seed-"
#define ATTR_CHANGED "user.conqueror.changed"   /* on a shell: a program changed it, so it is the only copy of its bytes */

typedef struct File {
    struct File *next;
    PlatSeedId id;
    char key[KEY_CAP];                  /* the identity as text: the name of the folder in the mount and of the shell */
    uint64_t lookups;                   /* PlatSeeds.lock, also refs and listed */
    int refs;
    bool listed, held;                  /* held: one more reference, from the last byte until the file is at its place */
    pthread_mutex_t lock;
    pthread_cond_t change;
    char *shell;                        /* the path of the first file */
    int fd;                             /* the open shell, -1 */
    int opens, writers;
    uint32_t blocks, have, wish, last;  /* wish: a program waits for this block. last: the last block that a program read */
    bool stale;                         /* a write failed: the cache of the kernel is not the file */
    bool wished, all, feeding, whole, changed, published;     /* all: every block is needed. whole: an ordinary file from now on */
    uint32_t failed;                    /* the number of feeds that ended without all */
    PlatErr error;
    char program[96];
    uint8_t *state;                     /* 1: the block is there */
} File;

typedef struct Handle { File *f; bool writes; } Handle;

struct PlatSeeds {
    PlatSeedHost host;
    char dir[PATH_MAX], mnt[PATH_MAX];  /* <state folder>/seeds, and the mount in it */
    int dev, comm;
    bool dead;
    pthread_mutex_t lock, places;
    pthread_cond_t quiet;
    File *files;
    char **shells;                      /* the folders for shells that are known */
    int nshells, threads, idle, feeds;
};

static int exchange(const char *a, const char *b) {
#ifdef SYS_renameat2
    return syscall(SYS_renameat2, AT_FDCWD, a, AT_FDCWD, b, RENAME_EXCHANGE) ? errno : 0;
#else
    (void)a; (void)b;
    return ENOSYS;
#endif
}
static bool dir_of(const char *path, char out[PATH_MAX]) {
    const char *s = strrchr(path, '/');
    if (!s || (size_t)(s - path) >= PATH_MAX) return false;
    memcpy(out, path, (size_t)(s - path));
    out[s - path] = 0;
    if (s == path) strcpy(out, "/");
    return true;
}
static void sync_dir(const char *dir) { const int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC); if (fd >= 0) { fsync(fd); close(fd); } }
static bool starts(const char *path, const char *dir) { const size_t n = strlen(dir); return !strncmp(path, dir, n) && (!path[n] || path[n] == '/' || (n && dir[n - 1] == '/')); }

/* ---- the identity ------------------------------------------------------------------------------------------------------------------ */

static void key_of(const PlatSeedId *id, char out[KEY_CAP]) {
    int n = snprintf(out, KEY_CAP, "%llx-%llx-%llx-%o-", (unsigned long long)id->seed, (unsigned long long)id->size, (unsigned long long)id->written, id->mode & 07777);
    for (int i = 0; i < 32; i++) n += snprintf(out + n, (size_t)(KEY_CAP - n), "%02x", id->sha[i]);
}
static bool id_of_key(const char *s, size_t len, PlatSeedId *id) {
    char t[KEY_CAP], back[KEY_CAP], *e;
    if (len >= sizeof t) return false;
    memcpy(t, s, len);
    t[len] = 0;
    memset(id, 0, sizeof *id);
    id->seed = strtoull(t, &e, 16);
    if (*e++ != '-') return false;
    id->size = strtoull(e, &e, 16);
    if (*e++ != '-') return false;
    id->written = strtoull(e, &e, 16);
    if (*e++ != '-') return false;
    id->mode = (uint32_t)strtoul(e, &e, 8);
    if (*e++ != '-' || strlen(e) != 64) return false;
    for (int i = 0; i < 32; i++) { char two[3] = { e[i * 2], e[i * 2 + 1], 0 }; id->sha[i] = (uint8_t)strtoul(two, NULL, 16); }
    key_of(id, back);                                        /* only the one correct spelling */
    return !strcmp(back, t) && id->size && id->size <= PLAT_SEED_MOST;
}
/* The identity in the target of a link: ".../seeds/mnt/<identity>/<name>". */
static bool id_of_link_at(int at, const char *path, PlatSeedId *id) {
    char to[PATH_MAX];
    const ssize_t n = readlinkat(at, path, to, sizeof to - 1);
    if (n <= 0) return false;
    to[n] = 0;
    char *name = strrchr(to, '/');
    if (!name || name == to) return false;
    *name = 0;
    char *key = strrchr(to, '/');
    if (!key || key - to < 10 || strncmp(key - 10, "/seeds/mnt", 10)) return false;
    return id_of_key(key + 1, strlen(key + 1), id);
}
static bool id_of_link(const char *path, PlatSeedId *id) { return id_of_link_at(AT_FDCWD, path, id); }
bool lx_seed_link(int at, const char *name) { PlatSeedId id; return id_of_link_at(at, name, &id); }
static bool is_link_of(const char *path, const PlatSeedId *id) {
    PlatSeedId is;
    return id_of_link(path, &is) && is.seed == id->seed && !memcmp(is.sha, id->sha, 32);
}

bool plat_seed_read(const PlatChar *path, PlatSeedId *out) {
    PxPath u;
    if (!px_path(&u, path)) return false;
    const bool ok = id_of_link(u.s, out);
    px_path_free(&u);
    return ok;
}

/* ---- which files ----------------------------------------------------------------------------------------------------------------------- */

static bool good_disk(const char *dir) {
    /* local file systems with links, holes and the exchange of two names */
    static const uint32_t good[] = { 0xEF53 /* ext4 */, 0x9123683E /* btrfs */, 0x58465342 /* xfs */, 0xF2F52010 /* f2fs */,
                                     0x01021994 /* tmpfs */, 0x2FC12FC1 /* zfs */, 0xCA451A4E /* bcachefs */ };
    struct statfs f;
    if (statfs(dir, &f)) return false;
    for (size_t i = 0; i < sizeof good / sizeof *good; i++) if (good[i] == (uint32_t)f.f_type) return true;
    return false;
}
/* Folders of the system, and folders where programs expect their own files. */
static bool good_place(const char *dir) {
    static const char *const no[] = { "/usr", "/etc", "/bin", "/sbin", "/lib", "/lib64", "/boot", "/dev", "/proc", "/sys", "/run", "/snap", "/var/lib", "/nix" };
    static const char *const no_home[] = { ".config", ".cache", ".ssh", ".gnupg", ".local/state", ".local/share/Trash", ".local/share/keyrings" };
    char p[PATH_MAX];
    for (size_t i = 0; i < sizeof no / sizeof *no; i++) if (starts(dir, no[i]) && !starts(dir, "/run/media")) return false;      /* the drives of the user */
    for (size_t i = 0; i < sizeof no_home / sizeof *no_home; i++) {
        snprintf(p, sizeof p, "%s/%s", px_home(), no_home[i]);
        if (starts(dir, p)) return false;
    }
    const char *git = strstr(dir, "/.git");
    if (git && (!git[5] || git[5] == '/')) return false;
    return !strstr(dir, "/.Trash-") && !strstr(dir, "/.conqueror-seeds") && !strstr(dir, "/seeds/shell") && !strstr(dir, "/seeds/mnt");
}

static PlatSeedNo can_be_in(const char *dir) {
    char real[PATH_MAX], exe[PATH_MAX];
    struct stat st;
    if (access("/dev/fuse", R_OK | W_OK) || !fuse_program(exe, sizeof exe)) return PLAT_SEED_NO_SYSTEM;
    if (!realpath(dir, real) || stat(real, &st) || !S_ISDIR(st.st_mode)) return PLAT_SEED_NO_PLACE;
    if (!good_disk(real)) return PLAT_SEED_NO_DISK;
    return good_place(real) && !access(real, W_OK | X_OK) ? PLAT_SEED_YES : PLAT_SEED_NO_PLACE;
}
PlatSeedNo plat_seed_can_be_in(const PlatChar *dir) {
    PxPath u;
    if (!px_path(&u, dir)) return PLAT_SEED_NO_PLACE;
    const PlatSeedNo no = can_be_in(u.s);
    px_path_free(&u);
    return no;
}

PlatSeedNo plat_seed_can(const PlatChar *path) {
    PxPath u;
    char dir[PATH_MAX];
    struct stat st;
    PlatSeedId id;
    if (!px_path(&u, path)) return PLAT_SEED_NO_FILE;
    PlatSeedNo no = PLAT_SEED_YES;
    if (id_of_link(u.s, &id)) no = PLAT_SEED_IS_SEED;
    else if (lstat(u.s, &st) || !S_ISREG(st.st_mode) || !dir_of(u.s, dir)) no = PLAT_SEED_NO_FILE;
    else if ((no = can_be_in(dir)) == PLAT_SEED_YES) {
        if (st.st_nlink > 1) no = PLAT_SEED_NO_LINKS;
        else if (!st.st_size || st.st_uid != geteuid() || access(u.s, R_OK | W_OK) || (st.st_mode & (S_ISUID | S_ISGID))) no = PLAT_SEED_NO_ATTRS;
    }
    px_path_free(&u);
    return no;
}

static bool attr_text(const char *path, const char *name, char *out, int cap) {
    const ssize_t n = getxattr(path, name, out, (size_t)cap - 1);
    out[n > 0 ? n : 0] = 0;
    return n > 0 && (!strncasecmp(out, "https://", 8) || !strncasecmp(out, "http://", 7));
}
bool plat_seed_origin(const PlatChar *path, char *url, char *page, int cap) {
    PxPath u;
    if (!px_path(&u, path)) return false;
    if (!attr_text(u.s, "user.xdg.referrer.url", page, cap)) page[0] = 0;
    const bool ok = attr_text(u.s, "user.xdg.origin.url", url, cap);
    px_path_free(&u);
    return ok;
}
void plat_seed_mark_web(const PlatChar *path) { (void)path; }          /* a link cannot have such an attribute */
uint32_t plat_seed_mode(const PlatChar *path) {
    PxPath u;
    struct stat st;
    uint32_t m = 0644;
    if (!px_path(&u, path)) return m;
    if (!lstat(u.s, &st)) m = st.st_mode & 07777;
    px_path_free(&u);
    return m;
}

/* ---- the shells ------------------------------------------------------------------------------------------------------------------------------ */

static void shells_add(PlatSeeds *p, const char *dir, bool save) {       /* p->places is held */
    for (int i = 0; i < p->nshells; i++) if (!strcmp(p->shells[i], dir)) return;
    char **g = realloc(p->shells, (size_t)(p->nshells + 1) * sizeof *g), *d = strdup(dir);
    if (g) p->shells = g;
    if (!g || !d) { free(d); return; }
    p->shells[p->nshells++] = d;
    if (!save || strchr(dir, '\n')) return;
    char list[PATH_MAX + 8];
    snprintf(list, sizeof list, "%s/shells", p->dir);
    FILE *f = fopen(list, "ae");
    if (f) { fprintf(f, "%s\n", dir); fflush(f); fsync(fileno(f)); fclose(f); }
}

/* The folder for the shell of a file in dir: on the same disk, so that a rename can move the file. */
static bool shell_dir(PlatSeeds *p, const char *dir, char out[PATH_MAX]) {
    struct stat st, up;
    char at[PATH_MAX], best[PATH_MAX] = "";
    if (stat(dir, &st) || !realpath(dir, at)) return false;
    if (!stat(p->dir, &up) && up.st_dev == st.st_dev) snprintf(out, PATH_MAX, "%.4000s/shell", p->dir);
    else {
        for (;;) {                                                       /* the highest folder of this disk where the user can write */
            if (stat(at, &up) || up.st_dev != st.st_dev) break;
            if (!access(at, W_OK | X_OK) && !(up.st_mode & S_ISVTX)) strcpy(best, at);
            char next[PATH_MAX];
            if (!strcmp(at, "/") || !dir_of(at, next)) break;
            strcpy(at, next);
        }
        if (!best[0]) return false;
        snprintf(out, PATH_MAX, "%.4000s/.conqueror-seeds", best);
    }
    const int e = px_make_dirs(out, 0700);
    if (e && e != EEXIST) return false;
    pthread_mutex_lock(&p->places);
    shells_add(p, out, true);
    pthread_mutex_unlock(&p->places);
    return true;
}

static bool punch(int fd, uint64_t size) { return !fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, 0, (off_t)size); }

/* The path of the shell of a seed (free), NULL when there is none. */
static char *shell_find(PlatSeeds *p, const char *key) {
    char *out = NULL;
    pthread_mutex_lock(&p->places);
    for (int i = 0; i < p->nshells && !out; i++) {
        char *s;
        struct stat st;
        if (asprintf(&s, "%s/%s", p->shells[i], key) < 0) continue;
        if (!lstat(s, &st) && S_ISREG(st.st_mode)) out = s; else free(s);
    }
    pthread_mutex_unlock(&p->places);
    return out;
}
/* A new shell, on the disk of the seed when its place is known. */
static char *shell_make(PlatSeeds *p, const PlatSeedId *id, const char *key) {
    char dir[PATH_MAX], up[PATH_MAX], *out = NULL;
    wchar_t *w = malloc(PATH_MAX * sizeof *w);
    char *at = w && p->host.where && p->host.where(p->host.user, id, w, PATH_MAX) ? px_u8(w) : NULL;
    free(w);
    if (!at || !dir_of(at, up) || !shell_dir(p, up, dir)) snprintf(dir, sizeof dir, "%.4000s/shell", p->dir);
    free(at);
    px_make_dirs(dir, 0700);
    if (asprintf(&out, "%s/%s", dir, key) < 0) return NULL;
    const int fd = open(out, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    const bool ok = fd >= 0 && !ftruncate(fd, (off_t)id->size) && !fchmod(fd, id->mode ? id->mode & 0777 : 0644);
    if (fd >= 0) close(fd);
    if (ok) return out;
    if (fd >= 0) unlink(out);
    free(out);
    return NULL;
}

/* ---- the files --------------------------------------------------------------------------------------------------------------------------------- */

static File *file_get(PlatSeeds *p, const PlatSeedId *id, uint64_t lookups) {      /* one more reference */
    char key[KEY_CAP];
    key_of(id, key);
    pthread_mutex_lock(&p->lock);
    File *f = p->files;
    while (f && (!f->listed || strcmp(f->key, key))) f = f->next;
    if (!f && (f = calloc(1, sizeof *f)) != NULL) {
        f->id = *id;
        strcpy(f->key, key);
        f->fd = -1;
        f->blocks = (uint32_t)((id->size + PLAT_SEED_BLOCK - 1) / PLAT_SEED_BLOCK);
        f->state = calloc(f->blocks, 1);
        pthread_mutex_init(&f->lock, NULL);
        pthread_condattr_t a;
        pthread_condattr_init(&a);
        pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
        pthread_cond_init(&f->change, &a);
        pthread_condattr_destroy(&a);
        f->listed = true;
        f->next = p->files;
        p->files = f;
        if (!f->state) { p->files = f->next; free(f); f = NULL; }
    }
    if (f) { f->refs++; f->lookups += lookups; }
    pthread_mutex_unlock(&p->lock);
    return f;
}
static void file_free(File *f) {
    if (f->fd >= 0) close(f->fd);
    pthread_mutex_destroy(&f->lock);
    pthread_cond_destroy(&f->change);
    free(f->shell);
    free(f->state);
    free(f);
}
static void hold(PlatSeeds *p, File *f, bool on) {                       /* the caller has a reference too */
    pthread_mutex_lock(&p->lock);
    pthread_mutex_lock(&f->lock);
    on = on && !f->published;                                            /* nothing would end it */
    pthread_mutex_unlock(&f->lock);
    if (f->held != on) { f->held = on; f->refs += on ? 1 : -1; }
    pthread_mutex_unlock(&p->lock);
}
static void file_put(PlatSeeds *p, File *f, uint64_t lookups) {
    pthread_mutex_lock(&p->lock);
    f->lookups = f->lookups > lookups ? f->lookups - lookups : 0;
    if (!lookups) f->refs--;
    const bool last = !f->refs && !f->lookups;
    for (File **at = &p->files; last && *at; at = &(*at)->next) if (*at == f) { *at = f->next; break; }
    pthread_mutex_unlock(&p->lock);
    if (last) file_free(f);
}

/* Opens the shell. Bytes from an earlier use are not known to be correct, so they go. f->lock is held. 0 or an errno value. */
static int shell_open(PlatSeeds *p, File *f) {
    if (f->fd >= 0) return 0;
    if (f->published) return ESTALE;                                     /* the kernel looks for the name again and finds the real file */
    if (!f->shell) f->shell = shell_find(p, f->key);
    if (!f->shell) f->shell = shell_make(p, &f->id, f->key);
    if (!f->shell) return EIO;
    struct stat st;
    int fd = open(f->shell, O_RDWR | O_CLOEXEC);
    if (fd < 0 && errno == EACCES && !lstat(f->shell, &st)) {            /* a program made it read-only */
        chmod(f->shell, (st.st_mode & 07777) | S_IWUSR);
        fd = open(f->shell, O_RDWR | O_CLOEXEC);
        chmod(f->shell, st.st_mode & 07777);
    }
    if (fd < 0) { const int e = errno; free(f->shell); f->shell = NULL; return e; }
    char mark;
    if (fgetxattr(fd, ATTR_CHANGED, &mark, 1) == 1) { f->fd = fd; f->whole = f->changed = true; f->have = f->blocks; return 0; }
    if (fstat(fd, &st) || ((uint64_t)st.st_size != f->id.size && ftruncate(fd, (off_t)f->id.size)) || !punch(fd, f->id.size)) { close(fd); return EIO; }
    memset(f->state, 0, f->blocks);
    f->have = 0;
    f->fd = fd;
    return 0;
}
/* Nobody uses the file: the blocks that came go again. A file that is at its place keeps its bytes. f->lock is held. */
static void shell_close(File *f) {
    if (f->fd < 0 || f->opens || f->feeding || (f->whole && !f->published) || (f->all && !f->whole)) return;
    if (f->have && !f->whole) punch(f->fd, f->id.size);
    close(f->fd);
    f->fd = -1;
    f->have = 0;
    memset(f->state, 0, f->blocks);
}

/* ---- the bytes ------------------------------------------------------------------------------------------------------------------------------------ */

static void after(struct timespec *t, int s) { clock_gettime(CLOCK_MONOTONIC, t); t->tv_sec += s; }

typedef struct Feed { PlatSeeds *p; File *f; } Feed;

static int64_t feed_next(void *to) {
    Feed *d = to;
    File *f = d->f;
    struct timespec t;
    int64_t block = -1;
    after(&t, IDLE_S);
    pthread_mutex_lock(&f->lock);
    while (!d->p->dead && f->have < f->blocks && !f->whole) {
        if (f->wished && f->state[f->wish]) f->wished = false;
        if (f->wished) { block = f->wish; break; }
        if (f->all) { for (uint32_t i = 0; i < f->blocks && block < 0; i++) if (!f->state[i]) block = i; break; }
        if (!f->opens) break;
        for (uint32_t i = f->last; i < f->blocks && i <= f->last + AHEAD && block < 0; i++) if (!f->state[i]) block = i;
        /* the half is there: get the others too, so that the file comes back (the kernel can have some blocks and asks for them no more) */
        for (uint32_t i = 0; f->have * 2 >= f->blocks && i < f->blocks && block < 0; i++) if (!f->state[i]) block = i;
        if (block >= 0 || pthread_cond_timedwait(&f->change, &f->lock, &t) == ETIMEDOUT) break;
    }
    pthread_mutex_unlock(&f->lock);
    return block;
}
static bool feed_put(void *to, uint32_t block, const void *bytes, uint32_t n) {
    Feed *d = to;
    File *f = d->f;
    const uint64_t at = (uint64_t)block * PLAT_SEED_BLOCK;
    if (block >= f->blocks || at + n > f->id.size || (n != PLAT_SEED_BLOCK && at + n != f->id.size)) return false;
    pthread_mutex_lock(&f->lock);
    const bool skip = f->state[block] || f->whole;
    const int fd = f->fd;
    pthread_mutex_unlock(&f->lock);
    if (skip) return true;
    int e = 0;
    for (uint32_t k = 0; k < n && !e;) {                                  /* fd stays open while the feed runs */
        const ssize_t w = pwrite(fd, (const char *)bytes + k, n - k, (off_t)(at + k));
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) e = w ? errno : EIO; else k += (uint32_t)w;
    }
    pthread_mutex_lock(&f->lock);
    if (!e && !f->state[block]) { f->state[block] = 1; f->have++; }
    if (e == ENOSPC || e == EDQUOT) f->error = PLAT_ERR_DISK_FULL;
    pthread_cond_broadcast(&f->change);
    const bool more = !e && !d->p->dead;
    pthread_mutex_unlock(&f->lock);
    return more;
}

/* The path of the file for the user, to free. NULL: a second link to a file that came back, so a change has no place to go. */
static char *home_of(PlatSeeds *p, const File *f) {
    wchar_t *w = malloc(PATH_MAX * sizeof *w);
    char *at = w && p->host.where && p->host.where(p->host.user, &f->id, w, PATH_MAX) ? px_u8(w) : NULL;
    free(w);
    return at;
}
static bool can_change(PlatSeeds *p, File *f) {
    pthread_mutex_lock(&f->lock);
    const bool done = f->changed;
    pthread_mutex_unlock(&f->lock);
    char *at = done ? NULL : home_of(p, f);
    const bool can = done || at;
    free(at);
    return can;
}

static void *feed(void *arg) {
    Feed d = *(Feed *)arg;
    PlatSeeds *p = d.p;
    File *f = d.f;
    free(arg);
    PlatSeedAsk ask = { .to = &d, .next = feed_next, .put = feed_put };
    pthread_mutex_lock(&f->lock);
    px_wide_into(ask.program, 96, f->program);
    f->error = PLAT_ERR_SUCCESS;
    pthread_mutex_unlock(&f->lock);
    const PlatErr e = p->host.give(p->host.user, &f->id, &ask);
    char *at = home_of(p, f);                                             /* without a place, the bytes stay only while the file is open */
    const bool home = at != NULL;
    free(at);
    pthread_mutex_lock(&f->lock);
    f->feeding = false;
    if (f->error != PLAT_ERR_DISK_FULL) f->error = e;
    const bool all = home && f->have == f->blocks && !f->whole;
    if (!home) f->all = false;
    if (all) f->whole = true;
    else if (e || f->error || p->dead) f->failed++;
    if (e) f->all = false;
    pthread_cond_broadcast(&f->change);
    shell_close(f);
    pthread_mutex_unlock(&f->lock);
    if (all) hold(p, f, true);
    pthread_mutex_lock(&f->lock);
    const bool there = f->published;                                       /* plat_seeds_fill was faster */
    pthread_mutex_unlock(&f->lock);
    if (all && !there && !p->dead) p->host.finish(p->host.user, &f->id, L"");
    file_put(p, f, 0);
    pthread_mutex_lock(&p->lock);
    if (!--p->feeds) pthread_cond_broadcast(&p->quiet);
    pthread_mutex_unlock(&p->lock);
    return NULL;
}

static bool feed_start(PlatSeeds *p, File *f) {                           /* f->lock is held */
    pthread_t t;
    pthread_attr_t a;
    Feed *d = malloc(sizeof *d);
    if (!d) return false;
    *d = (Feed){ p, f };
    /* the order of the locks: the counts first, with f->lock free */
    f->feeding = true;
    pthread_mutex_unlock(&f->lock);
    pthread_mutex_lock(&p->lock);
    const bool dead = p->dead;
    if (!dead) { f->refs++; p->feeds++; }
    pthread_mutex_unlock(&p->lock);
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    const bool ok = !dead && !pthread_create(&t, &a, feed, d);
    pthread_attr_destroy(&a);
    if (!ok) {
        free(d);
        if (!dead) {
            pthread_mutex_lock(&p->lock);
            f->refs--;
            if (!--p->feeds) pthread_cond_broadcast(&p->quiet);
            pthread_mutex_unlock(&p->lock);
        }
    }
    pthread_mutex_lock(&f->lock);
    if (!ok) { f->feeding = false; f->failed++; pthread_cond_broadcast(&f->change); }
    return ok;
}

/* Waits until the blocks from first to last are there. all: every block of the file. 0 or an errno value. */
static int need(PlatSeeds *p, File *f, uint32_t first, uint32_t last, bool all) {
    int e = 0;
    pthread_mutex_lock(&f->lock);
    if (all) f->all = true;
    if (first > f->last || first + AHEAD < f->last) f->last = first;
    f->last = last > f->last ? last : f->last;
    const uint32_t failed = f->failed;
    while (!f->whole && !p->dead) {
        int64_t missing = -1;
        if (all) {
            if (f->have < f->blocks) missing = 0;
            else if (!f->feeding) break;                                   /* no place for the file any more */
        }
        for (uint32_t i = first; !all && i <= last && missing < 0; i++) if (!f->state[i]) missing = i;
        if (missing < 0 && !all) {
            pthread_cond_broadcast(&f->change);                            /* the feed reads ahead */
            if (!f->feeding && f->have < f->blocks && f->failed == failed) {
                if (f->have * 2 >= f->blocks) feed_start(p, f);
                else for (uint32_t i = last; i < f->blocks && i <= last + AHEAD; i++) if (!f->state[i]) { feed_start(p, f); break; }
            }
            break;
        }
        if (f->failed != failed) { e = f->error == PLAT_ERR_DISK_FULL ? ENOSPC : EIO; break; }
        if (!all && !f->wished) { f->wished = true; f->wish = (uint32_t)missing; }
        pthread_cond_broadcast(&f->change);
        if (!f->feeding) { feed_start(p, f); continue; }
        struct timespec t;
        after(&t, 5);
        pthread_cond_timedwait(&f->change, &f->lock, &t);
    }
    if (!e && p->dead && !f->whole) e = EIO;
    pthread_mutex_unlock(&f->lock);
    return e;
}

/* ---- the protocol --------------------------------------------------------------------------------------------------------------------------------- */

static bool reply(PlatSeeds *p, uint64_t unique, int err, const void *a, size_t an) {
    struct fuse_out_header h = { .len = (uint32_t)(sizeof h + (err ? 0 : an)), .error = -err, .unique = unique };
    struct iovec v[2] = { { &h, sizeof h }, { (void *)(uintptr_t)a, an } };
    return writev(p->dev, v, err || !an ? 1 : 2) >= 0;
}
static File *file_of(uint64_t node) { return node == FUSE_ROOT_ID ? NULL : (File *)(uintptr_t)(node & ~(uint64_t)FILE_BIT); }
static bool is_file(uint64_t node) { return node != FUSE_ROOT_ID && (node & FILE_BIT); }

static int attr_of(PlatSeeds *p, uint64_t node, struct fuse_attr *a) {
    struct stat st;
    memset(&st, 0, sizeof st);
    if (!is_file(node)) {
        st.st_mode = S_IFDIR | 0500;
        st.st_nlink = 2;
        st.st_uid = geteuid();
        st.st_gid = getegid();
        st.st_ino = node;
        st.st_blksize = 4096;
        fuse_to_attr(&st, a);
        return 0;
    }
    File *f = file_of(node);
    pthread_mutex_lock(&f->lock);
    if (f->published && f->fd < 0) { pthread_mutex_unlock(&f->lock); return ESTALE; }
    if (!f->shell) f->shell = shell_find(p, f->key);
    if (f->fd >= 0 ? fstat(f->fd, &st) : f->shell ? lstat(f->shell, &st) : 1) {
        st.st_mode = S_IFREG | (f->id.mode ? f->id.mode & 0777 : 0644);
        st.st_uid = geteuid();
        st.st_gid = getegid();
        st.st_nlink = 1;
        st.st_blksize = 4096;
    }
    if (!f->changed) {
        st.st_size = (off_t)f->id.size;
        px_timespec(f->id.written, &st.st_mtim);
        st.st_blocks = (blkcnt_t)((f->id.size + 511) / 512);              /* a tool that copies must not look for holes */
    }
    st.st_ino = node;
    pthread_mutex_unlock(&f->lock);
    fuse_to_attr(&st, a);
    return 0;
}

static void do_lookup(PlatSeeds *p, const struct fuse_in_header *h, const char *name) {
    struct fuse_entry_out o = { 0 };
    PlatSeedId id;
    File *f = NULL;
    uint64_t node = 0;
    if (h->nodeid == FUSE_ROOT_ID) {
        if (id_of_key(name, strlen(name), &id) && (f = file_get(p, &id, 1)) != NULL) { node = (uintptr_t)f; file_put(p, f, 0); }
    } else if (!is_file(h->nodeid)) {
        f = file_of(h->nodeid);
        pthread_mutex_lock(&p->lock);
        f->lookups++;
        pthread_mutex_unlock(&p->lock);
        node = h->nodeid | FILE_BIT;
    }
    const int e = f ? attr_of(p, node, &o.attr) : ENOENT;
    o.nodeid = node;                                                       /* no time: a file that came back leaves this file system */
    if ((!reply(p, h->unique, e, &o, OUT_ENTRY) || e) && f) file_put(p, f, 1);      /* after an error the kernel forgets nothing */
}

static void do_getattr(PlatSeeds *p, const struct fuse_in_header *h) {
    struct fuse_attr_out o = { 0 };
    const int e = attr_of(p, h->nodeid, &o.attr);
    reply(p, h->unique, e, &o, OUT_ATTR);
}

/* The name of the program that sent a request. */
static void program_of(uint32_t pid, char out[96]) {
    char path[64], exe[PATH_MAX];
    out[0] = 0;
    if (!pid || pid == (uint32_t)getpid()) return;
    snprintf(path, sizeof path, "/proc/%u/exe", pid);
    const ssize_t n = readlink(path, exe, sizeof exe - 1);
    if (n > 0) { exe[n] = 0; const char *s = strrchr(exe, '/'); snprintf(out, 96, "%.95s", s ? s + 1 : exe); return; }
    snprintf(path, sizeof path, "/proc/%u/comm", pid);
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    const ssize_t k = fd >= 0 ? read(fd, out, 95) : 0;
    if (fd >= 0) close(fd);
    out[k > 0 ? k : 0] = 0;
    out[strcspn(out, "\n")] = 0;
}

static void handle_close(PlatSeeds *p, Handle *x) {
    File *f = x->f;
    pthread_mutex_lock(&f->lock);
    f->opens--;
    if (x->writes) f->writers--;
    const bool finish = f->whole && !f->published && !p->dead;
    pthread_cond_broadcast(&f->change);
    shell_close(f);
    pthread_mutex_unlock(&f->lock);
    if (finish) p->host.finish(p->host.user, &f->id, L"");
    file_put(p, f, 0);
    free(x);
}

static void do_open(PlatSeeds *p, const struct fuse_in_header *h, const struct fuse_open_in *in) {
    struct fuse_open_out o = { .open_flags = FOPEN_KEEP_CACHE | NO_FLUSH };
    File *f = is_file(h->nodeid) ? file_of(h->nodeid) : NULL;
    Handle *x = f ? calloc(1, sizeof *x) : NULL;
    if (!x) { reply(p, h->unique, f ? ENOMEM : EISDIR, NULL, 0); return; }
    x->writes = (in->flags & O_ACCMODE) != O_RDONLY;
    if (x->writes && !can_change(p, f)) { free(x); reply(p, h->unique, EROFS, NULL, 0); return; }
    pthread_mutex_lock(&p->lock);
    f->refs++;
    pthread_mutex_unlock(&p->lock);
    pthread_mutex_lock(&f->lock);
    int e = shell_open(p, f);
    if (!e) {
        x->f = f;
        f->opens++;
        if (x->writes) f->writers++;
        if (!f->feeding) { program_of(h->pid, f->program); f->last = 0; }
        if (f->stale) { o.open_flags &= ~(uint32_t)FOPEN_KEEP_CACHE; f->stale = false; }
    }
    pthread_mutex_unlock(&f->lock);
    if (e) { file_put(p, f, 0); free(x); }
    o.fh = (uintptr_t)x;
    if (!reply(p, h->unique, e, &o, OUT_OPEN) && !e) handle_close(p, x);
}

static void do_read(PlatSeeds *p, const struct fuse_in_header *h, const struct fuse_read_in *in, char *out) {
    File *f = ((Handle *)(uintptr_t)in->fh)->f;
    uint32_t n = in->size < MAX_IO ? in->size : MAX_IO, got = 0;
    int e = 0;
    pthread_mutex_lock(&f->lock);
    const bool whole = f->whole;
    pthread_mutex_unlock(&f->lock);
    if (!whole) {
        if (in->offset >= f->id.size) n = 0;
        else if (in->offset + n > f->id.size) n = (uint32_t)(f->id.size - in->offset);
        if (n) e = need(p, f, (uint32_t)(in->offset / PLAT_SEED_BLOCK), (uint32_t)((in->offset + n - 1) / PLAT_SEED_BLOCK), false);
    }
    while (!e && got < n) {
        const ssize_t k = pread(f->fd, out + got, n - got, (off_t)(in->offset + got));      /* open while the handle is open */
        if (k < 0 && errno == EINTR) continue;
        if (k < 0) e = errno;
        if (k <= 0) break;
        got += (uint32_t)k;
    }
    reply(p, h->unique, e, out, got);
}

static PlatErr finish(PlatSeeds *p, File *f, const char *path);

/* Before a program changes the bytes: all of them must be there. Then the file goes to its place at once, so that a change is never
 * only in the shell. When that is not possible now, a mark on the shell tells that it is not a copy of a source any more. empty: the
 * program removes all bytes, so none has to come. The caller has the file open. 0 or an errno value. */
static int ready_to_change(PlatSeeds *p, File *f, bool empty) {
    int e = 0;
    pthread_mutex_lock(&f->lock);
    bool done = f->changed;
    pthread_mutex_unlock(&f->lock);
    if (done) return 0;
    char *at = home_of(p, f);
    if (!at) return EROFS;                                                   /* the program gets an error, and not a change that nobody finds */
    pthread_mutex_lock(&f->lock);
    done = f->changed;
    if (!done && empty) {
        f->whole = true;
        pthread_cond_broadcast(&f->change);
        while (f->feeding) pthread_cond_wait(&f->change, &f->lock);         /* a last block must not come after the change */
        if (ftruncate(f->fd, 0)) e = errno;
        f->changed = !e;
    }
    pthread_mutex_unlock(&f->lock);
    if (!done && !e && !empty) e = need(p, f, 0, f->blocks - 1, true);
    if (done || e) { free(at); return e; }
    hold(p, f, true);
    wchar_t *to = finish(p, f, at) == PLAT_ERR_SUCCESS ? px_wide(at) : NULL;
    if (to) p->host.finish(p->host.user, &f->id, to);                       /* the link is gone, so the host needs the path */
    free(to);
    free(at);
    pthread_mutex_lock(&f->lock);
    if (!f->published && fsetxattr(f->fd, ATTR_CHANGED, "1", 1, 0)) e = errno;
    if (!e) f->changed = true;
    pthread_mutex_unlock(&f->lock);
    return e;
}

static void do_write(PlatSeeds *p, const struct fuse_in_header *h, const struct fuse_write_in *in) {
    struct fuse_write_out o = { .size = in->size };
    File *f = ((Handle *)(uintptr_t)in->fh)->f;
    int e = ready_to_change(p, f, false);
    for (uint32_t k = 0; !e && k < in->size;) {
        const ssize_t w = pwrite(f->fd, (const char *)in + IN_WRITE + k, in->size - k, (off_t)(in->offset + k));
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) e = w ? errno : EIO; else k += (uint32_t)w;
    }
    if (e) {                                                                 /* the kernel keeps the new bytes in its cache, but no file has them */
        pthread_mutex_lock(&f->lock);
        f->stale = true;
        pthread_mutex_unlock(&f->lock);
    }
    reply(p, h->unique, e, &o, OUT_WRITE);
}

static void do_setattr(PlatSeeds *p, const struct fuse_in_header *h, const struct fuse_setattr_in *in) {
    struct fuse_attr_out o = { 0 };
    File *f = is_file(h->nodeid) ? file_of(h->nodeid) : NULL;
    if (!f) { reply(p, h->unique, EPERM, NULL, 0); return; }
    pthread_mutex_lock(&p->lock);
    f->refs++;
    pthread_mutex_unlock(&p->lock);
    pthread_mutex_lock(&f->lock);
    int e = shell_open(p, f);
    if (!e) f->opens++;
    pthread_mutex_unlock(&f->lock);
    if (!e) {
        const bool size = (in->valid & FATTR_SIZE) && (in->size != f->id.size || f->changed), time = (in->valid & (FATTR_MTIME | FATTR_MTIME_NOW)) != 0;
        if (size || time) e = ready_to_change(p, f, size && !in->size);
        if (!e && size && ftruncate(f->fd, (off_t)in->size)) e = errno;
        if (!e && (in->valid & FATTR_MODE) && fchmod(f->fd, in->mode & 07777)) e = errno;
        if (!e && (in->valid & (FATTR_UID | FATTR_GID)) && fchown(f->fd, in->valid & FATTR_UID ? in->uid : (uid_t)-1, in->valid & FATTR_GID ? in->gid : (gid_t)-1)) e = errno;
        if (!e && time) {
            struct timespec t[2] = { { .tv_nsec = UTIME_OMIT }, { .tv_sec = (time_t)in->mtime, .tv_nsec = in->mtimensec } };
            if (in->valid & FATTR_MTIME_NOW) t[1].tv_nsec = UTIME_NOW;
            if (futimens(f->fd, t)) e = errno;
        }
        pthread_mutex_lock(&f->lock);
        f->opens--;
        const bool finish = f->whole && !f->published && !p->dead;
        shell_close(f);
        pthread_mutex_unlock(&f->lock);
        if (finish) p->host.finish(p->host.user, &f->id, L"");
    }
    if (!e) e = attr_of(p, h->nodeid, &o.attr);
    file_put(p, f, 0);
    reply(p, h->unique, e, &o, OUT_ATTR);
}

static void do_xattr(PlatSeeds *p, const struct fuse_in_header *h, const void *in, char *out) {
    File *f = is_file(h->nodeid) ? file_of(h->nodeid) : NULL;
    char *path = NULL;
    int fd = -1;
    if (f) {
        pthread_mutex_lock(&f->lock);
        if (!f->shell) f->shell = shell_find(p, f->key);
        fd = f->fd >= 0 ? dup(f->fd) : -1;                                /* a published file can have a new name */
        if (fd >= 0) { if (asprintf(&path, "/proc/self/fd/%d", fd) < 0) path = NULL; } else path = f->shell ? strdup(f->shell) : NULL;
        pthread_mutex_unlock(&f->lock);
    }
    if (h->opcode == FUSE_SETXATTR || h->opcode == FUSE_REMOVEXATTR) {
        int e = path ? 0 : ENOTSUP;
        const struct fuse_setxattr_in *s = in;
        const char *name = h->opcode == FUSE_SETXATTR ? (const char *)in + IN_SETXATTR : in;
        if (!e) e = (h->opcode == FUSE_SETXATTR ? setxattr(path, name, name + strlen(name) + 1, s->size, (int)s->flags) : removexattr(path, name)) ? errno : 0;
        reply(p, h->unique, e, NULL, 0);
    } else {
        const struct fuse_getxattr_in *g = in;
        const uint32_t cap = g->size < MAX_IO ? g->size : MAX_IO;
        const char *name = (const char *)in + IN_GETXATTR;
        const ssize_t n = !path ? (h->opcode == FUSE_LISTXATTR ? 0 : -1) : h->opcode == FUSE_LISTXATTR ? listxattr(path, out, cap) : getxattr(path, name, out, cap);
        const int e = n >= 0 ? 0 : path ? errno : ENODATA;
        struct fuse_getxattr_out o = { .size = (uint32_t)(n > 0 ? n : 0) };
        if (!g->size) reply(p, h->unique, e, &o, OUT_XATTR); else reply(p, h->unique, e, out, (size_t)(n > 0 ? n : 0));
    }
    free(path);
    if (fd >= 0) close(fd);
}

static void do_statfs(PlatSeeds *p, const struct fuse_in_header *h) {
    struct statvfs s;
    struct fuse_statfs_out o = { 0 };
    const int e = statvfs(p->dir, &s) ? errno : 0;
    if (!e) o.st = (struct fuse_kstatfs){ .blocks = s.f_blocks, .bfree = s.f_bfree, .bavail = s.f_bavail, .files = s.f_files, .ffree = s.f_ffree,
                                          .bsize = (uint32_t)s.f_bsize, .namelen = 255, .frsize = (uint32_t)s.f_frsize };
    reply(p, h->unique, e, &o, OUT_STATFS);
}
static void do_init(PlatSeeds *p, const struct fuse_in_header *h, const struct fuse_init_in *in) {
    struct fuse_init_out o = { .major = FUSE_KERNEL_VERSION, .minor = in->minor < MINOR ? in->minor : MINOR };
    o.flags = (FUSE_ASYNC_READ | FUSE_BIG_WRITES | FUSE_AUTO_INVAL_DATA | FUSE_MAX_PAGES) & in->flags;
    o.max_pages = MAX_IO / 4096;
    o.max_readahead = in->max_readahead;
    o.max_background = 64;
    o.congestion_threshold = 48;
    o.max_write = MAX_IO;
    o.time_gran = 1;
    reply(p, h->unique, in->major < 7 ? EPROTO : 0, &o, OUT_INIT);
}
static void forget(PlatSeeds *p, uint64_t node, uint64_t n) { File *f = file_of(node); if (f && n) file_put(p, f, n); }

static void answer(PlatSeeds *p, const struct fuse_in_header *h, char *out) {
    const void *in = (const char *)h + IN_HEADER;
    switch (h->opcode) {
    case FUSE_INIT:        do_init(p, h, in); break;
    case FUSE_LOOKUP:      do_lookup(p, h, in); break;
    case FUSE_FORGET:      forget(p, h->nodeid, ((const struct fuse_forget_in *)in)->nlookup); break;
    case FUSE_BATCH_FORGET: {
        const struct fuse_batch_forget_in *b = in;
        const struct fuse_forget_one *f = (const void *)((const char *)in + IN_FORGETS);
        for (uint32_t i = 0; i < b->count; i++) forget(p, f[i].nodeid, f[i].nlookup);
        break;
    }
    case FUSE_GETATTR:     do_getattr(p, h); break;
    case FUSE_SETATTR:     do_setattr(p, h, in); break;
    case FUSE_OPEN:        do_open(p, h, in); break;
    case FUSE_READ:        do_read(p, h, in, out); break;
    case FUSE_WRITE:       do_write(p, h, in); break;
    case FUSE_RELEASE:     handle_close(p, (Handle *)(uintptr_t)((const struct fuse_release_in *)in)->fh); reply(p, h->unique, 0, NULL, 0); break;
    case FUSE_FSYNC:       reply(p, h->unique, fsync(((Handle *)(uintptr_t)((const struct fuse_fsync_in *)in)->fh)->f->fd) ? errno : 0, NULL, 0); break;
    case FUSE_FALLOCATE: {
        const struct fuse_fallocate_in *a = in;
        File *f = ((Handle *)(uintptr_t)a->fh)->f;
        int e = ready_to_change(p, f, false);
        if (!e && fallocate(f->fd, (int)a->mode, (off_t)a->offset, (off_t)a->length)) e = errno;
        reply(p, h->unique, e, NULL, 0);
        break;
    }
    case FUSE_OPENDIR:     { const struct fuse_open_out o = { 0 }; reply(p, h->unique, 0, &o, OUT_OPEN); break; }
    case FUSE_READDIR: case FUSE_RELEASEDIR: case FUSE_FSYNCDIR: case FUSE_DESTROY: reply(p, h->unique, 0, NULL, 0); break;       /* the folders look empty */
    case FUSE_STATFS:      do_statfs(p, h); break;
    case FUSE_SETXATTR: case FUSE_GETXATTR: case FUSE_LISTXATTR: case FUSE_REMOVEXATTR: do_xattr(p, h, in, out); break;
    case FUSE_INTERRUPT:   break;
    case FUSE_CREATE: case FUSE_MKDIR: case FUSE_MKNOD: case FUSE_SYMLINK: case FUSE_LINK: case FUSE_UNLINK: case FUSE_RMDIR: case FUSE_RENAME:
    case FUSE_RENAME2:     reply(p, h->unique, EPERM, NULL, 0); break;
    default:               reply(p, h->unique, ENOSYS, NULL, 0); break;
    }
}

static void *serve(void *arg);
static bool serve_more(PlatSeeds *p) {                                      /* p->lock is held */
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    p->threads++;
    p->idle++;
    const bool ok = !pthread_create(&t, &a, serve, p);
    if (!ok) { p->threads--; p->idle--; }
    pthread_attr_destroy(&a);
    return ok;
}
static void *serve(void *arg) {
    PlatSeeds *p = arg;
    char *in = malloc(IN_SIZE), *out = malloc(MAX_IO);
    while (in && out) {
        const ssize_t n = read(p->dev, in, IN_SIZE);
        if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == ENOENT)) continue;
        if (n < (ssize_t)IN_HEADER) break;                                   /* the mount is gone */
        pthread_mutex_lock(&p->lock);
        if (!--p->idle && p->threads < MAX_THREADS) serve_more(p);
        pthread_mutex_unlock(&p->lock);
        answer(p, (const struct fuse_in_header *)(const void *)in, out);
        pthread_mutex_lock(&p->lock);
        p->idle++;
        pthread_mutex_unlock(&p->lock);
    }
    free(in);
    free(out);
    pthread_mutex_lock(&p->lock);
    p->idle--;
    p->threads--;
    pthread_cond_broadcast(&p->quiet);
    pthread_mutex_unlock(&p->lock);
    return NULL;
}

/* ---- open and close --------------------------------------------------------------------------------------------------------------------------------- */

static bool shell_changed(const char *dir, const char *name) {
    char path[PATH_MAX], c;
    return snprintf(path, sizeof path, "%s/%s", dir, name) < (int)sizeof path && lgetxattr(path, ATTR_CHANGED, &c, 1) == 1;
}
/* The shells of seeds that are in no catalogue. One that has bytes stays: it can be the only copy. */
static void shells_tidy(PlatSeeds *p) {
    wchar_t *w = malloc(PATH_MAX * sizeof *w);
    for (int i = 0; w && i < p->nshells; i++) {
        DIR *d = opendir(p->shells[i]);
        for (struct dirent *e; d && (e = readdir(d)) != NULL;) {
            PlatSeedId id;
            struct stat st;
            if (!id_of_key(e->d_name, strlen(e->d_name), &id) || fstatat(dirfd(d), e->d_name, &st, AT_SYMLINK_NOFOLLOW) || !S_ISREG(st.st_mode)) continue;
            if (st.st_blocks * 512 < 65536 && !shell_changed(p->shells[i], e->d_name) && !p->host.where(p->host.user, &id, w, PATH_MAX)) unlinkat(dirfd(d), e->d_name, 0);
        }
        if (d) closedir(d);
    }
    free(w);
}

static int mount_now(PlatSeeds *p) {
    char exe[PATH_MAX];
    if (!fuse_program(exe, sizeof exe)) return ENOTSUP;
    for (int i = 0; i < 4 && fuse_is_dead(p->mnt); i++) fuse_unmount(p->mnt);
    int e = px_make_dirs(p->mnt, 0700);
    if (e && e != EEXIST) return e;
    e = fuse_mount(exe, p->mnt, true, &p->dev, &p->comm);
    if (e) e = fuse_mount(exe, p->mnt, false, &p->dev, &p->comm);
    if (e) return e;
    pthread_mutex_lock(&p->lock);
    const bool ok = serve_more(p);
    pthread_mutex_unlock(&p->lock);
    if (!ok) { fuse_unmount(p->mnt); return EAGAIN; }
    return 0;
}

static void seeds_free(PlatSeeds *p) {
    if (p->dev >= 0) close(p->dev);
    if (p->comm >= 0) close(p->comm);
    for (File *f = p->files, *next; f; f = next) { next = f->next; file_free(f); }
    for (int i = 0; i < p->nshells; i++) free(p->shells[i]);
    free(p->shells);
    pthread_mutex_destroy(&p->lock);
    pthread_mutex_destroy(&p->places);
    pthread_cond_destroy(&p->quiet);
    free(p);
}

PlatSeeds *plat_seeds_open(const PlatChar *state_dir, const PlatSeedHost *host) {
    PxPath u;
    char full[PATH_MAX];
    if (!px_path(&u, state_dir)) return NULL;
    px_make_dirs(u.s, 0700);
    const bool have = realpath(u.s, full) != NULL && strlen(full) < PATH_MAX - 400;
    px_path_free(&u);
    PlatSeeds *p = have ? calloc(1, sizeof *p) : NULL;
    if (!p) { px_fail(have ? PLAT_ERR_NOT_ENOUGH_MEMORY : PLAT_ERR_PATH_NOT_FOUND); return NULL; }
    p->host = *host;
    p->dev = p->comm = -1;
    pthread_mutex_init(&p->lock, NULL);
    pthread_mutex_init(&p->places, NULL);
    pthread_condattr_t a;
    pthread_condattr_init(&a);
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
    pthread_cond_init(&p->quiet, &a);
    pthread_condattr_destroy(&a);
    snprintf(p->dir, sizeof p->dir, "%.3600s/seeds", full);
    snprintf(p->mnt, sizeof p->mnt, "%.3700s/mnt", p->dir);
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%.3700s/shell", p->dir);
    px_make_dirs(path, 0700);
    shells_add(p, path, false);
    snprintf(path, sizeof path, "%.3700s/shells", p->dir);
    FILE *f = fopen(path, "re");
    while (f && fgets(path, sizeof path, f)) { path[strcspn(path, "\n")] = 0; if (path[0] == '/') shells_add(p, path, false); }
    if (f) fclose(f);
    if (p->host.where) shells_tidy(p);
    const int e = mount_now(p);
    if (!e) return p;
    seeds_free(p);
    px_fail(px_err_of(e));
    return NULL;
}

void plat_seeds_close(PlatSeeds *p) {
    if (!p) return;
    struct stat st;
    struct timespec t;
    char path[80] = "";
    if (!stat(p->mnt, &st)) snprintf(path, sizeof path, "/sys/fs/fuse/connections/%u/abort", minor(st.st_dev));
    pthread_mutex_lock(&p->lock);
    p->dead = true;
    for (File *f = p->files; f; f = f->next) { pthread_mutex_lock(&f->lock); pthread_cond_broadcast(&f->change); pthread_mutex_unlock(&f->lock); }
    after(&t, 60);
    while (p->feeds && pthread_cond_timedwait(&p->quiet, &p->lock, &t) != ETIMEDOUT) {}
    pthread_mutex_unlock(&p->lock);
    /* a program can still have a file open: this ends its use, and the threads here with it. The file is open before the unmount,
     * because a new mount of another program can get the same number after it */
    const int fd = path[0] ? open(path, O_WRONLY | O_CLOEXEC) : -1;
    fuse_unmount(p->mnt);
    if (fd >= 0) { if (write(fd, "1", 1) < 0) {} close(fd); }
    pthread_mutex_lock(&p->lock);
    after(&t, 20);
    while (p->threads && pthread_cond_timedwait(&p->quiet, &p->lock, &t) != ETIMEDOUT) {}
    const bool idle = !p->threads && !p->feeds;
    pthread_mutex_unlock(&p->lock);
    if (idle) seeds_free(p);                                                  /* else a thread still uses it, and the process ends soon */
}

/* No folder needs a preparation. */
bool plat_seeds_root_for(PlatSeeds *p, const PlatChar *dir, PlatChar *out, int cap) { (void)p; (void)dir; if (cap > 0) out[0] = 0; return cap > 0; }
PlatErr plat_seeds_attach(PlatSeeds *p, const PlatChar *root) { (void)p; (void)root; return PLAT_ERR_SUCCESS; }
void plat_seeds_detach(PlatSeeds *p, const PlatChar *root) { (void)p; (void)root; }
bool plat_seeds_release(PlatSeeds *p, const PlatChar *root) { (void)p; (void)root; return true; }

/* ---- the lock of a file ------------------------------------------------------------------------------------------------------------------------------- */

/* A lease: the kernel stops another program at its open until the lease ends. A thread ends it at once in that case. */
struct PlatSeedLock { int fd; char *path; struct stat st; pthread_t watch; pthread_mutex_t lock; bool held, end; };

static void *watch_lease(void *arg) {
    PlatSeedLock *l = arg;
    for (;;) {
        pthread_mutex_lock(&l->lock);
        if (l->held && fcntl(l->fd, F_GETLEASE) != F_WRLCK) { fcntl(l->fd, F_SETLEASE, F_UNLCK); l->held = false; }
        const bool end = l->end || !l->held;
        pthread_mutex_unlock(&l->lock);
        if (end) return NULL;
        usleep(20000);
    }
}
static bool lease_held(PlatSeedLock *l) {
    pthread_mutex_lock(&l->lock);
    if (l->held && fcntl(l->fd, F_GETLEASE) != F_WRLCK) { fcntl(l->fd, F_SETLEASE, F_UNLCK); l->held = false; }
    const bool held = l->held;
    pthread_mutex_unlock(&l->lock);
    return held;
}

PlatSeedLock *plat_seed_lock(const PlatChar *path) {
    PlatSeedLock *l = calloc(1, sizeof *l);
    if (!l || !(l->path = px_u8(path))) { free(l); px_fail(PLAT_ERR_NOT_ENOUGH_MEMORY); return NULL; }
    l->fd = open(l->path, O_RDWR | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    int e = l->fd < 0 || fstat(l->fd, &l->st) ? errno : 0;
    if (!e) {
        fcntl(l->fd, F_SETSIG, SIGURG);                                       /* a signal that does nothing: SIGIO would end the process */
        if (fcntl(l->fd, F_SETLEASE, F_WRLCK)) e = errno == EAGAIN ? EBUSY : errno;
        else l->held = true;
    }
    if (!e) {
        pthread_mutex_init(&l->lock, NULL);
        e = pthread_create(&l->watch, NULL, watch_lease, l);
        if (e) pthread_mutex_destroy(&l->lock);
    }
    if (!e) return l;
    if (l->fd >= 0) close(l->fd);
    free(l->path);
    free(l);
    px_fail(e == EBUSY ? PLAT_ERR_SHARING_VIOLATION : px_err_of(e));
    return NULL;
}
bool plat_seed_lock_read(PlatSeedLock *l, uint64_t off, void *buf, uint32_t n) {
    for (uint32_t have = 0; have < n;) {
        const ssize_t k = pread(l->fd, (char *)buf + have, n - have, (off_t)(off + have));
        if (k < 0 && errno == EINTR) continue;
        if (k < 0) return px_errno();
        if (!k) return px_fail(PLAT_ERR_HANDLE_EOF);
        have += (uint32_t)k;
    }
    return lease_held(l) || px_fail(PLAT_ERR_SHARING_VIOLATION);
}
bool plat_seed_lock_info(PlatSeedLock *l, PlatFileInfo *out) {
    PlatFile f = { .fd = l->fd, .path = l->path, .cancel = -1 };
    if (!lease_held(l)) return px_fail(PLAT_ERR_SHARING_VIOLATION);
    return plat_file_info(&f, out);
}
void plat_seed_unlock(PlatSeedLock *l) {
    if (!l) return;
    pthread_mutex_lock(&l->lock);
    l->end = true;
    pthread_mutex_unlock(&l->lock);
    pthread_join(l->watch, NULL);
    close(l->fd);                                                             /* and the lease */
    pthread_mutex_destroy(&l->lock);
    free(l->path);
    free(l);
}

/* ---- from a file to a seed and back ------------------------------------------------------------------------------------------------------------------------ */

static bool target_of(PlatSeeds *p, const PlatSeedId *id, const char *path, char out[PATH_MAX]) {
    char key[KEY_CAP];
    const char *leaf = strrchr(path, '/');
    key_of(id, key);
    return leaf && snprintf(out, PATH_MAX, "%s/%s/%s", p->mnt, key, leaf + 1) < PATH_MAX;
}
static bool temp_of(const PlatSeedId *id, const char *path, char out[PATH_MAX]) {
    char dir[PATH_MAX];
    return dir_of(path, dir) && snprintf(out, PATH_MAX, "%s/" TEMP "%llx", strcmp(dir, "/") ? dir : "", (unsigned long long)id->seed) < PATH_MAX;
}
static void link_time(const char *path, uint64_t written) {
    struct timespec t[2] = { { .tv_nsec = UTIME_OMIT }, { 0 } };
    px_timespec(written, &t[1]);
    utimensat(AT_FDCWD, path, t, AT_SYMLINK_NOFOLLOW);
}

PlatErr plat_seeds_shrink(PlatSeeds *p, PlatSeedLock *l, const PlatSeedId *id) {
    char to[PATH_MAX], temp[PATH_MAX], dir[PATH_MAX], shells[PATH_MAX], shell[PATH_MAX], key[KEY_CAP];
    struct stat st;
    key_of(id, key);
    if (!target_of(p, id, l->path, to) || !temp_of(id, l->path, temp) || !dir_of(l->path, dir) || !shell_dir(p, dir, shells) ||
        snprintf(shell, sizeof shell, "%.3900s/%s", shells, key) >= (int)sizeof shell) return PLAT_ERR_FILENAME_EXCED_RANGE;
    if (!lease_held(l)) return PLAT_ERR_SHARING_VIOLATION;
    if (lstat(l->path, &st) || st.st_ino != l->st.st_ino || st.st_dev != l->st.st_dev || (uint64_t)st.st_size != id->size ||
        px_filetime(st.st_mtim.tv_sec, st.st_mtim.tv_nsec) != id->written) return PLAT_ERR_INVALID_DATA;
    unlink(temp);
    if (symlink(to, temp)) return px_err_of(errno);
    link_time(temp, id->written);
    int e = exchange(temp, l->path);
    if (e) { unlink(temp); return e == EINVAL || e == ENOSYS ? PLAT_ERR_NOT_SUPPORTED : px_err_of(e); }
    /* a program that found the file before the exchange opens it now, and the lease tells it */
    usleep(40000);
    PlatErr bad = PLAT_ERR_SUCCESS;
    if (!lease_held(l)) bad = PLAT_ERR_SHARING_VIOLATION;
    else if (fstat(l->fd, &st) || st.st_nlink != 1 || (uint64_t)st.st_size != id->size || px_filetime(st.st_mtim.tv_sec, st.st_mtim.tv_nsec) != id->written) bad = PLAT_ERR_INVALID_DATA;
    else if ((e = px_rename_new(temp, shell)) != 0) bad = px_err_of(e);
    if (!bad) {
        sync_dir(dir);
        sync_dir(shells);
        if (!punch(l->fd, id->size)) { bad = PLAT_ERR_NOT_SUPPORTED; rename(shell, temp); }
        else fsync(l->fd);
    }
    if (bad) { if (!exchange(temp, l->path)) unlink(temp); }                  /* the file is complete again at its place */
    return bad;
}

PlatErr plat_seeds_make(PlatSeeds *p, const PlatChar *path, const PlatSeedId *id) {
    char to[PATH_MAX];
    PxPath u;
    if (!px_path(&u, path)) return plat_last_error();
    PlatErr e = PLAT_ERR_FILENAME_EXCED_RANGE;
    if (target_of(p, id, u.s, to)) {
        e = symlink(to, u.s) ? px_err_of(errno) : PLAT_ERR_SUCCESS;
        if (!e) link_time(u.s, id->written);
    }
    px_path_free(&u);
    return e;
}

/* The file has no hole. Its count of blocks can't tell this: the tables of a large file count too. */
static bool has_all(const char *path, uint64_t size) {
    struct stat st;
    const int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    const bool all = fd >= 0 && !fstat(fd, &st) && (uint64_t)st.st_size == size && !fsync(fd) && lseek(fd, 0, SEEK_HOLE) == (off_t)size;
    if (fd >= 0) close(fd);
    return all;
}

/* After a stop between the steps of plat_seeds_shrink. */
void plat_seeds_tidy(PlatSeeds *p, const PlatChar *path, const PlatSeedId *id) {
    PxPath u;
    char temp[PATH_MAX], dir[PATH_MAX], shells[PATH_MAX], shell[PATH_MAX], key[KEY_CAP];
    struct stat st, at;
    if (!px_path(&u, path)) return;
    key_of(id, key);
    if (temp_of(id, u.s, temp) && !lstat(temp, &st)) {
        if (S_ISLNK(st.st_mode)) unlink(temp);                                /* the exchange did not happen, or it was undone */
        else if (lstat(u.s, &at)) px_rename_new(temp, u.s);
        else if (is_link_of(u.s, id) && !exchange(temp, u.s)) unlink(temp);   /* the file still has its bytes: it stays a file */
    } else if (is_link_of(u.s, id) && dir_of(u.s, dir) && shell_dir(p, dir, shells) && snprintf(shell, sizeof shell, "%.3900s/%s", shells, key) < (int)sizeof shell &&
               !lstat(shell, &st) && has_all(shell, id->size) && px_filetime(st.st_mtim.tv_sec, st.st_mtim.tv_nsec) == id->written) {
        if (!exchange(shell, u.s)) unlink(shell);                             /* no byte went */
    }
    px_path_free(&u);
}

/* Puts the complete shell in the place of the link. f->lock is held. */
static PlatErr publish(File *f, const char *path) {
    char dir[PATH_MAX], temp[PATH_MAX];
    if (!f->changed) { struct timespec t[2] = { { .tv_nsec = UTIME_OMIT }, { 0 } }; px_timespec(f->id.written, &t[1]); futimens(f->fd, t); }
    if (fsync(f->fd)) return px_err_of(errno);
    const char *from = f->shell;
    int e = exchange(from, path);
    if (e == EXDEV) {                                                         /* the link is on a different disk now */
        if (f->writers) return PLAT_ERR_BUSY;
        if (!temp_of(&f->id, path, temp)) return PLAT_ERR_FILENAME_EXCED_RANGE;
        unlink(temp);
        e = px_copy_file(from, temp, false, NULL, NULL, NULL);
        if (e) return px_err_of(e);
        const int fd = open(temp, O_RDONLY | O_CLOEXEC);
        if (fd < 0 || fsync(fd)) e = errno;
        if (fd >= 0) close(fd);
        if (!e) e = exchange(temp, path);
        if (e) { unlink(temp); return px_err_of(e); }
        unlink(from);
        from = temp;
    } else if (e) return e == ENOENT ? PLAT_ERR_NOT_FOUND : px_err_of(e);
    /* what was at the path must be the link */
    if (!is_link_of(from, &f->id)) { exchange(from, path); return PLAT_ERR_NOT_FOUND; }
    unlink(from);
    if (dir_of(path, dir)) sync_dir(dir);
    removexattr(path, ATTR_CHANGED);
    f->published = true;
    free(f->shell);                                                           /* never a path that shell_open could empty */
    f->shell = NULL;
    return PLAT_ERR_SUCCESS;
}

/* The file is at the place of its link already, and it is not a different file. f->lock is held. */
static bool is_there(const File *f, const char *path) {
    struct stat st, mine;
    return !lstat(path, &st) && S_ISREG(st.st_mode) &&
           (f->published || (f->fd >= 0 && !fstat(f->fd, &mine) && st.st_ino == mine.st_ino && st.st_dev == mine.st_dev) ||
            ((uint64_t)st.st_size == f->id.size && px_filetime(st.st_mtim.tv_sec, st.st_mtim.tv_nsec) == f->id.written));
}

/* A program that reads the last byte and a job can finish the same seed. So the lock comes before the look at the path: the second one
 * finds the file, and not an error. */
static PlatErr finish(PlatSeeds *p, File *f, const char *path) {
    pthread_mutex_lock(&f->lock);
    if (!is_link_of(path, &f->id)) {
        const bool same = is_there(f, path);
        pthread_mutex_unlock(&f->lock);
        return same ? PLAT_ERR_SUCCESS : PLAT_ERR_NOT_FOUND;
    }
    const PlatErr e = f->published ? PLAT_ERR_NOT_FOUND : f->whole && f->fd >= 0 ? publish(f, path) : PLAT_ERR_NOT_READY;
    if (!e) shell_close(f);
    pthread_mutex_unlock(&f->lock);
    if (!e) {
        pthread_mutex_lock(&p->lock);
        f->listed = false;                                                    /* the next lookup of this identity makes a new File */
        pthread_mutex_unlock(&p->lock);
        hold(p, f, false);
    }
    return e;
}

bool plat_seeds_is(PlatSeeds *p, const PlatChar *path, const PlatSeedId *id) {
    char to[PATH_MAX], real[PATH_MAX], dir[PATH_MAX];
    PxPath u;
    if (!px_path(&u, path)) return false;
    const ssize_t n = is_link_of(u.s, id) ? readlink(u.s, to, sizeof to - 1) : -1;
    px_path_free(&u);
    if (n <= 0) return false;
    to[n] = 0;
    if (starts(to, p->mnt)) return true;
    /* the same data folder with a different spelling */
    char *mnt = strstr(to, "/seeds/mnt/");
    if (!mnt) return false;
    mnt[6] = 0;
    return realpath(to, real) && realpath(p->dir, dir) && !strcmp(real, dir);
}

PlatErr plat_seeds_finish(PlatSeeds *p, const PlatChar *path, const PlatSeedId *id) {
    PxPath u;
    if (!px_path(&u, path)) return PLAT_ERR_NOT_FOUND;
    File *f = file_get(p, id, 0);
    const PlatErr e = f ? finish(p, f, u.s) : PLAT_ERR_NOT_ENOUGH_MEMORY;
    if (f) file_put(p, f, 0);
    px_path_free(&u);
    return e;
}

PlatErr plat_seeds_fill(PlatSeeds *p, const PlatChar *path, const PlatSeedId *id) {
    PxPath u;
    struct stat st;
    if (!px_path(&u, path)) return PLAT_ERR_NOT_FOUND;
    File *f = is_link_of(u.s, id) ? file_get(p, id, 0) : NULL;
    if (f) pthread_mutex_lock(&f->lock);
    const bool link = f && is_link_of(u.s, id);                               /* a program that reads the last byte can be faster */
    PlatErr e = !lstat(u.s, &st) && S_ISREG(st.st_mode) ? PLAT_ERR_SUCCESS : PLAT_ERR_NOT_FOUND;     /* already an ordinary file */
    if (f && !link) { pthread_mutex_unlock(&f->lock); file_put(p, f, 0); }
    if (link) {
        int x = shell_open(p, f);
        if (!x) { f->opens++; if (!f->feeding) f->program[0] = 0; }
        pthread_mutex_unlock(&f->lock);
        if (!x) {
            x = need(p, f, 0, f->blocks - 1, true);
            if (!x) { hold(p, f, true); e = finish(p, f, u.s); }
            pthread_mutex_lock(&f->lock);
            if (x) e = f->error ? f->error : px_err_of(x);
            f->opens--;
            f->all = false;
            shell_close(f);
            pthread_mutex_unlock(&f->lock);
        } else e = px_err_of(x);
        file_put(p, f, 0);
    }
    px_path_free(&u);
    return e;
}

bool plat_seed_source_sync(const PlatChar *path) {
    PxPath u;
    char dir[PATH_MAX];
    if (!px_path(&u, path)) return false;
    const int fd = open(u.s, O_RDONLY | O_CLOEXEC);
    const bool ok = fd >= 0 && (!fsync(fd) || errno == EINVAL || errno == EROFS);      /* a file system without this call has nothing to write */
    if (fd >= 0) close(fd);
    if (ok && dir_of(u.s, dir)) sync_dir(dir);
    px_path_free(&u);
    return ok;
}

bool plat_seed_in_memory(const PlatChar *path) {
    PxPath u;
    struct statfs f;
    if (!px_path(&u, path)) return false;
    bool there = !statfs(u.s, &f);
    char dir[PATH_MAX];
    if (!there && dir_of(u.s, dir)) there = !statfs(dir, &f);                /* the file itself can be away */
    px_path_free(&u);
    return there && ((uint32_t)f.f_type == 0x01021994 /* tmpfs */ || (uint32_t)f.f_type == 0x858458F6 /* ramfs */);
}
