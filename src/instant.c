/* instant.c: the engine of instant files (instant.h). */
#include "instant.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "plat/plat_file.h"
#include "plat/plat_instant.h"
#include "plat/plat_proc.h"
#include "plat/plat_time.h"
#include "util.h"

#define JOB_MAGIC 0x314A4943u          /* "CIJ1" */
#define STATUS_MAGIC 0x31534943u
#define NOW_MAGIC 0x314E4943u
#define PATH_CAP 32768
#define MAX_ITEMS 1000000u
#define MAX_POOL (512u << 20)
#define SPARE_BYTES (256ull << 20)     /* the space that a job leaves on the target */
/* The attributes that a new top folder gets from its source at the end. They are in the bits 8 and up of JobRoot.made. */
#define ROOT_ATTRS (PLAT_ATTR_READONLY | PLAT_ATTR_HIDDEN | PLAT_ATTR_SYSTEM)
#define MB (1ull << 20)

/* ---- the job file -------------------------------------------------------------------------------------------------- */

/* All text is in one pool of characters, and the records have offsets into it. The file is only for this computer, so it
 * has the byte order and the character size of this computer. */
typedef struct JobHead {
    uint32_t magic, size;              /* size: of this record, which also checks the character size */
    uint64_t id, bytes, largest, pool;
    uint32_t roots, tops, items, files;
    uint32_t dest, char_size;
    uint64_t dest_volume;
} JobHead;
typedef struct JobRoot { uint32_t path, first, count, made; } JobRoot;   /* made: not 0 when the root is a new folder of this job */
typedef struct JobTop {
    uint32_t from, to, volume_root, slow;
    uint64_t volume;
    uint8_t id[16];                    /* the file id of the source: a renamed or deleted (Recycle Bin) source is found */
} JobTop;
typedef struct JobItem {
    uint32_t rel, top;                 /* the path below the root; the source that it belongs to */
    uint32_t src, skip;                /* the first value of rel; its characters that are in the path of the source */
    uint32_t attrs, unused;
    uint64_t size, created, written;
} JobItem;

struct InstantPlan {
    JobHead h;
    JobRoot *roots;
    JobTop *tops;
    JobItem *items;
    wchar_t *pool;
    uint32_t roots_cap, tops_cap, items_cap;
    uint64_t pool_cap;
    PlatAtomic *cancel;
    uint64_t now;
    PlatErr why;
};

static bool grow(void **p, uint64_t need, uint64_t *cap, size_t each) {
    if (need <= *cap) return true;
    uint64_t c = *cap ? *cap * 2 : 64;
    while (c < need) c *= 2;
    void *q = realloc(*p, (size_t)(c * each));
    if (!q) return false;
    *p = q;
    *cap = c;
    return true;
}
static bool grow32(void **p, uint32_t need, uint32_t *cap, size_t each) {
    uint64_t c = *cap;
    bool ok = grow(p, need, &c, each);
    *cap = (uint32_t)c;
    return ok;
}

static uint32_t put_text(InstantPlan *p, const wchar_t *a, const wchar_t *b) {   /* a, or a + separator + b */
    size_t na = wcslen(a), nb = b ? wcslen(b) : 0, sep = b && na ? 1 : 0, n = na + sep + nb + 1;
    if (p->h.pool + n > MAX_POOL / sizeof(wchar_t) || !grow((void **)&p->pool, p->h.pool + n, &p->pool_cap, sizeof *p->pool)) {
        p->why = PLAT_ERR_NOT_ENOUGH_MEMORY;
        return 0;
    }
    uint32_t at = (uint32_t)p->h.pool;
    wchar_t *d = p->pool + at;
    wmemcpy(d, a, na);
    if (sep) d[na] = PLAT_SEP;
    if (b) wmemcpy(d + na + sep, b, nb);
    d[n - 1] = 0;
    p->h.pool += n;
    return at;
}

static bool put_item(InstantPlan *p, uint32_t top, uint32_t rel, uint32_t skip, uint32_t attrs, uint64_t size, uint64_t written) {
    if (p->why) return false;
    if (p->h.items >= MAX_ITEMS || !grow32((void **)&p->items, p->h.items + 1, &p->items_cap, sizeof *p->items)) {
        p->why = PLAT_ERR_NOT_ENOUGH_MEMORY;
        return false;
    }
    p->items[p->h.items++] = (JobItem){ .rel = rel, .top = top, .src = rel, .skip = skip, .attrs = attrs, .size = size,
                                        .created = p->now, .written = written };
    if (!(attrs & PLAT_ATTR_DIRECTORY)) {
        p->h.files++;
        p->h.bytes += size;
        if (size > p->h.largest) p->h.largest = size;
    }
    return true;
}

/* ---- the look through the sources ----------------------------------------------------------------------------------- */

/* An item that needs more than its bytes: a link, an encrypted file, or a file that is only in a cloud. */
static bool special(uint32_t attrs) {
    return (attrs & (PLAT_ATTR_REPARSE_POINT | PLAT_ATTR_ENCRYPTED | PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_OPEN |
                     PLAT_ATTR_RECALL_ON_DATA_ACCESS)) != 0;
}

/* The files of a folder come one after the other, then its folders. rel: the folder in the pool. A folder that an earlier job
 * still fills is refused, so an ordinary copy does the work. */
static bool scan_folder(InstantPlan *p, uint32_t top, uint32_t rel, uint32_t skip, wchar_t *path, size_t len, int depth) {
    if (depth > 200) { p->why = PLAT_ERR_FILENAME_EXCED_RANGE; return false; }
    if (plat_instant_covers(path)) { p->why = PLAT_ERR_NOT_SUPPORTED; return false; }
    PlatDir *d = plat_dir_open(path, PLAT_DIR_LARGE_FETCH);
    if (!d) { p->why = plat_last_error(); if (!p->why) p->why = PLAT_ERR_GEN_FAILURE; return false; }
    PlatDirEntry e;
    uint32_t *sub = NULL, subs = 0, cap = 0;       /* the items that are folders */
    while (!p->why && plat_dir_next(d, &e)) {
        if (!wcscmp(e.name, L".") || !wcscmp(e.name, L"..")) continue;
        if (p->cancel && plat_atomic_get(p->cancel)) p->why = PLAT_ERR_CANCELLED;
        else if (special(e.attrs)) p->why = PLAT_ERR_NOT_SUPPORTED;
        if (p->why) break;
        bool dir = (e.attrs & PLAT_ATTR_DIRECTORY) != 0;
        wchar_t *base = p->pool + rel;
        size_t n = wcslen(base);
        wchar_t *copy = n ? malloc((n + 1) * sizeof *copy) : NULL;   /* the pool can move in put_text */
        if (n && !copy) { p->why = PLAT_ERR_NOT_ENOUGH_MEMORY; break; }
        if (n) wmemcpy(copy, base, n + 1);
        uint32_t at = put_text(p, n ? copy : L"", e.name);
        free(copy);
        if (dir) {
            if (!grow32((void **)&sub, subs + 1, &cap, sizeof *sub)) p->why = PLAT_ERR_NOT_ENOUGH_MEMORY;
            else sub[subs++] = at;
        } else {
            size_t k = wcslen(e.name);
            if (!e.size && len + k + 2 <= PATH_CAP) {
                path[len] = PLAT_SEP;
                wmemcpy(path + len + 1, e.name, k + 1);
                if (plat_instant_no_file(path)) p->why = PLAT_ERR_NOT_SUPPORTED;
                path[len] = 0;
            }
            put_item(p, top, at, skip, e.attrs, e.size, e.written);
        }
    }
    if (!p->why && plat_last_error() != PLAT_ERR_NO_MORE_FILES) p->why = plat_last_error();
    plat_dir_close(d);
    for (uint32_t i = 0; i < subs && !p->why; i++) {
        const wchar_t *name = path_leaf(p->pool + sub[i]);
        size_t n = wcslen(name);
        if (len + n + 2 > PATH_CAP) { p->why = PLAT_ERR_FILENAME_EXCED_RANGE; break; }
        PlatStat st = { 0 };
        path[len] = PLAT_SEP;
        wmemcpy(path + len + 1, name, n + 1);
        if (!plat_stat(path, &st)) p->why = plat_last_error();
        else if (put_item(p, top, sub[i], skip, st.attrs, 0, st.written)) scan_folder(p, top, sub[i], skip, path, len + 1 + n, depth + 1);
        path[len] = 0;
    }
    free(sub);
    return !p->why;
}

static bool volume_of(const wchar_t *path, wchar_t *root, int cap, uint64_t *volume) {
    PlatFileInfo fi;
    if (!plat_volume_root(path, root, cap) || !plat_path_info(root, false, &fi)) return false;
    *volume = fi.volume;
    return true;
}

static bool same_text(const wchar_t *a, const wchar_t *b, size_t n) {
#ifdef _WIN32
    return !_wcsnicmp(a, b, n);
#else
    return !wcsncmp(a, b, n);
#endif
}

InstantPlan *instant_scan(const wchar_t *const *from, int n, const wchar_t *dest, PlatAtomic *cancel, PlatErr *why) {
    PlatErr none;
    if (!why) why = &none;
    *why = PLAT_ERR_NOT_ENOUGH_MEMORY;
    InstantPlan *p = calloc(1, sizeof *p);
    wchar_t *buf = malloc(3 * PATH_CAP * sizeof *buf), *long_from = buf + PATH_CAP, *vol = buf + 2 * PATH_CAP;
    if (!p || !buf) { free(p); free(buf); return NULL; }
    p->cancel = cancel;
    p->now = plat_time_now();
    p->h.magic = JOB_MAGIC;
    p->h.size = sizeof p->h;
    p->h.char_size = sizeof(wchar_t);
    put_text(p, L"", NULL);                         /* offset 0 is the empty text */
    p->h.dest = put_text(p, dest, NULL);
    bool loose = false;
    const bool own_roots = plat_instant_files_only();
    for (int i = 0; i < n && !p->why; i++) {
        PlatStat st;
        path_for_api(long_from, PATH_CAP, from[i]);
        if (!plat_stat(long_from, &st)) p->why = plat_last_error();
        else if (special(st.attrs) || path_is_root(from[i]) || plat_instant_covers(long_from) || (!st.size && plat_instant_no_file(long_from))) p->why = PLAT_ERR_NOT_SUPPORTED;
        else if (!(st.attrs & PLAT_ATTR_DIRECTORY)) loose = true;
        /* a folder cannot go into itself */
        size_t len = wcslen(from[i]);
        if (!p->why && same_text(dest, from[i], len) && (!dest[len] || dest[len] == PLAT_SEP)) p->why = PLAT_ERR_CIRCULAR_DEPENDENCY;
    }
    if (n < 1) p->why = PLAT_ERR_INVALID_PARAMETER;
    /* Each new folder is a root of its own, and the other items of the target stay out of the job. Loose files have the target
     * folder as their root. On Windows that root has the new folders too, because a root cannot be in another one. */
    if (!p->why) p->why = plat_instant_can(dest, !loose);
    if (!p->why && !volume_of(dest, vol, PATH_CAP, &p->h.dest_volume)) p->why = plat_last_error();
    if (!p->why && loose) {
        if (!grow32((void **)&p->roots, 1, &p->roots_cap, sizeof *p->roots)) p->why = PLAT_ERR_NOT_ENOUGH_MEMORY;
        else p->roots[p->h.roots++] = (JobRoot){ .path = p->h.dest };
    }
    /* with a shared root the loose files come first, so that they are in one group */
    for (int pass = loose ? 0 : 1; pass < 2 && !p->why; pass++) {
        for (int i = 0; i < n && !p->why; i++) {
            PlatStat st;
            path_for_api(long_from, PATH_CAP, from[i]);
            if (!plat_stat(long_from, &st)) { p->why = plat_last_error(); break; }
            bool dir = (st.attrs & PLAT_ATTR_DIRECTORY) != 0;
            if (dir != (pass == 1)) continue;
            const wchar_t *leaf = path_leaf(from[i]);
            size_t dn = wcslen(dest);
            while (dn && dest[dn - 1] == PLAT_SEP) dn--;
            if (dn + wcslen(leaf) + 2 > PATH_CAP) { p->why = PLAT_ERR_FILENAME_EXCED_RANGE; break; }
            JobTop t = { 0 };
            t.from = put_text(p, long_from, NULL);
            swprintf(buf, PATH_CAP, L"%.*ls" PLAT_SEPW L"%ls", (int)dn, dest, leaf);
            t.to = put_text(p, buf, NULL);
            if (!p->why && plat_attrs(buf) != PLAT_ATTR_INVALID) p->why = PLAT_ERR_ALREADY_EXISTS;
            if (!p->why && !volume_of(long_from, vol, PATH_CAP, &t.volume)) p->why = plat_last_error();
            PlatFileInfo fi;
            if (!p->why && plat_path_info(long_from, true, &fi)) memcpy(t.id, fi.id, 16);
            if (p->why) break;
            t.volume_root = put_text(p, vol, NULL);
            PlatDriveType kind = plat_drive_type(vol);
            t.slow = kind == PLAT_DRIVE_REMOVABLE || kind == PLAT_DRIVE_REMOTE || kind == PLAT_DRIVE_CDROM;
            if (!grow32((void **)&p->tops, p->h.tops + 1, &p->tops_cap, sizeof *p->tops)) { p->why = PLAT_ERR_NOT_ENOUGH_MEMORY; break; }
            uint32_t top = p->h.tops++;
            p->tops[top] = t;
            uint32_t rel = 0, skip = 0;
            if (loose && !(dir && own_roots)) {
                rel = put_text(p, leaf, NULL);
                skip = (uint32_t)wcslen(leaf);
                put_item(p, top, rel, skip, st.attrs, dir ? 0 : st.size, st.written);
            } else {
                if (!grow32((void **)&p->roots, p->h.roots + 1, &p->roots_cap, sizeof *p->roots)) { p->why = PLAT_ERR_NOT_ENOUGH_MEMORY; break; }
                p->roots[p->h.roots++] = (JobRoot){ .path = t.to, .first = p->h.items, .made = 1 | (st.attrs & ROOT_ATTRS) << 8 };
            }
            if (dir && !p->why) {
                wcscpy(buf, long_from);
                scan_folder(p, top, rel, skip, buf, wcslen(buf), 0);
            }
            if (!p->why) p->roots[p->h.roots - 1].count = p->h.items - p->roots[p->h.roots - 1].first;
        }
    }
    uint64_t avail = 0;
    if (!p->why && !plat_disk_space(dest, &avail, NULL, NULL)) p->why = plat_last_error();
    if (!p->why && avail < p->h.bytes + (uint64_t)p->h.items * 4096 + SPARE_BYTES) p->why = PLAT_ERR_DISK_FULL;
    free(buf);
    *why = p->why;
    if (!p->why) return p;
    instant_plan_free(p);
    return NULL;
}

void instant_plan_free(InstantPlan *p) {
    if (!p) return;
    free(p->roots);
    free(p->tops);
    free(p->items);
    free(p->pool);
    free(p);
}

InstantTotals instant_totals(const InstantPlan *p) {
    InstantTotals t = { .bytes = p->h.bytes, .largest = p->h.largest, .files = p->h.files, .folders = p->h.items - p->h.files };
    for (uint32_t i = 0; i < p->h.tops; i++) if (p->tops[i].slow) t.slow_source = true;
    return t;
}

bool instant_worth(const InstantTotals *t) {
    if (t->slow_source) return t->bytes >= 32 * MB || t->files >= 500;
    return t->bytes >= 2048 * MB || t->files >= 20000;   /* an ordinary copy of less takes a few seconds */
}

/* ---- the job folder ----------------------------------------------------------------------------------------------------- */

/* <state>/instant, <state>/instant/<id> or a file in it */
static bool job_path(wchar_t *out, const wchar_t *state_dir, uint64_t id, const wchar_t *name) {
    int n = id ? swprintf(out, PATH_CAP, L"%ls" PLAT_SEPW L"instant" PLAT_SEPW L"%016llx%ls%ls", state_dir, (unsigned long long)id,
                          name ? PLAT_SEPW : L"", name ? name : L"")
               : swprintf(out, PATH_CAP, L"%ls" PLAT_SEPW L"instant%ls%ls", state_dir, name ? PLAT_SEPW : L"", name ? name : L"");
    return n > 0;
}
static wchar_t *job_path_new(const wchar_t *state_dir, uint64_t id, const wchar_t *name) {
    wchar_t *p = malloc(PATH_CAP * sizeof *p);
    if (p && !job_path(p, state_dir, id, name)) { free(p); p = NULL; }
    return p;
}

static bool folder_ready(const wchar_t *dir) {
    PlatErr e = plat_make_dirs(dir);
    return !e || ((e == PLAT_ERR_ALREADY_EXISTS || e == PLAT_ERR_FILE_EXISTS) && plat_attrs(dir) != PLAT_ATTR_INVALID);
}

bool instant_submit(InstantPlan *p, const wchar_t *state_dir, uint64_t *id) {
    if (!plat_random(&p->h.id, sizeof p->h.id)) return false;
    p->h.id |= 1;                                   /* never 0 */
    wchar_t *dir = job_path_new(state_dir, p->h.id, NULL), *tmp = job_path_new(state_dir, p->h.id, L"job.new"),
            *job = job_path_new(state_dir, p->h.id, L"job");
    bool ok = dir && tmp && job && folder_ready(dir);
    PlatFile *f = ok ? plat_file_open(tmp, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS) : NULL;
    ok = f && plat_file_write_all(f, &p->h, sizeof p->h) && plat_file_write_all(f, p->roots, p->h.roots * sizeof *p->roots) &&
         plat_file_write_all(f, p->tops, p->h.tops * sizeof *p->tops) &&
         (!p->h.items || plat_file_write_all(f, p->items, p->h.items * sizeof *p->items)) &&
         plat_file_write_all(f, p->pool, (size_t)p->h.pool * sizeof *p->pool) && plat_file_flush(f);
    if (f) plat_file_close(f);
    /* the helper takes a job when the file has its last name, so it never reads a part of a job */
    ok = ok && plat_move(tmp, job, PLAT_MOVE_WRITE_THROUGH);
    if (!ok && tmp && dir) { PlatErr e = plat_last_error(); plat_delete_file(tmp); plat_remove_dir(dir); plat_set_last_error(e); }
    if (ok) *id = p->h.id;
    free(dir);
    free(tmp);
    free(job);
    return ok;
}

static bool text_ok(const InstantPlan *p, uint32_t at) { return at < p->h.pool; }

static InstantPlan *job_load(const wchar_t *state_dir, uint64_t id) {
    wchar_t *path = job_path_new(state_dir, id, L"job");
    PlatFile *f = path ? plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_READ | PLAT_SHARE_DELETE | PLAT_OPEN_SEQUENTIAL) : NULL;
    free(path);
    if (!f) return NULL;
    InstantPlan *p = calloc(1, sizeof *p);
    uint64_t size = 0;
    bool ok = p && plat_file_size(f, &size) && plat_file_read_all(f, &p->h, sizeof p->h) && p->h.magic == JOB_MAGIC &&
              p->h.size == sizeof p->h && p->h.char_size == sizeof(wchar_t) && p->h.id == id && p->h.items <= MAX_ITEMS &&
              p->h.roots <= MAX_ITEMS && p->h.tops <= MAX_ITEMS && p->h.pool && p->h.pool <= MAX_POOL &&
              size == sizeof p->h + (uint64_t)p->h.roots * sizeof *p->roots + (uint64_t)p->h.tops * sizeof *p->tops +
                          (uint64_t)p->h.items * sizeof *p->items + p->h.pool * sizeof *p->pool;
    if (ok) {
        p->roots = calloc(p->h.roots + 1u, sizeof *p->roots);
        p->tops = calloc(p->h.tops + 1u, sizeof *p->tops);
        p->items = calloc(p->h.items + 1u, sizeof *p->items);
        p->pool = malloc((size_t)p->h.pool * sizeof *p->pool);
        ok = p->roots && p->tops && p->items && p->pool && plat_file_read_all(f, p->roots, p->h.roots * sizeof *p->roots) &&
             plat_file_read_all(f, p->tops, p->h.tops * sizeof *p->tops) &&
             (!p->h.items || plat_file_read_all(f, p->items, p->h.items * sizeof *p->items)) &&
             plat_file_read_all(f, p->pool, (size_t)p->h.pool * sizeof *p->pool) && !p->pool[p->h.pool - 1];
    }
    plat_file_close(f);
    for (uint32_t i = 0; ok && i < p->h.roots; i++)
        ok = text_ok(p, p->roots[i].path) && (uint64_t)p->roots[i].first + p->roots[i].count <= p->h.items;
    for (uint32_t i = 0; ok && i < p->h.tops; i++)
        ok = text_ok(p, p->tops[i].from) && text_ok(p, p->tops[i].to) && text_ok(p, p->tops[i].volume_root);
    for (uint32_t i = 0; ok && i < p->h.items; i++) {
        const JobItem *it = &p->items[i];
        ok = text_ok(p, it->rel) && text_ok(p, it->src) && it->top < p->h.tops && it->skip <= wcslen(p->pool + it->src);
    }
    if (ok) ok = text_ok(p, p->h.dest);
    if (!ok) { instant_plan_free(p); return NULL; }
    return p;
}

static uint32_t sum_of(const void *data, size_t n) {
    const uint8_t *b = data;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 16777619u;
    return h;
}
static uint32_t status_sum(const InstantStatus *s) { return sum_of(s, offsetof(InstantStatus, sum)); }

/* The file "status" has two records. The second one came later, so a program that knows only the first one can read it. */
typedef struct NowRecord { FastFile file[FASTCOPY_LANES]; uint32_t magic, sum; } NowRecord;
typedef struct StatusFile { InstantStatus status; NowRecord now; } StatusFile;
static bool status_ok(const void *r) { const InstantStatus *s = r; return s->magic == STATUS_MAGIC && s->sum == status_sum(s); }
static bool now_ok(const void *r) { const NowRecord *n = r; return n->magic == NOW_MAGIC && n->sum == sum_of(n, offsetof(NowRecord, sum)); }

static bool record_read(const wchar_t *state_dir, uint64_t id, uint64_t at, void *out, uint32_t size, bool (*good)(const void *)) {
    wchar_t *path = job_path_new(state_dir, id, L"status");
    PlatFile *f = path ? plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_ALL) : NULL;
    free(path);
    if (!f) return false;
    bool ok = false;
    /* the helper writes the record in place, so a read can get two halves: the sum tells it */
    for (int i = 0; i < 5 && !ok; i++) {
        uint32_t got = 0;
        ok = plat_file_read_at(f, at, out, size, &got) && got == size && good(out);
        if (!ok && got == size) plat_sleep(1);
        else if (!ok) break;
    }
    plat_file_close(f);
    return ok;
}

bool instant_status(const wchar_t *state_dir, uint64_t id, InstantStatus *out) {
    return record_read(state_dir, id, 0, out, sizeof *out, status_ok);
}

bool instant_now(const wchar_t *state_dir, uint64_t id, FastFile now[FASTCOPY_LANES]) {
    NowRecord r;
    memset(now, 0, FASTCOPY_LANES * sizeof *now);
    if (!record_read(state_dir, id, offsetof(StatusFile, now), &r, sizeof r, now_ok)) return false;
    memcpy(now, r.file, sizeof r.file);
    return true;
}

bool instant_stop(const wchar_t *state_dir, uint64_t id) {
    wchar_t *path = job_path_new(state_dir, id, L"stop");
    PlatFile *f = path ? plat_file_open(path, PLAT_OPEN_WRITE | PLAT_OPEN_ALWAYS | PLAT_SHARE_ALL) : NULL;
    free(path);
    if (f) plat_file_close(f);
    return f != NULL;
}

bool instant_forget(const wchar_t *state_dir, uint64_t id) {
    static const wchar_t *const names[] = { L"stop", L"done", L"moves", L"roots", L"job.new", L"job", L"status" };
    InstantStatus s;
    if (!instant_status(state_dir, id, &s) || !instant_ended(s.state)) return false;
    /* the status goes last: a job folder without a status looks like a new job */
    for (int i = 0; i < countof(names); i++) {
        wchar_t *path = job_path_new(state_dir, id, names[i]);
        if (path) plat_delete_file(path);
        free(path);
    }
    wchar_t *dir = job_path_new(state_dir, id, NULL);
    bool ok = dir && plat_remove_dir(dir);
    free(dir);
    return ok;
}

int instant_jobs(const wchar_t *state_dir, uint64_t *ids, int cap) {
    wchar_t *dir = job_path_new(state_dir, 0, NULL);
    PlatDir *d = dir ? plat_dir_open(dir, 0) : NULL;
    free(dir);
    int n = 0;
    PlatDirEntry e;
    while (d && n < cap && plat_dir_next(d, &e)) {
        wchar_t *end;
        if (!(e.attrs & PLAT_ATTR_DIRECTORY) || wcslen(e.name) != 16) continue;
        uint64_t id = wcstoull(e.name, &end, 16);
        if (*end || !id) continue;
        wchar_t *job = job_path_new(state_dir, id, L"job");
        if (job && plat_attrs(job) != PLAT_ATTR_INVALID) ids[n++] = id;
        free(job);
    }
    if (d) plat_dir_close(d);
    return n;
}

bool instant_exists(const wchar_t *state_dir, uint64_t id) {
    wchar_t *job = job_path_new(state_dir, id, L"job");
    bool yes = true;
    if (job && plat_attrs(job) == PLAT_ATTR_INVALID) {   /* another error does not tell that the file is gone */
        PlatErr e = plat_last_error();
        yes = e != PLAT_ERR_FILE_NOT_FOUND && e != PLAT_ERR_PATH_NOT_FOUND;
    }
    free(job);
    return yes;
}

bool instant_items(const wchar_t *state_dir, uint64_t id, InstantItems *out) {
    memset(out, 0, sizeof *out);
    InstantPlan *p = job_load(state_dir, id);
    if (!p) return false;
    out->dest = w_dup(p->pool + p->h.dest);
    out->from = calloc(p->h.tops + 1u, sizeof *out->from);
    out->to = calloc(p->h.tops + 1u, sizeof *out->to);
    bool ok = out->dest && out->from && out->to;
    wchar_t *job = job_path_new(state_dir, id, L"job");
    PlatStat st;
    if (job && plat_stat(job, &st)) out->begun = st.written;
    free(job);
    for (uint32_t i = 0; ok && i < p->h.tops; i++) {
        const wchar_t *f = p->pool + p->tops[i].from;
        wchar_t *plain = NULL;                      /* without the long form of Windows */
        if (!wcsncmp(f, L"\\\\?\\UNC\\", 8)) { plain = w_dup(f + 6); if (plain) plain[0] = PLAT_SEP; }
        else plain = w_dup(!wcsncmp(f, L"\\\\?\\", 4) ? f + 4 : f);
        out->from[i] = plain;
        out->to[i] = w_dup(p->pool + p->tops[i].to);
        ok = out->from[i] && out->to[i];
        out->n = (int)i + 1;
    }
    instant_plan_free(p);
    if (!ok) instant_items_free(out);
    return ok;
}

void instant_items_free(InstantItems *it) {
    for (int i = 0; i < it->n; i++) { free(it->from[i]); free(it->to[i]); }
    free(it->from);
    free(it->to);
    free(it->dest);
    memset(it, 0, sizeof *it);
}

static bool helper_args(wchar_t *out, int cap, int *n, const wchar_t *state_dir) {
    return win_arg_append(out, cap, n, L"--state") && win_arg_append(out, cap, n, state_dir);
}

bool instant_launch(const wchar_t *exe, const wchar_t *state_dir) {
    wchar_t *cmd = malloc(PATH_CAP * sizeof *cmd);
    int n = 0;
    bool ok = cmd && win_arg_append(cmd, PATH_CAP, &n, exe) && helper_args(cmd, PATH_CAP, &n, state_dir);
    if (ok) {
        PlatProcSpec s = { .exe = exe, .cmdline = cmd, .flags = PLAT_PROC_NO_WINDOW };
        PlatProc *p = plat_proc_start(&s);
        ok = p != NULL;
        if (p) plat_proc_free(p);
    }
    free(cmd);
    return ok;
}

/* ---- the work ------------------------------------------------------------------------------------------------------------- */

enum { IT_WAIT, IT_BUSY, IT_DONE, IT_AWAY, IT_FAILED };   /* AWAY: the user deleted or moved it */
enum { SOURCES = 8, WORKERS = 10, WORKERS_SLOW = 4, WANTED = 16 };

typedef struct Source { uint32_t item; int refs; uint64_t used; PlatFile *f; } Source;

typedef struct Job Job;
typedef struct Root {
    Job *job;
    PlatInstant *p;
    PlatInstantItem *items;
    uint32_t first, count;
    bool settled;
    wchar_t *path;                     /* where the folder is now */
    uint8_t id[16];                    /* its file id: the user can rename the folder while no helper runs */
    bool has_id;
} Root;

struct Job {
    InstantPlan *plan;
    const InstantOptions *opt;
    const wchar_t *state_dir;
    uint64_t id;
    Root *roots;
    uint8_t *state, *tries;
    uint64_t *got;
    wchar_t **from;                    /* for each source: its path now (lock) */
    PlatAtomic *read_error;            /* for each item: the last error of a read of its source */
    PlatLock lock;                     /* all that follows */
    PlatCond change;
    uint32_t *queue, queued, next;
    uint32_t wanted[WANTED];           /* the items that a program waits for go first */
    int wanted_n;
    int urgent, no_source, full;
    bool large_busy;
    uint32_t busy[WORKERS];            /* what each worker copies now: the item + 1, or 0 */
    Source src[SOURCES];
    uint64_t src_used, limit_next;
    InstantStatus st;
    PlatFile *log, *moves, *status_file, *ids;
    PlatAtomic stop, quit, target_away;
    PlatAtomic force;                  /* a stop completes this item first */
    PlatThread *thread;
    PlatAtomic ended;
    Job *link;
};

static const wchar_t *txt(const Job *j, uint32_t at) { return j->plan->pool + at; }

/* The path of the source of an item. */
static bool source_path(Job *j, uint32_t g, wchar_t *out, int cap) {
    const JobItem *it = &j->plan->items[g];
    const wchar_t *rest = txt(j, it->src) + it->skip;
    if (*rest == PLAT_SEP) rest++;
    wchar_t *plain = malloc(PATH_CAP * sizeof *plain);
    if (!plain) return false;
    plat_lock_shared(&j->lock);
    const wchar_t *from = j->from[it->top];
    int n = *rest ? swprintf(plain, PATH_CAP, L"%ls" PLAT_SEPW L"%ls", from, rest) : swprintf(plain, PATH_CAP, L"%ls", from);
    plat_unlock_shared(&j->lock);
    /* a file deep below a short top can have a long path, which needs the long form (up to 8 characters more) */
    bool ok = n > 0 && n < PATH_CAP - 8 && n + (n >= 240 ? 8 : 0) < cap;
    if (ok) path_for_api(out, cap, plain);
    free(plain);
    return ok;
}

static bool is_away(const wchar_t *volume_root, uint64_t volume) {
    PlatFileInfo fi;
    return !plat_path_info(volume_root, false, &fi) || fi.volume != volume;
}

static bool halted(Job *j) { return plat_atomic_get(&j->quit) || (plat_atomic_get(&j->stop) && !plat_atomic_get(&j->force)); }

/* Waits, but not longer than a stop. */
static void rest(Job *j, uint32_t ms) {
    for (uint32_t t = 0; t < ms && !halted(j); t += 50) plat_sleep(50);
}

/* ---- the source */

static bool same_version(PlatFile *f, const JobItem *it) {
    PlatFileInfo fi;
    return plat_file_info(f, &fi) && fi.size == it->size && fi.written == it->written;
}

static PlatErr source_open(Job *j, uint32_t g, PlatFile **out) {
    wchar_t *path = malloc(PATH_CAP * sizeof *path);
    *out = NULL;
    if (!path) return PLAT_ERR_NOT_ENOUGH_MEMORY;
    PlatErr e = PLAT_ERR_FILENAME_EXCED_RANGE;
    if (source_path(j, g, path, PATH_CAP)) {
        PlatFile *f = plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_ALL | PLAT_OPEN_SEQUENTIAL);
        e = f ? PLAT_ERR_SUCCESS : plat_last_error();
        if (f && !same_version(f, &j->plan->items[g])) { plat_file_close(f); f = NULL; e = PLAT_ERR_INVALID_DATA; }
        if (!f && !e) e = PLAT_ERR_GEN_FAILURE;
        *out = f;
    }
    free(path);
    return e;
}

/* A large file stays open between its reads. */
static PlatErr source_get(Job *j, uint32_t g, Source **slot, PlatFile **file) {
    *slot = NULL;
    plat_lock(&j->lock);
    for (int i = 0; i < SOURCES; i++) {
        Source *s = &j->src[i];
        if (s->f && s->item == g) {
            s->refs++;
            s->used = ++j->src_used;
            *slot = s;
            *file = s->f;
            plat_unlock(&j->lock);
            return PLAT_ERR_SUCCESS;
        }
    }
    plat_unlock(&j->lock);
    PlatErr e = source_open(j, g, file);
    if (e) return e;
    PlatFile *old = NULL;
    plat_lock(&j->lock);
    Source *s = NULL;
    for (int i = 0; i < SOURCES; i++) {
        if (j->src[i].refs) continue;
        if (!s || !j->src[i].f || (s->f && j->src[i].used < s->used)) s = &j->src[i];
        if (!s->f) break;
    }
    if (s) {
        old = s->f;
        *s = (Source){ .item = g, .refs = 1, .used = ++j->src_used, .f = *file };
        *slot = s;
    }
    plat_unlock(&j->lock);
    if (old) plat_file_close(old);
    return PLAT_ERR_SUCCESS;
}

static void source_release(Job *j, Source *s, PlatFile *f, bool close) {
    PlatFile *old = NULL;
    if (!s) { plat_file_close(f); return; }
    plat_lock(&j->lock);
    if (close) s->used = 0;                          /* the last user closes it */
    if (!--s->refs && !s->used) { old = s->f; s->f = NULL; }
    plat_unlock(&j->lock);
    if (old) plat_file_close(old);
}

static void sources_close(Job *j) {
    for (int i = 0; i < SOURCES; i++) {
        PlatFile *old = NULL;
        plat_lock(&j->lock);
        if (!j->src[i].refs) { old = j->src[i].f; j->src[i].f = NULL; }
        else j->src[i].used = 0;
        plat_unlock(&j->lock);
        if (old) plat_file_close(old);
    }
}

static void limit(Job *j, uint32_t n) {
    if (!j->opt->limit_kb) return;
    plat_lock(&j->lock);
    uint64_t now = plat_ticks_ms();
    if (j->limit_next < now) j->limit_next = now;
    j->limit_next += (uint64_t)n * 1000 / 1024 / j->opt->limit_kb;
    uint64_t until = j->limit_next;
    plat_unlock(&j->lock);
    while (plat_ticks_ms() < until && !halted(j)) plat_sleep(5);
}

static PlatErr host_read(void *user, uint32_t item, uint64_t off, void *buf, uint32_t n, bool urgent) {
    Root *r = user;
    Job *j = r->job;
    uint32_t g = r->first + item;
    if (halted(j)) return PLAT_ERR_OPERATION_ABORTED;
    plat_lock(&j->lock);
    if (urgent) {
        j->urgent++;
        bool known = false;
        for (int i = 0; i < j->wanted_n; i++) known |= j->wanted[i] == g;
        if (!known && j->state[g] == IT_WAIT && j->wanted_n < WANTED) j->wanted[j->wanted_n++] = g;
    } else {
        /* a program that waits goes first, but the copy still gets a part of the time */
        uint64_t end = plat_ticks_ms() + 250;
        while (j->urgent && plat_ticks_ms() < end) plat_cond_wait(&j->change, &j->lock, 50);
    }
    uint64_t size = j->plan->items[g].size;
    plat_unlock(&j->lock);

    Source *s = NULL;
    PlatFile *f = NULL;
    PlatErr e = off + n <= size ? source_get(j, g, &s, &f) : PLAT_ERR_INVALID_DATA;
    if (!e) {
        uint32_t have = 0, got = 0;
        while (have < n) {
            if (!plat_file_read_at(f, off + have, (char *)buf + have, n - have, &got)) { e = plat_last_error(); break; }
            if (!got) { e = PLAT_ERR_INVALID_DATA; break; }   /* the file is shorter now */
            have += got;
        }
        /* a change of the source during the copy: the last read finds it */
        bool last = off + n == size;
        if (!e && last && !same_version(f, &j->plan->items[g])) e = PLAT_ERR_INVALID_DATA;
        source_release(j, s, f, e || last);
        if (!e) limit(j, n);
    }
    if (e) plat_atomic_set(&j->read_error[g], (long)e);
    plat_lock(&j->lock);
    if (urgent && !--j->urgent) plat_cond_wake_all(&j->change);
    if (!e) {
        uint64_t add = size - j->got[g] < n ? size - j->got[g] : n;
        j->got[g] += add;
        j->st.bytes += add;
    }
    plat_unlock(&j->lock);
    return e;
}

static bool host_from(void *user, uint32_t item, PlatChar *out, int cap) {
    Root *r = user;
    return source_path(r->job, r->first + item, out, cap);
}

/* The path of a file id, out has PATH_CAP characters. A system that cannot open a file by its id finds only an item that has a
 * new name in its old folder. */
static bool path_of_id(const wchar_t *volume, const wchar_t *old, const uint8_t id[16], wchar_t *out) {
    if (plat_path_from_id(volume, id, out, PATH_CAP)) return true;
    if (plat_last_error() != PLAT_ERR_NOT_SUPPORTED) return false;
    wchar_t *dir = w_dup(old);
    size_t n = dir ? wcslen(dir) : 0;
    while (n && dir[n - 1] == PLAT_SEP) dir[--n] = 0;
    wchar_t *cut = dir ? wcsrchr(dir, PLAT_SEP) : NULL;
    if (cut && cut != dir) *cut = 0;
    PlatDir *d = cut ? plat_dir_open(dir, 0) : NULL;
    PlatDirEntry e;
    bool ok = false;
    while (d && !ok && plat_dir_next(d, &e)) {
        PlatFileInfo fi;
        ok = wcscmp(e.name, L".") && wcscmp(e.name, L"..") && path_join(out, PATH_CAP, dir, e.name) && plat_path_info(out, true, &fi) &&
             !memcmp(fi.id, id, 16);
    }
    if (d) plat_dir_close(d);
    free(dir);
    return ok;
}

/* The user renamed, moved or deleted a source during the copy. When it is on the same volume, also in the Recycle Bin, its
 * file id still finds it, and nothing is lost. True when the path is a new one. */
static bool source_find(Job *j, uint32_t top) {
    static const uint8_t none[16] = { 0 };
    const JobTop *t = &j->plan->tops[top];
    PlatFileInfo fi;
    if (!memcmp(t->id, none, 16)) return false;
    plat_lock_shared(&j->lock);
    wchar_t *old = w_dup(j->from[top]);
    plat_unlock_shared(&j->lock);
    wchar_t *now = malloc(PATH_CAP * sizeof *now), *api = malloc(PATH_CAP * sizeof *api);
    bool there = old && plat_path_info(old, true, &fi) && !memcmp(fi.id, t->id, 16), ok = false;
    if (now && api && old && !there && path_of_id(txt(j, t->volume_root), old, t->id, now)) {
        path_for_api(api, PATH_CAP, now);
        ok = plat_path_info(api, true, &fi) && fi.volume == t->volume && !memcmp(fi.id, t->id, 16);
        wchar_t *keep = ok ? w_dup(api) : NULL;
        if (keep) {
            plat_lock(&j->lock);
            free(j->from[top]);
            j->from[top] = keep;
            plat_unlock(&j->lock);
        } else ok = false;
    }
    free(old);
    free(now);
    free(api);
    return ok;
}

/* ---- the items */

/* An item that needs no more work. The log lets a job continue. */
static void finish(Job *j, uint32_t g, uint8_t state) {
    plat_lock(&j->lock);
    uint8_t was = j->state[g];
    j->state[g] = state;
    if (was != IT_DONE && was != IT_AWAY && was != IT_FAILED) {
        const JobItem *it = &j->plan->items[g];
        j->st.bytes += it->size - j->got[g];
        j->got[g] = it->size;
        if (state == IT_FAILED) {
            if (!j->st.failed++) {
                const wchar_t *leaf = path_leaf(txt(j, it->rel));
                swprintf(j->st.failed_name, countof(j->st.failed_name), L"%.*ls", countof(j->st.failed_name) - 1, leaf);
            }
        } else j->st.files++;
    }
    if (j->log && was != state) {
        uint32_t rec = g | (state == IT_FAILED ? 0x80000000u : 0);
        plat_file_write(j->log, &rec, sizeof rec, NULL);
    }
    plat_unlock(&j->lock);
}

static void host_removed(void *user, uint32_t item) {
    Root *r = user;
    finish(r->job, r->first + item, IT_AWAY);
}

static void host_moved(void *user, uint32_t item, const PlatChar *rel) {
    Root *r = user;
    uint32_t head[2] = { r->first + item, (uint32_t)wcslen(rel) };
    plat_lock(&r->job->lock);
    if (r->job->moves) {
        plat_file_write(r->job->moves, head, sizeof head, NULL);
        plat_file_write(r->job->moves, rel, head[1] * (uint32_t)sizeof *rel, NULL);
    }
    plat_unlock(&r->job->lock);
}

static Root *root_of(Job *j, uint32_t g) {
    for (uint32_t i = 0; i < j->plan->h.roots; i++)
        if (g >= j->roots[i].first && g < j->roots[i].first + j->roots[i].count) return &j->roots[i];
    return NULL;
}

static void count_state(Job *j, int *what, int by) {
    plat_lock(&j->lock);
    *what += by;
    plat_unlock(&j->lock);
}

/* The source has a new version of the file: the item gets its new size and time, and the copy of it starts again. */
static PlatErr take_new_version(Job *j, Root *r, uint32_t g) {
    wchar_t *path = malloc(PATH_CAP * sizeof *path);
    PlatStat st = { 0 };
    PlatErr e = PLAT_ERR_NOT_ENOUGH_MEMORY;
    if (path && source_path(j, g, path, PATH_CAP)) e = plat_stat(path, &st) ? PLAT_ERR_SUCCESS : plat_last_error();
    free(path);
    if (e) return e;
    sources_close(j);
    JobItem *it = &j->plan->items[g];
    PlatInstantItem *pi = &r->items[g - r->first];
    plat_lock(&j->lock);
    j->st.bytes -= j->got[g];
    j->st.total += st.size - it->size;
    j->got[g] = 0;
    it->size = pi->size = st.size;
    it->written = pi->written = st.written;
    plat_unlock(&j->lock);
    e = plat_instant_renew(r->p, g - r->first, pi);
    if (!e && !st.size) finish(j, g, IT_DONE);
    return e;
}

/* The source of the item is gone. A file that a program changed stays, with the data of the program. */
static void give_up(Job *j, Root *r, uint32_t g) {
    plat_instant_drop(r->p, g - r->first);
    finish(j, g, IT_FAILED);
    plat_instant_keep(r->p, g - r->first);
}

static void fill_item(Job *j, uint32_t g) {
    Root *r = root_of(j, g);
    const JobTop *top = &j->plan->tops[j->plan->items[g].top];
    if (!r || (j->plan->items[g].attrs & PLAT_ATTR_DIRECTORY) || !j->plan->items[g].size) { finish(j, g, IT_DONE); return; }
    while (!halted(j) && !plat_atomic_get(&j->target_away)) {
        plat_atomic_set(&j->read_error[g], 0);
        PlatErr e = plat_instant_fill(r->p, g - r->first), src = (PlatErr)plat_atomic_set(&j->read_error[g], 0);
        if (!e) { finish(j, g, IT_DONE); return; }
        if (halted(j)) return;
        if (is_away(txt(j, j->plan->h.dest), j->plan->h.dest_volume)) { plat_atomic_set(&j->target_away, 1); return; }
        plat_lock(&j->lock);
        j->st.error = src ? src : e;
        plat_unlock(&j->lock);
        if (!src && (e == PLAT_ERR_DISK_FULL || e == PLAT_ERR_HANDLE_DISK_FULL)) {
            count_state(j, &j->full, 1);
            rest(j, 2000);
            count_state(j, &j->full, -1);
            continue;
        }
        if (!src && e == PLAT_ERR_FILE_NOT_FOUND) { finish(j, g, IT_AWAY); return; }
        if (src == PLAT_ERR_INVALID_DATA) {
            e = take_new_version(j, r, g);
            if (!e) { if (!j->plan->items[g].size) return; rest(j, 200); continue; }
            if (e == PLAT_ERR_SHARING_VIOLATION) { rest(j, 1000); if (++j->tries[g] < 60) continue; }
            if (e == PLAT_ERR_LOCK_VIOLATION) { give_up(j, r, g); return; }      /* the edit of the user stays */
        }
        if (src) {
            /* A drive that goes away gives many errors. The question that counts is if the same drive is still there. */
            if (is_away(txt(j, top->volume_root), top->volume)) {
                sources_close(j);
                count_state(j, &j->no_source, 1);
                while (!halted(j) && is_away(txt(j, top->volume_root), top->volume)) rest(j, 1000);
                count_state(j, &j->no_source, -1);
                rest(j, 500);
                continue;
            }
        }
        bool gone = src == PLAT_ERR_FILE_NOT_FOUND || src == PLAT_ERR_PATH_NOT_FOUND;
        if (gone && source_find(j, j->plan->items[g].top)) continue;
        if (++j->tries[g] < (gone ? 2 : 5)) { rest(j, gone ? 300 : 1000); continue; }
        give_up(j, r, g);
        return;
    }
}

static unsigned work(void *arg) {
    Job *j = arg;
    for (;;) {
        plat_lock(&j->lock);
        uint32_t g = UINT32_MAX;
        while (j->wanted_n && g == UINT32_MAX) {
            uint32_t w = j->wanted[0];
            memmove(j->wanted, j->wanted + 1, (size_t)--j->wanted_n * sizeof *j->wanted);
            if (j->state[w] == IT_WAIT) g = w;
        }
        while (g == UINT32_MAX && j->next < j->queued) {
            uint32_t q = j->queue[j->next++];
            if (j->state[q] == IT_WAIT) g = q;
        }
        if (g == UINT32_MAX || halted(j) || plat_atomic_get(&j->target_away)) { plat_unlock(&j->lock); return 0; }
        j->state[g] = IT_BUSY;
        bool large = j->plan->items[g].size >= 8 * MB;   /* one large file at a time: two are slower on most drives */
        while (large && j->large_busy && !halted(j)) plat_cond_wait(&j->change, &j->lock, 200);
        if (large) j->large_busy = true;
        int slot = 0;
        while (slot < WORKERS - 1 && j->busy[slot]) slot++;
        j->busy[slot] = g + 1;
        plat_unlock(&j->lock);
        fill_item(j, g);
        plat_lock(&j->lock);
        j->busy[slot] = 0;
        if (j->state[g] == IT_BUSY) j->state[g] = IT_WAIT;
        if (large) { j->large_busy = false; plat_cond_wake_all(&j->change); }
        plat_unlock(&j->lock);
    }
}

static void run_queue(Job *j) {
    PlatThread *t[WORKERS] = { 0 };
    int workers = WORKERS;                           /* a stick or a share gets slower with many reads at a time */
    for (uint32_t i = 0; i < j->plan->h.tops; i++) if (j->plan->tops[i].slow) workers = WORKERS_SLOW;
    for (int i = 1; i < workers && (uint32_t)i < j->queued; i++) t[i] = plat_thread_start(work, j);
    work(j);
    for (int i = 1; i < WORKERS; i++)
        if (t[i]) { plat_thread_join(t[i], PLAT_FOREVER); plat_thread_free(t[i]); }
}

/* ---- the state of the job */

static void now_fill(const Job *j, NowRecord *r) {
    int n = 0;
    for (int i = 0; i < WORKERS && n < FASTCOPY_LANES; i++) {
        if (!j->busy[i]) continue;
        uint32_t g = j->busy[i] - 1;
        const JobItem *it = &j->plan->items[g];
        FastFile *f = &r->file[n++];
        f->busy = true;
        f->size = it->size;
        f->done = j->got[g] < it->size ? j->got[g] : it->size;
        wcsncpy(f->name, path_leaf(txt(j, it->rel)), countof(f->name) - 1);
    }
    r->magic = NOW_MAGIC;
    r->sum = sum_of(r, offsetof(NowRecord, sum));
}

static void status_write(Job *j) {
    StatusFile both;
    memset(&both, 0, sizeof both);
    plat_lock(&j->lock);
    InstantStatus s = j->st;
    if (s.state == INSTANT_COPYING) {
        if (plat_atomic_get(&j->target_away)) s.state = INSTANT_NO_TARGET;
        else if (j->no_source) s.state = INSTANT_NO_SOURCE;
        else if (j->full) s.state = INSTANT_DISK_FULL;
    }
    if (s.bytes > s.total) s.bytes = s.total;
    s.when = plat_time_now();
    s.pid = plat_process_id();
    s.magic = STATUS_MAGIC;
    s.sum = status_sum(&s);
    both.status = s;
    now_fill(j, &both.now);
    if (j->status_file && plat_file_seek(j->status_file, 0, PLAT_SEEK_SET, NULL)) {
        plat_file_write(j->status_file, &both, sizeof both, NULL);
        if (instant_ended(s.state)) plat_file_flush(j->status_file);
    }
    plat_unlock(&j->lock);
}

static void set_state(Job *j, InstantState s, PlatErr e) {
    plat_lock(&j->lock);
    j->st.state = s;
    j->st.error = e;
    plat_unlock(&j->lock);
    status_write(j);
}

static void roots_close(Job *j) {
    for (uint32_t i = 0; i < j->plan->h.roots; i++) {
        plat_instant_close(j->roots[i].p);
        j->roots[i].p = NULL;
    }
}

/* The path of an item at the start of the job. */
static wchar_t *made_path(Job *j, const Root *r, const JobItem *it) {
    const wchar_t *root = r->path;
    size_t n = wcslen(root) + wcslen(txt(j, it->rel)) + 2;
    wchar_t *plain = malloc(n * sizeof *plain), *out = malloc(PATH_CAP * sizeof *out);
    if (plain && out) {
        size_t rn = wcslen(root);
        while (rn && root[rn - 1] == PLAT_SEP) rn--;
        swprintf(plain, n, L"%.*ls" PLAT_SEPW L"%ls", (int)rn, root, txt(j, it->rel));
        path_for_api(out, PATH_CAP, plain);
    } else { free(out); out = NULL; }
    free(plain);
    return out;
}

/* Takes away the folders of the job that have no items, and (all) the empty files too. */
static void remove_empty(Job *j, bool all) {
    for (uint32_t i = 0; i < j->plan->h.roots; i++) {
        Root *r = &j->roots[i];
        for (uint32_t k = r->count; k-- > 0;) {
            const JobItem *it = &j->plan->items[r->first + k];
            bool dir = (it->attrs & PLAT_ATTR_DIRECTORY) != 0;
            if (!dir && !(all && !it->size)) continue;
            wchar_t *path = made_path(j, r, it);
            PlatStat st;
            if (path && dir) plat_remove_dir(path);
            else if (path && plat_stat(path, &st) && !st.size && st.created == it->created && st.written == it->written) {
                plat_set_attrs(path, PLAT_ATTR_NORMAL);
                plat_delete_file(path);
            }
            free(path);
        }
        if (j->plan->roots[i].made) plat_remove_dir(r->path);
    }
}

static bool folder_id(const wchar_t *path, uint8_t id[16]) {
    PlatFileInfo fi;
    if (!plat_path_info(path, true, &fi) || !(fi.attrs & PLAT_ATTR_DIRECTORY)) return false;
    memcpy(id, fi.id, 16);
    return true;
}

/* The folder of a root that continues: at its last path, or at the path that its file id gives. 1: found, 0: the user deleted
 * it, -1: the system cannot tell now. */
static int root_find(Job *j, uint32_t i) {
    Root *r = &j->roots[i];
    uint8_t id[16];
    plat_instant_recover(r->path, j->id + i);
    if (folder_id(r->path, id) && (!r->has_id || !memcmp(id, r->id, 16))) return 1;
    PlatErr e = plat_last_error();
    if (plat_attrs(r->path) == PLAT_ATTR_INVALID && (e = plat_last_error()) != PLAT_ERR_FILE_NOT_FOUND && e != PLAT_ERR_PATH_NOT_FOUND) return -1;
    wchar_t *now = r->has_id ? malloc(PATH_CAP * sizeof *now) : NULL;
    bool ok = now && path_of_id(txt(j, j->plan->h.dest), r->path, r->id, now) && folder_id(now, id) && !memcmp(id, r->id, 16);
    if (ok) {
        wchar_t *keep = w_dup(now);
        if (keep) { free(r->path); r->path = keep; }
        ok = keep != NULL;
    }
    free(now);
    return ok;
}

static bool roots_open(Job *j, PlatInstantStart start) {
    static const PlatInstantHost calls = { .read = host_read, .from = host_from, .moved = host_moved, .removed = host_removed };
    for (uint32_t i = 0; i < j->plan->h.roots; i++) {
        Root *r = &j->roots[i];
        if (r->settled || r->p) continue;
        int found = start != PLAT_INSTANT_NEW && r->has_id ? root_find(j, i) : 1;
        if (found < 1) {
            if (found < 0 || is_away(txt(j, j->plan->h.dest), j->plan->h.dest_volume)) return false;
            r->settled = true;             /* the user deleted the folder: nothing is left to do */
            continue;
        }
        if (j->plan->roots[i].made && start != PLAT_INSTANT_READY && !r->has_id && !plat_make_dir(r->path) &&
            !(start == PLAT_INSTANT_PARTIAL && plat_last_error() == PLAT_ERR_ALREADY_EXISTS)) return false;
        if (!r->has_id && folder_id(r->path, r->id)) {
            r->has_id = true;
            if (j->ids && plat_file_seek(j->ids, (int64_t)i * 16, PLAT_SEEK_SET, NULL)) {
                plat_file_write(j->ids, r->id, 16, NULL);
                plat_file_flush(j->ids);
            }
        }
        PlatInstantHost h = calls;
        h.user = r;
        for (uint32_t k = 0; k < r->count; k++) {
            uint8_t s = j->state[r->first + k];
            /* an empty file has no bytes to wait for, but it must be made */
            r->items[k].done = (s == IT_DONE && r->items[k].size) || s == IT_AWAY || s == IT_FAILED;
        }
        r->p = plat_instant_open(r->path, j->id + i, r->items, r->count, start, j->plan->roots[i].made != 0, &h);
        if (!r->p) return false;
    }
    return true;
}

/* A new top folder gets the Hidden, System and Read-only marks of its source (a folder with its own icon needs one). */
static void root_attrs(Job *j, uint32_t i) {
    uint32_t add = (j->plan->roots[i].made >> 8) & ROOT_ATTRS;
    wchar_t *api = add ? malloc(PATH_CAP * sizeof *api) : NULL;
    if (!api) return;
    path_for_api(api, PATH_CAP, j->roots[i].path);
    uint32_t now = plat_attrs(api);
    if (now != PLAT_ATTR_INVALID) plat_set_attrs(api, (now & (ROOT_ATTRS | PLAT_ATTR_ARCHIVE)) | add);
    free(api);
}

/* Makes ordinary files of all roots. stop: the items without their bytes go away. False: the job must start again. */
static bool settle_all(Job *j, bool stop) {
    uint32_t cap = j->plan->h.items + 1, *left = malloc((size_t)cap * sizeof *left);
    if (!left) return false;
    for (uint32_t i = 0; i < j->plan->h.roots; i++) {
        Root *r = &j->roots[i];
        if (!r->p) r->settled = true;
        for (int round = 0; !r->settled; round++) {
            if (plat_atomic_get(&j->quit) || (!stop && plat_atomic_get(&j->stop))) { free(left); return false; }
            int n = plat_instant_left(r->p, left, (int)cap);
            if (n == 0 && plat_instant_settle(r->p) == PLAT_ERR_SUCCESS) {
                r->settled = true;
                if (!stop) root_attrs(j, i);
                break;
            }
            if (is_away(txt(j, j->plan->h.dest), j->plan->h.dest_volume)) { plat_atomic_set(&j->target_away, 1); free(left); return false; }
            if (n > (int)cap) n = (int)cap;
            for (int k = 0; stop && k < n; k++) {
                plat_instant_drop(r->p, left[k]);
                /* an item that a program changed must be complete, else its data goes away */
                if (round < 2) continue;
                const uint32_t g = r->first + left[k];
                const JobTop *top = &j->plan->tops[j->plan->items[g].top];
                plat_atomic_set(&j->read_error[g], 0);
                plat_atomic_set(&j->force, 1);
                PlatErr e = plat_instant_fill(r->p, left[k]), src = (PlatErr)plat_atomic_set(&j->read_error[g], 0);
                plat_atomic_set(&j->force, 0);
                if (!e || !src) continue;
                const bool gone = src == PLAT_ERR_FILE_NOT_FOUND || src == PLAT_ERR_PATH_NOT_FOUND;
                if (round < 20 && ((!gone && src != PLAT_ERR_INVALID_DATA) || is_away(txt(j, top->volume_root), top->volume))) continue;
                if (gone && source_find(j, j->plan->items[g].top)) continue;
                give_up(j, r, g);                        /* its other bytes can never come */
            }
            if (!stop && n > 0) {
                plat_lock(&j->lock);
                j->queued = j->next = 0;
                for (int k = 0; k < n; k++) {
                    uint32_t g = r->first + left[k];
                    if (j->state[g] == IT_FAILED) continue;
                    if (j->state[g] == IT_DONE || j->state[g] == IT_AWAY) j->st.files--;      /* finish counts it again */
                    j->state[g] = IT_WAIT;
                    j->queue[j->queued++] = g;
                }
                j->st.state = INSTANT_COPYING;
                plat_unlock(&j->lock);
                for (int k = 0; k < n; k++)
                    if (j->state[r->first + left[k]] == IT_FAILED) { plat_instant_drop(r->p, left[k]); plat_instant_keep(r->p, left[k]); }
                run_queue(j);
                if (plat_atomic_get(&j->target_away)) { free(left); return false; }
                plat_lock(&j->lock);
                j->st.state = INSTANT_FINISHING;
                plat_unlock(&j->lock);
            }
            if (round) {   /* a program has a file open, or the drive has a problem */
                for (int t = 0; t < 10 && !plat_atomic_get(&j->quit) && (stop || !plat_atomic_get(&j->stop)); t++) plat_sleep(50);
            }
        }
    }
    free(left);
    return true;
}

static unsigned run_job(void *arg) {
    Job *j = arg;
    PlatInstantStart start = j->st.state == INSTANT_NONE ? PLAT_INSTANT_NEW
                             : j->st.state == INSTANT_STARTING ? PLAT_INSTANT_PARTIAL : PLAT_INSTANT_READY;
    for (;;) {
        if (start != PLAT_INSTANT_READY) set_state(j, INSTANT_STARTING, 0);
        plat_set_last_error(0);
        if (!roots_open(j, start)) {
            PlatErr e = plat_last_error();
            if (start == PLAT_INSTANT_NEW) {        /* nothing was there before: take all away again */
                bool ok = settle_all(j, true);
                remove_empty(j, true);
                roots_close(j);
                if (ok || !plat_atomic_get(&j->quit)) set_state(j, INSTANT_REFUSED, e ? e : PLAT_ERR_GEN_FAILURE);
                break;
            }
            roots_close(j);
            bool away = is_away(txt(j, j->plan->h.dest), j->plan->h.dest_volume);
            plat_atomic_set(&j->target_away, away);
            set_state(j, INSTANT_COPYING, e);
            for (int t = 0; t < 40 && !plat_atomic_get(&j->quit); t++) plat_sleep(50);
            if (plat_atomic_get(&j->quit)) break;
            continue;
        }
        plat_atomic_set(&j->target_away, 0);
        set_state(j, INSTANT_COPYING, 0);
        start = PLAT_INSTANT_READY;
        plat_lock(&j->lock);
        j->queued = j->next = 0;
        for (uint32_t g = 0; g < j->plan->h.items; g++)
            if (j->state[g] == IT_WAIT) j->queue[j->queued++] = g;
        plat_unlock(&j->lock);
        run_queue(j);
        if (plat_atomic_get(&j->quit)) break;
        bool stop = plat_atomic_get(&j->stop) != 0, away = plat_atomic_get(&j->target_away) != 0, ended = false;
        if (!away) {
            set_state(j, INSTANT_FINISHING, 0);
            ended = settle_all(j, stop);
            if (!ended && !stop && plat_atomic_get(&j->stop)) { stop = true; ended = settle_all(j, true); }
        }
        if (ended) {
            sources_close(j);
            roots_close(j);
            if (stop) remove_empty(j, false);
            set_state(j, stop ? INSTANT_STOPPED : INSTANT_DONE, 0);
            break;
        }
        if (plat_atomic_get(&j->quit)) break;
        roots_close(j);
        for (int t = 0; t < 40 && !plat_atomic_get(&j->quit); t++) plat_sleep(50);
        if (plat_atomic_get(&j->quit)) break;
    }
    sources_close(j);
    roots_close(j);
    status_write(j);
    plat_atomic_set(&j->ended, 1);
    return 0;
}

/* ---- the helper --------------------------------------------------------------------------------------------------------------- */

static void job_free(Job *j) {
    if (!j) return;
    if (j->thread) { plat_thread_join(j->thread, PLAT_FOREVER); plat_thread_free(j->thread); }
    for (uint32_t i = 0; j->roots && i < j->plan->h.roots; i++) { free(j->roots[i].items); free(j->roots[i].path); }
    if (j->log) plat_file_close(j->log);
    if (j->moves) plat_file_close(j->moves);
    if (j->status_file) plat_file_close(j->status_file);
    if (j->ids) plat_file_close(j->ids);
    for (uint32_t i = 0; j->from && i < j->plan->h.tops; i++) free(j->from[i]);
    free(j->from);
    free(j->roots);
    free(j->state);
    free(j->tries);
    free(j->got);
    free((void *)j->read_error);
    free(j->queue);
    instant_plan_free(j->plan);
    free(j);
}

static PlatFile *job_file(Job *j, const wchar_t *name) {
    wchar_t *path = job_path_new(j->state_dir, j->id, name);
    PlatFile *f = path ? plat_file_open(path, PLAT_OPEN_READ | PLAT_OPEN_WRITE | PLAT_OPEN_ALWAYS | PLAT_SHARE_ALL) : NULL;
    free(path);
    return f;
}

/* The items that an earlier run completed, and the new paths of the items that a program moved. */
static bool logs_read(Job *j) {
    uint32_t rec[1024], got = 0;
    uint64_t pos = 0;
    while (plat_file_read_at(j->log, pos, rec, sizeof rec, &got) && got >= sizeof *rec) {
        got -= got % (uint32_t)sizeof *rec;
        for (uint32_t i = 0; i < got / sizeof *rec; i++) {
            uint32_t g = rec[i] & 0x7FFFFFFFu;
            if (g < j->plan->h.items && j->state[g] == IT_WAIT) {
                PlatFile *log = j->log;
                j->log = NULL;
                finish(j, g, rec[i] >> 31 ? IT_FAILED : IT_DONE);
                j->log = log;
            }
        }
        pos += got;
    }
    if (!plat_file_seek(j->log, (int64_t)pos, PLAT_SEEK_SET, NULL)) return false;
    pos = 0;
    uint32_t head[2];
    while (plat_file_read_at(j->moves, pos, head, sizeof head, &got) && got == sizeof head && head[0] < j->plan->h.items && head[1] < PATH_CAP) {
        wchar_t *rel = calloc(head[1] + 1u, sizeof *rel);
        uint32_t n = head[1] * (uint32_t)sizeof *rel;
        if (!rel || !plat_file_read_at(j->moves, pos + sizeof head, rel, n, &got) || got != n) { free(rel); break; }
        uint32_t at = put_text(j->plan, rel, NULL);
        free(rel);
        if (!at) return false;
        j->plan->items[head[0]].rel = at;
        pos += sizeof head + n;
    }
    return plat_file_seek(j->moves, (int64_t)pos, PLAT_SEEK_SET, NULL);
}

static Job *job_new(const wchar_t *state_dir, uint64_t id, const InstantOptions *o) {
    InstantStatus old = { 0 };
    bool known = instant_status(state_dir, id, &old);
    if (known && instant_ended(old.state)) return NULL;
    Job *j = calloc(1, sizeof *j);
    if (!j) return NULL;
    j->plan = job_load(state_dir, id);
    if (!j->plan) { free(j); return NULL; }
    const JobHead *h = &j->plan->h;
    j->opt = o;
    j->state_dir = state_dir;
    j->id = id;
    j->roots = calloc(h->roots + 1u, sizeof *j->roots);
    j->from = calloc(h->tops + 1u, sizeof *j->from);
    j->state = calloc(h->items + 1u, 1);
    j->tries = calloc(h->items + 1u, 1);
    j->got = calloc(h->items + 1u, sizeof *j->got);
    j->read_error = calloc(h->items + 1u, sizeof *j->read_error);
    j->queue = calloc(h->items + 1u, sizeof *j->queue);
    j->status_file = job_file(j, L"status");
    j->log = job_file(j, L"done");
    j->moves = job_file(j, L"moves");
    j->ids = job_file(j, L"roots");
    bool ok = j->from && j->roots && j->state && j->tries && j->got && j->read_error && j->queue && j->status_file && j->log && j->moves && j->ids;
    if (ok) {
        j->st.total = h->bytes;
        j->st.files_total = h->files;
        for (uint32_t g = 0; g < h->items; g++)      /* folders and empty files need no bytes */
            if ((j->plan->items[g].attrs & PLAT_ATTR_DIRECTORY) || !j->plan->items[g].size) {
                if (!(j->plan->items[g].attrs & PLAT_ATTR_DIRECTORY)) j->st.files++;
                j->state[g] = IT_DONE;
            }
        ok = logs_read(j);
        j->st.state = known ? old.state : INSTANT_NONE;
    }
    for (uint32_t i = 0; ok && i < h->tops; i++) ok = (j->from[i] = w_dup(txt(j, j->plan->tops[i].from))) != NULL;
    for (uint32_t i = 0; ok && i < h->roots; i++) {
        const JobRoot *jr = &j->plan->roots[i];
        Root *r = &j->roots[i];
        r->job = j;
        r->first = jr->first;
        r->count = jr->count;
        r->items = calloc(jr->count + 1u, sizeof *r->items);
        r->path = w_dup(txt(j, jr->path));
        ok = r->items != NULL && r->path != NULL;
        static const uint8_t none[16] = { 0 };
        uint32_t got = 0;
        r->has_id = plat_file_read_at(j->ids, (uint64_t)i * 16, r->id, 16, &got) && got == 16 && memcmp(r->id, none, 16);
        for (uint32_t k = 0; ok && k < jr->count; k++) {
            const JobItem *it = &j->plan->items[jr->first + k];
            r->items[k] = (PlatInstantItem){ .rel = txt(j, it->rel), .attrs = it->attrs, .size = it->size,
                                             .created = it->created, .written = it->written };
        }
    }
    if (ok) ok = (j->thread = plat_thread_start(run_job, j)) != NULL;
    if (!ok) { job_free(j); return NULL; }
    return j;
}

static bool wants_stop(const wchar_t *state_dir, uint64_t id) {
    wchar_t *path = job_path_new(state_dir, id, L"stop");
    bool yes = path && plat_attrs(path) != PLAT_ATTR_INVALID;
    free(path);
    return yes;
}

/* A job that ended a week ago and that no Conqueror asked for. */
static void drop_old(const wchar_t *state_dir, uint64_t id) {
    InstantStatus s;
    if (instant_status(state_dir, id, &s) && instant_ended(s.state) &&
        plat_time_now() - s.when > 7ull * 24 * 3600 * PLAT_FILETIME_PER_SECOND) instant_forget(state_dir, id);
}

/* The setup program asks for the end. An old request, from a setup that did not end well, does not count. */
static bool wants_end(const wchar_t *path) {
    PlatStat st;
    if (!plat_stat(path, &st)) return false;
    if (plat_time_now() - st.written < 60ull * PLAT_FILETIME_PER_SECOND) return true;
    plat_delete_file(path);
    return false;
}

int instant_serve(const wchar_t *state_dir, const InstantOptions *o) {
    static const InstantOptions plain = { 0 };
    if (!o) o = &plain;
    wchar_t *dir = job_path_new(state_dir, 0, NULL), *lock_path = job_path_new(state_dir, 0, L"lock");
    wchar_t *end_path = job_path_new(state_dir, 0, L"end"), *args = malloc(PATH_CAP * sizeof *args);
    int an = 0;
    if (!dir || !lock_path || !end_path || !args || !folder_ready(dir) || !helper_args(args, PATH_CAP, &an, state_dir)) {
        free(dir);
        free(lock_path);
        free(end_path);
        free(args);
        return 1;
    }
    Job *jobs = NULL;
    void *lock = NULL;
    uint64_t ids[256], idle = plat_ticks_ms();
    int signed_in = -1;                              /* not known: an earlier helper could leave the entry behind */
    bool quit = false;
    /* The lock is free for a short time at the end. A job that Conqueror wrote then is found by the look after it. */
    for (int last = 0; last < 2 && !quit; last++) {
        lock = plat_instant_lock(lock_path);
        if (!lock) break;
        for (bool first = true;; first = false) {
            int n = instant_jobs(state_dir, ids, countof(ids));
            for (int i = 0; i < n; i++) {
                Job *j = jobs;
                while (j && j->id != ids[i]) j = j->link;
                if (!j && (j = job_new(state_dir, ids[i], o)) != NULL) { j->link = jobs; jobs = j; }
                else if (!j && first) drop_old(state_dir, ids[i]);
                if (j && !plat_atomic_get(&j->stop) && wants_stop(state_dir, j->id)) plat_atomic_set(&j->stop, 1);
            }
            quit = quit || (o->quit && plat_atomic_get(o->quit)) || wants_end(end_path);
            for (Job **at = &jobs; *at;) {
                Job *j = *at;
                if (quit) plat_atomic_set(&j->quit, 1);
                if (plat_atomic_get(&j->ended)) { *at = j->link; job_free(j); continue; }
                status_write(j);
                at = &j->link;
            }
            int need = jobs != NULL || (quit && instant_unended(state_dir) > 0);
            if (o->exe && need != signed_in) {
                signed_in = need;
                plat_instant_at_sign_in(L"Conqueror instant copy", o->exe, args, need);
            }
            if (jobs || plat_instant_in_use()) idle = plat_ticks_ms();
            if (!jobs && (quit || last || plat_ticks_ms() - idle >= (o->idle_ms ? o->idle_ms : 3000))) break;
            plat_sleep(last || quit ? 20 : 100);
        }
        plat_instant_unlock(lock);
    }
    free(dir);
    free(lock_path);
    free(end_path);
    free(args);
    return 0;
}

/* ---- for the setup program ------------------------------------------------------------------------------------------- */

int instant_unended(const wchar_t *state_dir) {
    uint64_t ids[256];
    int n = instant_jobs(state_dir, ids, countof(ids)), left = 0;
    InstantStatus s;
    for (int i = 0; i < n; i++) left += !instant_status(state_dir, ids[i], &s) || !instant_ended(s.state);
    return left;
}

bool instant_end_helper(const wchar_t *state_dir, uint32_t wait_ms) {
    wchar_t *dir = job_path_new(state_dir, 0, NULL), *lock_path = job_path_new(state_dir, 0, L"lock");
    wchar_t *end_path = job_path_new(state_dir, 0, L"end");
    bool ended = dir && plat_attrs(dir) == PLAT_ATTR_INVALID;       /* no job was ever here */
    if (!ended && dir && lock_path && end_path) {
        uint64_t stop = plat_ticks_ms() + wait_ms;
        bool asked = false;
        for (;; plat_sleep(50)) {
            void *lock = plat_instant_lock(lock_path);
            if (lock) { plat_instant_unlock(lock); ended = true; }
            if (ended || plat_ticks_ms() >= stop) break;
            if (asked) continue;
            PlatFile *f = plat_file_open(end_path, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS | PLAT_SHARE_ALL);
            if (f) plat_file_close(f);
            asked = f != NULL;
        }
        if (asked) plat_delete_file(end_path);
    }
    free(dir);
    free(lock_path);
    free(end_path);
    return ended;
}

typedef struct Serving { const wchar_t *state_dir; InstantOptions o; } Serving;
static unsigned serve_all(void *a) { Serving *s = a; return (unsigned)instant_serve(s->state_dir, &s->o); }

int instant_stop_all(const wchar_t *state_dir, const InstantOptions *o, uint32_t wait_ms) {
    uint64_t ids[256], end = plat_ticks_ms() + wait_ms;
    PlatAtomic quit = { 0 };
    Serving s = { .state_dir = state_dir };
    if (o) s.o = *o;
    s.o.quit = &quit;
    s.o.idle_ms = 200;
    InstantStatus st;
    int n = instant_jobs(state_dir, ids, countof(ids)), left;
    for (int i = 0; i < n; i++)
        if (!instant_status(state_dir, ids[i], &st) || !instant_ended(st.state)) instant_stop(state_dir, ids[i]);
    while ((left = instant_unended(state_dir)) > 0 && plat_ticks_ms() < end) {
        PlatThread *t = plat_thread_start(serve_all, &s);           /* it ends at once when a helper runs: that one does the work */
        if (!t) break;
        while (!plat_thread_join(t, 50)) if (plat_ticks_ms() >= end) plat_atomic_set(&quit, 1);
        plat_thread_free(t);
        plat_sleep(50);
    }
    return left;
}
