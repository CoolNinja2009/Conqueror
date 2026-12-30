/* side_tree.c: the model of the folder tree of the navigation pane. See side_tree.h.
 * A node has a path, an open flag and a list of kids. The list never changes after the worker made it. A new read
 * makes a new list and puts the old one on a retire list. The UI thread frees the retire list in side_tree_frame,
 * when it holds no pointer into the lists. Nodes stay for the session. A closed node without subfolders goes back to
 * unread, so its chevron stays and the next open reads again. */
#include "side_tree.h"
#include "plat/plat.h"
#include "util.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct Kids {
    struct Kids *next;      /* the retire list */
    int n;
    SideTreeKid *kid;
} Kids;

typedef struct Node {
    struct Node *next;
    wchar_t *path;
    bool open;
    SideTreeState state;
    Kids *kids;
} Node;

static PlatLock lock = PLAT_LOCK_INIT;
static Node *nodes;
static Kids *retired;
static void (*wake_fn)(void);

void side_tree_set_wake(void (*fn)(void)) { wake_fn = fn; }

/* The length of the path without the backslashes at its end (a drive root "C:\\" keeps its one). */
static int trimmed_len(const wchar_t *p) {
    int n = (int)wcslen(p);
    while (n > PLAT_ROOT_LEN && p[n - 1] == PLAT_SEP) n--;
    return n;
}

static bool same_path(const wchar_t *a, const wchar_t *b) {
    int an = trimmed_len(a), bn = trimmed_len(b);
    return plat_path_equal(a, an, b, bn);
}

/* The caller holds the lock. */
static Node *find_node(const wchar_t *path) {
    for (Node *n = nodes; n; n = n->next)
        if (same_path(n->path, path)) return n;
    return NULL;
}

static void free_kids(Kids *k) {
    if (!k) return;
    for (int i = 0; i < k->n; i++) free((void *)k->kid[i].path);
    free(k->kid);
    free(k);
}

void side_tree_frame(void) {
    plat_lock(&lock);
    Kids *k = retired;
    retired = NULL;
    plat_unlock(&lock);
    while (k) {
        Kids *next = k->next;
        free_kids(k);
        k = next;
    }
}

/* ---- the worker ---- */

typedef struct Temp {
    SideTreeKid kid;
    uint8_t *key;
    int key_len;
} Temp;

static int temp_cmp(const void *a, const void *b) {
    const Temp *x = a, *y = b;
    int n = x->key_len < y->key_len ? x->key_len : y->key_len;
    int c = n > 0 ? memcmp(x->key, y->key, (size_t)n) : 0;
    if (c) return c;
    return x->key_len - y->key_len;
}

/* Reads the subfolders of dir. NULL when the folder cannot be read. */
static Kids *read_kids(const wchar_t *dir, bool *ok) {
    *ok = false;
    wchar_t *api = malloc(sizeof *api * 32768);   /* a name can end in a dot, and a path can be long */
    if (!api) return NULL;
    path_for_api(api, 32768, dir);
    PlatDir *d = plat_dir_open(api, 0);
    free(api);
    if (!d) return NULL;
    int cap = 64, n = 0;
    Temp *tmp = malloc((size_t)cap * sizeof *tmp);
    int dir_len = trimmed_len(dir);
    bool root = dir_len > 0 && dir[dir_len - 1] == PLAT_SEP;   /* "C:\" already has its backslash */
    PlatDirEntry e;
    while (tmp && n < SIDE_TREE_MAX_KIDS && plat_dir_next(d, &e)) {
        if (!(e.attrs & PLAT_ATTR_DIRECTORY)) continue;
        if (!wcscmp(e.name, L".") || !wcscmp(e.name, L"..")) continue;
        if (n == cap) {
            Temp *bigger = realloc(tmp, (size_t)cap * 2 * sizeof *tmp);
            if (!bigger) break;
            tmp = bigger;
            cap *= 2;
        }
        int nl = (int)wcslen(e.name);
        wchar_t *path = malloc((size_t)(dir_len + 1 + nl + 1) * sizeof *path);
        if (!path) break;
        wmemcpy(path, dir, (size_t)dir_len);
        int at = dir_len;
        if (!root) path[at++] = PLAT_SEP;
        wmemcpy(path + at, e.name, (size_t)nl + 1);
        Temp *t = &tmp[n++];
        t->kid.path = path;
        t->kid.name = path + at;
        t->kid.hidden = (e.attrs & (PLAT_ATTR_HIDDEN | PLAT_ATTR_SYSTEM)) != 0;
        int kn = plat_sort_key(e.name, nl, NULL, 0);
        t->key = kn > 0 ? malloc((size_t)kn) : NULL;
        t->key_len = t->key ? plat_sort_key(e.name, nl, t->key, kn) : 0;
    }
    plat_dir_close(d);
    Kids *k = calloc(1, sizeof *k);
    SideTreeKid *arr = n ? malloc((size_t)n * sizeof *arr) : NULL;
    if (!tmp || !k || (n && !arr)) {
        for (int i = 0; tmp && i < n; i++) { free((void *)tmp[i].kid.path); free(tmp[i].key); }
        free(tmp);
        free(k);
        free(arr);
        return NULL;
    }
    qsort(tmp, (size_t)n, sizeof *tmp, temp_cmp);
    for (int i = 0; i < n; i++) {
        arr[i] = tmp[i].kid;
        free(tmp[i].key);
    }
    free(tmp);
    k->n = n;
    k->kid = arr;
    *ok = true;
    return k;
}

typedef struct Job {
    Node *node;
    wchar_t *path;
} Job;

/* The caller holds the lock. A closed node that shows no subfolder forgets its read: the folder can get one later. */
static void forget_empty(Node *n) {
    if (n->open || n->state == SIDE_TREE_LOADING) return;
    for (int i = 0; n->kids && i < n->kids->n; i++)
        if (!n->kids->kid[i].hidden) return;   /* a list with only hidden folders is read again too */
    if (n->kids) {
        n->kids->next = retired;
        retired = n->kids;
        n->kids = NULL;
    }
    n->state = SIDE_TREE_UNREAD;
}

static unsigned job_run(void *arg) {
    Job *j = arg;
    bool ok;
    Kids *k = read_kids(j->path, &ok);
    plat_lock(&lock);
    Kids *old = j->node->kids;
    j->node->kids = k;
    j->node->state = ok ? SIDE_TREE_READY : SIDE_TREE_FAILED;
    if (old) {
        old->next = retired;
        retired = old;
    }
    forget_empty(j->node);   /* the user closed the node while the worker read it */
    plat_unlock(&lock);
    free(j->path);
    free(j);
    if (wake_fn) wake_fn();
    return 0;
}

/* The caller holds the lock. */
static void start_read(Node *n) {
    Job *j = malloc(sizeof *j);
    if (!j) return;
    j->node = n;
    j->path = _wcsdup(n->path);
    n->state = SIDE_TREE_LOADING;
    if (!j->path || !plat_thread_detach(job_run, j)) {
        n->state = n->kids ? SIDE_TREE_READY : SIDE_TREE_FAILED;
        free(j->path);
        free(j);
    }
}

/* ---- the calls of the UI thread ---- */

bool side_tree_is_open(const wchar_t *path) {
    if (!path) return false;
    plat_lock(&lock);
    Node *n = find_node(path);
    bool open = n && n->open;
    plat_unlock(&lock);
    return open;
}

void side_tree_toggle(const wchar_t *path) {
    if (!path || !path[0]) return;
    plat_lock(&lock);
    Node *n = find_node(path);
    if (!n) {
        n = calloc(1, sizeof *n);
        if (n) n->path = _wcsdup(path);
        if (!n || !n->path) {
            free(n);
            plat_unlock(&lock);
            return;
        }
        n->next = nodes;
        nodes = n;
    }
    n->open = !n->open;
    if (n->open && n->state != SIDE_TREE_LOADING) start_read(n);
    else forget_empty(n);
    plat_unlock(&lock);
}

int side_tree_get(const wchar_t *path, const SideTreeKid **kids, SideTreeState *st) {
    int count = 0;
    if (kids) *kids = NULL;
    if (st) *st = SIDE_TREE_UNREAD;
    if (!path) return 0;
    plat_lock(&lock);
    Node *n = find_node(path);
    if (n) {
        if (st) *st = n->state;
        if (n->kids) {
            if (kids) *kids = n->kids->kid;
            count = n->kids->n;
        }
    }
    plat_unlock(&lock);
    return count;
}

int side_tree_has_kids(const wchar_t *path, bool show_hidden) {
    if (!path) return -1;
    int result = -1;
    plat_lock(&lock);
    Node *n = find_node(path);
    if (n && n->state == SIDE_TREE_FAILED && !n->kids) result = 0;
    else if (n && n->kids) {
        result = 0;
        for (int i = 0; i < n->kids->n && !result; i++)
            if (show_hidden || !n->kids->kid[i].hidden) result = 1;
    }
    plat_unlock(&lock);
    return result;
}
