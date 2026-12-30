/* watch.c: folder watches with inotify (plat_watch.h).
 *
 * A watch is one epoll descriptor with an inotify descriptor and a timer in it. The kernel watches one folder at a time,
 * so a watch with subfolders has a thread that adds the folders below: the window does not wait for a large tree. That
 * thread also looks for items that changed after the start and before their folder had its watch (the late items). The
 * timer is the second way: it reports "anything can have changed" when the kernel has no more watches, and for network
 * file systems, where inotify sees only the changes of this computer. */
#include "linux.h"

#include <dirent.h>
#include <poll.h>
#include <pthread.h>
#include <sys/epoll.h>
#include <sys/inotify.h>
#include <sys/timerfd.h>

typedef struct Dir { int wd; char *rel; } Dir;             /* rel: below the root, "" for the root itself */
typedef struct Item { char *name; PlatWatchAction action; } Item;

struct PlatWatch {
    PxWait w;                                               /* the epoll descriptor */
    PlatWatch *next;                                        /* in the list of the closed watches */
    int in, timer;
    char *root;
    bool subtree, items, gone;
    uint32_t mask, limit;
    PlatLock lock;                                          /* dirs, with the thread */
    Dir *dirs;
    int dir_n, dir_cap;
    int *slot;                                              /* a hash table: the watch descriptor to its place in dirs */
    int slot_cap;
    PlatThread *walker;
    PlatAtomic stop, full;
    struct timespec began;
    char **late;                                            /* paths below the root, with lock */
    int late_n;
    bool late_all, late_wake;                               /* more than MAX_LATE; the timer is for them */
    Item *item;
    int item_n, item_cap;
    size_t bytes;
    bool overflow;
    PlatChar name[PATH_MAX];
};

enum { FALLBACK_S = 10, FALLBACK_TREE_S = 60, MAX_LATE = 512 };

static void every(PlatWatch *w, int seconds) {
    struct itimerspec t = { { seconds, 0 }, { seconds, 0 } };
    timerfd_settime(w->timer, 0, &t, NULL);
}

/* ---- the folders ---- */

static int find(PlatWatch *w, int wd) {
    if (!w->slot_cap) return -1;
    for (uint32_t i = (uint32_t)wd * 2654435761u;; i++) {
        int s = w->slot[i % (uint32_t)w->slot_cap];
        if (s < 0) return -1;
        if (w->dirs[s].wd == wd) return s;
    }
}
static bool put_slot(PlatWatch *w) {
    if (w->dir_n * 2 >= w->slot_cap) {
        int cap = w->slot_cap ? w->slot_cap * 2 : 64, *s = malloc(sizeof *s * (size_t)cap);
        if (!s) return false;
        for (int i = 0; i < cap; i++) s[i] = -1;
        free(w->slot);
        w->slot = s;
        w->slot_cap = cap;
        for (int k = 0; k < w->dir_n; k++) {
            uint32_t i = (uint32_t)w->dirs[k].wd * 2654435761u;
            while (s[i % (uint32_t)cap] >= 0) i++;
            s[i % (uint32_t)cap] = k;
        }
        return true;
    }
    uint32_t i = (uint32_t)w->dirs[w->dir_n - 1].wd * 2654435761u;
    while (w->slot[i % (uint32_t)w->slot_cap] >= 0) i++;
    w->slot[i % (uint32_t)w->slot_cap] = w->dir_n - 1;
    return true;
}

static void full_path(const PlatWatch *w, const char *rel, char *out, size_t cap) {
    if (!rel[0]) snprintf(out, cap, "%s", w->root);
    else snprintf(out, cap, "%s/%s", !strcmp(w->root, "/") ? "" : w->root, rel);
}

/* Adds one folder. False when the kernel has no more watches. A folder that cannot be read counts as added. */
static bool add_dir(PlatWatch *w, const char *rel) {
    char path[PATH_MAX];
    full_path(w, rel, path, sizeof path);
    int wd = inotify_add_watch(w->in, path, w->mask | IN_ONLYDIR | IN_DONT_FOLLOW | IN_EXCL_UNLINK);
    if (wd < 0) return errno != ENOSPC && errno != ENOMEM;
    plat_lock(&w->lock);
    int at = find(w, wd);
    if (at >= 0) {                                          /* the folder moved inside the tree: it has a new name */
        char *n = strdup(rel);
        if (n) { free(w->dirs[at].rel); w->dirs[at].rel = n; }
    } else {
        if (w->dir_n == w->dir_cap) {
            int cap = w->dir_cap ? w->dir_cap * 2 : 16;
            Dir *d = realloc(w->dirs, sizeof *d * (size_t)cap);
            if (!d) { plat_unlock(&w->lock); return false; }
            w->dirs = d;
            w->dir_cap = cap;
        }
        w->dirs[w->dir_n++] = (Dir){ wd, strdup(rel) };
        put_slot(w);
    }
    plat_unlock(&w->lock);
    return true;
}

/* Notes an item that changed since the start of the watch. The time of the kernel moves in ticks, so an equal time counts. */
static void note_late(PlatWatch *w, const char *rel, const char *name, const struct stat *st) {
    if (st->st_ctim.tv_sec < w->began.tv_sec ||
        (st->st_ctim.tv_sec == w->began.tv_sec && st->st_ctim.tv_nsec < w->began.tv_nsec)) return;
    size_t n = strlen(rel) + strlen(name) + 2;
    plat_lock(&w->lock);
    if (!w->late) w->late = calloc(MAX_LATE, sizeof *w->late);
    char *s = w->late && w->late_n < MAX_LATE ? malloc(n) : NULL;
    if (s) {
        snprintf(s, n, "%s%s%s", rel, rel[0] && name[0] ? "/" : "", name);
        w->late[w->late_n++] = s;
    } else w->late_all = true;
    plat_unlock(&w->lock);
}

/* first: the thread of the start, which also looks for late items. */
static bool add_tree(PlatWatch *w, const char *rel, int depth, bool first) {
    char path[PATH_MAX];
    if (w->stop || depth > 128) return true;
    if (!add_dir(w, rel)) return false;
    full_path(w, rel, path, sizeof path);
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    DIR *d = fd >= 0 ? fdopendir(fd) : NULL;
    if (!d) { if (fd >= 0) close(fd); return true; }
    bool ok = true;
    struct stat own;
    if (first && rel[0] && fstat(fd, &own) == 0) note_late(w, rel, "", &own);
    for (struct dirent *e; ok && !w->stop && (e = readdir(d)) != NULL; ) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        bool dir = e->d_type == DT_DIR;
        struct stat st;
        if ((e->d_type == DT_UNKNOWN || (first && !dir)) && fstatat(dirfd(d), e->d_name, &st, AT_SYMLINK_NOFOLLOW) == 0) {
            dir = S_ISDIR(st.st_mode);
            if (first && !dir) note_late(w, rel, e->d_name, &st);
        }
        if (!dir) continue;
        char *sub = malloc(strlen(rel) + strlen(e->d_name) + 2);
        if (!sub) break;
        sprintf(sub, "%s%s%s", rel, rel[0] ? "/" : "", e->d_name);
        ok = add_tree(w, sub, depth + 1, first);
        free(sub);
    }
    closedir(d);
    return ok;
}

static unsigned walk(void *arg) {
    PlatWatch *w = arg;
    plat_thread_priority(NULL, PLAT_PRIORITY_BACKGROUND_BEGIN);
    if (!add_tree(w, "", 0, true)) {
        w->full = 1;
        every(w, FALLBACK_TREE_S);
        return 0;
    }
    plat_lock(&w->lock);
    if (w->late_n || w->late_all) {
        struct itimerspec now = { .it_value = { 0, 1 } };
        w->late_wake = true;
        timerfd_settime(w->timer, 0, &now, NULL);           /* the reader takes them as events */
    }
    plat_unlock(&w->lock);
    return 0;
}

/* The kernel can need more than half a second to close an inotify descriptor. The window closes a watch at each change of
 * the folder, so one thread closes them. A user can have 128 of these descriptors, so a new watch waits for that thread
 * when there are no more. */
static pthread_mutex_t old_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t old_less = PTHREAD_COND_INITIALIZER;
static PlatWatch *old_first;
static int old_count;
static bool old_runs;
static uint64_t old_wait_after;

static int new_inotify(void) {
    int fd;
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec++;                                         /* at most one second, and not again soon after that */
    if (plat_ticks_ms() < __atomic_load_n(&old_wait_after, __ATOMIC_RELAXED)) until.tv_sec--;
    while ((fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC)) < 0 && errno == EMFILE) {
        pthread_mutex_lock(&old_lock);
        int e = old_count ? pthread_cond_timedwait(&old_less, &old_lock, &until) : ETIMEDOUT;
        pthread_mutex_unlock(&old_lock);
        if (e) {
            __atomic_store_n(&old_wait_after, plat_ticks_ms() + 10000, __ATOMIC_RELAXED);
            errno = EMFILE;
            break;
        }
    }
    return fd;
}

/* ---- the interface ---- */

static PlatWatch *start(const PlatChar *path, bool subtree, uint32_t what, uint32_t limit, bool items) {
    PlatWatch *w = calloc(1, sizeof *w);
    if (!w) { px_fail(PLAT_ERR_NOT_ENOUGH_MEMORY); return NULL; }
    w->w.fd = w->in = w->timer = -1;
    w->root = px_u8(path);
    w->subtree = subtree;
    w->items = items;
    w->limit = limit;
    if (what & (PLAT_WATCH_FILE_NAME | PLAT_WATCH_DIR_NAME)) w->mask |= IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO;
    if (what & (PLAT_WATCH_SIZE | PLAT_WATCH_WRITE)) w->mask |= IN_MODIFY | IN_CLOSE_WRITE;
    if (what & (PLAT_WATCH_ATTRIBUTES | PLAT_WATCH_SECURITY)) w->mask |= IN_ATTRIB;
    w->mask |= IN_DELETE_SELF | IN_MOVE_SELF;
    if (subtree) w->mask |= IN_CREATE | IN_MOVED_TO | IN_MOVED_FROM;
    size_t n = w->root ? strlen(w->root) : 0;
    while (n > 1 && w->root[n - 1] == '/') w->root[--n] = 0;
    clock_gettime(CLOCK_REALTIME_COARSE, &w->began);         /* the clock of the file times */
    struct stat st;
    int e = 0;
    if (!w->root || stat(w->root, &st)) e = w->root ? errno : ENOMEM;
    else if (!S_ISDIR(st.st_mode)) e = ENOTDIR;
    else if ((w->in = new_inotify()) < 0) e = errno;
    else if ((w->timer = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC)) < 0) e = errno;
    else if ((w->w.fd = epoll_create1(EPOLL_CLOEXEC)) < 0) e = errno;
    if (!e) {
        struct epoll_event a = { .events = EPOLLIN, .data.fd = w->in }, b = { .events = EPOLLIN, .data.fd = w->timer };
        if (epoll_ctl(w->w.fd, EPOLL_CTL_ADD, w->in, &a) || epoll_ctl(w->w.fd, EPOLL_CTL_ADD, w->timer, &b)) e = errno;
    }
    if (!e) {
        char real[PATH_MAX];
        if (realpath(w->root, real)) {                      /* a link to a folder: watch the folder */
            char *r = strdup(real);
            if (r) { free(w->root); w->root = r; }
        }
        if (access(w->root, R_OK | X_OK)) e = errno;
        else if (!add_dir(w, "")) every(w, subtree ? FALLBACK_TREE_S : FALLBACK_S);
        LxMount m;
        if (!e && lx_mount_at(w->root, &m) && lx_is_network(m.type)) every(w, subtree ? FALLBACK_TREE_S : FALLBACK_S);
        else if (!e && subtree) w->walker = plat_thread_start(walk, w);
    }
    if (e) {
        plat_watch_close(w);
        px_fail(px_err_of(e));
        return NULL;
    }
    return w;
}

PlatWatch *plat_watch_start(const PlatChar *path, bool subtree, uint32_t what) { return start(path, subtree, what, 0, false); }
PlatWatch *plat_watch_items_start(const PlatChar *path, bool subtree, uint32_t what, uint32_t buffer_bytes) {
    return start(path, subtree, what, buffer_bytes, true);
}

static void clear(PlatWatch *w) {
    for (int i = 0; i < w->item_n; i++) free(w->item[i].name);
    w->item_n = 0;
    w->bytes = 0;
    w->overflow = false;
}

static void end(PlatWatch *w) {
    if (w->walker) {
        plat_thread_join(w->walker, PLAT_FOREVER);
        plat_thread_free(w->walker);
    }
    if (w->w.fd >= 0) close(w->w.fd);
    if (w->in >= 0) close(w->in);
    if (w->timer >= 0) close(w->timer);
    clear(w);
    for (int i = 0; i < w->dir_n; i++) free(w->dirs[i].rel);
    for (int i = 0; i < w->late_n; i++) free(w->late[i]);
    free(w->late);
    free(w->dirs);
    free(w->slot);
    free(w->item);
    free(w->root);
    free(w);
}

static void *closer(void *arg) {
    (void)arg;
    pthread_mutex_lock(&old_lock);
    while (old_first) {
        PlatWatch *w = old_first;
        old_first = w->next;
        pthread_mutex_unlock(&old_lock);
        end(w);
        pthread_mutex_lock(&old_lock);
        old_count--;
        pthread_cond_broadcast(&old_less);
    }
    old_runs = false;
    pthread_mutex_unlock(&old_lock);
    return NULL;
}

void plat_watch_close(PlatWatch *w) {
    if (!w) return;
    w->stop = 1;
    pthread_mutex_lock(&old_lock);
    if (!old_runs) {
        pthread_t t;
        pthread_attr_t a;
        pthread_attr_init(&a);
        pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
        old_runs = pthread_create(&t, &a, closer, NULL) == 0;      /* it starts its work when this lock is free */
        pthread_attr_destroy(&a);
    }
    bool given = old_runs;
    if (given) {
        w->next = old_first;
        old_first = w;
        old_count++;
    }
    pthread_mutex_unlock(&old_lock);
    if (!given) end(w);
}

static void add_item(PlatWatch *w, const char *rel, const char *name, PlatWatchAction action) {
    size_t n = strlen(rel) + strlen(name) + 2;
    /* a file that a program writes gives many equal events */
    if (action == PLAT_WATCH_MODIFIED && w->item_n) {
        Item *last = &w->item[w->item_n - 1];
        size_t r = strlen(rel);
        if (last->action == action && !strncmp(last->name, rel, r) && (!r || last->name[r] == '/') && !strcmp(last->name + (r ? r + 1 : 0), name)) return;
    }
    w->bytes += n * 2 + 12;                                 /* the size of a record of Windows */
    if (w->bytes > w->limit) { w->overflow = true; return; }
    if (w->item_n == w->item_cap) {
        int cap = w->item_cap ? w->item_cap * 2 : 64;
        Item *m = realloc(w->item, sizeof *m * (size_t)cap);
        if (!m) { w->overflow = true; return; }
        w->item = m;
        w->item_cap = cap;
    }
    char *s = malloc(n);
    if (!s) { w->overflow = true; return; }
    snprintf(s, n, "%s%s%s", rel, rel[0] ? "/" : "", name);
    w->item[w->item_n++] = (Item){ s, action };
}

/* The items in a folder that came with its items: the kernel tells only about the folder. */
static void add_new_tree(PlatWatch *w, const char *rel, int depth) {
    char path[PATH_MAX];
    if (depth > 64 || w->overflow) return;
    full_path(w, rel, path, sizeof path);
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    DIR *d = fd >= 0 ? fdopendir(fd) : NULL;
    if (!d) { if (fd >= 0) close(fd); return; }
    for (struct dirent *e; (e = readdir(d)) != NULL; ) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (w->items) add_item(w, rel, e->d_name, PLAT_WATCH_ADDED);
        if (e->d_type != DT_DIR) continue;
        char sub[PATH_MAX];
        if ((size_t)snprintf(sub, sizeof sub, "%s/%s", rel, e->d_name) < sizeof sub) add_new_tree(w, sub, depth + 1);
    }
    closedir(d);
}

/* Reads all events that wait. */
static void drain(PlatWatch *w) {
    uint64_t ticks;
    if (read(w->timer, &ticks, sizeof ticks) > 0) {
        plat_lock(&w->lock);
        if (w->late_wake) {
            w->late_wake = false;
            if (w->late_all) w->overflow = true;
            for (int i = 0; i < w->late_n; i++) {
                if (w->items) add_item(w, "", w->late[i], PLAT_WATCH_MODIFIED);
                free(w->late[i]);
            }
            w->late_n = 0;
        } else w->overflow = true;
        plat_unlock(&w->lock);
    }
    _Alignas(struct inotify_event) char buf[32768];
    for (;;) {
        ssize_t n = read(w->in, buf, sizeof buf / 2), seen = 0;
        if (n <= 0) break;
        /* A rename is two events, and the second can come after this read: wait for it a short time. What comes then can
         * end with the first half of the next rename, so look again. */
        const struct inotify_event *last = NULL;
        while (w->items) {
            for (; seen < n; seen += (ssize_t)(sizeof *last + last->len)) last = (const struct inotify_event *)(const void *)(buf + seen);
            struct pollfd more = { .fd = w->in, .events = POLLIN };
            if (!(last->mask & IN_MOVED_FROM) || (size_t)n + sizeof *last + NAME_MAX + 1 > sizeof buf || poll(&more, 1, 20) <= 0) break;
            ssize_t m = read(w->in, buf + n, sizeof *last + NAME_MAX + 1);
            if (m <= 0) break;
            n += m;
        }
        for (char *p = buf; p < buf + n; ) {
            const struct inotify_event *e = (const struct inotify_event *)(const void *)p;
            p += sizeof *e + e->len;
            if (e->mask & IN_Q_OVERFLOW) { w->overflow = true; continue; }
            plat_lock(&w->lock);
            int at = find(w, e->wd);
            char *rel = at >= 0 && w->dirs[at].rel ? strdup(w->dirs[at].rel) : NULL;
            plat_unlock(&w->lock);
            if (!rel) {                                      /* an event before the thread wrote the folder down */
                if (!(e->mask & (IN_IGNORED | IN_DELETE_SELF))) w->overflow = true;
                continue;
            }
            if (e->mask & (IN_DELETE_SELF | IN_MOVE_SELF | IN_UNMOUNT)) {
                if (!rel[0] && !(e->mask & IN_MOVE_SELF)) w->gone = true;
                if (!rel[0] && (e->mask & IN_MOVE_SELF)) { struct stat st; if (stat(w->root, &st)) w->gone = true; }
                free(rel);
                continue;
            }
            if (!e->len) { free(rel); continue; }           /* the attributes of the folder itself */
            bool dir = (e->mask & IN_ISDIR) != 0;
            if (w->items) {
                PlatWatchAction a = e->mask & IN_CREATE ? PLAT_WATCH_ADDED : e->mask & IN_DELETE ? PLAT_WATCH_REMOVED
                                  : e->mask & IN_MOVED_FROM ? PLAT_WATCH_RENAMED_OLD : e->mask & IN_MOVED_TO ? PLAT_WATCH_RENAMED_NEW
                                  : PLAT_WATCH_MODIFIED;
                /* a rename is two events with one number; one alone, or with a different folder, is a move (as on Windows) */
                if (a == PLAT_WATCH_RENAMED_OLD) {
                    const struct inotify_event *next = (const struct inotify_event *)(const void *)p;
                    if (p >= buf + n || !(next->mask & IN_MOVED_TO) || next->cookie != e->cookie || next->wd != e->wd) a = PLAT_WATCH_REMOVED;
                } else if (a == PLAT_WATCH_RENAMED_NEW) {
                    if (!w->item_n || w->item[w->item_n - 1].action != PLAT_WATCH_RENAMED_OLD) a = PLAT_WATCH_ADDED;
                }
                add_item(w, rel, e->name, a);
            }
            if (dir && w->subtree && (e->mask & (IN_CREATE | IN_MOVED_TO))) {
                char sub[PATH_MAX];
                if ((size_t)snprintf(sub, sizeof sub, "%s%s%s", rel, rel[0] ? "/" : "", e->name) < sizeof sub) {
                    if (!add_tree(w, sub, 0, false) && !w->full) { w->full = 1; every(w, FALLBACK_TREE_S); }
                    if (e->mask & IN_CREATE) add_new_tree(w, sub, 0);
                }
            }
            free(rel);
        }
    }
}

bool plat_watch_next(PlatWatch *w) {
    if (!w) return false;
    if (!w->items) drain(w);
    clear(w);
    return !w->gone || px_fail(PLAT_ERR_FILE_NOT_FOUND);
}

PlatWatchResult plat_watch_result(PlatWatch *w) {
    if (!w || !w->items) return PLAT_WATCH_FAILED;
    clear(w);
    drain(w);
    if (w->overflow) return PLAT_WATCH_OVERFLOW;
    if (w->gone && !w->item_n) return PLAT_WATCH_FAILED;
    return PLAT_WATCH_ITEMS;
}

bool plat_watch_item_ex(PlatWatch *w, size_t *pos, const PlatChar **name, int *len, PlatWatchAction *action) {
    if (!w || *pos >= (size_t)w->item_n) return false;
    const Item *i = &w->item[(*pos)++];
    int n = plat_utf8_to_utf16(i->name, -1, w->name, PATH_MAX - 1);
    w->name[n] = 0;
    *name = w->name;
    *len = n;
    if (action) *action = i->action;
    return true;
}
bool plat_watch_item(PlatWatch *w, size_t *pos, const PlatChar **name, int *len) { return plat_watch_item_ex(w, pos, name, len, NULL); }
