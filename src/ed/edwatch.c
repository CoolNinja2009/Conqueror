/* edwatch.c: the watch of the open files of the editor (edwatch.h).
 *
 * The UI thread changes the list of keys and takes the events under the lock. The watch thread copies the list
 * when it changed, and keeps its own state of each key and each folder. It reads the files outside the lock. */
#include "../plat/plat_text.h"
#include "edwatch.h"
#include "plat/plat_watch.h"

#include <stdlib.h>
#include <string.h>

#define RENAMED_MAX 64                 /* new names of renames that a folder keeps until its next read */
#define BUSY_MS     1000               /* a folder that is never quiet is read at least this often */
#define PATH_CAP    32768

/* ---- PlatChar strings ------------------------------------------------------------------------------------------ */

static size_t pc_len(const PlatChar *s) { size_t n = 0; while (s[n]) n++; return n; }

static PlatChar *pc_dupn(const PlatChar *s, size_t n) {
    PlatChar *d = malloc((n + 1) * sizeof *d);
    if (!d) return NULL;
    memcpy(d, s, n * sizeof *d);
    d[n] = 0;
    return d;
}

static PlatChar *pc_dup(const PlatChar *s) { return s ? pc_dupn(s, pc_len(s)) : NULL; }

static PlatChar fold(PlatChar c) {
#ifdef _WIN32
    return c >= 'A' && c <= 'Z' ? (PlatChar)(c - 'A' + 'a') : c == '/' ? PLAT_SEPC : c;
#else
    return c;
#endif
}

/* Equal without the case of ASCII letters (a file name on Windows). */
static bool pc_ieqn(const PlatChar *a, size_t an, const PlatChar *b, size_t bn) {
    if (an != bn) return false;
    for (size_t i = 0; i < an; i++) if (fold(a[i]) != fold(b[i])) return false;
    return true;
}

static bool pc_ieq(const PlatChar *a, const PlatChar *b) { return pc_ieqn(a, pc_len(a), b, pc_len(b)); }

/* True when s has the part p (ASCII case ignored). */
static bool pc_has(const PlatChar *s, const char *p) {
    size_t n = pc_len(s), m = strlen(p);
    for (size_t i = 0; i + m <= n; i++) {
        size_t k = 0;
        while (k < m && fold(s[i + k]) == (PlatChar)fold((PlatChar)(unsigned char)p[k])) k++;
        if (k == m) return true;
    }
    return false;
}

/* The start of the last name of a path (after the last separator). */
static size_t leaf_at(const PlatChar *p) {
    size_t n = pc_len(p), at = 0;
    for (size_t i = 0; i < n; i++) if (plat_is_sep(p[i])) at = i + 1;
    return at;
}

/* The folder of a path. A drive root keeps its separator ("C:\"), because "C:" names the current folder of C. */
static PlatChar *folder_of(const PlatChar *p) {
    size_t at = leaf_at(p);
    if (!at) return pc_dup(p);
    size_t n = at - 1;
    if (n && p[n - 1] == ':') n++;
    return pc_dupn(p, n);
}

/* folder + "\" + name. */
static PlatChar *join(const PlatChar *folder, const PlatChar *name, size_t name_len) {
    size_t fn = pc_len(folder);
    bool sep = fn && !plat_is_sep(folder[fn - 1]);
    PlatChar *r = malloc((fn + sep + name_len + 1) * sizeof *r);
    if (!r) return NULL;
    memcpy(r, folder, fn * sizeof *r);
    if (sep) r[fn] = PLAT_SEPC;
    memcpy(r + fn + sep, name, name_len * sizeof *r);
    r[fn + sep + name_len] = 0;
    return r;
}

/* The path in its usual form: without "\\?\" ("\\?\C:\x" gives "C:\x", "\\?\UNC\s\x" gives "\\s\x"). */
static PlatChar *usual_form(const PlatChar *p) {
    static const char pre[] = "\\\\?\\", unc[] = "\\\\?\\UNC\\";
    size_t n = pc_len(p);
    bool has_pre = n >= 4, has_unc = n >= 8;
    for (int i = 0; i < 4 && has_pre; i++) if (p[i] != (PlatChar)pre[i]) has_pre = false;
    for (int i = 0; i < 8 && has_unc; i++) if (fold(p[i]) != fold((PlatChar)unc[i])) has_unc = false;
    if (has_unc) {
        PlatChar *r = pc_dupn(p + 6, n - 6);   /* "\\?\UNC\s" -> "C\s": then the first character becomes "\" */
        if (r) r[0] = PLAT_SEPC;
        return r;
    }
    if (has_pre && n >= 6 && p[5] == ':') return pc_dupn(p + 4, n - 4);
    return pc_dupn(p, n);
}

/* ---- state ----------------------------------------------------------------------------------------------------- */

typedef struct SKey { uint32_t key; PlatChar *path; } SKey;

typedef struct TKey {
    uint32_t key;
    PlatChar *path;
    size_t leaf;                       /* where the file name starts in path */
    int folder;
    bool known;                        /* the thread read the key one time */
    bool exists;
    PlatFileInfo last;                 /* the last state in which the file was there */
} TKey;

typedef struct TFolder {
    PlatChar *path;
    PlatWatch *watch;                  /* NULL: polled */
    uint64_t due, first;               /* read the files at due (0: no read is due); first: the first change */
    PlatChar *renamed[RENAMED_MAX];    /* full paths of the new names of renames since the last read */
    int nren;
} TFolder;

struct EdWatch {
    PlatLock lock;
    PlatEvent *stop, *control;
    PlatThread *thread;
    void (*wake)(void *user);
    void *user;
    /* under the lock */
    SKey *keys;
    int nkeys, capkeys;
    bool dirty, check_all;
    EdWatchEvent *ev;
    int nev, capev;
    /* the thread's own */
    TKey *tk;
    int ntk;
    TFolder *tf;
    int ntf;
    uint64_t next_poll;
    PlatChar *buf;                     /* PATH_CAP characters for plat_path_from_id */
};

static void folder_free(TFolder *f) {
    if (f->watch) plat_watch_close(f->watch);
    for (int i = 0; i < f->nren; i++) free(f->renamed[i]);
    free(f->path);
}

/* ---- events ---------------------------------------------------------------------------------------------------- */

/* Posts a state (the thread). A newer state of a key replaces an older one that the UI did not take. */
static void post(EdWatch *w, const EdWatchEvent *e, const PlatChar *path) {
    bool posted = false;
    plat_lock(&w->lock);
    bool still = false;   /* the UI can have forgotten the key, or given it a new path, in the meantime */
    for (int i = 0; i < w->nkeys && !still; i++) still = w->keys[i].key == e->key && pc_ieq(w->keys[i].path, path);
    for (int i = 0; still && i < w->nev; i++) {
        if (w->ev[i].key != e->key) continue;
        free(w->ev[i].moved_to);
        memmove(w->ev + i, w->ev + i + 1, (size_t)(w->nev - i - 1) * sizeof *w->ev);
        w->nev--;
        break;
    }
    if (still && w->nev == w->capev) {
        int cap = w->capev ? w->capev * 2 : 16;
        EdWatchEvent *n = realloc(w->ev, (size_t)cap * sizeof *n);
        if (n) { w->ev = n; w->capev = cap; }
    }
    if (still && w->nev < w->capev) {
        w->ev[w->nev++] = *e;
        posted = true;
    }
    plat_unlock(&w->lock);
    if (!posted) free(e->moved_to);
    if (posted && w->wake) w->wake(w->user);
}

/* ---- reading the files ----------------------------------------------------------------------------------------- */

static bool known_id(const PlatFileInfo *i) {
    for (int k = 0; k < 16; k++) if (i->id[k]) return true;
    return false;
}

/* The new path of a file that left its path, or NULL. */
static PlatChar *find_moved(EdWatch *w, TKey *k) {
    if (!known_id(&k->last) || k->folder < 0) return NULL;
    TFolder *f = &w->tf[k->folder];
    PlatChar *found = NULL;
    for (int i = 0; i < f->nren && !found; i++) {
        PlatFileInfo at;
        if (plat_path_info(f->renamed[i], false, &at) && plat_same_file(&at, &k->last)) found = usual_form(f->renamed[i]);
    }
    if (!found && w->buf) {
        bool ok = plat_path_from_id(f->path, k->last.id, w->buf, PATH_CAP);
        if (!ok) {   /* the folder itself can be gone: ask the volume */
            PlatChar *root = malloc(PATH_CAP * sizeof *root);
            if (root && plat_volume_root(f->path, root, PATH_CAP)) ok = plat_path_from_id(root, k->last.id, w->buf, PATH_CAP);
            free(root);
        }
        if (ok) {
            PlatFileInfo at;
            /* the id is the same file only on the same volume */
            if (plat_path_info(w->buf, false, &at) && plat_same_file(&at, &k->last)) found = usual_form(w->buf);
        }
    }
    if (found && (pc_has(found, "\\$Recycle.Bin\\") || pc_ieq(found, k->path))) {
        free(found);
        found = NULL;
    }
    return found;
}

/* Reads the state of one key and posts it when it is new. */
static void read_key(EdWatch *w, TKey *k) {
    PlatFileInfo now;
    bool opened = plat_path_info(k->path, false, &now);
    if (!opened) {
        PlatErr e = plat_last_error();
        /* another error (a network drive that does not answer, no permission) says nothing about the file */
        if (e != PLAT_ERR_FILE_NOT_FOUND && e != PLAT_ERR_PATH_NOT_FOUND) return;
    }
    bool exists = opened && !(now.attrs & PLAT_ATTR_DIRECTORY);   /* a folder with the name is not the file */
    bool changed = !k->known || exists != k->exists ||
                   (exists && (!plat_same_file(&now, &k->last) || now.size != k->last.size ||
                               now.written != k->last.written || now.attrs != k->last.attrs ||
                               now.links != k->last.links));
    k->known = true;
    if (!changed) return;
    k->exists = exists;
    EdWatchEvent e = { .key = k->key, .exists = exists };
    if (exists) {
        e.now = now;
        k->last = now;
    } else {
        e.moved_to = find_moved(w, k);
    }
    post(w, &e, k->path);
}

static void read_folder(EdWatch *w, int fi) {
    for (int i = 0; i < w->ntk; i++) if (w->tk[i].folder == fi) read_key(w, &w->tk[i]);
    TFolder *f = &w->tf[fi];
    for (int i = 0; i < f->nren; i++) free(f->renamed[i]);
    f->nren = 0;
    f->due = 0;
}

/* ---- the folders ----------------------------------------------------------------------------------------------- */

static int watched_count(const EdWatch *w) {
    int n = 0;
    for (int i = 0; i < w->ntf; i++) n += w->tf[i].watch != NULL;
    return n;
}

/* Takes the new list of keys: it keeps the state of the keys and the watches of the folders that stay. */
static void rebuild(EdWatch *w, SKey *keys, int n) {
    TKey *tk = calloc((size_t)(n ? n : 1), sizeof *tk);
    TFolder *tf = calloc((size_t)(n ? n : 1), sizeof *tf);
    if (!tk || !tf) {
        free(tk);
        free(tf);
        for (int i = 0; i < n; i++) free(keys[i].path);
        return;
    }
    int ntf = 0;
    bool *kept = calloc((size_t)(w->ntf ? w->ntf : 1), sizeof *kept);
    for (int i = 0; i < n; i++) {
        TKey *k = &tk[i];
        k->key = keys[i].key;
        k->path = keys[i].path;   /* the copy belongs to the thread now */
        k->leaf = leaf_at(k->path);
        for (int j = 0; j < w->ntk; j++) {
            TKey *o = &w->tk[j];
            if (o->key != k->key || !pc_ieq(o->path, k->path)) continue;
            k->known = o->known;
            k->exists = o->exists;
            k->last = o->last;
        }
        PlatChar *dir = folder_of(k->path);
        int fi = -1;
        for (int j = 0; dir && j < ntf && fi < 0; j++) if (pc_ieq(tf[j].path, dir)) fi = j;
        if (fi < 0 && dir) {
            fi = ntf++;
            tf[fi].path = dir;
            dir = NULL;
            for (int j = 0; kept && j < w->ntf; j++) {   /* the watch of this folder stays */
                if (kept[j] || !pc_ieq(w->tf[j].path, tf[fi].path)) continue;
                kept[j] = true;
                tf[fi].watch = w->tf[j].watch;
                w->tf[j].watch = NULL;
                break;
            }
        }
        free(dir);
        k->folder = fi;   /* -1 (no memory): only edwatch_check_all reads the key */
    }
    for (int j = 0; j < w->ntk; j++) free(w->tk[j].path);
    free(w->tk);
    for (int j = 0; j < w->ntf; j++) folder_free(&w->tf[j]);
    free(w->tf);
    free(kept);
    free(keys);
    w->tk = tk;
    w->ntk = n;
    w->tf = tf;
    w->ntf = ntf;
    int watched = watched_count(w);
    for (int j = 0; j < ntf; j++) {
        if (tf[j].watch || watched >= EDWATCH_FOLDERS_MAX) continue;
        tf[j].watch = plat_watch_items_start(tf[j].path, false, PLAT_WATCH_FILE_NAME | PLAT_WATCH_SIZE |
                                             PLAT_WATCH_WRITE | PLAT_WATCH_ATTRIBUTES, 16384);
        if (tf[j].watch) watched++;
    }
    for (int i = 0; i < w->ntk; i++) if (!w->tk[i].known) read_key(w, &w->tk[i]);
}

/* A change in a folder with a watch. */
static void on_change(EdWatch *w, int fi) {
    TFolder *f = &w->tf[fi];
    bool relevant = false;
    PlatWatchResult r = plat_watch_result(f->watch);
    if (r == PLAT_WATCH_ITEMS) {
        size_t pos = 0;
        const PlatChar *name;
        int len;
        PlatWatchAction act;
        while (plat_watch_item_ex(f->watch, &pos, &name, &len, &act)) {
            if (act == PLAT_WATCH_RENAMED_NEW) {
                if (f->nren == RENAMED_MAX) {
                    for (int i = 0; i < f->nren; i++) free(f->renamed[i]);
                    f->nren = 0;
                }
                PlatChar *full = join(f->path, name, (size_t)len);
                if (full) f->renamed[f->nren++] = full;
            }
            for (int i = 0; i < w->ntk && !relevant; i++) {
                const TKey *k = &w->tk[i];
                if (k->folder == fi) relevant = pc_ieqn(k->path + k->leaf, pc_len(k->path + k->leaf), name, (size_t)len);
            }
        }
    } else {
        relevant = true;   /* too many changes, or the read failed: anything can have changed */
    }
    uint64_t now = plat_ticks_ms();
    if (!plat_watch_next(f->watch)) {   /* the watch stopped (the folder went away): poll it from now on */
        plat_watch_close(f->watch);
        f->watch = NULL;
        relevant = true;
    }
    if (relevant) {
        if (!f->due) f->first = now;
        f->due = now + EDWATCH_QUIET_MS;
    }
}

/* ---- the thread ------------------------------------------------------------------------------------------------ */

static unsigned watch_main(void *arg) {
    EdWatch *w = arg;
    w->next_poll = plat_ticks_ms() + EDWATCH_POLL_MS;
    for (;;) {
        plat_lock(&w->lock);
        bool dirty = w->dirty, all = w->check_all;
        w->dirty = w->check_all = false;
        SKey *copy = NULL;
        int n = 0;
        if (dirty) {
            copy = calloc((size_t)(w->nkeys ? w->nkeys : 1), sizeof *copy);
            for (int i = 0; copy && i < w->nkeys; i++) {
                copy[n].key = w->keys[i].key;
                copy[n].path = pc_dup(w->keys[i].path);
                if (copy[n].path) n++;
            }
            if (!copy) w->dirty = true;   /* no memory: try again with the next wake */
        }
        plat_unlock(&w->lock);
        if (copy) rebuild(w, copy, n);
        if (all) for (int i = 0; i < w->ntk; i++) read_key(w, &w->tk[i]);

        void *objs[2 + EDWATCH_FOLDERS_MAX];
        int map[2 + EDWATCH_FOLDERS_MAX];
        int no = 0;
        objs[no++] = w->stop;
        objs[no++] = w->control;
        bool polled = false;
        uint64_t now = plat_ticks_ms(), until = UINT64_MAX;
        for (int i = 0; i < w->ntf; i++) {
            TFolder *f = &w->tf[i];
            if (f->watch && no < 2 + EDWATCH_FOLDERS_MAX) { map[no] = i; objs[no++] = f->watch; }
            else if (!f->watch) polled = true;
            if (f->due) {
                uint64_t at = f->due < f->first + BUSY_MS ? f->due : f->first + BUSY_MS;
                if (at < until) until = at;
            }
        }
        if (polled && w->next_poll < until) until = w->next_poll;
        uint32_t ms = until == UINT64_MAX ? PLAT_FOREVER : until <= now ? 0 : (uint32_t)(until - now);
        int r = plat_wait_any(objs, no, ms);
        if (r == 0 || r == PLAT_WAIT_FAILED) break;
        if (r >= 2) on_change(w, map[r]);

        now = plat_ticks_ms();
        for (int i = 0; i < w->ntf; i++) {
            TFolder *f = &w->tf[i];
            if (f->due && (now >= f->due || now >= f->first + BUSY_MS)) read_folder(w, i);
        }
        if (now >= w->next_poll) {
            for (int i = 0; i < w->ntf; i++) if (!w->tf[i].watch) read_folder(w, i);
            w->next_poll = now + EDWATCH_POLL_MS;
        }
    }
    return 0;
}

/* ---- the UI side ----------------------------------------------------------------------------------------------- */

EdWatch *edwatch_start(void (*wake)(void *user), void *user) {
    EdWatch *w = calloc(1, sizeof *w);
    if (!w) return NULL;
    plat_lock_init(&w->lock);
    w->wake = wake;
    w->user = user;
    w->buf = malloc(PATH_CAP * sizeof *w->buf);
    w->stop = plat_event_new(true, false);
    w->control = plat_event_new(false, false);
    w->thread = w->stop && w->control && w->buf ? plat_thread_start(watch_main, w) : NULL;
    if (!w->thread) {
        if (w->stop) plat_event_free(w->stop);
        if (w->control) plat_event_free(w->control);
        free(w->buf);
        free(w);
        return NULL;
    }
    return w;
}

void edwatch_stop(EdWatch *w) {
    if (!w) return;
    plat_event_set(w->stop);
    plat_thread_join(w->thread, PLAT_FOREVER);
    plat_thread_free(w->thread);
    plat_event_free(w->stop);
    plat_event_free(w->control);
    for (int i = 0; i < w->nkeys; i++) free(w->keys[i].path);
    free(w->keys);
    for (int i = 0; i < w->nev; i++) free(w->ev[i].moved_to);
    free(w->ev);
    for (int i = 0; i < w->ntk; i++) free(w->tk[i].path);
    free(w->tk);
    for (int i = 0; i < w->ntf; i++) folder_free(&w->tf[i]);
    free(w->tf);
    free(w->buf);
    free(w);
}

/* Removes the event of a key that the UI did not take (under the lock). */
static void drop_event(EdWatch *w, uint32_t key) {
    for (int i = 0; i < w->nev; i++) {
        if (w->ev[i].key != key) continue;
        free(w->ev[i].moved_to);
        memmove(w->ev + i, w->ev + i + 1, (size_t)(w->nev - i - 1) * sizeof *w->ev);
        w->nev--;
        break;
    }
}

void edwatch_set(EdWatch *w, uint32_t key, const PlatChar *path) {
    if (!w) return;
    bool wake = false;
    plat_lock(&w->lock);
    int at = -1;
    for (int i = 0; i < w->nkeys && at < 0; i++) if (w->keys[i].key == key) at = i;
    if (!path) {
        if (at >= 0) {
            free(w->keys[at].path);
            w->keys[at] = w->keys[--w->nkeys];
            drop_event(w, key);
            wake = w->dirty = true;
        }
    } else if (at < 0 || !pc_ieq(w->keys[at].path, path)) {
        PlatChar *copy = pc_dup(path);
        if (copy && at >= 0) {
            free(w->keys[at].path);
            w->keys[at].path = copy;
            drop_event(w, key);         /* it tells about the old path */
            wake = w->dirty = true;
        } else if (copy) {
            if (w->nkeys == w->capkeys) {
                int cap = w->capkeys ? w->capkeys * 2 : 16;
                SKey *n = realloc(w->keys, (size_t)cap * sizeof *n);
                if (n) { w->keys = n; w->capkeys = cap; }
            }
            if (w->nkeys < w->capkeys) {
                w->keys[w->nkeys++] = (SKey){ key, copy };
                wake = w->dirty = true;
            } else {
                free(copy);
            }
        }
    }
    plat_unlock(&w->lock);
    if (wake) plat_event_set(w->control);
}

void edwatch_check_all(EdWatch *w) {
    if (!w) return;
    plat_lock(&w->lock);
    w->check_all = true;
    plat_unlock(&w->lock);
    plat_event_set(w->control);
}

int edwatch_take(EdWatch *w, EdWatchEvent *out, int cap) {
    if (!w || cap <= 0) return 0;
    plat_lock(&w->lock);
    int n = w->nev < cap ? w->nev : cap;
    if (n) memcpy(out, w->ev, (size_t)n * sizeof *out);
    if (n) memmove(w->ev, w->ev + n, (size_t)(w->nev - n) * sizeof *w->ev);
    w->nev -= n;
    plat_unlock(&w->lock);
    return n;
}
