/* instant.c: files that are in a folder before their bytes are there, with FUSE (plat_instant.h). This file speaks the
 * protocol of the kernel itself (linux/fuse.h) and needs no library, only the program fusermount3 or fusermount.
 *
 * - The real folder has only complete files. The bytes of the other items go into its hidden folder ".conqueror-<id>", and
 *   a rename puts a complete file in its place. So a crash never leaves a file that only looks complete.
 * - A new folder: the file system is mounted over it. It shows the real files and the items that wait for their bytes.
 *   The paths stay the same when the copy ends and the mount goes away.
 * - Loose files in a folder of the user: the folder is not covered. The file system is mounted on the hidden folder, and
 *   the user gets links to it. The complete file replaces its link in one step.
 *
 * Locks, in this order: tree (the names; exclusive for a change of them), table (the nodes), parts, the lock of a part. */
#include "linux.h"

#include <dirent.h>
#include <linux/fs.h>
#include <linux/fuse.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/uio.h>
#include <sys/vfs.h>
#include <sys/wait.h>
#include <sys/xattr.h>

#include "../plat_instant.h"

extern char **environ;

#define CHUNK (256u << 10)
#define RUN 4u                          /* the chunks of one read of the source */
#define MAX_IO (1u << 20)
#define IN_SIZE (MAX_IO + 8192)
#define MAX_THREADS 24
#define NO_ITEM UINT32_MAX
#define NO_FLUSH (1u << 5)              /* FOPEN_NOFLUSH (Linux 5.16): a close does not wait for this process, so this process can end */
#define FUSE_MAGIC 0x65735546u         /* statfs of a FUSE mount */
#define ATTR_WAITS "user.conqueror.waits"      /* the answers of this file system about an item and about itself */
#define ATTR_MOUNT "user.conqueror.mount"
#define MAP_MAGIC 0x314D4943u           /* "CIM1" */
#define INO_BASE 0x4351000000000000ull  /* the file numbers of the items */

/* This file speaks version 7.31 of the protocol (Linux 5.4), and each later kernel accepts it. The kernel refuses a reply
 * with another size, and linux/fuse.h of a later version has longer records. So the sizes of version 7.31 are here: new fields
 * always come at the end of a record. IN: the records before a name or before data. */
enum {
    MINOR = 31,
    OUT_ENTRY = 128, OUT_ATTR = 104, OUT_OPEN = 16, OUT_WRITE = 8, OUT_STATFS = 80, OUT_XATTR = 8, OUT_INIT = 64,
    OUT_INVAL_INODE = 24, OUT_INVAL_ENTRY = 16,
    IN_HEADER = 40, IN_CREATE = 16, IN_MKDIR = 8, IN_MKNOD = 16, IN_LINK = 8, IN_RENAME = 8, IN_RENAME2 = 16, IN_WRITE = 40,
    IN_SETXATTR = 8, IN_GETXATTR = 8, IN_FORGETS = 8
};
#define HOLDS(type, n) _Static_assert(sizeof(struct type) >= (n), "linux/fuse.h is older than version 7.31")
HOLDS(fuse_entry_out, OUT_ENTRY);
HOLDS(fuse_attr_out, OUT_ATTR);
HOLDS(fuse_open_out, OUT_OPEN);
HOLDS(fuse_statfs_out, OUT_STATFS);
HOLDS(fuse_init_out, OUT_INIT);
HOLDS(fuse_write_in, IN_WRITE);

enum { IT_NONE, IT_WAITS, IT_COMPLETE, IT_GONE };
enum { MISSING, LOADING, PRESENT };

/* The bytes of an item that arrive. The file is open while somebody uses it. */
typedef struct Part {
    pthread_mutex_t lock;
    pthread_cond_t change;
    int fd, users, loading;
    uint32_t chunks, have;
    uint64_t size;
    bool whole, cut, publishing, published;   /* cut: a program made the file empty, so no byte of the source is needed */
    uint8_t state[];
} Part;

typedef struct Node Node;
typedef struct Virt {
    Node *node;
    Part *part;
    char *link;                         /* loose files: the name of the link after a rename by the user */
    uint64_t size;
    struct timespec atime, mtime;
    mode_t mode;                        /* 0: not known yet */
    uint8_t state;
} Virt;

/* What a program has open, first in Handle and DirList. When a mount goes away the kernel does not close all of it. */
typedef struct Opened { struct Opened *next, **at; bool dir; } Opened;

typedef struct Handle {
    Opened o;
    Node *node;
    Part *part;
    uint32_t item;
    int fd;                             /* -1 with a part */
    struct Handle *next, **at;
} Handle;

struct Node {
    Node *parent, *next;                /* next: in the hash table */
    Node *kids, *kid_next, **kid_at;    /* the pinned nodes of a folder. A gone node: the list "away" */
    Handle *open;
    char *name;
    uint64_t lookups, ino;
    uint32_t refs, item;                /* item: it waits for its bytes. NO_ITEM: a real file or folder */
    bool pinned, gone;
};

typedef struct DirEntry { uint64_t ino; uint32_t type, name; } DirEntry;
typedef struct DirList {
    Opened o;
    pthread_mutex_t lock;
    DirEntry *e;
    char *names;
    size_t n, cap, used, names_cap;
    bool read;
} DirList;

struct PlatInstant {
    PlatInstantHost host;
    uint64_t id;
    uint32_t count;
    bool loose;
    int base, parts, dev, comm;         /* the real folder, its hidden folder, /dev/fuse, the socket of fusermount */
    char hidden[40];
    Virt *v;
    Node root;
    pthread_rwlock_t tree;
    pthread_mutex_t table, part_lock, state;
    Node **hash, *away;
    Opened *opened;
    uint32_t mask, nodes;
    /* under state */
    pthread_cond_t quiet;
    int calls, refs, threads, idle;
    bool dead, mounted, settled;
};

static PlatAtomic live;                 /* the mounts that a program still uses */

/* ---- small parts ---------------------------------------------------------------------------------------------------- */

static bool waits(const PlatInstant *p, const Node *n) { return n->item != NO_ITEM && p->v[n->item].state == IT_WAITS; }

static int rename_new(int fa, const char *a, int fb, const char *b, unsigned flags) {
#ifdef SYS_renameat2
    if (!syscall(SYS_renameat2, fa, a, fb, b, flags)) return 0;
    if (flags != RENAME_NOREPLACE || (errno != ENOSYS && errno != EINVAL)) return errno;
#endif
    if (flags == RENAME_NOREPLACE) {
        struct stat st;
        if (!fstatat(fb, b, &st, AT_SYMLINK_NOFOLLOW)) return EEXIST;
    } else if (flags) return EINVAL;
    return renameat(fa, a, fb, b) ? errno : 0;
}

/* The path of a source, UTF-8 (free). */
static char *source_of(PlatInstant *p, uint32_t item) {
    enum { CAP = 32768 };
    char *out = NULL;
    pthread_mutex_lock(&p->state);
    bool ok = !p->dead;
    if (ok) p->calls++;
    pthread_mutex_unlock(&p->state);
    if (!ok) return NULL;
    wchar_t *w = malloc(CAP * sizeof *w);
    if (w && p->host.from && p->host.from(p->host.user, item, w, CAP)) out = px_u8(w);
    free(w);
    pthread_mutex_lock(&p->state);
    if (!--p->calls) pthread_cond_broadcast(&p->quiet);
    pthread_mutex_unlock(&p->state);
    return out;
}

static mode_t source_mode(PlatInstant *p, uint32_t item, mode_t other) {
    char *from = source_of(p, item);
    struct stat st;
    mode_t m = from && !stat(from, &st) ? st.st_mode & 0777 : other;
    free(from);
    return m;
}

static PlatErr host_read(PlatInstant *p, uint32_t item, uint64_t off, void *buf, uint32_t n, bool urgent) {
    pthread_mutex_lock(&p->state);
    bool ok = !p->dead;
    if (ok) p->calls++;
    pthread_mutex_unlock(&p->state);
    if (!ok) return PLAT_ERR_OPERATION_ABORTED;
    PlatErr e = p->host.read(p->host.user, item, off, buf, n, urgent);
    pthread_mutex_lock(&p->state);
    if (!--p->calls) pthread_cond_broadcast(&p->quiet);
    pthread_mutex_unlock(&p->state);
    return e;
}

static void host_removed(PlatInstant *p, uint32_t item) {
    pthread_mutex_lock(&p->state);
    bool ok = !p->dead;
    if (ok) p->calls++;
    pthread_mutex_unlock(&p->state);
    if (!ok) return;
    if (p->host.removed) p->host.removed(p->host.user, item);
    pthread_mutex_lock(&p->state);
    if (!--p->calls) pthread_cond_broadcast(&p->quiet);
    pthread_mutex_unlock(&p->state);
}

/* ---- the names -------------------------------------------------------------------------------------------------------- */

static uint32_t hash_of(const Node *parent, const char *name, size_t len) {
    uint64_t h = 0xCBF29CE484222325ull ^ (uintptr_t)parent;
    for (size_t i = 0; i < len; i++) h = (h ^ (unsigned char)name[i]) * 0x100000001B3ull;
    return (uint32_t)(h ^ h >> 32);
}

static Node *node_find(PlatInstant *p, const Node *parent, const char *name, size_t len) {     /* table */
    for (Node *n = p->hash[hash_of(parent, name, len) & p->mask]; n; n = n->next)
        if (n->parent == parent && !strncmp(n->name, name, len) && !n->name[len]) return n;
    return NULL;
}

static void node_hash(PlatInstant *p, Node *n) {
    if (p->nodes > p->mask) {
        uint32_t cap = (p->mask + 1) * 2;
        Node **h = calloc(cap, sizeof *h);
        if (h) {
            for (uint32_t i = 0; i <= p->mask; i++)
                for (Node *x = p->hash[i], *next; x; x = next) {
                    next = x->next;
                    uint32_t k = hash_of(x->parent, x->name, strlen(x->name)) & (cap - 1);
                    x->next = h[k];
                    h[k] = x;
                }
            free(p->hash);
            p->hash = h;
            p->mask = cap - 1;
        }
    }
    uint32_t k = hash_of(n->parent, n->name, strlen(n->name)) & p->mask;
    n->next = p->hash[k];
    p->hash[k] = n;
    p->nodes++;
}

static void node_unhash(PlatInstant *p, Node *n) {
    for (Node **at = &p->hash[hash_of(n->parent, n->name, strlen(n->name)) & p->mask]; *at; at = &(*at)->next)
        if (*at == n) { *at = n->next; p->nodes--; return; }
}

static Node *node_add(PlatInstant *p, Node *parent, const char *name, size_t len) {
    Node *n = calloc(1, sizeof *n);
    if (!n || !(n->name = strndup(name, len))) { free(n); return NULL; }
    n->parent = parent;
    n->item = NO_ITEM;
    parent->refs++;
    node_hash(p, n);
    return n;
}

static void node_pin(Node *n) {
    n->pinned = true;
    n->kid_next = n->parent->kids;
    if (n->kid_next) n->kid_next->kid_at = &n->kid_next;
    n->kid_at = &n->parent->kids;
    n->parent->kids = n;
}
static void node_unpin(Node *n) {
    if (!n->pinned) return;
    n->pinned = false;
    *n->kid_at = n->kid_next;
    if (n->kid_next) n->kid_next->kid_at = n->kid_at;
    n->kid_next = NULL;
    n->kid_at = NULL;
}

/* Frees a node that nothing needs, and then its folder. */
static void node_check(PlatInstant *p, Node *n) {
    while (n != &p->root && !n->refs && !n->lookups && !n->pinned) {
        Node *up = n->parent;
        if (!n->gone) node_unhash(p, n);
        else { *n->kid_at = n->kid_next; if (n->kid_next) n->kid_next->kid_at = n->kid_at; }
        free(n->name);
        free(n);
        up->refs--;
        n = up;
    }
}

/* The name of the node is not in the folder any more. Programs can have it open. */
static void node_gone(PlatInstant *p, Node *n) {
    if (n->gone) return;
    node_unhash(p, n);
    node_unpin(n);
    n->gone = true;
    n->kid_next = p->away;
    if (n->kid_next) n->kid_next->kid_at = &n->kid_next;
    n->kid_at = &p->away;
    p->away = n;
}

static void opened_add(PlatInstant *p, Opened *o) {      /* table */
    o->next = p->opened;
    if (o->next) o->next->at = &o->next;
    o->at = &p->opened;
    p->opened = o;
}
static void opened_remove(Opened *o) {
    *o->at = o->next;
    if (o->next) o->next->at = o->at;
}

/* The path below the real folder, "." for the folder itself. 0 or an errno value. tree is held. */
static int node_path(const Node *n, const char *leaf, char out[PATH_MAX]) {
    char *end = out + PATH_MAX - 1;
    *end = 0;
    char *at = end;
    for (int first = 1;; first = 0) {
        const char *s = first && leaf ? leaf : n->name;
        if (!(first && leaf)) {
            if (n->gone) return ENOENT;
            if (!n->parent) break;
        }
        size_t k = strlen(s);
        if ((size_t)(at - out) < k + 1) return ENAMETOOLONG;
        if (at != end) *--at = '/';
        at -= k;
        memcpy(at, s, k);
        if (!(first && leaf)) n = n->parent;
    }
    if (at == end) *--at = '.';
    memmove(out, at, (size_t)(end - at) + 1);
    return 0;
}

static bool is_hidden(const PlatInstant *p, const Node *parent, const char *name) { return parent == &p->root && !strcmp(name, p->hidden); }

/* ---- the bytes ----------------------------------------------------------------------------------------------------------- */

static void part_name(char out[24], uint32_t item) { snprintf(out, 24, "%u", item); }

static void part_free(Part *q) {
    if (!q) return;
    if (q->fd >= 0) close(q->fd);
    pthread_mutex_destroy(&q->lock);
    pthread_cond_destroy(&q->change);
    free(q);
}

static Part *part_new(uint64_t size) {
    uint32_t chunks = (uint32_t)((size + CHUNK - 1) / CHUNK);
    Part *q = calloc(1, sizeof *q + chunks);
    if (!q) return NULL;
    pthread_mutex_init(&q->lock, NULL);
    pthread_cond_init(&q->change, NULL);
    q->fd = -1;
    q->size = size;
    q->chunks = chunks;
    return q;
}

/* The part of an item that waits, with its file open. NULL and errno: ENOENT when the item does not wait any more. */
static Part *part_get(PlatInstant *p, uint32_t item) {
    Virt *v = &p->v[item];
    int e = 0;
    pthread_mutex_lock(&p->part_lock);
    Part *q = NULL;
    if (v->state != IT_WAITS) e = ENOENT;
    else if (!v->part && !(v->part = part_new(v->size))) e = ENOMEM;
    else {
        q = v->part;
        if (q->fd < 0) {
            char name[24];
            part_name(name, item);
            q->fd = openat(p->parts, name, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
            if (q->fd < 0) e = errno;
            else if (!q->have && ftruncate(q->fd, (off_t)q->size)) { e = errno; close(q->fd); q->fd = -1; }
        }
        if (e) q = NULL;
        else q->users++;
    }
    pthread_mutex_unlock(&p->part_lock);
    errno = e;
    return q;
}

static void part_put(PlatInstant *p, uint32_t item, Part *q) {
    Virt *v = &p->v[item];
    pthread_mutex_lock(&p->part_lock);
    if (!--q->users) {
        close(q->fd);
        q->fd = -1;
        if (v->state != IT_WAITS) { v->part = NULL; part_free(q); }
    }
    pthread_mutex_unlock(&p->part_lock);
}

static bool put_all(int fd, const char *b, size_t n, uint64_t off) {
    while (n) {
        ssize_t k = pwrite(fd, b, n, (off_t)off);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) { if (!k) errno = ENOSPC; return false; }
        b += k;
        n -= (size_t)k;
        off += (uint64_t)k;
    }
    return true;
}

/* Waits until the bytes [off, end) are there. A program that reads on from bytes that are there gets more than it asks. */
static PlatErr part_need(PlatInstant *p, uint32_t item, Part *q, uint64_t off, uint64_t end, bool urgent) {
    if (end > q->size) end = q->size;
    if (off >= end) return PLAT_ERR_SUCCESS;
    uint32_t c = (uint32_t)(off / CHUNK), last = (uint32_t)((end - 1) / CHUNK);
    bool more = urgent;
    char *buf = NULL;
    PlatErr err = PLAT_ERR_SUCCESS;
    pthread_mutex_lock(&q->lock);
    while (c <= last && !q->whole && !err) {
        if (q->cut || q->state[c] == LOADING) { pthread_cond_wait(&q->change, &q->lock); continue; }
        if (q->state[c] == PRESENT) { c++; continue; }
        uint32_t stop = last, n = 0;
        if (more && c && q->state[c - 1] == PRESENT && stop < c + RUN - 1) stop = c + RUN - 1;
        if (stop >= q->chunks) stop = q->chunks - 1;
        while (n < RUN && c + n <= stop && q->state[c + n] == MISSING) q->state[c + n++] = LOADING;
        q->loading++;
        pthread_mutex_unlock(&q->lock);
        uint64_t at = (uint64_t)c * CHUNK, len = (uint64_t)n * CHUNK;
        if (at + len > q->size) len = q->size - at;
        if (!buf) buf = malloc(RUN * CHUNK);
        PlatErr e = buf ? host_read(p, item, at, buf, (uint32_t)len, urgent) : PLAT_ERR_NOT_ENOUGH_MEMORY;
        if (!e && !put_all(q->fd, buf, (size_t)len, at)) e = px_err_of(errno);
        pthread_mutex_lock(&q->lock);
        for (uint32_t i = 0; i < n; i++) q->state[c + i] = e ? MISSING : PRESENT;
        if (!e && (q->have += n) == q->chunks) q->whole = true;
        q->loading--;
        pthread_cond_broadcast(&q->change);
        if (e && more && c + n - 1 > last) more = false;       /* the bytes that nobody asked for: try without them */
        else err = e;
    }
    pthread_mutex_unlock(&q->lock);
    free(buf);
    return err;
}

/* ---- a complete item -------------------------------------------------------------------------------------------------------- */

static mode_t virt_mode(PlatInstant *p, uint32_t item) {
    Virt *v = &p->v[item];
    if (!v->mode) {
        mode_t m = source_mode(p, item, 0);
        if (!m) return 0644 | S_IFREG;               /* the drive of the source is away: ask again later */
        v->mode = m | S_IFREG;
    }
    return v->mode;
}

static void copy_xattrs(PlatInstant *p, uint32_t item, int fd) {
    char names[4096], value[4096], *from = source_of(p, item);
    ssize_t n = from ? llistxattr(from, names, sizeof names) : 0;
    for (char *s = names; n > 0 && s < names + n; s += strlen(s) + 1) {
        if (strncmp(s, "user.", 5)) continue;
        ssize_t k = lgetxattr(from, s, value, sizeof value);
        if (k >= 0 && fsetxattr(fd, s, value, (size_t)k, 0)) {}
    }
    free(from);
}

static bool our_link(PlatInstant *p, const Node *n, const char *name) {
    char want[NAME_MAX + 48], is[NAME_MAX + 48];
    snprintf(want, sizeof want, "%s/%s", p->hidden, n->name);
    ssize_t k = readlinkat(p->base, name, is, sizeof is - 1);
    if (k < 0) return false;
    is[k] = 0;
    return !strcmp(is, want);
}

static const char *link_name(const Virt *v) { return v->link ? v->link : v->node->name; }

/* Puts the complete file in its place. 0, or an errno value: ENOENT when the item was removed. */
static int publish(PlatInstant *p, uint32_t item, Part *q) {
    Virt *v = &p->v[item];
    pthread_mutex_lock(&q->lock);
    while (q->publishing) pthread_cond_wait(&q->change, &q->lock);
    bool ready = q->published;
    q->publishing = true;
    pthread_mutex_unlock(&q->lock);
    int e = 0;
    if (!ready) {
        fchmod(q->fd, virt_mode(p, item) & 07777);
        copy_xattrs(p, item, q->fd);
        if (!q->cut) {
            struct timespec t[2] = { v->atime, v->mtime };
            futimens(q->fd, t);
        }
        if (fdatasync(q->fd)) e = errno;
    }
    if (!ready && !e) {
        char name[24], path[PATH_MAX];
        part_name(name, item);
        pthread_rwlock_wrlock(&p->tree);
        if (v->state != IT_WAITS) e = v->state == IT_COMPLETE ? 0 : ENOENT;
        else {
            if (p->loose) e = !our_link(p, v->node, link_name(v)) ? ENOENT : renameat(p->parts, name, p->base, link_name(v)) ? errno : 0;
            else if (!(e = node_path(v->node, NULL, path))) e = rename_new(p->parts, name, p->base, path, RENAME_NOREPLACE);
            if (!e) {
                pthread_mutex_lock(&p->table);
                pthread_mutex_lock(&p->part_lock);
                v->state = IT_COMPLETE;
                pthread_mutex_unlock(&p->part_lock);
                v->node->item = NO_ITEM;
                if (!p->loose) node_unpin(v->node);
                node_check(p, v->node);
                v->node = NULL;
                pthread_mutex_unlock(&p->table);
            }
        }
        pthread_rwlock_unlock(&p->tree);
    }
    pthread_mutex_lock(&q->lock);
    q->publishing = false;
    if (!e) q->published = true;
    pthread_cond_broadcast(&q->change);
    pthread_mutex_unlock(&q->lock);
    return e;
}

/* A program changes an item that is not complete: it gets all its bytes first (or none, when the program makes it empty). */
static int make_real(PlatInstant *p, uint32_t item, Part *q, bool empty) {
    if (empty) {
        pthread_mutex_lock(&q->lock);
        if (!q->whole) {
            q->cut = true;
            while (q->loading) pthread_cond_wait(&q->change, &q->lock);
            if (ftruncate(q->fd, 0)) {}
            q->whole = true;
            pthread_cond_broadcast(&q->change);
        }
        pthread_mutex_unlock(&q->lock);
    } else if (part_need(p, item, q, 0, q->size, true)) return EIO;
    int e = publish(p, item, q);
    return e == ENOENT ? 0 : e;                /* deleted, but still open: the bytes stay until it is closed */
}

/* The item is away. tree is held exclusively. The caller tells the host after that. */
static void virt_gone(PlatInstant *p, uint32_t item) {
    Virt *v = &p->v[item];
    char name[24];
    part_name(name, item);
    pthread_mutex_lock(&p->table);
    pthread_mutex_lock(&p->part_lock);
    v->state = IT_GONE;
    if (v->part && !v->part->users) { part_free(v->part); v->part = NULL; }
    pthread_mutex_unlock(&p->part_lock);
    Node *n = v->node;
    v->node = NULL;
    n->item = NO_ITEM;
    node_gone(p, n);
    node_check(p, n);
    pthread_mutex_unlock(&p->table);
    unlinkat(p->parts, name, 0);
}

/* ---- the protocol ------------------------------------------------------------------------------------------------------------- */

/* False when the program does not wait any more. The kernel then also does not close what this reply opened. */
static bool reply(PlatInstant *p, uint64_t unique, int err, const void *a, size_t an, const void *b, size_t bn) {
    struct fuse_out_header h = { .len = (uint32_t)(sizeof h + (err ? 0 : an + bn)), .error = -err, .unique = unique };
    struct iovec v[3] = { { &h, sizeof h }, { (void *)(uintptr_t)a, an }, { (void *)(uintptr_t)b, bn } };
    return writev(p->dev, v, err ? 1 : bn ? 3 : an ? 2 : 1) >= 0;
}

static void notify_inode(PlatInstant *p, const Node *n) {
    struct fuse_notify_inval_inode_out o = { .ino = (uintptr_t)n };
    struct fuse_out_header h = { .len = sizeof h + OUT_INVAL_INODE, .error = FUSE_NOTIFY_INVAL_INODE };
    struct iovec v[2] = { { &h, sizeof h }, { &o, OUT_INVAL_INODE } };
    if (writev(p->dev, v, 2) < 0) {}
}
static void notify_name(PlatInstant *p, uint64_t parent, const char *name) {
    struct fuse_notify_inval_entry_out o = { .parent = parent, .namelen = (uint32_t)strlen(name) };
    struct fuse_out_header h = { .len = (uint32_t)(sizeof h + OUT_INVAL_ENTRY + o.namelen + 1), .error = FUSE_NOTIFY_INVAL_ENTRY };
    struct iovec v[3] = { { &h, sizeof h }, { &o, OUT_INVAL_ENTRY }, { (void *)(uintptr_t)name, o.namelen + 1 } };
    if (writev(p->dev, v, 3) < 0) {}
}

static Node *node_of(PlatInstant *p, uint64_t id) { return id == FUSE_ROOT_ID ? &p->root : (Node *)(uintptr_t)id; }
static uint64_t id_of(const PlatInstant *p, const Node *n) { return n == &p->root ? FUSE_ROOT_ID : (uintptr_t)n; }

static void to_attr(const struct stat *s, struct fuse_attr *a) {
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

static void virt_stat(PlatInstant *p, uint32_t item, struct stat *s) {
    const Virt *v = &p->v[item];
    memset(s, 0, sizeof *s);
    s->st_ino = INO_BASE + item;
    s->st_mode = virt_mode(p, item);
    s->st_nlink = 1;
    s->st_uid = geteuid();
    s->st_gid = getegid();
    s->st_size = (off_t)v->size;
    s->st_blocks = (blkcnt_t)((v->size + 511) / 512);
    s->st_blksize = 4096;
    s->st_atim = v->atime;
    s->st_mtim = s->st_ctim = v->mtime;
}

/* What a program sees of a node. tree is held. 0 or an errno value. */
static int node_stat(PlatInstant *p, Node *n, struct stat *s) {
    if (waits(p, n)) { virt_stat(p, n->item, s); return 0; }
    int e;
    if (n->gone) {                              /* deleted, but open */
        pthread_mutex_lock(&p->table);
        const Handle *h = n->open;
        e = !h ? ESTALE : 0;
        if (h && h->part) {
            bool ours = p->v[h->item].state != IT_COMPLETE;
            if (fstat(h->part->fd, s)) e = errno;
            else if (ours) { s->st_nlink = 0; s->st_mode = virt_mode(p, h->item); }
        } else if (h && fstat(h->fd, s)) e = errno;
        pthread_mutex_unlock(&p->table);
    } else {
        char path[PATH_MAX];
        e = node_path(n, NULL, path);
        if (!e && fstatat(p->base, path, s, AT_SYMLINK_NOFOLLOW | AT_NO_AUTOMOUNT)) e = errno;
    }
    if (!e && n->ino) s->st_ino = n->ino;       /* the number of an item stays the same when it is complete */
    return e;
}

/* The node for a name that is there, with one more lookup, and the answer of the kernel about it. tree is held. */
static int enter(PlatInstant *p, Node *parent, const char *name, struct fuse_entry_out *o) {
    struct stat st;
    pthread_mutex_lock(&p->table);
    Node *n = node_find(p, parent, name, strlen(name));
    bool fresh = !n;
    if (fresh) n = node_add(p, parent, name, strlen(name));
    if (n) n->lookups++;
    pthread_mutex_unlock(&p->table);
    int e = n ? node_stat(p, n, &st) : ENOMEM;
    if (e && n) {
        pthread_mutex_lock(&p->table);
        n->lookups--;
        node_check(p, n);
        pthread_mutex_unlock(&p->table);
    }
    if (e) return e;
    memset(o, 0, sizeof *o);
    o->nodeid = id_of(p, n);
    o->entry_valid = o->attr_valid = 1;
    to_attr(&st, &o->attr);
    return 0;
}

static void forget(PlatInstant *p, uint64_t id, uint64_t n) {
    Node *x = node_of(p, id);
    if (x == &p->root) return;
    pthread_mutex_lock(&p->table);
    x->lookups = x->lookups > n ? x->lookups - n : 0;
    node_check(p, x);
    pthread_mutex_unlock(&p->table);
}

static void do_lookup(PlatInstant *p, const struct fuse_in_header *h, const char *name) {
    Node *parent = node_of(p, h->nodeid);
    struct fuse_entry_out o;
    int e = 0;
    pthread_rwlock_rdlock(&p->tree);
    if (is_hidden(p, parent, name)) e = ENOENT;
    else if (p->loose && parent == &p->root) {       /* only the names of this copy, and what a program made here */
        pthread_mutex_lock(&p->table);
        if (!node_find(p, parent, name, strlen(name))) e = ENOENT;
        pthread_mutex_unlock(&p->table);
    }
    if (!e) e = enter(p, parent, name, &o);
    pthread_rwlock_unlock(&p->tree);
    if (!reply(p, h->unique, e, &o, OUT_ENTRY, NULL, 0) && !e) forget(p, o.nodeid, 1);
}

static void do_getattr(PlatInstant *p, const struct fuse_in_header *h) {
    struct stat st;
    struct fuse_attr_out o = { .attr_valid = 1 };
    pthread_rwlock_rdlock(&p->tree);
    int e = node_stat(p, node_of(p, h->nodeid), &st);
    pthread_rwlock_unlock(&p->tree);
    if (!e) to_attr(&st, &o.attr);
    reply(p, h->unique, e, &o, OUT_ATTR, NULL, 0);
}

/* The item of a node when it waits, else NO_ITEM. */
static uint32_t item_of(PlatInstant *p, uint64_t nodeid) {
    pthread_rwlock_rdlock(&p->tree);
    const Node *n = node_of(p, nodeid);
    uint32_t item = waits(p, n) ? n->item : NO_ITEM;
    pthread_rwlock_unlock(&p->tree);
    return item;
}

/* The descriptor of a handle for a change of its file: an item that waits becomes a real file first. */
static int writable(PlatInstant *p, Handle *f, bool empty, int *fd) {
    *fd = f->part ? f->part->fd : f->fd;
    if (!f->part) return 0;
    pthread_mutex_lock(&f->part->lock);
    bool ready = f->part->published;
    pthread_mutex_unlock(&f->part->lock);
    return ready ? 0 : make_real(p, f->item, f->part, empty);
}

static void set_time(struct timespec *t, uint32_t valid, uint32_t now, uint32_t set, uint64_t s, uint32_t ns) {
    if (valid & now) clock_gettime(CLOCK_REALTIME, t);
    else if (valid & set) *t = (struct timespec){ .tv_sec = (time_t)s, .tv_nsec = ns };
}

static void do_setattr(PlatInstant *p, const struct fuse_in_header *h, const struct fuse_setattr_in *in) {
    Node *n = node_of(p, h->nodeid);
    Handle *f = in->valid & FATTR_FH ? (Handle *)(uintptr_t)in->fh : NULL;
    int e = 0;
    uint32_t valid = in->valid, item = item_of(p, h->nodeid);
    if (item != NO_ITEM && (valid & FATTR_SIZE) && in->size == p->v[item].size) valid &= ~(uint32_t)FATTR_SIZE;
    else if (item != NO_ITEM && (valid & FATTR_SIZE)) {
        Part *q = part_get(p, item);
        if (q) { e = make_real(p, item, q, !in->size); part_put(p, item, q); }
        else if (errno != ENOENT) e = errno;
    }
    if (!e && (valid & FATTR_SIZE) && f) {
        int fd;
        e = writable(p, f, !in->size, &fd);
        if (!e && ftruncate(fd, (off_t)in->size)) e = errno;
        valid &= ~(uint32_t)FATTR_SIZE;
    }
    struct stat st;
    struct fuse_attr_out o = { .attr_valid = 1 };
    pthread_rwlock_rdlock(&p->tree);
    if (!e && waits(p, n)) {
        Virt *v = &p->v[n->item];
        if (valid & FATTR_MODE) v->mode = (in->mode & 07777) | S_IFREG;
        if (((valid & FATTR_UID) && in->uid != geteuid()) || ((valid & FATTR_GID) && in->gid != getegid())) e = EPERM;
        set_time(&v->atime, valid, FATTR_ATIME_NOW, FATTR_ATIME, in->atime, in->atimensec);
        set_time(&v->mtime, valid, FATTR_MTIME_NOW, FATTR_MTIME, in->mtime, in->mtimensec);
    } else if (!e) {
        char path[PATH_MAX];
        /* a file that was deleted but is open: through its descriptor */
        if (n->gone) {
            int fd = f ? f->part ? f->part->fd : f->fd : -1;
            if (fd < 0) e = ESTALE;
            else snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
        } else e = node_path(n, NULL, path);
        const int follow = n->gone ? 0 : AT_SYMLINK_NOFOLLOW;
        if (!e && (valid & FATTR_SIZE)) {
            int fd = openat(p->base, path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
            if (fd < 0 || ftruncate(fd, (off_t)in->size)) e = errno;
            if (fd >= 0) close(fd);
        }
        if (!e && (valid & (FATTR_UID | FATTR_GID)) &&
            fchownat(p->base, path, valid & FATTR_UID ? in->uid : (uid_t)-1, valid & FATTR_GID ? in->gid : (gid_t)-1, follow)) e = errno;
        if (!e && (valid & FATTR_MODE) && fchmodat(p->base, path, in->mode & 07777, 0)) e = errno;
        if (!e && (valid & (FATTR_ATIME | FATTR_MTIME | FATTR_ATIME_NOW | FATTR_MTIME_NOW))) {
            struct timespec t[2] = { { .tv_nsec = UTIME_OMIT }, { .tv_nsec = UTIME_OMIT } };
            set_time(&t[0], valid, FATTR_ATIME_NOW, FATTR_ATIME, in->atime, in->atimensec);
            set_time(&t[1], valid, FATTR_MTIME_NOW, FATTR_MTIME, in->mtime, in->mtimensec);
            if (utimensat(p->base, path, t, follow)) e = errno;
        }
    }
    if (!e) e = node_stat(p, n, &st);
    pthread_rwlock_unlock(&p->tree);
    if (!e) to_attr(&st, &o.attr);
    reply(p, h->unique, e, &o, OUT_ATTR, NULL, 0);
}

static void handle_link(PlatInstant *p, Handle *f, Node *n) {
    pthread_mutex_lock(&p->table);
    f->node = n;
    n->refs++;
    f->next = n->open;
    if (f->next) f->next->at = &f->next;
    f->at = &n->open;
    n->open = f;
    opened_add(p, &f->o);
    pthread_mutex_unlock(&p->table);
}

static void handle_close(PlatInstant *p, Handle *f) {
    pthread_mutex_lock(&p->table);
    opened_remove(&f->o);
    *f->at = f->next;
    if (f->next) f->next->at = f->at;
    f->node->refs--;
    node_check(p, f->node);
    pthread_mutex_unlock(&p->table);
    if (f->part) part_put(p, f->item, f->part);
    if (f->fd >= 0) close(f->fd);
    free(f);
}

static void do_open(PlatInstant *p, const struct fuse_in_header *h, const struct fuse_open_in *in) {
    Node *n = node_of(p, h->nodeid);
    struct fuse_open_out o = { .open_flags = NO_FLUSH };
    Handle *f = calloc(1, sizeof *f);
    int e = f ? 0 : ENOMEM;
    if (f) {
        f->fd = -1;
        pthread_rwlock_rdlock(&p->tree);
        if (waits(p, n)) {
            f->item = n->item;
            f->part = part_get(p, n->item);
            if (!f->part) e = errno;
            o.open_flags = FOPEN_KEEP_CACHE | NO_FLUSH;
        } else {
            char path[PATH_MAX];
            /* the kernel gives the offset of each write, also for O_APPEND */
            const int flags = (int)in->flags & ~(O_CREAT | O_EXCL | O_TRUNC | O_NOCTTY | O_APPEND | O_DIRECT);
            e = node_path(n, NULL, path);
            if (!e && (f->fd = openat(p->base, path, flags | O_CLOEXEC | O_NOFOLLOW)) < 0) e = errno;
        }
        if (!e) handle_link(p, f, n);
        pthread_rwlock_unlock(&p->tree);
    }
    if (e) free(f);
    else o.fh = (uintptr_t)f;
    if (!reply(p, h->unique, e, &o, OUT_OPEN, NULL, 0) && !e) handle_close(p, f);
}

static void do_release(PlatInstant *p, const struct fuse_in_header *h, const struct fuse_release_in *in) {
    handle_close(p, (Handle *)(uintptr_t)in->fh);
    reply(p, h->unique, 0, NULL, 0, NULL, 0);
}

static void do_read(PlatInstant *p, const struct fuse_in_header *h, const struct fuse_read_in *in, char *out) {
    Handle *f = (Handle *)(uintptr_t)in->fh;
    uint32_t n = in->size < MAX_IO ? in->size : MAX_IO, got = 0;
    int e = 0;
    if (f->part) {
        PlatErr x = part_need(p, f->item, f->part, in->offset, in->offset + n, true);
        if (x) e = x == PLAT_ERR_DISK_FULL ? ENOSPC : EIO;
    }
    while (!e && got < n) {
        ssize_t k = pread(f->part ? f->part->fd : f->fd, out + got, n - got, (off_t)(in->offset + got));
        if (k < 0 && errno == EINTR) continue;
        if (k < 0) e = errno;
        if (k <= 0) break;
        got += (uint32_t)k;
    }
    reply(p, h->unique, e, out, got, NULL, 0);
}

static void do_write(PlatInstant *p, const struct fuse_in_header *h, const struct fuse_write_in *in) {
    struct fuse_write_out o = { .size = in->size };
    int fd, e = writable(p, (Handle *)(uintptr_t)in->fh, false, &fd);
    if (!e && !put_all(fd, (const char *)in + IN_WRITE, in->size, in->offset)) e = errno;
    reply(p, h->unique, e, &o, OUT_WRITE, NULL, 0);
}

/* ---- folders */

static bool list_add(DirList *d, uint64_t ino, uint32_t type, const char *name) {
    size_t k = strlen(name) + 1;
    if (d->n == d->cap) {
        size_t c = d->cap ? d->cap * 2 : 64;
        DirEntry *e = realloc(d->e, c * sizeof *e);
        if (!e) return false;
        d->e = e;
        d->cap = c;
    }
    if (d->used + k > d->names_cap) {
        size_t c = d->names_cap ? d->names_cap * 2 : 2048;
        while (c < d->used + k) c *= 2;
        char *s = realloc(d->names, c);
        if (!s) return false;
        d->names = s;
        d->names_cap = c;
    }
    d->e[d->n++] = (DirEntry){ ino, type, (uint32_t)d->used };
    memcpy(d->names + d->used, name, k);
    d->used += k;
    return true;
}

static int list_read(PlatInstant *p, Node *n, DirList *d) {
    char path[PATH_MAX];
    int e = 0;
    d->n = d->used = 0;
    pthread_rwlock_rdlock(&p->tree);
    const bool only_ours = p->loose && n == &p->root;
    if (!list_add(d, 1, DT_DIR, ".") || !list_add(d, 1, DT_DIR, "..")) e = ENOMEM;
    if (!e && !only_ours && !(e = node_path(n, NULL, path))) {
        int fd = openat(p->base, path, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        DIR *dir = fd >= 0 ? fdopendir(fd) : NULL;
        if (!dir) { e = errno; if (fd >= 0) close(fd); }
        for (struct dirent *x; dir && !e && (x = readdir(dir)) != NULL;) {
            if (!strcmp(x->d_name, ".") || !strcmp(x->d_name, "..") || is_hidden(p, n, x->d_name)) continue;
            if (!list_add(d, x->d_ino, x->d_type, x->d_name)) e = ENOMEM;
        }
        if (dir) closedir(dir);
    }
    pthread_mutex_lock(&p->table);
    for (const Node *k = n->kids; k && !e; k = k->kid_next)
        if (!list_add(d, k->ino, DT_REG, k->name)) e = ENOMEM;
    pthread_mutex_unlock(&p->table);
    pthread_rwlock_unlock(&p->tree);
    d->read = !e;
    return e;
}

static void do_readdir(PlatInstant *p, const struct fuse_in_header *h, const struct fuse_read_in *in, char *out) {
    DirList *d = (DirList *)(uintptr_t)in->fh;
    size_t cap = in->size < MAX_IO ? in->size : MAX_IO, used = 0;
    pthread_mutex_lock(&d->lock);
    int e = !in->offset || !d->read ? list_read(p, node_of(p, h->nodeid), d) : 0;
    for (uint64_t i = in->offset; !e && i < d->n; i++) {
        const char *name = d->names + d->e[i].name;
        size_t len = strlen(name), size = FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET + len);
        if (used + size > cap) break;
        struct fuse_dirent *x = (struct fuse_dirent *)(void *)(out + used);
        memset(x, 0, size);
        x->ino = d->e[i].ino;
        x->off = i + 1;
        x->namelen = (uint32_t)len;
        x->type = d->e[i].type;
        memcpy(x->name, name, len);
        used += size;
    }
    pthread_mutex_unlock(&d->lock);
    reply(p, h->unique, e, out, used, NULL, 0);
}

static void list_close(PlatInstant *p, DirList *d) {
    pthread_mutex_lock(&p->table);
    opened_remove(&d->o);
    pthread_mutex_unlock(&p->table);
    pthread_mutex_destroy(&d->lock);
    free(d->e);
    free(d->names);
    free(d);
}
static void do_opendir(PlatInstant *p, const struct fuse_in_header *h) {
    struct fuse_open_out o = { 0 };
    DirList *d = calloc(1, sizeof *d);
    if (d) {
        d->o.dir = true;
        pthread_mutex_init(&d->lock, NULL);
        pthread_mutex_lock(&p->table);
        opened_add(p, &d->o);
        pthread_mutex_unlock(&p->table);
    }
    o.fh = (uintptr_t)d;
    if (!reply(p, h->unique, d ? 0 : ENOMEM, &o, OUT_OPEN, NULL, 0) && d) list_close(p, d);
}
static void do_releasedir(PlatInstant *p, const struct fuse_in_header *h, const struct fuse_release_in *in) {
    list_close(p, (DirList *)(uintptr_t)in->fh);
    reply(p, h->unique, 0, NULL, 0, NULL, 0);
}

/* A new item with this name. The mode comes without the bits of the umask of the program, so the umask of this process must
 * not change it. */
typedef struct Make { uint32_t op, mode, rdev; int flags; const char *target; Handle *f; } Make;
static int make(PlatInstant *p, Node *parent, const char *name, const Make *m, struct fuse_entry_out *o) {
    char path[PATH_MAX];
    pthread_rwlock_rdlock(&p->tree);
    int e = is_hidden(p, parent, name) ? EACCES : node_path(parent, name, path);
    pthread_mutex_lock(&p->table);
    Node *n = e ? NULL : node_find(p, parent, name, strlen(name));
    if (n && n->pinned) e = EEXIST;
    pthread_mutex_unlock(&p->table);
    if (!e) switch (m->op) {
    case FUSE_MKDIR:   if (mkdirat(p->base, path, m->mode & 07777) || fchmodat(p->base, path, m->mode & 07777, 0)) e = errno; break;
    case FUSE_SYMLINK: if (symlinkat(m->target, p->base, path)) e = errno; break;
    case FUSE_MKNOD:   if (mknodat(p->base, path, m->mode, m->rdev) || fchmodat(p->base, path, m->mode & 07777, 0)) e = errno; break;
    case FUSE_CREATE:
        m->f->fd = openat(p->base, path, (m->flags & ~(O_NOCTTY | O_APPEND | O_DIRECT)) | O_CREAT | O_CLOEXEC | O_NOFOLLOW, m->mode & 07777);
        if (m->f->fd < 0) e = errno;
        else fchmod(m->f->fd, m->mode & 07777);
        break;
    default: break;
    }
    if (!e) e = enter(p, parent, name, o);
    if (!e && m->f) handle_link(p, m->f, node_of(p, o->nodeid));
    pthread_rwlock_unlock(&p->tree);
    return e;
}

static void do_make(PlatInstant *p, const struct fuse_in_header *h, const char *name, const Make *m) {
    struct fuse_entry_out o;
    int e = make(p, node_of(p, h->nodeid), name, m, &o);
    if (!reply(p, h->unique, e, &o, OUT_ENTRY, NULL, 0) && !e) forget(p, o.nodeid, 1);
}

static void do_create(PlatInstant *p, const struct fuse_in_header *h, const struct fuse_create_in *in) {
    struct fuse_entry_out o;
    struct fuse_open_out f = { .open_flags = NO_FLUSH };
    Handle *x = calloc(1, sizeof *x);
    int e = ENOMEM;
    if (x) {
        x->fd = -1;
        Make m = { .op = FUSE_CREATE, .mode = in->mode, .flags = (int)in->flags, .f = x };
        e = make(p, node_of(p, h->nodeid), (const char *)in + IN_CREATE, &m, &o);
        if (e) { if (x->fd >= 0) close(x->fd); free(x); }
        else f.fh = (uintptr_t)x;
    }
    if (!reply(p, h->unique, e, &o, OUT_ENTRY, &f, OUT_OPEN) && !e) { handle_close(p, x); forget(p, o.nodeid, 1); }
}

static void do_link(PlatInstant *p, const struct fuse_in_header *h, const struct fuse_link_in *in) {
    char from[PATH_MAX], to[PATH_MAX];
    struct fuse_entry_out o;
    Node *parent = node_of(p, h->nodeid), *old = node_of(p, in->oldnodeid);
    const char *name = (const char *)in + IN_LINK;
    pthread_rwlock_rdlock(&p->tree);
    int e = waits(p, old) || is_hidden(p, parent, name) ? EPERM : node_path(old, NULL, from);
    if (!e) e = node_path(parent, name, to);
    if (!e && linkat(p->base, from, p->base, to, 0)) e = errno;
    if (!e) e = enter(p, parent, name, &o);
    pthread_rwlock_unlock(&p->tree);
    if (!reply(p, h->unique, e, &o, OUT_ENTRY, NULL, 0) && !e) forget(p, o.nodeid, 1);
}

static void do_remove(PlatInstant *p, const struct fuse_in_header *h, const char *name, bool dir) {
    Node *parent = node_of(p, h->nodeid);
    char path[PATH_MAX];
    uint32_t away = NO_ITEM;
    pthread_rwlock_wrlock(&p->tree);
    int e = is_hidden(p, parent, name) ? ENOENT : node_path(parent, name, path);
    pthread_mutex_lock(&p->table);
    Node *n = e ? NULL : node_find(p, parent, name, strlen(name));
    pthread_mutex_unlock(&p->table);
    if (!e && n && waits(p, n)) {
        if (dir) e = ENOTDIR;
        else {
            away = n->item;
            if (p->loose && our_link(p, n, link_name(&p->v[away]))) unlinkat(p->base, link_name(&p->v[away]), 0);
            virt_gone(p, away);
        }
    } else if (!e) {
        if (dir && n && n->kids) e = ENOTEMPTY;
        else if (unlinkat(p->base, path, dir ? AT_REMOVEDIR : 0)) e = errno;
        else if (n) {
            pthread_mutex_lock(&p->table);
            node_gone(p, n);
            node_check(p, n);
            pthread_mutex_unlock(&p->table);
        }
    }
    pthread_rwlock_unlock(&p->tree);
    if (away != NO_ITEM) host_removed(p, away);
    reply(p, h->unique, e, NULL, 0, NULL, 0);
}

/* The new paths of the items below a folder that has a new name (n), or of n itself. */
typedef struct Moved { uint32_t item; wchar_t *rel; } Moved;
static Moved *moved_items(PlatInstant *p, const Node *n, uint32_t *count) {
    Moved *m = NULL;
    uint32_t cap = 0;
    char path[PATH_MAX];
    *count = 0;
    for (uint32_t i = n->item != NO_ITEM ? n->item : 0; i < p->count; i++) {
        const Node *x = p->v[i].state == IT_WAITS ? p->v[i].node : NULL;
        while (x && x != n) x = x->parent;
        if (x && !node_path(p->v[i].node, NULL, path)) {
            if (*count == cap) {
                Moved *q = realloc(m, (cap = cap ? cap * 2 : 16) * sizeof *q);
                if (!q) return m;
                m = q;
            }
            m[(*count)++] = (Moved){ i, px_wide(path) };
        }
        if (n->item != NO_ITEM) break;
    }
    return m;
}

static void do_rename(PlatInstant *p, const struct fuse_in_header *h, uint64_t to_id, uint32_t flags, const char *from) {
    const char *to = from + strlen(from) + 1;
    Node *op = node_of(p, h->nodeid), *np = node_of(p, to_id);
    char a[PATH_MAX], b[PATH_MAX];
    uint32_t away = NO_ITEM, count = 0;
    Moved *moved = NULL;
    pthread_rwlock_wrlock(&p->tree);
    int e = is_hidden(p, op, from) || is_hidden(p, np, to) ? EACCES : node_path(op, from, a);
    if (!e) e = node_path(np, to, b);
    pthread_mutex_lock(&p->table);
    Node *x = e ? NULL : node_find(p, op, from, strlen(from)), *y = e ? NULL : node_find(p, np, to, strlen(to));
    pthread_mutex_unlock(&p->table);
    bool wx = x && waits(p, x), wy = y && waits(p, y);
    struct stat st;
    if (!e && x == y && x) goto done;
    if (!e && (flags & ~(uint32_t)RENAME_NOREPLACE) && (wx || wy || flags != RENAME_EXCHANGE)) e = EINVAL;
    else if (!e && wy && (flags & RENAME_NOREPLACE)) e = EEXIST;
    else if (!e && wx && p->loose) e = EBUSY;
    else if (!e && wx && !wy) {                       /* the target can be a real file: it goes away */
        bool there = !fstatat(p->base, b, &st, AT_SYMLINK_NOFOLLOW);
        if (there && (flags & RENAME_NOREPLACE)) e = EEXIST;
        else if (there && S_ISDIR(st.st_mode)) e = EISDIR;
        else if (there && unlinkat(p->base, b, 0)) e = errno;
        else if (!there && errno != ENOENT) e = errno;
    } else if (!e && !wx) {
        if (wy && !fstatat(p->base, a, &st, AT_SYMLINK_NOFOLLOW) && S_ISDIR(st.st_mode)) e = ENOTDIR;
        else if (y && y->kids) e = ENOTEMPTY;         /* a folder with items that wait */
        else e = rename_new(p->base, a, p->base, b, flags);
    }
    if (!e && flags != RENAME_EXCHANGE) {
        if (wy) { away = y->item; virt_gone(p, away); }
        pthread_mutex_lock(&p->table);
        if (y && !wy) { node_gone(p, y); node_check(p, y); }
        char *name = x ? strdup(to) : NULL;
        if (x && !name) { node_gone(p, x); }          /* no memory: the kernel asks for the name again */
        else if (x) {
            bool pinned = x->pinned;
            node_unhash(p, x);
            node_unpin(x);
            free(x->name);
            x->name = name;
            x->parent->refs--;
            Node *up = x->parent;
            x->parent = np;
            np->refs++;
            node_hash(p, x);
            if (pinned) node_pin(x);
            node_check(p, up);
        }
        pthread_mutex_unlock(&p->table);
        if (x && name) moved = moved_items(p, x, &count);
    } else if (!e) {                                  /* an exchange: two nodes change their places */
        pthread_mutex_lock(&p->table);
        if (x) node_gone(p, x);
        if (y) node_gone(p, y);
        pthread_mutex_unlock(&p->table);
    }
done:
    pthread_rwlock_unlock(&p->tree);
    for (uint32_t i = 0; i < count; i++) {
        pthread_mutex_lock(&p->state);
        bool ok = !p->dead && moved[i].rel;
        if (ok) p->calls++;
        pthread_mutex_unlock(&p->state);
        if (ok) {
            if (p->host.moved) p->host.moved(p->host.user, moved[i].item, moved[i].rel);
            pthread_mutex_lock(&p->state);
            if (!--p->calls) pthread_cond_broadcast(&p->quiet);
            pthread_mutex_unlock(&p->state);
        }
        free(moved[i].rel);
    }
    free(moved);
    if (away != NO_ITEM) host_removed(p, away);
    reply(p, h->unique, e, NULL, 0, NULL, 0);
}

/* ---- the rest of the calls */

/* The name of a real item for the calls that take no folder descriptor. */
static int proc_path(PlatInstant *p, const Node *n, char *out, size_t cap) {
    char path[PATH_MAX];
    int e = node_path(n, NULL, path);
    if (!e && snprintf(out, cap, "/proc/self/fd/%d/%s", p->base, path) >= (int)cap) e = ENAMETOOLONG;
    return e;
}

static void do_xattr(PlatInstant *p, const struct fuse_in_header *h, const void *in, char *out) {
    char path[PATH_MAX + 32];
    Node *n = node_of(p, h->nodeid);
    ssize_t k = 0;
    uint32_t size = 0;
    pthread_rwlock_rdlock(&p->tree);
    const bool wait = waits(p, n);
    int e = wait ? 0 : proc_path(p, n, path, sizeof path);
    if (h->opcode == FUSE_SETXATTR) {
        const struct fuse_setxattr_in *s = in;      /* the short form of the record: 8 bytes */
        const char *name = (const char *)in + IN_SETXATTR, *value = name + strlen(name) + 1;
        if (wait) e = ENOTSUP;
        else if (!e && lsetxattr(path, name, value, s->size, (int)s->flags)) e = errno;
    } else if (h->opcode == FUSE_REMOVEXATTR) {
        if (wait) e = ENODATA;
        else if (!e && lremovexattr(path, in)) e = errno;
    } else {
        const struct fuse_getxattr_in *g = in;
        const char *name = (const char *)in + IN_GETXATTR;
        size = g->size < MAX_IO ? g->size : MAX_IO;
        const bool ask = h->opcode == FUSE_GETXATTR;
        if (ask && (!strcmp(name, ATTR_MOUNT) || (wait && !strcmp(name, ATTR_WAITS)))) {
            e = 0;
            k = 1;
            if (size) out[0] = '1';
        } else if (wait && ask) e = ENODATA; else if (!wait && !e) {
            k = ask ? lgetxattr(path, name, size ? out : NULL, size) : llistxattr(path, size ? out : NULL, size);
            if (k < 0) e = errno;
        }
    }
    pthread_rwlock_unlock(&p->tree);
    struct fuse_getxattr_out o = { .size = (uint32_t)(k > 0 ? k : 0) };
    if (h->opcode == FUSE_SETXATTR || h->opcode == FUSE_REMOVEXATTR) reply(p, h->unique, e, NULL, 0, NULL, 0);
    else if (size) reply(p, h->unique, e, out, (size_t)(k > 0 ? k : 0), NULL, 0);
    else reply(p, h->unique, e, &o, OUT_XATTR, NULL, 0);
}

static void do_readlink(PlatInstant *p, const struct fuse_in_header *h, char *out) {
    char path[PATH_MAX];
    pthread_rwlock_rdlock(&p->tree);
    int e = node_path(node_of(p, h->nodeid), NULL, path);
    ssize_t k = e ? 0 : readlinkat(p->base, path, out, PATH_MAX);
    if (!e && k < 0) e = errno;
    pthread_rwlock_unlock(&p->tree);
    reply(p, h->unique, e, out, (size_t)(k > 0 ? k : 0), NULL, 0);
}

static void do_statfs(PlatInstant *p, const struct fuse_in_header *h) {
    struct statvfs s;
    struct fuse_statfs_out o = { 0 };
    int e = fstatvfs(p->base, &s) ? errno : 0;
    if (!e) o.st = (struct fuse_kstatfs){ .blocks = s.f_blocks, .bfree = s.f_bfree, .bavail = s.f_bavail, .files = s.f_files, .ffree = s.f_ffree,
                                          .bsize = (uint32_t)s.f_bsize, .namelen = (uint32_t)s.f_namemax, .frsize = (uint32_t)s.f_frsize };
    reply(p, h->unique, e, &o, OUT_STATFS, NULL, 0);
}

static void do_init(PlatInstant *p, const struct fuse_in_header *h, const struct fuse_init_in *in) {
    struct fuse_init_out o = { .major = FUSE_KERNEL_VERSION, .minor = in->minor < MINOR ? in->minor : MINOR };
    uint32_t want = FUSE_ASYNC_READ | FUSE_BIG_WRITES | FUSE_AUTO_INVAL_DATA | FUSE_PARALLEL_DIROPS;
    want |= FUSE_MAX_PAGES;
    o.max_pages = MAX_IO / 4096;
    o.flags = want & in->flags;
    o.max_readahead = in->max_readahead;
    o.max_background = 64;
    o.congestion_threshold = 48;
    o.max_write = MAX_IO;
    o.time_gran = 1;
    reply(p, h->unique, in->major < 7 ? EPROTO : 0, &o, OUT_INIT, NULL, 0);
}

static void answer(PlatInstant *p, const struct fuse_in_header *h, char *out) {
    const void *in = (const char *)h + IN_HEADER;
    const char *name = in;
    switch (h->opcode) {
    case FUSE_INIT:       do_init(p, h, in); break;
    case FUSE_LOOKUP:     do_lookup(p, h, name); break;
    case FUSE_FORGET:     forget(p, h->nodeid, ((const struct fuse_forget_in *)in)->nlookup); break;
    case FUSE_BATCH_FORGET: {
        const struct fuse_batch_forget_in *b = in;
        const struct fuse_forget_one *f = (const void *)((const char *)in + IN_FORGETS);
        for (uint32_t i = 0; i < b->count; i++) forget(p, f[i].nodeid, f[i].nlookup);
        break;
    }
    case FUSE_GETATTR:    do_getattr(p, h); break;
    case FUSE_SETATTR:    do_setattr(p, h, in); break;
    case FUSE_OPEN:       do_open(p, h, in); break;
    case FUSE_CREATE:     do_create(p, h, in); break;
    case FUSE_READ:       do_read(p, h, in, out); break;
    case FUSE_WRITE:      do_write(p, h, in); break;
    case FUSE_RELEASE:    do_release(p, h, in); break;
    case FUSE_OPENDIR:    do_opendir(p, h); break;
    case FUSE_READDIR:    do_readdir(p, h, in, out); break;
    case FUSE_RELEASEDIR: do_releasedir(p, h, in); break;
    case FUSE_MKDIR:      do_make(p, h, name + IN_MKDIR, &(Make){ .op = FUSE_MKDIR, .mode = ((const struct fuse_mkdir_in *)in)->mode }); break;
    case FUSE_MKNOD: {
        const struct fuse_mknod_in *m = in;
        do_make(p, h, name + IN_MKNOD, &(Make){ .op = FUSE_MKNOD, .mode = m->mode, .rdev = m->rdev });
        break;
    }
    case FUSE_SYMLINK:    do_make(p, h, name, &(Make){ .op = FUSE_SYMLINK, .target = name + strlen(name) + 1 }); break;
    case FUSE_LINK:       do_link(p, h, in); break;
    case FUSE_UNLINK:     do_remove(p, h, name, false); break;
    case FUSE_RMDIR:      do_remove(p, h, name, true); break;
    case FUSE_RENAME:     do_rename(p, h, ((const struct fuse_rename_in *)in)->newdir, 0, name + IN_RENAME); break;
    case FUSE_RENAME2:    do_rename(p, h, ((const struct fuse_rename2_in *)in)->newdir, ((const struct fuse_rename2_in *)in)->flags,
                                    name + IN_RENAME2); break;
    case FUSE_READLINK:   do_readlink(p, h, out); break;
    case FUSE_STATFS:     do_statfs(p, h); break;
    case FUSE_SETXATTR: case FUSE_GETXATTR: case FUSE_LISTXATTR: case FUSE_REMOVEXATTR: do_xattr(p, h, in, out); break;
    case FUSE_FSYNC: {
        const struct fuse_fsync_in *s = in;
        const Handle *f = (const Handle *)(uintptr_t)s->fh;
        int fd = f->part ? f->part->fd : f->fd;
        reply(p, h->unique, (s->fsync_flags & 1 ? fdatasync(fd) : fsync(fd)) ? errno : 0, NULL, 0, NULL, 0);
        break;
    }
    case FUSE_FSYNCDIR:   reply(p, h->unique, 0, NULL, 0, NULL, 0); break;
    case FUSE_FALLOCATE: {
        const struct fuse_fallocate_in *a = in;
        int fd, e = writable(p, (Handle *)(uintptr_t)a->fh, false, &fd);
        if (!e && fallocate(fd, (int)a->mode, (off_t)a->offset, (off_t)a->length)) e = errno;
        reply(p, h->unique, e, NULL, 0, NULL, 0);
        break;
    }
    case FUSE_INTERRUPT:  break;
    case FUSE_DESTROY:    reply(p, h->unique, 0, NULL, 0, NULL, 0); break;
    default:              reply(p, h->unique, ENOSYS, NULL, 0, NULL, 0); break;   /* the kernel then does it in its own way */
    }
}

/* ---- the threads ------------------------------------------------------------------------------------------------------------------ */

static void fs_free(PlatInstant *p) {
    while (p->opened) {
        if (p->opened->dir) list_close(p, (DirList *)(void *)p->opened);
        else handle_close(p, (Handle *)(void *)p->opened);
    }
    for (Node *n = p->away, *next; n; n = next) { next = n->kid_next; free(n->name); free(n); }
    if (p->dev >= 0) close(p->dev);
    if (p->comm >= 0) close(p->comm);
    if (p->base >= 0) close(p->base);
    if (p->parts >= 0) close(p->parts);
    for (uint32_t i = 0; p->hash && i <= p->mask; i++)
        for (Node *n = p->hash[i], *next; n; n = next) { next = n->next; free(n->name); free(n); }
    for (uint32_t i = 0; p->v && i < p->count; i++) { part_free(p->v[i].part); free(p->v[i].link); }
    free(p->hash);
    free(p->v);
    pthread_rwlock_destroy(&p->tree);
    pthread_mutex_destroy(&p->table);
    pthread_mutex_destroy(&p->part_lock);
    pthread_mutex_destroy(&p->state);
    pthread_cond_destroy(&p->quiet);
    free(p);
}

static void fs_put(PlatInstant *p) {
    pthread_mutex_lock(&p->state);
    bool last = !--p->refs;
    pthread_mutex_unlock(&p->state);
    if (last) fs_free(p);
}

static void *serve(void *arg);
static bool serve_more(PlatInstant *p) {        /* state is held */
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&a, 256 << 10);
    p->refs++;
    p->threads++;
    p->idle++;
    bool ok = !pthread_create(&t, &a, serve, p);
    if (!ok) { p->refs--; p->threads--; p->idle--; }
    pthread_attr_destroy(&a);
    return ok;
}

static void *serve(void *arg) {
    PlatInstant *p = arg;
    char *in = malloc(IN_SIZE), *out = malloc(MAX_IO);
    while (in && out) {
        ssize_t n = read(p->dev, in, IN_SIZE);
        if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == ENOENT)) continue;
        if (n < (ssize_t)IN_HEADER) break;       /* ENODEV: the mount is gone, and no program uses it */
        pthread_mutex_lock(&p->state);
        if (!--p->idle && p->threads < MAX_THREADS) serve_more(p);
        pthread_mutex_unlock(&p->state);
        answer(p, (const struct fuse_in_header *)(const void *)in, out);
        pthread_mutex_lock(&p->state);
        p->idle++;
        pthread_mutex_unlock(&p->state);
    }
    free(in);
    free(out);
    pthread_mutex_lock(&p->state);
    p->idle--;
    bool last = !--p->threads;
    pthread_mutex_unlock(&p->state);
    if (last) plat_atomic_dec(&live);
    fs_put(p);
    return NULL;
}

/* ---- the mount ---------------------------------------------------------------------------------------------------------------------- */

static bool fuse_program(char *out, int cap) { return px_find_program("fusermount3", out, cap) || px_find_program("fusermount", out, cap); }

static bool unmount(const char *path) {
    char exe[PATH_MAX];
    if (!fuse_program(exe, sizeof exe)) return false;
    char *argv[] = { exe, (char *)(uintptr_t)"-u", (char *)(uintptr_t)"-z", (char *)(uintptr_t)"-q", (char *)(uintptr_t)"--",
                     (char *)(uintptr_t)path, NULL };
    return px_run(argv, NULL, 20000) == 0;
}

/* The path of the real folder now: a folder above it can have a new name. */
static bool base_path(const PlatInstant *p, const char *leaf, char out[PATH_MAX]) {
    char link[40];
    snprintf(link, sizeof link, "/proc/self/fd/%d", p->base);
    ssize_t n = readlink(link, out, PATH_MAX - 1);
    if (n <= 0) return false;
    out[n] = 0;
    if (leaf) { size_t k = strlen(leaf); if ((size_t)n + k + 2 > PATH_MAX) return false; out[n] = '/'; memcpy(out + n + 1, leaf, k + 1); }
    return true;
}

/* A mount whose program ended. */
static bool is_dead(const char *path) { struct stat st; return stat(path, &st) && (errno == ENOTCONN || errno == ECONNABORTED); }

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

/* fusermount has the right to mount, and it gives the descriptor through a socket. With auto_unmount it waits and takes the
 * mount away when this process ends in any way. */
static int mount_with(PlatInstant *p, const char *exe, const char *path, bool watch) {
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
        p->dev = take_fd(s[1]);
        if (p->dev < 0) err = EPERM;
        if (watch && !err) px_forget(pid);
        else while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
    }
    if (!err && watch) p->comm = s[1];
    else close(s[1]);
    return err;
}

static int mount_now(PlatInstant *p) {
    char exe[PATH_MAX], path[PATH_MAX];
    if (!fuse_program(exe, sizeof exe)) return ENOTSUP;
    if (!base_path(p, p->loose ? p->hidden : NULL, path)) return ENOENT;
    int e = mount_with(p, exe, path, true);
    if (e) e = mount_with(p, exe, path, false);
    if (e) return e;
    pthread_mutex_lock(&p->state);
    p->mounted = true;
    plat_atomic_inc(&live);
    bool ok = serve_more(p);
    pthread_mutex_unlock(&p->state);
    if (!ok) { plat_atomic_dec(&live); unmount(path); p->mounted = false; return EAGAIN; }
    return 0;
}

static bool unmount_now(PlatInstant *p) {
    char path[PATH_MAX];
    if (!p->mounted) return true;
    if (!base_path(p, p->loose ? p->hidden : NULL, path) || !unmount(path)) return false;
    p->mounted = false;
    return true;
}

/* ---- where a root can be --------------------------------------------------------------------------------------------------------------- */

PlatErr plat_instant_can(const PlatChar *dir, bool new_root) {
    (void)new_root;
    char exe[PATH_MAX];
    struct statfs f;
    struct stat st;
    PxPath path;
    if (!px_path(&path, dir)) return plat_last_error();
    int e = stat(path.s, &st) || statfs(path.s, &f) ? errno : !S_ISDIR(st.st_mode) ? ENOTDIR : access(path.s, W_OK | X_OK) ? errno : 0;
    px_path_free(&path);
    if (e) return px_err_of(e);
    /* local file systems with links and a rename that does not replace */
    static const uint32_t good[] = { 0xEF53 /* ext4 */, 0x9123683E /* btrfs */, 0x58465342 /* xfs */, 0xF2F52010 /* f2fs */,
                                     0x01021994 /* tmpfs */, 0x2FC12FC1 /* zfs */, 0xCA451A4E /* bcachefs */ };
    bool ok = false;
    for (size_t i = 0; i < sizeof good / sizeof *good; i++) ok |= good[i] == (uint32_t)f.f_type;
    if (!ok || access("/dev/fuse", R_OK | W_OK) || !fuse_program(exe, sizeof exe)) return PLAT_ERR_NOT_SUPPORTED;
    return PLAT_ERR_SUCCESS;
}

bool plat_instant_files_only(void) { return true; }

void plat_instant_recover(const PlatChar *root, uint64_t id) {
    char inner[PATH_MAX];
    PxPath path;
    if (!px_path(&path, root)) return;
    for (int i = 0; i < 4 && is_dead(path.s); i++) unmount(path.s);
    if (snprintf(inner, sizeof inner, "%s/.conqueror-%016llx", path.s, (unsigned long long)id) < (int)sizeof inner)
        for (int i = 0; i < 4 && is_dead(inner); i++) unmount(inner);
    px_path_free(&path);
}

static bool answers(const PlatChar *path, const char *name) {
    PxPath u;
    char c;
    if (!px_path(&u, path)) return false;
    bool yes = getxattr(u.s, name, &c, 1) == 1;
    px_path_free(&u);
    return yes;
}
bool plat_instant_waits(const PlatChar *path) { return answers(path, ATTR_WAITS); }
bool plat_instant_covers(const PlatChar *dir) { return answers(dir, ATTR_MOUNT); }

bool plat_instant_no_file(const PlatChar *path) {
    PxPath u;
    struct stat st;
    if (!px_path(&u, path)) return true;
    bool file = !lstat(u.s, &st) && (S_ISREG(st.st_mode) || S_ISDIR(st.st_mode));
    px_path_free(&u);
    return !file;
}

bool plat_instant_in_use(void) { return plat_atomic_get(&live) > 0; }

/* ---- the items ---------------------------------------------------------------------------------------------------------------------------- */

typedef struct MapHead { uint32_t magic, chunks; uint64_t size, written; } MapHead;

static void map_name(char out[32], uint32_t item) { snprintf(out, 32, "%u.map", item); }

/* The chunks that an earlier run got. The map is there only after an ordinary end of that run, so it is always correct. */
static void map_load(PlatInstant *p, uint32_t item, uint64_t written) {
    char name[32], part[24];
    MapHead h;
    struct stat st;
    map_name(name, item);
    part_name(part, item);
    int fd = openat(p->parts, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd >= 0) {
        Part *q = part_new(p->v[item].size);
        bool ok = q && read(fd, &h, sizeof h) == sizeof h && h.magic == MAP_MAGIC && h.size == q->size && h.written == written &&
                  h.chunks == q->chunks && read(fd, q->state, q->chunks) == (ssize_t)q->chunks &&
                  !fstatat(p->parts, part, &st, AT_SYMLINK_NOFOLLOW) && (uint64_t)st.st_size == q->size;
        for (uint32_t i = 0; ok && i < q->chunks; i++) {
            if (q->state[i] != PRESENT) q->state[i] = MISSING;
            else q->have++;
        }
        if (ok) { q->whole = q->have == q->chunks; p->v[item].part = q; }
        else part_free(q);
        close(fd);
        unlinkat(p->parts, name, 0);
    }
    if (!p->v[item].part) unlinkat(p->parts, part, 0);
}

static void map_save(PlatInstant *p, uint32_t item) {
    Virt *v = &p->v[item];
    char name[32];
    Part *q = v->state == IT_WAITS && v->part && v->part->have ? part_get(p, item) : NULL;
    if (!q) return;
    map_name(name, item);
    pthread_mutex_lock(&q->lock);
    MapHead h = { MAP_MAGIC, q->chunks, q->size, px_filetime(v->mtime.tv_sec, v->mtime.tv_nsec) };
    int fd = q->cut || fdatasync(q->fd) ? -1 : openat(p->parts, name, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd >= 0) {
        bool ok = put_all(fd, (const char *)&h, sizeof h, 0) && put_all(fd, (const char *)q->state, q->chunks, sizeof h) && !fdatasync(fd);
        close(fd);
        if (!ok) unlinkat(p->parts, name, 0);
    }
    pthread_mutex_unlock(&q->lock);
    part_put(p, item, q);
}

static int make_empty(PlatInstant *p, uint32_t item, const char *rel, uint64_t written, bool partial) {
    int fd = openat(p->base, rel, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return partial && errno == EEXIST ? 0 : errno;
    struct timespec t[2];
    fchmod(fd, source_mode(p, item, 0644));
    copy_xattrs(p, item, fd);
    px_timespec(written, &t[0]);
    t[1] = t[0];
    futimens(fd, t);
    close(fd);
    return 0;
}

/* The folder node of a path, with the nodes above it. NULL: no memory. */
static Node *folder_node(PlatInstant *p, const char *rel, size_t len) {
    Node *n = &p->root;
    for (size_t at = 0; n && at < len;) {
        size_t k = at;
        while (k < len && rel[k] != '/') k++;
        Node *x = node_find(p, n, rel + at, k - at);
        n = x ? x : node_add(p, n, rel + at, k - at);
        at = k + 1;
    }
    return n;
}

static int items_make(PlatInstant *p, const PlatInstantItem *items, PlatInstantStart start) {
    int e = 0;
    char *last = NULL;                               /* the last folder that is there */
    for (uint32_t i = 0; i < p->count && !e; i++) {
        const PlatInstantItem *it = &items[i];
        if (start == PLAT_INSTANT_READY || !(it->attrs & PLAT_ATTR_DIRECTORY)) continue;
        char *rel = px_u8(it->rel);
        if (!rel) { e = ENOMEM; break; }
        if (mkdirat(p->base, rel, 0777) && errno != EEXIST) e = errno;
        else fchmodat(p->base, rel, source_mode(p, i, 0755) | 0700, 0);
        free(rel);
    }
    for (uint32_t i = 0; i < p->count && !e; i++) {
        const PlatInstantItem *it = &items[i];
        Virt *v = &p->v[i];
        if ((it->attrs & PLAT_ATTR_DIRECTORY) || it->done) continue;
        char *rel = px_u8(it->rel);
        if (!rel) { e = ENOMEM; break; }
        struct stat st;
        const char *slash = strrchr(rel, '/');
        size_t dn = slash ? (size_t)(slash - rel) : 0;
        bool there = start != PLAT_INSTANT_NEW && !fstatat(p->base, rel, &st, AT_SYMLINK_NOFOLLOW) && S_ISREG(st.st_mode);
        if (!it->size) {
            if (start != PLAT_INSTANT_READY) e = make_empty(p, i, rel, it->written, start == PLAT_INSTANT_PARTIAL);
        } else if (there) v->state = IT_COMPLETE;    /* its rename was the last thing of an earlier run */
        else {
            /* the user can have deleted the folder of the item */
            bool ok = !dn || start == PLAT_INSTANT_NEW || (last && strlen(last) == dn && !strncmp(last, rel, dn));
            if (!ok) {
                char *dir = strndup(rel, dn);
                ok = dir && !fstatat(p->base, dir, &st, 0) && S_ISDIR(st.st_mode);
                free(last);
                last = ok ? dir : NULL;
                if (!ok) free(dir);
            }
            Node *up = ok ? folder_node(p, rel, dn) : NULL;
            const char *leaf = slash ? slash + 1 : rel;
            Node *n = up ? node_add(p, up, leaf, strlen(leaf)) : NULL;
            if (!ok) { v->state = IT_GONE; host_removed(p, i); }
            else if (!n) e = ENOMEM;
            else {
                n->item = i;
                n->ino = INO_BASE + i;
                node_pin(n);
                v->node = n;
                v->state = IT_WAITS;
                v->size = it->size;
                px_timespec(it->written, &v->mtime);
                v->atime = v->mtime;
                if (start != PLAT_INSTANT_NEW) map_load(p, i, it->written);
                if (p->loose && start != PLAT_INSTANT_READY) {
                    char target[NAME_MAX + 48];
                    snprintf(target, sizeof target, "%s/%s", p->hidden, leaf);
                    if (symlinkat(target, p->base, rel) && !(start == PLAT_INSTANT_PARTIAL && errno == EEXIST && our_link(p, n, rel))) e = errno;
                }
            }
        }
        free(rel);
    }
    free(last);
    return e;
}

/* Takes away the hidden folder with what is left in it. */
static void parts_remove(PlatInstant *p) {
    int fd = p->parts >= 0 ? openat(p->parts, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC) : -1;
    DIR *d = fd >= 0 ? fdopendir(fd) : NULL;
    if (d) {
        for (struct dirent *e; (e = readdir(d)) != NULL;)
            if (e->d_name[0] >= '0' && e->d_name[0] <= '9') unlinkat(p->parts, e->d_name, 0);
        closedir(d);
    } else if (fd >= 0) close(fd);
    unlinkat(p->base, p->hidden, AT_REMOVEDIR);
}

PlatInstant *plat_instant_open(const PlatChar *root, uint64_t id, const PlatInstantItem *items, uint32_t count,
                               PlatInstantStart start, bool new_root, const PlatInstantHost *host) {
    struct rlimit lim;
    if (!getrlimit(RLIMIT_NOFILE, &lim) && lim.rlim_cur < lim.rlim_max) { lim.rlim_cur = lim.rlim_max; setrlimit(RLIMIT_NOFILE, &lim); }
    plat_instant_recover(root, id);
    PlatInstant *p = calloc(1, sizeof *p);
    if (!p) { px_fail(PLAT_ERR_NOT_ENOUGH_MEMORY); return NULL; }
    p->host = *host;
    p->id = id;
    p->count = count;
    p->loose = !new_root;
    p->base = p->parts = p->dev = p->comm = -1;
    p->root.item = NO_ITEM;
    p->root.pinned = true;
    p->refs = 1;
    pthread_rwlockattr_t ra;
    pthread_rwlockattr_init(&ra);
#ifdef __GLIBC__                         /* musl has no such choice: a writer can wait longer there */
    pthread_rwlockattr_setkind_np(&ra, PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP);
#endif
    pthread_rwlock_init(&p->tree, &ra);
    pthread_rwlockattr_destroy(&ra);
    pthread_mutex_init(&p->table, NULL);
    pthread_mutex_init(&p->part_lock, NULL);
    pthread_mutex_init(&p->state, NULL);
    pthread_cond_init(&p->quiet, NULL);
    snprintf(p->hidden, sizeof p->hidden, ".conqueror-%016llx", (unsigned long long)id);
    p->v = calloc((size_t)count + 1, sizeof *p->v);
    p->mask = 1023;
    while (p->mask < count && p->mask < (1u << 21)) p->mask = p->mask * 2 + 1;
    p->hash = calloc((size_t)p->mask + 1, sizeof *p->hash);
    PxPath path;
    struct statfs f;
    int e = p->v && p->hash && px_path(&path, root) ? 0 : ENOMEM;
    if (!e) {
        p->base = open(path.s, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (p->base < 0) e = errno;
        else if (!fstatfs(p->base, &f) && (uint32_t)f.f_type == FUSE_MAGIC) e = EBUSY;     /* the mount of another helper */
        px_path_free(&path);
    }
    if (!e && mkdirat(p->base, p->hidden, 0700) && errno != EEXIST) e = errno;
    if (!e && (p->parts = openat(p->base, p->hidden, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)) < 0) e = errno;
    if (!e) e = items_make(p, items, start);
    if (!e) e = mount_now(p);
    if (!e) return p;
    if (start == PLAT_INSTANT_NEW && p->base >= 0) {
        for (uint32_t i = 0; p->loose && i < count; i++)
            if (p->v[i].node && our_link(p, p->v[i].node, p->v[i].node->name)) unlinkat(p->base, p->v[i].node->name, 0);
        parts_remove(p);
    }
    fs_put(p);
    px_fail(px_err_of(e));
    return NULL;
}

PlatErr plat_instant_fill(PlatInstant *p, uint32_t item) {
    if (item >= p->count) return PLAT_ERR_INVALID_PARAMETER;
    pthread_rwlock_rdlock(&p->tree);
    uint8_t state = p->v[item].state;
    bool away = state == IT_GONE || (state == IT_WAITS && p->loose && !our_link(p, p->v[item].node, link_name(&p->v[item])));
    pthread_rwlock_unlock(&p->tree);
    if (away) return PLAT_ERR_FILE_NOT_FOUND;
    if (state != IT_WAITS) return PLAT_ERR_SUCCESS;
    Part *q = part_get(p, item);
    if (!q) return errno == ENOENT ? PLAT_ERR_SUCCESS : px_err_of(errno);
    PlatErr err = PLAT_ERR_SUCCESS;
    for (uint64_t at = 0; at < q->size && !err; at += RUN * CHUNK) err = part_need(p, item, q, at, at + RUN * CHUNK, false);
    if (!err) {
        int e = publish(p, item, q);
        if (e) err = e == ENOENT ? PLAT_ERR_FILE_NOT_FOUND : px_err_of(e);
    }
    part_put(p, item, q);
    return err;
}

/* Loose files: the links that the user gave a new name in the same folder. */
static int links_find(PlatInstant *p) {
    int fd = openat(p->base, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR *d = fd >= 0 ? fdopendir(fd) : NULL;
    if (!d) { if (fd >= 0) close(fd); return -1; }
    const size_t k = strlen(p->hidden);
    char to[NAME_MAX + 48];
    for (struct dirent *e; (e = readdir(d)) != NULL;) {
        if (e->d_type != DT_LNK && e->d_type != DT_UNKNOWN) continue;
        ssize_t n = readlinkat(p->base, e->d_name, to, sizeof to - 1);
        if (n <= (ssize_t)k + 1 || strncmp(to, p->hidden, k) || to[k] != '/') continue;
        to[n] = 0;
        pthread_mutex_lock(&p->table);
        const Node *x = node_find(p, &p->root, to + k + 1, (size_t)n - k - 1);
        uint32_t item = x ? x->item : NO_ITEM;
        pthread_mutex_unlock(&p->table);
        if (item == NO_ITEM) continue;
        free(p->v[item].link);
        p->v[item].link = strcmp(e->d_name, x->name) ? strdup(e->d_name) : NULL;
    }
    closedir(d);
    return 0;
}

int plat_instant_left(PlatInstant *p, uint32_t *out, int cap) {
    int n = 0;
    pthread_rwlock_wrlock(&p->tree);
    if (p->loose && links_find(p)) n = -1;
    for (uint32_t i = 0; n >= 0 && i < p->count; i++) {
        Virt *v = &p->v[i];
        if (v->state != IT_WAITS) continue;
        if (p->loose && !our_link(p, v->node, link_name(v))) { virt_gone(p, i); continue; }     /* the user deleted it */
        if (n < cap) out[n] = i;
        n++;
    }
    pthread_rwlock_unlock(&p->tree);
    return n;
}

void plat_instant_drop(PlatInstant *p, uint32_t item) {
    if (item >= p->count) return;
    char *name = NULL;
    uint64_t parent = 0;
    pthread_rwlock_wrlock(&p->tree);
    Virt *v = &p->v[item];
    if (v->state == IT_WAITS) {
        name = strdup(v->node->name);
        parent = id_of(p, v->node->parent);
        if (p->loose && our_link(p, v->node, link_name(v))) unlinkat(p->base, link_name(v), 0);
        virt_gone(p, item);
    }
    pthread_rwlock_unlock(&p->tree);
    if (name) notify_name(p, parent, name);
    free(name);
}

PlatErr plat_instant_renew(PlatInstant *p, uint32_t item, const PlatInstantItem *now) {
    if (item >= p->count) return PLAT_ERR_INVALID_PARAMETER;
    char name[24], path[PATH_MAX];
    int e = 0;
    part_name(name, item);
    pthread_rwlock_wrlock(&p->tree);
    Virt *v = &p->v[item];
    Node *n = v->node;
    if (v->state != IT_WAITS) e = ENOENT;
    else {
        pthread_mutex_lock(&p->part_lock);
        if (v->part && v->part->users) e = EBUSY;
        else {
            part_free(v->part);
            v->part = NULL;
            v->size = now->size;
            v->mode = 0;
            px_timespec(now->written, &v->mtime);
            v->atime = v->mtime;
        }
        pthread_mutex_unlock(&p->part_lock);
    }
    if (!e) unlinkat(p->parts, name, 0);
    if (!e && !now->size) {                          /* an empty file needs no bytes: it is real at once */
        if (p->loose) {
            snprintf(path, sizeof path, "%s", link_name(v));
            if (our_link(p, n, path)) unlinkat(p->base, path, 0);
        } else e = node_path(n, NULL, path);
        if (!e) e = make_empty(p, item, path, now->written, false);
        if (!e) {
            pthread_mutex_lock(&p->table);
            v->state = IT_COMPLETE;
            v->node = NULL;
            n->item = NO_ITEM;
            n->lookups++;                            /* for the message below */
            if (!p->loose) node_unpin(n);
            pthread_mutex_unlock(&p->table);
        }
    }
    bool fresh = !e && v->state == IT_COMPLETE;
    pthread_rwlock_unlock(&p->tree);
    if (!e) notify_inode(p, n);
    if (fresh) forget(p, (uintptr_t)n, 1);
    return e == EBUSY ? PLAT_ERR_SHARING_VIOLATION : e ? px_err_of(e) : PLAT_ERR_SUCCESS;
}

PlatErr plat_instant_settle(PlatInstant *p) {
    if (plat_instant_left(p, NULL, 0) != 0 || !unmount_now(p)) return PLAT_ERR_BUSY;
    parts_remove(p);
    syncfs(p->base);                                 /* the user can now erase the source: also the names must be on the disk */
    p->settled = true;
    return PLAT_ERR_SUCCESS;
}

void plat_instant_close(PlatInstant *p) {
    if (!p) return;
    /* no call of the engine after this. A program that has a complete file open keeps it: the threads go on until it ends */
    pthread_mutex_lock(&p->state);
    p->dead = true;
    while (p->calls) pthread_cond_wait(&p->quiet, &p->state);
    pthread_mutex_unlock(&p->state);
    if (!p->settled) {
        unmount_now(p);
        for (uint32_t i = 0; i < p->count; i++) map_save(p, i);
    }
    if (p->comm >= 0) { close(p->comm); p->comm = -1; }
    fs_put(p);
}

/* ---- the helper process -------------------------------------------------------------------------------------------------------------------- */

static PlatAtomic *end_flag;
static void on_end(int sig) { (void)sig; if (end_flag) plat_atomic_set(end_flag, 1); }

void plat_instant_watch_end(PlatAtomic *quit) {
    end_flag = quit;
    struct sigaction a = { .sa_handler = on_end, .sa_flags = SA_RESTART };
    sigaction(SIGTERM, &a, NULL);
    sigaction(SIGINT, &a, NULL);
    sigaction(SIGHUP, &a, NULL);
    signal(SIGPIPE, SIG_IGN);
}

/* A word of an Exec line of a desktop file. */
static void exec_word(FILE *f, const char *s) {
    fputs(" \"", f);
    for (; *s; s++) {
        if (*s == '\\') fputs("\\\\\\\\", f);
        else if (*s == '"' || *s == '`' || *s == '$') fprintf(f, "\\\\%c", *s);
        else if (*s == '%') fputs("%%", f);
        else fputc(*s, f);
    }
    fputc('"', f);
}

bool plat_instant_at_sign_in(const PlatChar *label, const PlatChar *exe, const PlatChar *args, bool on) {
    char dir[PATH_MAX], path[PATH_MAX + 64];
    uint32_t hash = 2166136261u;                     /* one file for each state folder */
    for (const wchar_t *c = args; *c; c++) hash = (hash ^ (uint32_t)*c) * 16777619u;
    px_xdg("XDG_CONFIG_HOME", ".config", dir, sizeof dir);
    snprintf(path, sizeof path, "%s/autostart/conqueror-instant-%08x.desktop", dir, hash);
    if (!on) return !unlink(path) || errno == ENOENT;
    int n = 0;
    char **a = px_argv(args, &n), *prog = px_u8(exe);
    size_t k = strlen(dir);
    snprintf(dir + k, sizeof dir - k, "/autostart");
    int e = px_make_dirs(dir, 0700);
    FILE *f = a && prog && (!e || e == EEXIST) ? fopen(path, "we") : NULL;
    if (f) {
        char *name = px_u8(label);
        fprintf(f, "[Desktop Entry]\nType=Application\nName=%s\nNoDisplay=true\nExec=", name ? name : "Conqueror");
        free(name);
        exec_word(f, prog);
        for (int i = 0; i < n; i++) exec_word(f, a[i]);
        fputc('\n', f);
    }
    bool ok = f && !fclose(f);
    free(a);
    free(prog);
    return ok;
}

void *plat_instant_lock(const PlatChar *lock_file) {
    PxPath path;
    if (!px_path(&path, lock_file)) return NULL;
    int fd = open(path.s, O_RDWR | O_CREAT | O_CLOEXEC, 0600), *out = NULL;
    px_path_free(&path);
    if (fd >= 0 && !flock(fd, LOCK_EX | LOCK_NB)) out = malloc(sizeof *out);
    if (out) *out = fd;
    else if (fd >= 0) close(fd);
    return out;
}

void plat_instant_unlock(void *lock) {
    if (!lock) return;
    close(*(int *)lock);
    free(lock);
}
