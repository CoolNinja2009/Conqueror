/* rodrives.c: drives that the system can't open, as read-only locations (rodrives.h). */
#include "rodrives.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "plat/plat_base.h"
#include "plat/plat_sync.h"
#include "plat/plat_time.h"

enum { LOCS = 64, CACHE = 12, PIECE = 4 << 20, PAGE = 1000, WAIT_LIST_MS = 20000, ENTRIES_MOST = 2000000 };

typedef struct Drive_ {
    RoDrive pub;
    DiskInfo disk;                           /* without its partitions */
    DiskPartInfo part;
    uint32_t arrival;                        /* another number after each new connection */
} Drv;

typedef struct Cached {                      /* the content can't change while the drive stays connected, so a listing stays true */
    uint32_t loc;
    char *path;
    RemoteListing l;
    uint64_t used;
} Cached;

static struct {
    PlatAtomic once, ready;
    PlatLock lock;
    Drv drive[RODRIVES_MAX];
    int n;
    uint32_t arrivals, loc_seq;
    struct { uint32_t loc, arrival; char url[64]; } loc[LOCS];
    Cached cache[CACHE];
    uint64_t clock;
    bool known, allowed;
    void *owner;
    PlatAtomic quit;
    RoReader reader;
    bool (*rights)(void);
} D;

static void lock(void) {
    if (!plat_atomic_get(&D.ready)) {
        if (plat_atomic_inc(&D.once) == 1) { plat_lock_init(&D.lock); plat_atomic_set(&D.ready, 1); }
        else while (!plat_atomic_get(&D.ready)) plat_sleep(1);
    }
    plat_lock(&D.lock);
}
static void unlock(void) { plat_unlock(&D.lock); }

/* ---- the list --------------------------------------------------------------------------------------------------- */

/* The type of the partition decides, and the reader tells the file system. A type without a reader gives a clear answer when the user opens it. */
bool rodrives_wanted(const DiskInfo *d, const DiskPartInfo *p, const char **type) {
    static const struct { const char *type, *name; bool linux_opens; } known[] = {
        { "7c3457ef-0000-11aa-aa11-00306543ecac", "APFS", false },
        { "48465300-0000-11aa-aa11-00306543ecac", "HFS+", true },
        { "0fc63daf-8483-4772-8e79-3d69d8477de4", "Linux", true },
        { "4f68bce3-e8cd-4db1-96e7-fbcaf984b709", "Linux", true },       /* the root folder of Linux on x86-64 */
        { "933ac7e1-2eb4-4f13-b844-0e14e2aef915", "Linux", true },       /* its home folders */
        { "516e7cb6-6ecf-11d6-8ff8-00022d09712b", "UFS", false },
        { "516e7cba-6ecf-11d6-8ff8-00022d09712b", "ZFS", false },
        { "6a898cc3-1dd2-11b2-99a6-080020736631", "ZFS", false },
        { "0x83", "Linux", true }, { "0xaf", "HFS+", true }, { "0x80", "Minix", true }, { "0x81", "Minix", true },
        { "0xa5", "BSD", false }, { "0xa6", "BSD", false }, { "0xa9", "BSD", false }, { "0xbf", "Solaris", false },
        /* The types of Windows, when the system finds no file system: many tools format a stick and leave the type as it is. 0x07 is also HPFS. */
        { "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7", "", true }, { "0x07", "", true }, { "0x06", "", true }, { "0x0b", "", true }, { "0x0c", "", true }, { "0x0e", "", true },
    };
    if (d->error || d->offline || d->style == DISK_OTHER || p->system || p->locked || p->encrypted || !p->length) return false;
    bool opened = p->fs[0] && strcmp(p->fs, "RAW");
    if (opened && p->mount[0]) return false; /* the system opened it, also through a driver such as WinBtrfs */
    char t[40];
    size_t n = 0;
    for (; p->type[n] && n < sizeof t - 1; n++) t[n] = (char)(p->type[n] >= 'A' && p->type[n] <= 'Z' ? p->type[n] | 32 : p->type[n]);
    t[n] = 0;
    for (size_t i = 0; i < sizeof known / sizeof *known; i++) {
        if (strcmp(t, known[i].type)) continue;
        if (opened && !known[i].name[0]) return false;     /* a drive of Windows without a letter */
#ifndef _WIN32
        if (known[i].linux_opens) return false;
#endif
        if (type) *type = known[i].name;
        return true;
    }
    return false;
}

/* A disk without a partition table, for example a stick with a written image: the file system can start at the first byte. */
static bool whole(const DiskInfo *d, DiskPartInfo *p) {
#ifdef _WIN32
    if (d->n_parts || !d->size || d->error || d->offline || !(d->style == DISK_BLANK || d->raw_volume)) return false;
    memset(p, 0, sizeof *p);
    p->length = d->size;
    return true;
#else
    (void)d;                                 /* the system opens these, and the list has no other ones */
    (void)p;
    return false;
#endif
}

static uint64_t hash(uint64_t h, const void *data, size_t n) {
    const uint8_t *b = data;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 1099511628211ull;
    return h;
}
static uint64_t identity(const DiskInfo *d, const DiskPartInfo *p) {
    uint64_t h = 14695981039346656037ull;
    h = hash(h, d->serial, strlen(d->serial));
    h = hash(h, d->model, strlen(d->model));
    h = hash(h, &d->size, sizeof d->size);
    return hash(h, &p->start, sizeof p->start);
}

/* The name of the partition in the table, when a person gave it. */
static bool own_name(const char *s) {
    static const char *const common[] = { "primary", "Linux filesystem", "disk image", "Customer", "Apple_APFS", "Apple_HFS", "Basic data partition" };
    for (size_t i = 0; i < sizeof common / sizeof *common; i++) if (!strcmp(s, common[i])) return false;
    return s[0] != 0;
}

static void fill(Drv *v, const DiskInfo *d, const DiskPartInfo *p, const char *type, bool only) {
    memset(v, 0, sizeof *v);
    v->disk = *d;
    v->disk.parts = NULL;
    v->disk.n_parts = 0;
    v->part = *p;
    v->pub.size = p->length;
    v->pub.removable = d->removable || d->bus == DISK_BUS_USB || d->bus == DISK_BUS_SD;
    if (d->style == DISK_GPT && p->guid[0]) snprintf(v->pub.url, sizeof v->pub.url, "drive://%.39s", p->guid);
    else snprintf(v->pub.url, sizeof v->pub.url, "drive://%016llx", (unsigned long long)identity(d, p));
    snprintf(v->pub.fs, sizeof v->pub.fs, "%s", p->fs[0] && strcmp(p->fs, "RAW") ? p->fs : type);
    char title[128];
    disk_title(d, title, sizeof title);
    if (p->label[0]) snprintf(v->pub.name, sizeof v->pub.name, "%s", p->label);
    else if (own_name(p->name)) snprintf(v->pub.name, sizeof v->pub.name, "%s", p->name);
    else if (only) snprintf(v->pub.name, sizeof v->pub.name, "%s", title);
    else snprintf(v->pub.name, sizeof v->pub.name, "%s, partition %d", title, p->number);
}

static void cache_drop(Cached *c) {
    free(c->path);
    remote_listing_free(&c->l);
    memset(c, 0, sizeof *c);
}

bool rodrives_set(const DiskList *l) {
    static Drv next[RODRIVES_MAX];           /* the UI thread only */
    int n = 0;
    for (int i = 0; l && i < l->count; i++) {
        const DiskInfo *d = &l->disks[i];
        int here = 0;
        DiskPartInfo all;
        if (n < RODRIVES_MAX && whole(d, &all)) { fill(&next[n++], d, &all, "", true); continue; }
        for (int k = 0; k < d->n_parts; k++) here += rodrives_wanted(d, &d->parts[k], NULL);
        for (int k = 0; k < d->n_parts && n < RODRIVES_MAX; k++) {
            const char *type = "";
            if (!rodrives_wanted(d, &d->parts[k], &type)) continue;
            fill(&next[n], d, &d->parts[k], type, here == 1);
            for (int m = 0; m < n; m++)      /* a copied disk has the same GUIDs */
                if (!strcmp(next[m].pub.url, next[n].pub.url)) { snprintf(next[n].pub.url, sizeof next[n].pub.url, "drive://%016llx", (unsigned long long)identity(d, &d->parts[k])); break; }
            n++;
        }
    }
    bool changed = false;
    lock();
    for (int i = 0; i < n; i++) {
        const Drv *old = NULL;
        for (int k = 0; k < D.n && !old; k++) {
            const Drv *o = &D.drive[k];
            if (!strcmp(o->pub.url, next[i].pub.url) && o->part.start == next[i].part.start && o->part.length == next[i].part.length &&
                o->disk.number == next[i].disk.number && !strcmp(o->disk.serial, next[i].disk.serial)) old = o;
        }
        if (old) {                           /* what the first read told stays */
            next[i].arrival = old->arrival;
            memcpy(next[i].pub.fs, old->pub.fs, sizeof next[i].pub.fs);
            memcpy(next[i].pub.note, old->pub.note, sizeof next[i].pub.note);
        } else {
            next[i].arrival = ++D.arrivals;
            changed = true;
        }
    }
    changed = changed || n != D.n || !D.known;
    memcpy(D.drive, next, sizeof *next * (size_t)n);
    D.n = n;
    D.known = true;
    if (changed) for (int i = 0; i < CACHE; i++) cache_drop(&D.cache[i]);
    unlock();
    return changed;
}

bool rodrives_known(void) { lock(); bool k = D.known; unlock(); return k; }

int rodrives_get(RoDrive *out, int cap) {
    lock();
    int n = D.n < cap ? D.n : cap;
    for (int i = 0; i < n; i++) out[i] = D.drive[i].pub;
    unlock();
    return n;
}

static Drv *find(const char *url) {          /* with the lock held */
    for (int i = 0; i < D.n; i++) if (!strcmp(D.drive[i].pub.url, url)) return &D.drive[i];
    return NULL;
}
bool rodrives_find(const char *url, RoDrive *out) {
    lock();
    const Drv *v = find(url);
    if (v && out) *out = v->pub;
    unlock();
    return v != NULL;
}

void rodrives_allow(void *owner) { lock(); D.allowed = true; D.owner = owner; unlock(); }
void rodrives_quit(void) { plat_atomic_set(&D.quit, 1); }
void rodrives_reader(RoReader reader, bool (*rights)(void)) { D.reader = reader; D.rights = rights; plat_atomic_set(&D.quit, 0); }

/* ---- one request ------------------------------------------------------------------------------------------------ */

static int fail(RemoteError *err, int code, const char *text) {
    if (err) { err->code = code; snprintf(err->message, sizeof err->message, "%s", text); }
    return code;
}

static bool rights(void) { return D.rights ? D.rights() : disks_have_rights(); }

static DiskRead *begin(const Drv *v, const char *op, const char *args, void *owner) {
    return D.reader ? D.reader(op, &v->disk, &v->part, args, owner) : disk_read_start(op, &v->disk, &v->part, args, true, owner, NULL);
}

static int refused(const DiskReadInfo *i, RemoteError *err) {
    static const struct { const char *code; int rc; const char *text; } t[] = {
        { "cancelled", REMOTE_E_NEEDS_RIGHTS, "Conqueror needs administrator rights to read this drive." },
        { "denied", REMOTE_E_NEEDS_RIGHTS, "The system gave no administrator rights." },
        { "identity", REMOTE_E_OFFLINE, "The drive isn't connected." },
        { "gone", REMOTE_E_NOT_FOUND, "The drive has no such file or folder." },
        { "damaged", REMOTE_E_INTERNAL, "A part of this drive is damaged, so Conqueror can't read it." },
        { "engine", REMOTE_E_INTERNAL, "The disk reader stopped. Try again." },
    };
    for (size_t k = 0; k < sizeof t / sizeof *t; k++) if (!strcmp(i->code, t[k].code)) return fail(err, t[k].rc, t[k].text);
    if (!strcmp(i->code, "unsupported")) return fail(err, REMOTE_E_UNSUPPORTED, i->message[0] ? i->message : "Conqueror can't read this file system.");
    return fail(err, REMOTE_E_INTERNAL, i->message[0] ? i->message : "Conqueror couldn't read the drive.");
}

typedef bool (*OnRow)(const JsonNode *row, void *user);      /* false: stop */

/* Sends one read and waits for its end. *done is the event `done`: json_free is not for it, it lives in *r. */
static int run(const Drv *v, const char *op, const char *args, void *owner, OnRow row, void *user, DiskRead **r, RemoteError *err) {
    *r = begin(v, op, args, owner);
    if (!*r) return fail(err, REMOTE_E_NO_MEMORY, "Not enough memory.");
    int rc = REMOTE_OK;
    for (;;) {
        DiskReadInfo i;
        disk_read_info(*r, &i);              /* before the rows: after the end, no more of them come */
        for (JsonNode *o; rc == REMOTE_OK && (o = disk_read_row(*r)) != NULL; json_free(o))
            if (!row || !row(o, user)) { rc = fail(err, REMOTE_E_CANCELLED, "Stopped."); json_free(o); break; }
        if (rc != REMOTE_OK) break;
        if (i.state == DISK_READ_DONE) break;
        if (i.state == DISK_READ_FAILED) { rc = refused(&i, err); break; }
        if (i.state == DISK_READ_STOPPED || plat_atomic_get(&D.quit)) { rc = fail(err, REMOTE_E_CANCELLED, "Stopped."); break; }
        plat_sleep(1);
    }
    if (rc != REMOTE_OK) { disk_read_stop(*r); disk_read_free(*r); *r = NULL; }
    return rc;
}

/* The drive of a location, while it is still the same connection. */
static int at(uint32_t loc, Drv *out, RemoteError *err) {
    bool ok = false;
    lock();
    for (int i = 0; i < LOCS && !ok; i++) {
        if (D.loc[i].loc != loc) continue;
        const Drv *v = find(D.loc[i].url);
        if (v && v->arrival == D.loc[i].arrival) { *out = *v; ok = true; }
        break;
    }
    unlock();
    if (!ok) return fail(err, REMOTE_E_NO_LOCATION, "The drive isn't connected.");
    if (!rights()) return fail(err, REMOTE_E_NEEDS_RIGHTS, "Conqueror needs administrator rights to read this drive.");
    return REMOTE_OK;
}

/* A path as a JSON object with one member more. A malloc string. */
static char *ask(const char *key, const char *path, const char *more) {
    size_t n = strlen(path);
    char *s = malloc(n * 6 + strlen(more) + 40), *p = s;
    if (!s) return NULL;
    p += sprintf(p, "{\"%s\":\"", key);
    for (const char *c = path; *c; c++) {
        if (*c == '"' || *c == '\\') { *p++ = '\\'; *p++ = *c; }
        else if ((unsigned char)*c < 32) p += sprintf(p, "\\u%04x", (unsigned)(unsigned char)*c);
        else *p++ = *c;
    }
    sprintf(p, "\"%s}", more);
    return s;
}

/* ---- the calls -------------------------------------------------------------------------------------------------- */

bool rodrive_url(const char *url) { return !strncmp(url, "drive://", 8); }
int rodrive_refuse(RemoteError *err) { return fail(err, REMOTE_E_READ_ONLY, "This drive is read-only."); }

static bool no_row(const JsonNode *row, void *user) { (void)row; (void)user; return true; }

int rodrive_open(const char *url, RemoteOpened *out, RemoteError *err) {
    memset(out, 0, sizeof *out);
    Drv v;
    bool ok = false, allowed = false, known = false;
    void *owner = NULL;
    for (uint32_t ms = 0; !known; ms += 50) {               /* a tab of the last session comes before the first list */
        lock();
        known = D.known;
        const Drv *d = find(url);
        if (d) { v = *d; ok = true; }
        if (known) { allowed = D.allowed; D.allowed = false; owner = D.owner; }
        unlock();
        if (known) break;
        if (ms >= WAIT_LIST_MS || plat_atomic_get(&D.quit)) break;
        plat_sleep(50);
    }
    if (!ok) return fail(err, REMOTE_E_OFFLINE, "The drive isn't connected.");
    if (!allowed && !rights()) return fail(err, REMOTE_E_NEEDS_RIGHTS, "Conqueror needs administrator rights to read this drive.");
    /* the first page of the top folder reads the file system again, so a drive that was in another PC shows its new content */
    DiskRead *r;
    int rc = run(&v, "fs_list", "{\"folder\":\"\",\"count\":1}", owner, no_row, NULL, &r, err);
    if (rc != REMOTE_OK) return rc;
    const JsonNode *o = disk_read_result(r);
    const char *fs = json_get_str(o, "fs"), *note = json_get_str(o, "note");
    static const char *const nice[][2] = { { "apfs", "APFS" }, { "hfs+", "HFS+" }, { "hfs", "HFS" }, { "xfs", "XFS" }, { "btrfs", "Btrfs" }, { "ntfs", "NTFS" }, { "exfat", "exFAT" }, { "fat32", "FAT32" },
                                           { "f2fs", "F2FS" }, { "ufs1", "UFS1" }, { "ufs2", "UFS2" }, { "zfs", "ZFS" }, { "jfs", "JFS" }, { "reiserfs", "ReiserFS" }, { "nilfs2", "NILFS2" },
                                           { "erofs", "EROFS" }, { "squashfs", "SquashFS" }, { "iso9660", "ISO 9660" }, { "udf", "UDF" }, { "hpfs", "HPFS" }, { "minix", "Minix" },
                                           { "reiser4", "Reiser4" }, { "bcachefs", "Bcachefs" }, { "jffs2", "JFFS2" }, { "ubifs", "UBIFS" }, { "yaffs2", "YAFFS2" } };   /* only the letters: another name shows as it is */
    for (size_t i = 0; fs && i < sizeof nice / sizeof *nice; i++) if (!strcmp(fs, nice[i][0])) { fs = nice[i][1]; break; }
    lock();
    Drv *d = find(url);
    if (d && d->arrival == v.arrival) {
        if (fs) snprintf(d->pub.fs, sizeof d->pub.fs, "%s", fs);
        snprintf(d->pub.note, sizeof d->pub.note, "%s", note ? note : "");
        uint32_t k = ++D.loc_seq;
        out->loc = RODRIVE_LOC | (k & ~RODRIVE_LOC);
        D.loc[k % LOCS].loc = out->loc;
        D.loc[k % LOCS].arrival = v.arrival;
        snprintf(D.loc[k % LOCS].url, sizeof D.loc[0].url, "%s", url);
    } else rc = REMOTE_E_OFFLINE;
    unlock();
    disk_read_free(r);
    if (rc != REMOTE_OK) return fail(err, rc, "The drive isn't connected.");
    out->caps = REMOTE_CAP_READ | REMOTE_CAP_READ_RANGE | REMOTE_CAP_MTIME;
    strcpy(out->home, "/");
    snprintf(out->display, sizeof out->display, "%s", v.pub.name);
    return REMOTE_OK;
}

typedef struct Names {
    RemoteListing l;
    size_t *off, n, cap;
    int items_cap, rows;
    bool memory;
} Names;

static bool add(const JsonNode *row, void *user) {
    Names *k = user;
    k->rows++;
    const char *name = json_get_str(row, "name"), *kind = json_get_str(row, "kind");
    size_t n = name ? strlen(name) : 0;
    /* A path can't hold these names. In Windows "\\" is between the parts of a path. */
    if (!n || strchr(name, '/') || strchr(name, PLAT_SEPC) || !strcmp(name, ".") || !strcmp(name, "..")) return true;
    if (k->l.count == k->items_cap) {
        int cap = k->items_cap ? k->items_cap * 2 : 256;
        RemoteEntry *e = realloc(k->l.items, sizeof *e * (size_t)cap);
        if (e) k->l.items = e;
        size_t *o = realloc(k->off, sizeof *o * (size_t)cap);
        if (o) k->off = o;
        if (!e || !o) { k->memory = true; return false; }
        k->items_cap = cap;
    }
    if (k->n + n + 1 > k->cap) {
        size_t cap = (k->cap + n + 1) * 2;
        char *p = realloc(k->l.names, cap);
        if (!p) { k->memory = true; return false; }
        k->l.names = p;
        k->cap = cap;
    }
    memcpy(k->l.names + k->n, name, n + 1);
    k->off[k->l.count] = k->n;
    k->n += n + 1;
    double size = json_get_num(row, "size", 0);
    RemoteEntry *e = &k->l.items[k->l.count++];
    memset(e, 0, sizeof *e);
    e->kind = kind && !strcmp(kind, "folder") ? REMOTE_DIR : kind && !strcmp(kind, "file") ? REMOTE_FILE : REMOTE_LINK;   /* a device is as little a file as a link */
    e->size = size > 0 ? (uint64_t)size : 0;
    e->mtime_ms = (int64_t)json_get_num(row, "time", 0);
    e->flags = name[0] == '.' ? REMOTE_F_HIDDEN : 0;
    return true;
}

static bool copy_listing(const RemoteListing *a, RemoteListing *b) {
    memset(b, 0, sizeof *b);
    size_t n = 0;
    for (int i = 0; i < a->count; i++) n += strlen(a->items[i].name) + 1;
    b->items = malloc(sizeof *b->items * (size_t)(a->count + 1));
    b->names = malloc(n + 1);
    if (!b->items || !b->names) { remote_listing_free(b); return false; }
    char *p = b->names;
    for (int i = 0; i < a->count; i++) {
        size_t k = strlen(a->items[i].name) + 1;
        b->items[i] = a->items[i];
        b->items[i].name = memcpy(p, a->items[i].name, k);
        p += k;
    }
    b->count = a->count;
    return true;
}

static Cached *cached(uint32_t loc, const char *path) {      /* with the lock held */
    for (int i = 0; i < CACHE; i++)
        if (D.cache[i].path && D.cache[i].loc == loc && !strcmp(D.cache[i].path, path)) { D.cache[i].used = ++D.clock; return &D.cache[i]; }
    return NULL;
}

/* Reads the folder into the cache when it isn't there. On REMOTE_OK the lock is held and *c is the entry. */
static int listing(uint32_t loc, const char *path, Cached **c, RemoteError *err) {
    Drv v;
    int rc = at(loc, &v, err);
    if (rc != REMOTE_OK) return rc;
    lock();
    if ((*c = cached(loc, path)) != NULL) return REMOTE_OK;
    unlock();
    Names k = { 0 };
    for (double total = 1; rc == REMOTE_OK && k.rows < total;) {
        char more[60];
        int before = k.rows;
        snprintf(more, sizeof more, ",\"from\":%d,\"count\":%d", k.rows, PAGE);
        char *args = ask("folder", path, more);
        if (!args) { k.memory = true; break; }
        DiskRead *r;
        rc = run(&v, "fs_list", args, NULL, add, &k, &r, err);
        free(args);
        if (rc != REMOTE_OK) break;
        total = json_get_num(disk_read_result(r), "total", 0);
        disk_read_free(r);
        if (k.rows == before) break;
        if (k.rows > ENTRIES_MOST) { k.memory = true; break; }
    }
    if (k.memory) rc = fail(err, REMOTE_E_NO_MEMORY, "Not enough memory.");
    for (int i = 0; rc == REMOTE_OK && i < k.l.count; i++) k.l.items[i].name = k.l.names + k.off[i];
    free(k.off);
    char *copy = rc == REMOTE_OK ? malloc(strlen(path) + 1) : NULL;
    if (!copy) { remote_listing_free(&k.l); return rc != REMOTE_OK ? rc : fail(err, REMOTE_E_NO_MEMORY, "Not enough memory."); }
    strcpy(copy, path);
    lock();
    if ((*c = cached(loc, path)) != NULL) {  /* another worker was faster */
        remote_listing_free(&k.l);
        free(copy);
        return REMOTE_OK;
    }
    Cached *old = &D.cache[0];
    for (int i = 1; i < CACHE; i++) if (D.cache[i].used < old->used) old = &D.cache[i];
    cache_drop(old);
    *old = (Cached){ loc, copy, k.l, ++D.clock };
    *c = old;
    return REMOTE_OK;
}

int rodrive_list(uint32_t loc, const char *path, RemoteListing *out, RemoteError *err) {
    memset(out, 0, sizeof *out);
    Cached *c;
    int rc = listing(loc, path, &c, err);
    if (rc != REMOTE_OK) return rc;
    bool ok = copy_listing(&c->l, out);
    unlock();
    return ok ? REMOTE_OK : fail(err, REMOTE_E_NO_MEMORY, "Not enough memory.");
}

/* From the listing of the folder above: a copy of many files then needs one request for each folder. */
int rodrive_stat(uint32_t loc, const char *path, RemoteEntry *out, char *name, int name_cap, RemoteError *err) {
    memset(out, 0, sizeof *out);
    const char *leaf = strrchr(path, '/');
    leaf = leaf ? leaf + 1 : path;
    snprintf(name, (size_t)name_cap, "%s", leaf);
    out->name = name;
    if (!leaf[0]) {
        Drv v;
        out->kind = REMOTE_DIR;
        return at(loc, &v, err);
    }
    size_t n = (size_t)(leaf - path);
    char *up = malloc(n + 2);
    if (!up) return fail(err, REMOTE_E_NO_MEMORY, "Not enough memory.");
    memcpy(up, path, n);
    if (n > 1) n--;
    if (!n) up[n++] = '/';
    up[n] = 0;
    Cached *c;
    int rc = listing(loc, up, &c, err);
    free(up);
    if (rc != REMOTE_OK) return rc;
    rc = REMOTE_E_NOT_FOUND;
    for (int i = 0; i < c->l.count && rc != REMOTE_OK; i++) {
        if (strcmp(c->l.items[i].name, leaf)) continue;
        *out = c->l.items[i];
        out->name = name;
        rc = REMOTE_OK;
    }
    unlock();
    return rc == REMOTE_OK ? rc : fail(err, rc, "The drive has no such file or folder.");
}

typedef struct Bytes {
    uint8_t *b;
    uint32_t n, cap;
    uint64_t next;                           /* the offset of the next row */
    uint64_t sent;
    RemoteSink sink;
    void *user;
    bool bad;
} Bytes;

static int digit(int c) {
    return c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
}
static bool flush(Bytes *k) {
    if (!k->n) return true;
    bool go = k->sink(k->b, k->n, k->sent, k->user);
    k->sent += k->n;
    k->n = 0;
    return go;
}
static bool bytes(const JsonNode *row, void *user) {
    Bytes *k = user;
    const JsonNode *d = json_get(row, "data");
    const char *s = json_str(d);
    size_t n = d ? d->length : 0;
    if (!s || n % 4 || (uint64_t)json_get_num(row, "offset", -1) != k->next || n / 4 * 3 > k->cap) { k->bad = true; return false; }
    if (k->n + n / 4 * 3 > k->cap && !flush(k)) return false;
    for (size_t i = 0; i < n; i += 4) {
        int a = digit(s[i]), b = digit(s[i + 1]), c = digit(s[i + 2]), e = digit(s[i + 3]);
        bool last = i + 4 == n;
        if (a < 0 || b < 0 || (c < 0 && !(last && s[i + 2] == '=' && s[i + 3] == '=')) || (e < 0 && !(last && s[i + 3] == '='))) { k->bad = true; return false; }
        uint32_t v = (uint32_t)a << 18 | (uint32_t)b << 12 | (uint32_t)(c < 0 ? 0 : c) << 6 | (uint32_t)(e < 0 ? 0 : e);
        int take = c < 0 ? 1 : e < 0 ? 2 : 3;
        for (int j = 0; j < take; j++) k->b[k->n++] = (uint8_t)(v >> (16 - 8 * j));
        k->next += (uint64_t)take;
    }
    return true;
}

int rodrive_read(uint32_t loc, const char *path, uint64_t offset, uint64_t len, RemoteSink sink, void *user, RemoteError *err) {
    Bytes k = { .cap = REMOTE_CHUNK, .next = offset, .sent = offset, .sink = sink, .user = user };
    k.b = malloc(k.cap);
    if (!k.b) return fail(err, REMOTE_E_NO_MEMORY, "Not enough memory.");
    uint64_t end = len > UINT64_MAX - offset ? UINT64_MAX : offset + len;
    int rc = REMOTE_OK;
    while (k.next < end) {
        Drv v;
        if ((rc = at(loc, &v, err)) != REMOTE_OK) break;    /* each time: the drive can go away in a long copy */
        uint64_t before = k.next, want = end - k.next < PIECE ? end - k.next : PIECE;
        char more[80];
        snprintf(more, sizeof more, ",\"offset\":%llu,\"length\":%llu", (unsigned long long)k.next, (unsigned long long)want);
        char *args = ask("path", path, more);
        if (!args) { rc = fail(err, REMOTE_E_NO_MEMORY, "Not enough memory."); break; }
        DiskRead *r;
        rc = run(&v, "fs_read", args, NULL, bytes, &k, &r, err);
        free(args);
        if (rc != REMOTE_OK) break;
        double size = json_get_num(disk_read_result(r), "size", 0);
        disk_read_free(r);
        if (size >= 0 && (uint64_t)size < end) end = (uint64_t)size;
        if (k.next == before && k.next < end) { k.bad = true; break; }
    }
    if (k.bad) rc = fail(err, REMOTE_E_PROTOCOL, "The answer of the disk reader isn't valid.");
    else if (rc == REMOTE_OK && !flush(&k)) rc = fail(err, REMOTE_E_CANCELLED, "Stopped.");
    free(k.b);
    return rc;
}
