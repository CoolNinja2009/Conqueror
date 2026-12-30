/* edrecover.c: copies of text that is not saved (see edrecover.h). */
#include "edrecover.h"
#include "../addr.h"
#include "../util.h"
#include "../plat/plat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* ---- records --------------------------------------------------------------------------------------------------- */

#define MAGIC "CQRCV01"                /* 8 bytes with the 0 */

/* The fixed part. All numbers are little-endian, as on each system that Conqueror runs on. */
typedef struct Head {
    char magic[8];
    uint64_t hash;                     /* of all bytes after this field */
    uint32_t head_size, char_size, path_chars, name_bytes;
    uint64_t text_bytes, time;
    int32_t line, col;
    uint32_t encoding, code_page, bom, eol, new_eol, read_only;
    uint64_t disk_volume, disk_size, disk_created, disk_written, disk_hash;
    uint8_t disk_id[16];
    uint32_t disk_links, disk_attrs;
} Head;
#define HASHED offsetof(Head, head_size)
/* The text is UTF-8: that of a UTF-16 or ANSI file of ED_TEXT_MAX bytes is longer than ED_TEXT_MAX, and the user can add
 * text. The document has no more than INT32_MAX bytes. */
#define RECORD_MAX (0x7FFFFFFFull + (1u << 20))

void edrecord_free(EdRecord *r) {
    if (!r) return;
    free(r->path);
    free(r->text);
    free(r->file);
    free(r);
}

uint8_t *edrecord_pack(const EdRecord *r, size_t *n) {
    size_t pc = r->path ? wcslen(r->path) : 0, nb = strlen(r->name);
    size_t size = sizeof(Head) + pc * sizeof(PlatChar) + nb + r->len;
    uint8_t *b = malloc(size);
    if (!b) return NULL;
    Head h;
    memset(&h, 0, sizeof h);
    memcpy(h.magic, MAGIC, 8);
    h.head_size = sizeof h;
    h.char_size = sizeof(PlatChar);
    h.path_chars = (uint32_t)pc;
    h.name_bytes = (uint32_t)nb;
    h.text_bytes = r->len;
    h.time = r->time;
    h.line = r->line;
    h.col = r->col;
    h.encoding = (uint32_t)r->info.encoding;
    h.code_page = r->info.code_page;
    h.bom = r->info.bom;
    h.eol = (uint32_t)r->info.eol;
    h.new_eol = (uint32_t)r->info.new_eol;
    h.read_only = r->info.read_only;
    h.disk_volume = r->info.disk.volume;
    h.disk_size = r->info.disk.size;
    h.disk_created = r->info.disk.created;
    h.disk_written = r->info.disk.written;
    h.disk_hash = r->info.hash;
    memcpy(h.disk_id, r->info.disk.id, 16);
    h.disk_links = r->info.disk.links;
    h.disk_attrs = r->info.disk.attrs;
    uint8_t *p = b + sizeof h;
    if (pc) memcpy(p, r->path, pc * sizeof(PlatChar));
    p += pc * sizeof(PlatChar);
    memcpy(p, r->name, nb);
    p += nb;
    if (r->len) memcpy(p, r->text, r->len);
    memcpy(b, &h, sizeof h);
    h.hash = ed_hash(ED_HASH_START, b + HASHED, size - HASHED);
    memcpy(b, &h, sizeof h);
    *n = size;
    return b;
}

EdRecord *edrecord_unpack(const uint8_t *b, size_t n) {
    Head h;
    if (!b || n < sizeof h) return NULL;
    memcpy(&h, b, sizeof h);
    if (memcmp(h.magic, MAGIC, 8) || h.head_size != sizeof h || h.char_size != sizeof(PlatChar)) return NULL;
    if (h.path_chars > 40000 || h.name_bytes >= sizeof((EdRecord *)0)->name || h.text_bytes > n) return NULL;
    size_t need = sizeof h + (size_t)h.path_chars * sizeof(PlatChar) + h.name_bytes + (size_t)h.text_bytes;
    if (need != n || h.hash != ed_hash(ED_HASH_START, b + HASHED, n - HASHED)) return NULL;
    if (h.encoding > ED_ENC_ANSI || h.eol > ED_EOL_MIXED || h.new_eol > ED_EOL_MIXED) return NULL;
    EdRecord *r = calloc(1, sizeof *r);
    if (!r) return NULL;
    r->path = calloc((size_t)h.path_chars + 1, sizeof *r->path);
    r->text = malloc((size_t)h.text_bytes + 1);
    if (!r->path || !r->text) { edrecord_free(r); return NULL; }
    const uint8_t *p = b + sizeof h;
    memcpy(r->path, p, h.path_chars * sizeof(PlatChar));
    p += h.path_chars * sizeof(PlatChar);
    memcpy(r->name, p, h.name_bytes);
    p += h.name_bytes;
    memcpy(r->text, p, (size_t)h.text_bytes);
    r->text[h.text_bytes] = 0;
    r->len = (size_t)h.text_bytes;
    r->time = h.time;
    r->line = h.line;
    r->col = h.col;
    r->info.kind = ED_KIND_TEXT;
    r->info.encoding = (EdEncoding)h.encoding;
    r->info.code_page = h.code_page;
    r->info.bom = h.bom != 0;
    r->info.eol = (EdEol)h.eol;
    r->info.new_eol = (EdEol)h.new_eol;
    r->info.read_only = h.read_only;
    r->info.hash = h.disk_hash;
    r->info.disk.volume = h.disk_volume;
    r->info.disk.size = h.disk_size;
    r->info.disk.created = h.disk_created;
    r->info.disk.written = h.disk_written;
    memcpy(r->info.disk.id, h.disk_id, 16);
    r->info.disk.links = h.disk_links;
    r->info.disk.attrs = h.disk_attrs;
    return r;
}

/* ---- the store ------------------------------------------------------------------------------------------------- */

typedef struct Job {
    struct Job *next;
    uint32_t key;
    EdRecord *put;                     /* NULL: delete the copy of the key, or file */
    PlatChar *file;                    /* delete this file of an earlier run */
} Job;

/* A file of an earlier run that must go with the next copy of its document, because the write of the last one failed. */
typedef struct Left { struct Left *next; uint32_t key; PlatChar *file; } Left;

struct EdRecover {
    PlatChar dir[ADDR_MAX];
    PlatChar session[64];
    PlatFile *lock_file;
    PlatLock lock;
    PlatCond more, idle;
    Job *jobs;                         /* the oldest first */
    bool busy, stop;
    PlatAtomic failed;
    PlatThread *thread;
    Left *left;                        /* the worker only */
    int taken;                         /* the files that edrecover_take got */
};

static bool file_of(const EdRecover *e, uint32_t key, const PlatChar *ext, PlatChar *out) {
    PlatChar name[128];
    swprintf(name, countof(name), L"%ls-%u%ls", e->session, key, ext);
    PlatChar p[ADDR_MAX];
    if (!path_join(p, ADDR_MAX, e->dir, name)) return false;
    path_for_api(out, ADDR_MAX, p);
    return true;
}

static bool write_record(EdRecover *e, uint32_t key, const EdRecord *r) {
    PlatChar to[ADDR_MAX], tmp[ADDR_MAX];
    if (!file_of(e, key, L".cqr", to) || !file_of(e, key, L".tmp", tmp)) return false;
    size_t n = 0;
    uint8_t *b = edrecord_pack(r, &n);
    if (!b) return false;
    uint32_t how = PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS;
#ifndef _WIN32
    how |= PLAT_NEW_TEMPORARY;          /* only this user can read it: the file of the user can be private too */
#endif
    PlatFile *f = plat_file_open(tmp, how);
    bool ok = f && plat_file_write_all(f, b, n) && plat_file_flush(f);
    if (f) plat_file_close(f);
    free(b);
    ok = ok && plat_move(tmp, to, PLAT_MOVE_REPLACE);
    if (!ok) plat_delete_file(tmp);
    return ok;
}

static void left_add(EdRecover *e, uint32_t key, PlatChar *file) {
    Left *l = malloc(sizeof *l);
    if (!l) { free(file); return; }     /* the file stays for the next start */
    *l = (Left){ e->left, key, file };
    e->left = l;
}

/* The document has a new copy, or no changes: the old files go. */
static void left_delete(EdRecover *e, uint32_t key) {
    for (Left **p = &e->left; *p;) {
        Left *l = *p;
        if (l->key != key) { p = &l->next; continue; }
        *p = l->next;
        plat_delete_file(l->file);
        free(l->file);
        free(l);
    }
}

static unsigned worker(void *arg) {
    EdRecover *e = arg;
    plat_lock(&e->lock);
    for (;;) {
        while (!e->jobs && !e->stop) plat_cond_wait(&e->more, &e->lock, PLAT_FOREVER);
        Job *j = e->jobs;
        if (!j) break;
        e->jobs = j->next;
        e->busy = true;
        plat_unlock(&e->lock);
        PlatChar p[ADDR_MAX];
        if (j->put) {
            bool ok = write_record(e, j->key, j->put);
            if (!ok) plat_atomic_set(&e->failed, 1);
            if (ok && j->put->file) plat_delete_file(j->put->file);   /* the new copy is on the disk: the old one can go */
            if (ok) left_delete(e, j->key);
            else if (j->put->file) { left_add(e, j->key, j->put->file); j->put->file = NULL; }
        } else if (j->file) {
            plat_delete_file(j->file);
        } else {
            if (file_of(e, j->key, L".cqr", p)) plat_delete_file(p);
            left_delete(e, j->key);
        }
        edrecord_free(j->put);
        free(j->file);
        free(j);
        plat_lock(&e->lock);
        e->busy = false;
        if (!e->jobs) plat_cond_wake_all(&e->idle);
    }
    plat_unlock(&e->lock);
    return 0;
}

EdRecover *edrecover_start(const PlatChar *dir) {
    EdRecover *e = calloc(1, sizeof *e);
    if (!e || wcslen(dir) >= ADDR_MAX) { free(e); return NULL; }
    wcscpy(e->dir, dir);
    PlatErr err = plat_make_dirs(dir);
    if (err != PLAT_ERR_SUCCESS && err != PLAT_ERR_ALREADY_EXISTS && plat_attrs(dir) == PLAT_ATTR_INVALID) { free(e); return NULL; }
    plat_lock_init(&e->lock);
    plat_cond_init(&e->more);
    plat_cond_init(&e->idle);
    for (int i = 0; i < 100 && !e->lock_file; i++) {
        swprintf(e->session, countof(e->session), L"%u-%llx-%d", plat_process_id(), (unsigned long long)plat_ticks_ms(), i);
        PlatChar p[ADDR_MAX], api[ADDR_MAX], name[96];
        swprintf(name, countof(name), L"%ls.lock", e->session);
        if (!path_join(p, ADDR_MAX, e->dir, name)) break;
        path_for_api(api, ADDR_MAX, p);
        e->lock_file = plat_file_open(api, PLAT_OPEN_WRITE | PLAT_OPEN_DELETE | PLAT_CREATE_NEW);   /* exclusive */
    }
    if (e->lock_file) e->thread = plat_thread_start(worker, e);
    if (!e->thread) {
        if (e->lock_file) { plat_file_delete_on_close(e->lock_file, true); plat_file_close(e->lock_file); }
        free(e);
        return NULL;
    }
    return e;
}

/* Adds a job. A new copy, or a delete, replaces a copy of the same document that waits. */
static void add(EdRecover *e, uint32_t key, EdRecord *put, PlatChar *file) {
    Job *j = calloc(1, sizeof *j);
    if (!j) { edrecord_free(put); free(file); return; }
    j->key = key;
    j->put = put;
    j->file = file;
    plat_lock(&e->lock);
    Job **p = &e->jobs;
    while (*p) {
        Job *o = *p;
        if (!file && o->put && o->key == key) {
            if (put && o->put->file && !put->file) { put->file = o->put->file; o->put->file = NULL; }
            if (put || !o->put->file) {
                *p = o->next;
                edrecord_free(o->put);
                free(o);
                continue;
            }
            /* a delete after a copy that has the file of an earlier run: that file goes too */
            o->file = o->put->file;
            o->put->file = NULL;
            edrecord_free(o->put);
            o->put = NULL;
        }
        p = &o->next;
    }
    *p = j;
    plat_cond_wake(&e->more);
    plat_unlock(&e->lock);
}

void edrecover_put(EdRecover *e, uint32_t key, EdRecord *r) {
    if (!e || !r) { edrecord_free(r); return; }
    add(e, key, r, NULL);
}

bool edrecover_failed(EdRecover *e) {
    if (!e || !plat_atomic_get(&e->failed)) return false;
    plat_atomic_set(&e->failed, 0);
    return true;
}

void edrecover_drop(EdRecover *e, uint32_t key) { if (e) add(e, key, NULL, NULL); }

void edrecover_forget(EdRecover *e, const EdRecord *r) {
    if (e && r && r->file) add(e, 0, NULL, w_dup(r->file));
}

bool edrecover_flush(EdRecover *e, uint32_t ms) {
    if (!e) return true;
    uint64_t end = plat_ticks_ms() + ms;
    plat_lock(&e->lock);
    while (e->jobs || e->busy) {
        uint64_t now = plat_ticks_ms();
        if (now >= end) break;
        plat_cond_wait(&e->idle, &e->lock, (uint32_t)(end - now));
    }
    bool done = !e->jobs && !e->busy;
    plat_unlock(&e->lock);
    return done;
}

static uint8_t *read_file(const PlatChar *path, size_t *n) {
    PlatFile *f = plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_READ | PLAT_SHARE_DELETE);
    uint64_t size = 0;
    uint8_t *b = NULL;
    if (f && plat_file_size(f, &size) && size >= sizeof(Head) && size < RECORD_MAX) {
        b = malloc((size_t)size);
        if (b && !plat_file_read_all(f, b, (size_t)size)) { free(b); b = NULL; }
    }
    if (f) plat_file_close(f);
    *n = (size_t)size;
    return b;
}

static int newest(const void *a, const void *b) {
    const EdRecord *x = *(EdRecord *const *)a, *y = *(EdRecord *const *)b;
    return x->time < y->time ? 1 : x->time > y->time ? -1 : 0;
}

/* True when the run of the session is still there: its process runs and its lock file is open. The lock file of a killed
 * process can stay busy for a moment, so the process counts too. The number of a process can come again, so it is not
 * enough alone. The lock file of a run that ended goes
 * when the session has no copies any more (last). */
static bool alive(EdRecover *e, const PlatChar *session, bool last) {
    bool runs = plat_process_alive((uint32_t)wcstoul(session, NULL, 10));       /* "<process>-<time>-<number>" */
    PlatChar name[128], p[ADDR_MAX], api[ADDR_MAX];
    swprintf(name, countof(name), L"%ls.lock", session);
    if (!path_join(p, ADDR_MAX, e->dir, name)) return true;
    path_for_api(api, ADDR_MAX, p);
    PlatFile *f = plat_file_open(api, PLAT_OPEN_WRITE | PLAT_OPEN_DELETE);
    if (!f) return runs && plat_attrs(api) != PLAT_ATTR_INVALID;
    if (last) plat_file_delete_on_close(f, true);
    plat_file_close(f);
    return false;
}

/* Moves a file of a run that ended, or deletes it (to NULL). Right after a crash the file can be busy for a moment. */
static bool take_file(const PlatChar *from, const PlatChar *to, int *tries) {
    for (;;) {
        if (to ? plat_move(from, to, 0) : plat_delete_file(from)) return true;
        if (plat_last_error() != PLAT_ERR_SHARING_VIOLATION || --*tries < 0) return false;
        plat_sleep(5);
    }
}

int edrecover_take(EdRecover *e, EdRecord ***out) {
    *out = NULL;
    if (!e) return 0;
    PlatChar api[ADDR_MAX];
    path_for_api(api, ADDR_MAX, e->dir);
    PlatDir *d = plat_dir_open(api, 0);
    if (!d) return 0;
    PlatChar (*names)[128] = NULL;
    int nn = 0, cap = 0;
    PlatDirEntry it;
    while (plat_dir_next(d, &it)) {
        size_t k = wcslen(it.name);
        if (k >= 128 || (it.attrs & PLAT_ATTR_DIRECTORY)) continue;
        if (nn == cap) {
            cap = cap ? cap * 2 : 32;
            void *p = realloc(names, sizeof *names * (size_t)cap);
            if (!p) break;
            names = p;
        }
        wcscpy(names[nn++], it.name);
    }
    plat_dir_close(d);
    EdRecord **r = calloc((size_t)nn + 1, sizeof *r);
    int n = 0, tries = 20;              /* for all files: a start never waits longer than 0.1 seconds */
    for (int i = 0; i < nn && r; i++) {
        size_t k = wcslen(names[i]);
        bool copy = k > 4 && !wcscmp(names[i] + k - 4, L".cqr");
        bool part = k > 4 && !wcscmp(names[i] + k - 4, L".tmp");
        if (!copy && !part) continue;
        PlatChar session[128];
        wcscpy(session, names[i]);
        PlatChar *dash = wcsrchr(session, L'-');
        if (!dash) continue;
        *dash = 0;
        if (!wcscmp(session, e->session) || alive(e, session, false)) continue;
        PlatChar p[ADDR_MAX];
        if (!path_join(p, ADDR_MAX, e->dir, names[i])) continue;
        path_for_api(api, ADDR_MAX, p);
        if (part) { take_file(api, NULL, &tries); continue; }   /* a copy that the crash cut: the earlier one is complete */
        /* This session takes the file with a rename, so a second start at the same time does not get it too. A crash
         * now leaves it to the next start. */
        PlatChar mine[ADDR_MAX], name[128];
        swprintf(name, countof(name), L"%ls-r%d.cqr", e->session, ++e->taken);
        if (!path_join(p, ADDR_MAX, e->dir, name)) continue;
        path_for_api(mine, ADDR_MAX, p);
        if (!take_file(api, mine, &tries)) continue;
        size_t bytes = 0;
        uint8_t *b = read_file(mine, &bytes);
        EdRecord *x = b ? edrecord_unpack(b, bytes) : NULL;
        free(b);
        if (x) x->file = w_dup(mine);
        if (!x || !x->file) {   /* a damaged file stays: nothing here deletes text that it can't read */
            edrecord_free(x);
            continue;
        }
        r[n++] = x;
    }
    for (int i = 0; i < nn; i++) {   /* the lock files of ended runs without copies */
        size_t k = wcslen(names[i]);
        if (k <= 5 || wcscmp(names[i] + k - 5, L".lock")) continue;
        names[i][k - 5] = 0;
        if (!wcscmp(names[i], e->session)) continue;
        bool used = false;
        for (int j = 0; j < nn && !used; j++)
            used = j != i && !wcsncmp(names[j], names[i], k - 5) && names[j][k - 5] == L'-';
        if (!used) alive(e, names[i], true);
    }
    free(names);
    if (n > 1) qsort(r, (size_t)n, sizeof *r, newest);
    if (!n) { free(r); r = NULL; }
    *out = r;
    return n;
}

void edrecover_stop(EdRecover *e, bool keep) {
    if (!e) return;
    plat_lock(&e->lock);
    e->stop = true;
    plat_cond_wake_all(&e->more);
    plat_unlock(&e->lock);
    plat_thread_join(e->thread, PLAT_FOREVER);   /* it does the jobs that wait first */
    plat_thread_free(e->thread);
    bool left = false;
    PlatChar api[ADDR_MAX];
    path_for_api(api, ADDR_MAX, e->dir);
    PlatDir *d = plat_dir_open(api, 0);
    PlatDirEntry it;
    size_t k = wcslen(e->session);
    while (d && plat_dir_next(d, &it)) {
        if (wcsncmp(it.name, e->session, k) || it.name[k] != L'-') continue;
        PlatChar p[ADDR_MAX], a[ADDR_MAX];
        bool put = it.name[k + 1] != L'r';   /* else a file of an earlier run that nobody used: it stays for the next run */
        if (keep || !put || !path_join(p, ADDR_MAX, e->dir, it.name)) { left = true; continue; }
        path_for_api(a, ADDR_MAX, p);
        if (!plat_delete_file(a)) left = true;
    }
    if (d) plat_dir_close(d);
    if (!left) plat_file_delete_on_close(e->lock_file, true);
    plat_file_close(e->lock_file);
    while (e->left) { Left *l = e->left; e->left = l->next; free(l->file); free(l); }   /* the files stay */
    free(e);
}
