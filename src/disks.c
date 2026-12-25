/* disks.c: part 1 of disks.h, the model of the Disks view. It is pure: no thread, no lock, no system call. The request JSON of
 * docs/notes/disks-protocol.md is made here too.
 *
 * disk_can() is the first guard of an operation that can erase a disk. When it is not sure, it refuses. The engine examines all
 * rules again. */
#include "disks.h"
#include "disks_release.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

#define MIB (1024ull * 1024ull)
#define GIB (1024ull * MIB)
#define TIB (1024ull * GIB)

static const char *const op_words[DISK_OPS] = {
    "format", "label", "letter", "create", "delete", "resize", "setup", "allocate", "clone", "backup", "restore", "resume",
    "move", "split", "merge", "cluster", "convert", "convert_fs", "repair"
};

const char *disk_op_word(DiskOp op) { return (unsigned)op < DISK_OPS ? op_words[op] : ""; }

int disk_op_of(const char *word) {
    for (int i = 0; word && i < DISK_OPS; i++)
        if (!strcmp(word, op_words[i])) return i;
    return -1;
}

/* ---- small helpers ---------------------------------------------------------------------------------------------- */

static int ascii_lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static bool eq_ci(const char *a, const char *b) {
    while (*a && *b)
        if (ascii_lower((unsigned char)*a++) != ascii_lower((unsigned char)*b++)) return false;
    return !*a && !*b;
}

static bool is_fs(const char *fs, const char *name) { return eq_ci(fs, name); }

static bool fs_is_ext(const char *fs) { return is_fs(fs, "ext2") || is_fs(fs, "ext3") || is_fs(fs, "ext4"); }
static bool fs_is_fat(const char *fs) { return is_fs(fs, "fat32") || is_fs(fs, "vfat") || is_fs(fs, "fat") || is_fs(fs, "fat16"); }

/* The length of the UTF-8 sequence at s, or 0 when it is not valid. *cp gets the code point. */
static int utf8_len(const unsigned char *s, uint32_t *cp) {
    uint32_t c = s[0];
    int n;
    uint32_t min;
    if (c < 0x80) { *cp = c; return 1; }
    if ((c & 0xE0) == 0xC0) { n = 2; c &= 0x1F; min = 0x80; }
    else if ((c & 0xF0) == 0xE0) { n = 3; c &= 0x0F; min = 0x800; }
    else if ((c & 0xF8) == 0xF0) { n = 4; c &= 0x07; min = 0x10000; }
    else return 0;
    for (int i = 1; i < n; i++) {
        if ((s[i] & 0xC0) != 0x80) return 0;
        c = (c << 6) | (s[i] & 0x3Fu);
    }
    if (c < min || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) return 0;
    *cp = c;
    return n;
}

static bool utf8_ok(const char *s) {
    uint32_t cp;
    for (const unsigned char *p = (const unsigned char *)s; *p;) {
        int n = utf8_len(p, &cp);
        if (!n) return false;
        p += n;
    }
    return true;
}

/* A folder on a drive letter: "E:\\Work\\Stage", not the root, and without "..". */
static bool folder_path_ok(const char *s) {
    if (ascii_lower((unsigned char)s[0]) < 'a' || ascii_lower((unsigned char)s[0]) > 'z' || s[1] != ':' || s[2] != 0x5C || !s[3]) return false;
    if (!utf8_ok(s) || strpbrk(s + 2, ":*?\"<>|/")) return false;
    for (const char *p = s + 3;; p++) {
        size_t n = strcspn(p, "\\");
        if (!n || p[n - 1] == '.' || p[n - 1] == ' ') return false;      /* also "." and ".."; Windows removes a dot or a space at the end */
        for (size_t i = 0; i < n; i++) if ((unsigned char)p[i] < 0x20) return false;
        p += n;
        if (!*p) return true;
    }
}

bool disk_folder_ok(const char *s) {
    size_t n = s ? strlen(s) : 0;
    if (!n || n > 255 || s[0] == '$' || s[0] == ' ' || (s[0] == '-' && s[1] == '-') || s[n - 1] == '.' || s[n - 1] == ' ' || !utf8_ok(s)) return false;
    for (size_t i = 0; i < n; i++) if ((unsigned char)s[i] < 0x20 || strchr("\\/:*?\"<>|", s[i])) return false;
    return !eq_ci(s, "System Volume Information") && !eq_ci(s, "Recovery");
}

bool disk_root_folder(const char *mount, const char *path, char *name, int cap) {
    if (!mount || !path || !mount[0] || mount[1] != ':' || (mount[2] && (mount[2] != 0x5C || mount[3]))) return false;      /* a partition in a folder has no root of its own here */
    if (ascii_lower((unsigned char)path[0]) != ascii_lower((unsigned char)mount[0]) || path[1] != ':' || path[2] != 0x5C || !disk_folder_ok(path + 3)) return false;
    size_t n = strlen(path + 3);
    if (cap <= 0 || n >= (size_t)cap) return false;
    memcpy(name, path + 3, n + 1);
    return true;
}

/* ---- the kinds of the work ---- */

bool disk_op_counts_steps(DiskOp op) {
    return op == DISK_OP_ALLOCATE || op == DISK_OP_SPLIT || op == DISK_OP_MERGE || op == DISK_OP_CLUSTER || op == DISK_OP_CONVERT_FS;
}
bool disk_op_continues(DiskOp op) { return disk_op_counts_steps(op) || op == DISK_OP_MOVE || op == DISK_OP_RESUME; }

/* ---- copies ----------------------------------------------------------------------------------------------------- */

DiskInfo *disk_info_copy(const DiskInfo *d) {
    if (!d) return NULL;
    DiskInfo *c = malloc(sizeof *c);
    if (!c) return NULL;
    *c = *d;
    c->parts = NULL;
    c->n_parts = 0;
    if (d->n_parts > 0) {
        c->parts = malloc(sizeof *c->parts * (size_t)d->n_parts);
        if (!c->parts) { free(c); return NULL; }
        memcpy(c->parts, d->parts, sizeof *c->parts * (size_t)d->n_parts);
        c->n_parts = d->n_parts;
    }
    return c;
}

void disk_info_free(DiskInfo *d) {
    if (!d) return;
    free(d->parts);
    free(d);
}

/* ---- free space and segments ------------------------------------------------------------------------------------ */

static void usable(const DiskInfo *d, uint64_t *a, uint64_t *b) {
    uint64_t end = d->usable_end && d->usable_end <= d->size ? d->usable_end : d->size;
    uint64_t start = d->usable_start < end ? d->usable_start : 0;
    *a = start;
    *b = end;
}

static int part_by_start(const void *x, const void *y) {
    const DiskPartInfo *a = *(const DiskPartInfo *const *)x, *b = *(const DiskPartInfo *const *)y;
    return a->start < b->start ? -1 : a->start > b->start;
}

/* The partitions and the free gaps in the order of start. A malloc array. */
static DiskSeg *list_segments(const DiskInfo *d, int *n) {
    *n = 0;
    if (!d || d->error || !d->size) return NULL;
    int np = d->n_parts > 0 && d->parts ? d->n_parts : 0;
    DiskSeg *s = calloc((size_t)np * 2 + 1, sizeof *s);
    const DiskPartInfo **order = malloc(sizeof *order * (size_t)(np ? np : 1));
    if (!s || !order) { free(s); free(order); return NULL; }
    for (int i = 0; i < np; i++) order[i] = &d->parts[i];
    qsort(order, (size_t)np, sizeof *order, part_by_start);
    uint64_t at, end;
    usable(d, &at, &end);
    int k = 0;
    for (int i = 0; i < np; i++) {
        const DiskPartInfo *p = order[i];
        if (p->start > at && p->start - at >= DISK_FREE_MIN) {
            s[k].start = at;
            s[k++].length = p->start - at;
        }
        s[k].part = p;
        s[k].start = p->start;
        s[k++].length = p->length;
        uint64_t e = p->start + p->length;
        if (e > at) at = e;
    }
    if (end > at && end - at >= DISK_FREE_MIN) {
        s[k].start = at;
        s[k++].length = end - at;
    }
    free(order);
    if (!k) { free(s); return NULL; }
    *n = k;
    return s;
}

DiskSeg *disk_segments(const DiskInfo *d, float width, float min_w, float gap, int *n) {
    int k = 0;
    DiskSeg *s = list_segments(d, &k);
    if (n) *n = k;
    if (!s) return NULL;
    if (width < 0) width = 0;
    if (min_w < 0) min_w = 0;
    if (gap < 0) gap = 0;
    /* many partitions in a narrow bar: the gaps never take more than half of it */
    if (k > 1 && (double)gap * (k - 1) > (double)width / 2) gap = width / 2 / (float)(k - 1);
    double avail = (double)width - (double)gap * (k - 1);
    if (avail < 0) avail = 0;
    double *w = malloc(sizeof *w * (size_t)k);
    bool *fixed = calloc((size_t)k, sizeof *fixed);
    if (!w || !fixed || (double)min_w * k >= avail) {
        for (int i = 0; w && i < k; i++) w[i] = avail / k;
    } else {
        for (bool again = true; again;) {
            again = false;
            double rest = avail, sum = 0;
            for (int i = 0; i < k; i++) {
                if (fixed[i]) rest -= min_w;
                else sum += (double)s[i].length;
            }
            for (int i = 0; i < k; i++) {
                if (fixed[i]) { w[i] = min_w; continue; }
                w[i] = sum > 0 ? rest * (double)s[i].length / sum : 0;
                if (w[i] < min_w) { fixed[i] = true; again = true; }
            }
        }
    }
    float x = 0;
    for (int i = 0; i < k; i++) {
        float ww = w ? (float)w[i] : (float)(avail / k);
        if (x > width) x = width;
        if (ww > width - x) ww = width - x;
        while (ww > 0 && x + ww > width) ww = ww > 0.001f ? ww - 0.001f : 0;
        s[i].x = x;
        s[i].w = ww;
        x = x + ww + gap;
    }
    free(w);
    free(fixed);
    return s;
}

/* True when [start, start + size) lies in one free gap of the disk. */
static bool in_free(const DiskInfo *d, uint64_t start, uint64_t size) {
    int n = 0;
    DiskSeg *s = list_segments(d, &n);
    bool ok = false;
    for (int i = 0; i < n && !ok; i++)
        ok = !s[i].part && start >= s[i].start && size <= s[i].length && start - s[i].start <= s[i].length - size;
    free(s);
    return ok;
}

/* The partition of the disk that agrees with p (number, start, length, GUID), or NULL. */
static const DiskPartInfo *own_part(const DiskInfo *d, const DiskPartInfo *p) {
    for (int i = 0; p && i < d->n_parts; i++) {
        const DiskPartInfo *q = &d->parts[i];
        if (q->number == p->number && q->start == p->start && q->length == p->length && !strcmp(q->guid, p->guid)) return q;
    }
    return NULL;
}

static const DiskPartInfo *part_number(const DiskInfo *d, int number) {
    for (int i = 0; i < d->n_parts; i++)
        if (d->parts[i].number == number) return &d->parts[i];
    return NULL;
}

/* ---- what a user can do ----------------------------------------------------------------------------------------- */

static bool has_identity(const DiskInfo *d) { return d->serial[0] || d->guid[0]; }

static bool system_disk(const DiskInfo *d) {
    if (d->system) return true;
    for (int i = 0; i < d->n_parts; i++)
        if (d->parts[i].system) return true;
    return false;
}

static bool any_part(const DiskInfo *d, bool moving, bool locked) {
    for (int i = 0; i < d->n_parts; i++)
        if ((moving && d->parts[i].kind == DISK_PART_MOVING) || (locked && d->parts[i].locked)) return true;
    return false;
}

static bool table_full(const DiskInfo *d) {
    if (d->style == DISK_GPT) return d->n_parts >= 128;
    if (d->style == DISK_MBR) {
        int primary = 0;
        bool extended = false;
        for (int i = 0; i < d->n_parts; i++) {
            if (d->parts[i].logical) extended = true;
            else primary++;
        }
        return primary + (extended ? 1 : 0) >= 4;
    }
    return false;
}

static bool fs_resizable(const char *fs) {
#ifdef _WIN32
    return is_fs(fs, "ntfs");
#else
    return is_fs(fs, "ntfs") || fs_is_ext(fs) || is_fs(fs, "btrfs") || is_fs(fs, "xfs");
#endif
}

static bool fs_labelable(const char *fs) {
    return is_fs(fs, "ntfs") || is_fs(fs, "exfat") || fs_is_fat(fs) || fs_is_ext(fs) || is_fs(fs, "btrfs") || is_fs(fs, "xfs");
}

static bool fs_repairable(const char *fs) {
#ifdef _WIN32
    return is_fs(fs, "ntfs") || is_fs(fs, "exfat") || fs_is_fat(fs);
#else
    return fs_is_ext(fs) || is_fs(fs, "xfs") || is_fs(fs, "exfat") || fs_is_fat(fs);      /* only Windows repairs NTFS */
#endif
}

/* The place that a partition can move in: from the end of the partition before it to the start of the next one. */
static void room_of(const DiskInfo *d, const DiskPartInfo *p, uint64_t *lo, uint64_t *hi) {
    usable(d, lo, hi);
    for (int i = 0; i < d->n_parts; i++) {
        const DiskPartInfo *q = &d->parts[i];
        if (q->start < p->start && q->start + q->length > *lo) *lo = q->start + q->length;
        if (q->start > p->start && q->start < *hi) *hi = q->start;
    }
}

/* A merge: the partition after p. Its files must fit in p before its place is free. NULL: none, or not possible. */
static const DiskPartInfo *merge_from(const DiskInfo *d, const DiskPartInfo *p) {
    const DiskPartInfo *q = NULL;
    for (int i = 0; i < d->n_parts; i++)
        if (d->parts[i].start > p->start && (!q || d->parts[i].start < q->start)) q = &d->parts[i];
    if (!q || q->kind != DISK_PART_DATA || q->locked || !is_fs(q->fs, "ntfs")) return NULL;
    return p->has_space && q->has_space && q->used > p->free ? NULL : q;
}

/* The new partition of a split: the files, 64 MB, and 10% or 1 GB more (splitmerge.rs). bytes 0: not known. */
static uint64_t split_size(uint64_t bytes) {
    uint64_t need = bytes + 64 * MIB, more = need / 10 > GIB ? need / 10 : GIB;
    return (need + more + MIB - 1) / MIB * MIB;
}

/* The bytes at the start and at the end of a disk that a GPT needs. */
static uint64_t gpt_head(const DiskInfo *d) { return 16384 + 2ull * (d->sector ? d->sector : 512); }
static uint64_t gpt_tail(const DiskInfo *d) { return 16384 + (d->sector ? d->sector : 512); }

/* The partitions keep their place, so the other partition style must have room for them. */
static bool convert_fits(const DiskInfo *d) {
    int n = 0;
    uint64_t sector = d->sector ? d->sector : 512;
    for (int i = 0; i < d->n_parts; i++) {
        const DiskPartInfo *q = &d->parts[i];
        if (d->style == DISK_MBR) {
            if (q->start < gpt_head(d) || q->start + q->length > d->size - gpt_tail(d)) return false;
            if (system_disk(d) && q->logical) return false;        /* mbr2gpt: at most three partitions, all primary */
            n++;
        } else if (q->kind != DISK_PART_MSR) {
            if ((q->start + q->length) / sector > 0xFFFFFFFFull) return false;
            n++;
        }
    }
    return n <= (d->style == DISK_GPT ? 4 : system_disk(d) ? 3 : 128);
}

static bool is_donor(const DiskPartInfo *q, const DiskPartInfo *target) {
    return q->number != target->number && q->kind == DISK_PART_DATA && !q->locked && is_fs(q->fs, "ntfs");
}

bool disk_is_dynamic(const DiskInfo *d) {
    static const char *const types[] = { "0x42", "5808c8aa-7e8f-42e0-85d2-e1e90434cfb3", "af9b60a0-1431-4f62-bc68-3311714a69ad" };
    for (int i = 0; d && d->style == DISK_OTHER && i < d->n_parts; i++)
        for (int k = 0; k < 3; k++) if (!strcmp(d->parts[i].type, types[k])) return true;
    return false;
}

DiskWhyNot disk_can(const DiskInfo *d, const DiskSeg *seg, DiskOp op) {
    if (!d || (unsigned)op >= DISK_OPS) return DISK_NOT_HERE;
    if (disks_look_only()) return DISK_NOT_RELEASED;
    if (d->error || !d->size) return DISK_NOT_ENGINE;
    if (d->style == DISK_OTHER) return DISK_NOT_STYLE;

    const DiskPartInfo *p = NULL;
    if (seg && seg->part) {
        p = own_part(d, seg->part);
        if (!p) return DISK_NOT_HERE;      /* the segment is of an older list */
    }
    switch (op) {
    case DISK_OP_SETUP: case DISK_OP_CLONE: case DISK_OP_RESUME: case DISK_OP_CONVERT:
        if (seg && (p || d->style != DISK_BLANK)) return DISK_NOT_HERE;
        break;
    case DISK_OP_CREATE:
        if (!seg || p) return DISK_NOT_HERE;
        break;
    case DISK_OP_RESTORE:
        if (!seg) return DISK_NOT_HERE;
        break;
    default:
        if (!p) return DISK_NOT_HERE;
        break;
    }

    bool reads = op == DISK_OP_BACKUP || op == DISK_OP_CLONE;
    if ((d->read_only || d->offline) && !reads) return DISK_NOT_READONLY;
    if (d->health.level == DISK_HEALTH_FAILING && !reads && op != DISK_OP_LETTER && op != DISK_OP_RESUME) return DISK_NOT_HEALTH;
    if (op != DISK_OP_RESUME && any_part(d, true, false)) return DISK_NOT_MOVING;
    /* the running Windows: Windows itself has a program for the change from MBR to GPT, and only for that */
    bool own = op == DISK_OP_CONVERT && d->style == DISK_MBR;
    if (system_disk(d) && op != DISK_OP_LABEL && !reads && op != DISK_OP_ALLOCATE && op != DISK_OP_RESUME && !own)
        return p && p->system ? DISK_NOT_BOOT : DISK_NOT_SYSTEM;
    if (p && p->locked) return DISK_NOT_LOCKED;
    if ((op == DISK_OP_SETUP || op == DISK_OP_CLONE || op == DISK_OP_CONVERT) && any_part(d, false, true)) return DISK_NOT_LOCKED;

#ifndef _WIN32
    if (op == DISK_OP_ALLOCATE || (op >= DISK_OP_RESUME && op != DISK_OP_REPAIR)) return DISK_NOT_ENGINE;
#endif
    if (d->style == DISK_BLANK && op != DISK_OP_SETUP) return DISK_NOT_STYLE;
    if ((op == DISK_OP_ALLOCATE || op == DISK_OP_RESTORE || (op >= DISK_OP_RESUME && op != DISK_OP_CONVERT && op != DISK_OP_REPAIR)) && d->style != DISK_GPT) return DISK_NOT_STYLE;
#ifdef _WIN32
    if (reads && d->style != DISK_GPT) return DISK_NOT_STYLE;   /* disk-manage works only with GPT */
#endif

    /* also the jobs that remove a file system after they moved its files */
    bool loses = op == DISK_OP_FORMAT || op == DISK_OP_DELETE || (op == DISK_OP_RESTORE && p) || op == DISK_OP_MERGE || op == DISK_OP_CLUSTER ||
                 op == DISK_OP_CONVERT || op == DISK_OP_CONVERT_FS;
    if (loses && !has_identity(d)) return DISK_NOT_IDENTITY;

    if (p) {
        bool data = p->kind == DISK_PART_DATA;
#ifndef _WIN32
        data = data || (op == DISK_OP_FORMAT && p->kind == DISK_PART_SWAP);
#endif
        if (p->kind == DISK_PART_MOVING) return DISK_NOT_MOVING;
        switch (op) {
        case DISK_OP_FORMAT: case DISK_OP_LABEL: case DISK_OP_LETTER: case DISK_OP_RESIZE: case DISK_OP_ALLOCATE:
        case DISK_OP_MOVE: case DISK_OP_SPLIT: case DISK_OP_MERGE: case DISK_OP_CLUSTER: case DISK_OP_CONVERT_FS: case DISK_OP_REPAIR:
            if (!data) return DISK_NOT_KIND;
            break;
        case DISK_OP_DELETE: case DISK_OP_RESTORE:
            if (p->kind == DISK_PART_EFI || p->kind == DISK_PART_MSR || p->kind == DISK_PART_RECOVERY) return DISK_NOT_KIND;
            break;
        default: break;
        }
        if (op == DISK_OP_LABEL && !fs_labelable(p->fs)) return DISK_NOT_FS;
        if (op == DISK_OP_LETTER && !p->fs[0]) return DISK_NOT_FS;
        if (op == DISK_OP_RESIZE && !fs_resizable(p->fs)) return DISK_NOT_FS;
        if (op == DISK_OP_ALLOCATE) {
            if (!is_fs(p->fs, "ntfs")) return DISK_NOT_FS;
            bool donor = false;
            for (int i = 0; i < d->n_parts; i++) donor = donor || is_donor(&d->parts[i], p);
            if (!donor) return DISK_NOT_ROOM;
        }
        bool ntfs = is_fs(p->fs, "ntfs");
        if ((op == DISK_OP_MOVE || op == DISK_OP_SPLIT || op == DISK_OP_MERGE || op == DISK_OP_CLUSTER) && !ntfs) return DISK_NOT_FS;
        if (op == DISK_OP_CONVERT_FS && !ntfs && !fs_is_fat(p->fs)) return DISK_NOT_FS;
        if (op == DISK_OP_REPAIR && !fs_repairable(p->fs)) return DISK_NOT_FS;
        /* the files would come to a partition or to a folder without BitLocker, and the engine moves no encrypted sectors */
        if (p->encrypted && (op == DISK_OP_MOVE || op == DISK_OP_SPLIT || op == DISK_OP_CLUSTER || op == DISK_OP_CONVERT_FS)) return DISK_NOT_ENCRYPTED;
        if (op == DISK_OP_MOVE) {
            uint64_t lo, hi;
            room_of(d, p, &lo, &hi);
            if (p->start - (lo < p->start ? lo : p->start) < MIB && hi - (hi > p->start + p->length ? p->start + p->length : hi) < MIB) return DISK_NOT_ROOM;
        }
        if (op == DISK_OP_SPLIT && (table_full(d) || split_size(0) >= p->length || (p->has_space && p->free < split_size(0)))) return DISK_NOT_ROOM;
        if (op == DISK_OP_MERGE) {
            const DiskPartInfo *from = merge_from(d, p);
            if (!from) return DISK_NOT_ROOM;
            if (p->encrypted || from->encrypted) return DISK_NOT_ENCRYPTED;
        }
    } else if (op == DISK_OP_CONVERT) {
        if (!convert_fits(d)) return DISK_NOT_ROOM;
    } else if (op == DISK_OP_CREATE || op == DISK_OP_RESTORE) {
        if (seg->length < DISK_FREE_MIN || table_full(d)) return DISK_NOT_ROOM;
    }
    return DISK_CAN;
}

/* ---- the same disk ---------------------------------------------------------------------------------------------- */

static bool same_disk(const DiskInfo *a, const DiskInfo *b) {
    if (a->size != b->size) return false;
    if (has_identity(a) || has_identity(b)) return !strcmp(a->serial, b->serial) && !strcmp(a->guid, b->guid);
    return !strcmp(a->path, b->path) && !strcmp(a->model, b->model);
}

int disk_find(const DiskList *list, const DiskInfo *like) {
    if (!list || !like) return -1;
    int found = -1, matches = 0;
    for (int i = 0; i < list->count; i++) {
        if (!same_disk(&list->disks[i], like)) continue;
        matches++;
        if (found < 0 || !strcmp(list->disks[i].path, like->path)) found = i;
    }
    /* two disks with one identity: only the one at the same place is sure */
    if (matches > 1 && strcmp(list->disks[found].path, like->path)) return -1;
    return found;
}

bool disk_same(const DiskInfo *a, const DiskInfo *b) {
    if (!a || !b || !same_disk(a, b) || a->style != b->style || a->n_parts != b->n_parts) return false;
    for (int i = 0; i < a->n_parts; i++)
        if (!own_part(b, &a->parts[i])) return false;
    return true;
}

/* ---- the confirm word ------------------------------------------------------------------------------------------- */

static void trimmed(const char *s, const char **start, int *len) {
    while (*s == ' ' || *s == '\t') s++;
    int n = (int)strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n')) n--;
    *start = s;
    *len = n;
}

void disk_confirm_word(const DiskInfo *d, char *out, int cap) {
    if (!out || cap <= 0) return;
    out[0] = 0;
    if (!d) return;
    const char *s;
    int n;
    trimmed(d->serial, &s, &n);
    if (n > 0) {
        int from = n, chars = 0;
        while (from > 0 && chars < 4) {
            from--;
            if (((unsigned char)s[from] & 0xC0) != 0x80) chars++;
        }
        s += from;
        n -= from;
        while (n > 0 && *s == ' ') s++, n--;      /* the word must be one that the user can type */
    } else {
        trimmed(d->model, &s, &n);
    }
    snprintf(out, (size_t)cap, "%.*s", n, s);
}

bool disk_confirm_ok(const DiskInfo *d, const char *typed) {
    char word[128], in[256];
    disk_confirm_word(d, word, sizeof word);
    if (!word[0] || !typed) return false;
    const char *s;
    int n;
    trimmed(typed, &s, &n);
    if (n >= (int)sizeof in) return false;
    snprintf(in, sizeof in, "%.*s", n, s);
    return u8_starts_with_ci(in, word) && u8_starts_with_ci(word, in);
}

/* ---- file systems, labels and sizes ----------------------------------------------------------------------------- */

int disk_filesystems(const char **out, int max) {
#ifdef _WIN32
    static const char *const all[] = { "NTFS", "exFAT", "FAT32" };
#else
    static const char *const all[] = { "ext4", "btrfs", "xfs", "f2fs", "NTFS", "exFAT", "FAT32", "swap" };
#endif
    int n = 0;
    for (int i = 0; i < countof(all) && n < max; i++) out[n++] = all[i];
    return n;
}

static bool can_make(const char *fs) {
    const char *list[8];
    int n = disk_filesystems(list, 8);
    for (int i = 0; i < n; i++)
        if (eq_ci(fs, list[i])) return true;
    return false;
}

bool disk_fs_fits(const char *fs, uint64_t size) {
    if (!fs) return false;
    if (is_fs(fs, "fat32")) return size >= 32 * MIB && size <= 2 * TIB;
    if (is_fs(fs, "ntfs")) return size >= 8 * MIB && size <= 8192 * TIB;
    if (is_fs(fs, "exfat")) return size >= MIB && size <= 8192 * TIB;
    if (is_fs(fs, "ext4")) return size >= 8 * MIB && size <= 1024ull * 1024 * TIB;
    if (is_fs(fs, "btrfs")) return size >= 256 * MIB;
    if (is_fs(fs, "xfs")) return size >= 300 * MIB;
    if (is_fs(fs, "f2fs")) return size >= 100 * MIB && size <= 16 * TIB;
    if (is_fs(fs, "swap")) return size >= MIB && size <= 16 * TIB;
    return false;
}

bool disk_cluster_ok(const char *fs, uint64_t size, uint32_t sector, uint32_t cluster) {
    if (!cluster) return true;
    if (!fs || cluster < 512 || cluster > 65536 || (cluster & (cluster - 1)) || cluster < sector) return false;
    uint64_t most = is_fs(fs, "ntfs") || is_fs(fs, "exfat") ? 0xFFFFFFFFull : is_fs(fs, "fat32") ? 0x0FFFFFF5ull : 0;
    uint64_t n = size / cluster;
    return n <= most && !(is_fs(fs, "fat32") && n < 65525);
}

bool disk_label_ok(const char *fs, const char *label) {
    if (!fs || !label) return false;
    if (!fs_labelable(fs) && !is_fs(fs, "f2fs") && !is_fs(fs, "swap")) return false;      /* the last two get a label only when they are made */
    bool fat = fs_is_fat(fs), exfat = is_fs(fs, "exfat");
    size_t bytes = 0;
    int units = 0;          /* UTF-16 units */
    for (const unsigned char *p = (const unsigned char *)label; *p;) {
        uint32_t cp;
        int n = utf8_len(p, &cp);
        if (!n || cp < 0x20 || (cp >= 0x7F && cp < 0xA0)) return false;
        if (fat && (cp >= 0x80 || strchr("\"*+,./:;<=>?[\\]|", (int)cp))) return false;
        if (exfat && cp < 0x80 && strchr("\"*/:<>?\\|", (int)cp)) return false;
        units += cp >= 0x10000 ? 2 : 1;
        bytes += (size_t)n;
        p += n;
    }
    if (fat) return bytes <= 11;
    if (exfat) return units <= 11;
    if (is_fs(fs, "ntfs")) return units <= 32 && bytes < 128;
    if (is_fs(fs, "xfs")) return bytes <= 12;
    if (is_fs(fs, "swap")) return bytes <= 15;
    if (fs_is_ext(fs)) return bytes <= 16 && !strchr(label, '/');
    return bytes < 128;     /* btrfs: 255, but DiskRequest.label holds 127 */
}

void disk_size_text(uint64_t bytes, char *out, int cap) { fmt_size(out, cap, bytes); }

/* ---- names ---------------------------------------------------------------------------------------------------- */

void disk_title(const DiskInfo *d, char *out, size_t cap) {
    if (d->model[0]) snprintf(out, cap, "%s", d->model);
    else snprintf(out, cap, "Disk %d", d->number);
}

/* "Data (D:)", "Recovery", "Unallocated". */
void disk_part_title(const DiskPartInfo *p, char *out, size_t cap) {
    const char *n = p->label[0] ? p->label : NULL;
    if (!n) switch (p->kind) {
    case DISK_PART_EFI: n = "EFI system"; break;
    case DISK_PART_MSR: n = "Microsoft reserved"; break;
    case DISK_PART_RECOVERY: n = "Recovery"; break;
    case DISK_PART_SWAP: n = "Swap"; break;
    case DISK_PART_MOVING: n = "Unfinished move"; break;
    case DISK_PART_OTHER: n = "Unknown partition"; break;
    default: n = p->mount[0] ? "" : "No name"; break;
    }
    if (!p->mount[0]) snprintf(out, cap, "%s", n);
    else if (!n[0]) snprintf(out, cap, "%s", p->mount);
    else snprintf(out, cap, "%s (%s)", n, p->mount);
}

const char *disk_bus_name(DiskBus b) {
    switch (b) {
    case DISK_BUS_SATA: return "SATA";
    case DISK_BUS_NVME: return "NVMe";
    case DISK_BUS_USB: return "USB";
    case DISK_BUS_SD: return "SD card";
    case DISK_BUS_VIRTUAL: return "Virtual disk";
    default: return "";
    }
}
const char *disk_level_name(DiskLevel l) {
    return l == DISK_HEALTH_GOOD ? "Healthy" : l == DISK_HEALTH_WATCH ? "Watch this disk" : l == DISK_HEALTH_FAILING ? "Failing" : "No health data";
}

/* ---- the layout after a change ---------------------------------------------------------------------------------- */

static int info_by_start(const void *x, const void *y) {
    const DiskPartInfo *a = x, *b = y;
    return a->start < b->start ? -1 : a->start > b->start;
}

static void space_unknown(DiskPartInfo *p) {
    p->has_space = false;
    p->used = p->free = 0;
    p->encrypted = p->locked = false;
    p->crypt[0] = 0;
}

static DiskPartInfo *add_part(DiskInfo *d, uint64_t start, uint64_t length) {
    DiskPartInfo *a = realloc(d->parts, sizeof *a * (size_t)(d->n_parts + 1));
    if (!a) return NULL;
    d->parts = a;
    DiskPartInfo *p = &a[d->n_parts];
    memset(p, 0, sizeof *p);
    for (p->number = 1;; p->number++) {
        bool taken = false;
        for (int i = 0; i < d->n_parts; i++) taken = taken || a[i].number == p->number;
        if (!taken) break;
    }
    p->start = start;
    p->length = length;
    p->kind = DISK_PART_DATA;
    d->n_parts++;
    return p;
}

/* A new size of a partition. False when its files do not fit. */
static bool set_length(DiskPartInfo *p, uint64_t length) {
    if (p->has_space) {
        if (length < p->used) return false;
        p->free = length - p->used;
    }
    p->length = length;
    return true;
}

/* disk-manage allocate: target gets size more bytes. Free space between the two counts first. */
static bool allocate_after(DiskInfo *d, int target, int donor, uint64_t size) {
    qsort(d->parts, (size_t)d->n_parts, sizeof *d->parts, info_by_start);
    int t = -1, f = -1;
    for (int i = 0; i < d->n_parts; i++) {
        if (d->parts[i].number == target) t = i;
        if (d->parts[i].number == donor) f = i;
    }
    if (t < 0 || f < 0 || t == f) return false;
    DiskPartInfo *parts = d->parts;
    if (f > t) {          /* the donor is after the target: the parts between move to the end */
        uint64_t donor_end = parts[f].start + parts[f].length;
        uint64_t cursor = parts[t].start + parts[t].length + size;
        if (!set_length(&parts[t], parts[t].length + size)) return false;
        for (int i = t + 1; i < f; i++) {
            if (parts[i].start < cursor) parts[i].start = cursor;
            cursor = parts[i].start + parts[i].length;
        }
        if (parts[f].start < cursor) {
            if (cursor >= donor_end) return false;
            parts[f].start = cursor;
            if (!set_length(&parts[f], donor_end - cursor)) return false;
        }
    } else {              /* the donor is before the target: the parts between and the target move to the start */
        uint64_t end = parts[t].start + parts[t].length;
        if (size + parts[t].length > end) return false;
        if (!set_length(&parts[t], parts[t].length + size)) return false;
        parts[t].start = end - parts[t].length;
        uint64_t cursor = parts[t].start;
        for (int i = t - 1; i > f; i--) {
            uint64_t e = parts[i].start + parts[i].length;
            if (e > cursor) {
                if (parts[i].length > cursor) return false;
                parts[i].start = cursor - parts[i].length;
            }
            cursor = parts[i].start;
        }
        if (parts[f].start + parts[f].length > cursor) {
            if (cursor <= parts[f].start) return false;
            if (!set_length(&parts[f], cursor - parts[f].start)) return false;
        }
    }
    return true;
}

/* ---- the request ------------------------------------------------------------------------------------------------ */

typedef struct Str { char *s; size_t n, cap; bool bad; } Str;

static void put(Str *b, const char *s, size_t n) {
    if (b->bad) return;
    if (b->n + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 512;
        while (cap < b->n + n + 1) cap *= 2;
        char *p = realloc(b->s, cap);
        if (!p) { b->bad = true; return; }
        b->s = p;
        b->cap = cap;
    }
    memcpy(b->s + b->n, s, n);
    b->n += n;
    b->s[b->n] = 0;
}

static void lit(Str *b, const char *s) { put(b, s, strlen(s)); }

static void num(Str *b, uint64_t v) {
    char t[24];
    snprintf(t, sizeof t, "%llu", (unsigned long long)v);
    lit(b, t);
}

/* A JSON string. Bytes that are not UTF-8: with `replace` they become U+FFFD, else the line is not valid. */
static void str(Str *b, const char *s, bool replace) {
    lit(b, "\"");
    for (const unsigned char *p = (const unsigned char *)s; *p;) {
        uint32_t cp;
        int n = utf8_len(p, &cp);
        if (!n) {
            if (!replace) { b->bad = true; return; }
            lit(b, "\xEF\xBF\xBD");
            p++;
            continue;
        }
        if (cp == '"') lit(b, "\\\"");
        else if (cp == 0x5C) lit(b, "\\\\");
        else if (cp == '\n') lit(b, "\\n");
        else if (cp == '\r') lit(b, "\\r");
        else if (cp == '\t') lit(b, "\\t");
        else if (cp < 0x20 || cp == 0x7F) {
            char e[8];
            snprintf(e, sizeof e, "\\u%04x", (unsigned)cp);
            lit(b, e);
        } else put(b, (const char *)p, (size_t)n);
        p += n;
    }
    lit(b, "\"");
}

static void key(Str *b, const char *k) {
    if (b->n && b->s && b->s[b->n - 1] != '{') lit(b, ",");
    lit(b, "\"");
    lit(b, k);
    lit(b, "\":");
}

static void k_str(Str *b, const char *k, const char *v) { key(b, k); str(b, v, false); }
static void k_num(Str *b, const char *k, uint64_t v) { key(b, k); num(b, v); }
static void k_bool(Str *b, const char *k, bool v) { key(b, k); lit(b, v ? "true" : "false"); }
static void k_guid(Str *b, const char *k, const char *v) {
    key(b, k);
    if (v[0]) str(b, v, false);
    else lit(b, "null");
}

static void disk_members(Str *b, const DiskInfo *d) {
    static const char *const styles[] = { "blank", "mbr", "gpt", "other" };
    lit(b, "{");
    if (!strcmp(d->path, "image:")) {      /* tests: the file `model` in the place of the disk. Only a reader without rights accepts it */
        k_str(b, "image", d->model);
        k_num(b, "sector", d->sector);
        lit(b, "}");
        return;
    }
#ifdef _WIN32
    k_num(b, "number", (uint64_t)(d->number < 0 ? 0 : d->number));
#else
    k_str(b, "path", d->path);
#endif
    k_str(b, "serial", d->serial);
    key(b, "model");
    str(b, d->model, true);
    k_num(b, "size", d->size);
    k_guid(b, "guid", d->guid);
    k_str(b, "style", (unsigned)d->style < 4 ? styles[d->style] : "other");
    lit(b, "}");
}

static void disk_object(Str *b, const char *k, const DiskInfo *d) {
    key(b, k);
    disk_members(b, d);
}

static char *finish(Str *b) {
    if (b->bad || !b->s || b->n > 65535) { free(b->s); return NULL; }
    return b->s;
}

static void envelope(Str *b, int id, const char *req) {
    lit(b, "{");
    k_num(b, "v", 1);
    k_num(b, "id", (uint64_t)id);
    k_str(b, "req", req);
}

char *disk_ref_json(const DiskInfo *d) {
    Str b = {0};
    disk_members(&b, d);
    return finish(&b);
}

char *disk_health_json(const DiskInfo *d, int id) {
    if (!d || id <= 0) return NULL;
    Str b = {0};
    envelope(&b, id, "health");
    disk_object(&b, "disk", d);
    lit(&b, "}");
    return finish(&b);
}

/* A drive letter in upper case, or 0. */
static char drive_letter(const char *s) {
    if (!s[0] || s[1]) return 0;
    char c = (char)ascii_lower((unsigned char)s[0]);
    return c >= 'a' && c <= 'z' ? (char)(c - 32) : 0;
}

/* The clone of src can go to t. It loses the data of t, so t must have an identity. */
static bool target_ok(const DiskInfo *src, const DiskInfo *t) {
    if (!t || t == src || t->error || !t->size || t->style == DISK_OTHER) return false;
    if (t->read_only || t->offline || !has_identity(t) || system_disk(t) || any_part(t, true, true)) return false;
    if (t->number == src->number || (t->path[0] && !strcmp(t->path, src->path))) return false;
    if (t->serial[0] && !strcmp(t->serial, src->serial) && t->size == src->size) return false;
    return !(t->guid[0] && !strcmp(t->guid, src->guid));
}

/* A folder that holds the files while the partition gets its new file system. The helper examines that it exists and that it is empty. */
static bool stage_ok(const DiskPartInfo *p, const char *stage) {
    return strlen(stage) < 1000 && folder_path_ok(stage) &&
           !(p->mount[1] == ':' && ascii_lower((unsigned char)p->mount[0]) == ascii_lower((unsigned char)stage[0]));
}

static bool letter_word(const char *s) { return !s[0] || !strcmp(s, "auto") || !strcmp(s, "none") || drive_letter(s); }

static bool split_ok(const DiskRequest *r) {
    if (r->n_folders < 1 || r->n_folders > DISK_FOLDERS || !disk_label_ok("NTFS", r->label) || !letter_word(r->letter)) return false;
    for (int i = 0; i < r->n_folders; i++) {
        if (!disk_folder_ok(r->folders[i])) return false;
        for (int k = 0; k < i; k++) if (eq_ci(r->folders[i], r->folders[k])) return false;
    }
    return true;
}

static bool format_ok(const char *fs, const char *label, uint64_t size) {
    return can_make(fs) && disk_fs_fits(fs, size) && disk_label_ok(fs, label);
}

#define CRYPT_HEAD (16 * MIB)                  /* the space that the head of LUKS2 takes */

bool disk_password_ok(const char *password) {
    if (!password || strlen(password) > 255 || !utf8_ok(password)) return false;
    int n = 0;
    for (const unsigned char *s = (const unsigned char *)password; *s; s++) {
        if (*s < 0x20 || *s == 0x7f) return false;
        n += (*s & 0xc0) != 0x80;
    }
    return n >= 8;
}

/* All rules of one request. The layout preview and the JSON line use it. */
static bool request_ok(const DiskRequest *r) {
    if (!r || !r->disk || (unsigned)r->op >= DISK_OPS) return false;
    const DiskInfo *d = r->disk;
    const DiskPartInfo *p = NULL;
    if (r->part) {
        p = own_part(d, r->part);
        if (!p) return false;
    }
    DiskSeg seg = { p, p ? p->start : 0, p ? p->length : 0, 0, 0 };
    bool need_seg = p != NULL;
    switch (r->op) {
    case DISK_OP_SETUP: case DISK_OP_CLONE: case DISK_OP_RESUME: case DISK_OP_CONVERT:
        if (p) return false;
        break;
    case DISK_OP_CREATE:
        if (p || r->size < DISK_FREE_MIN || !in_free(d, r->offset, r->size)) return false;
        seg.start = r->offset;
        seg.length = r->size;
        need_seg = true;
        break;
    case DISK_OP_RESTORE:
        if (!p) {
            uint64_t len = r->size ? r->size : DISK_FREE_MIN;
            if (!in_free(d, r->offset, len)) return false;
            seg.start = r->offset;
            seg.length = len;
            need_seg = true;
        }
        break;
    default:
        if (!p) return false;
        break;
    }
    if (disk_can(d, need_seg ? &seg : NULL, r->op) != DISK_CAN) return false;

    switch (r->op) {
    case DISK_OP_FORMAT:
#ifndef _WIN32
        if (r->cluster) return false;
#endif
        if (r->encrypt) {       /* never a format without the encryption that the user chose */
#ifdef _WIN32
            return false;
#else
            return disk_password_ok(r->password) && !is_fs(r->fs, "swap") && p->length > CRYPT_HEAD && format_ok(r->fs, r->label, p->length - CRYPT_HEAD);
#endif
        }
        return format_ok(r->fs, r->label, p->length) && disk_cluster_ok(r->fs, p->length, d->sector, r->cluster);
    case DISK_OP_LABEL: return disk_label_ok(p->fs, r->label);
    case DISK_OP_LETTER:
#ifdef _WIN32
        return !r->letter[0] || !strcmp(r->letter, "none") || drive_letter(r->letter);
#else
        return true;
#endif
    case DISK_OP_CREATE:
        return format_ok(r->fs, r->label, r->size) && letter_word(r->letter);
    case DISK_OP_RESIZE: {
        if (!r->size) return true;                 /* only the range */
        uint64_t lo, end;
        usable(d, &lo, &end);
        for (int i = 0; i < d->n_parts; i++)
            if (d->parts[i].start > p->start && d->parts[i].start < end) end = d->parts[i].start;
        return r->size >= DISK_FREE_MIN && p->start < end && r->size <= end - p->start;
    }
    case DISK_OP_SETUP: {
        bool mbr = !strcmp(r->style, "mbr");
        if (!mbr && strcmp(r->style, "gpt")) return false;
        if (mbr && d->size / (d->sector ? d->sector : 512) > 0xFFFFFFFFull) return false;
        return d->size > 2 * MIB && !is_fs(r->fs, "swap") && format_ok(r->fs, r->label, d->size - 2 * MIB);
    }
    case DISK_OP_ALLOCATE: {
        const DiskPartInfo *from = part_number(d, r->from);
        return from && is_donor(from, p) && r->size && r->size < d->size;
    }
    case DISK_OP_CLONE: return target_ok(d, r->target);
    case DISK_OP_BACKUP: case DISK_OP_RESTORE: return r->file[0] && utf8_ok(r->file);
    case DISK_OP_MOVE: {
        uint64_t lo, hi, far = r->offset > p->start ? r->offset - p->start : p->start - r->offset;
        room_of(d, p, &lo, &hi);
        return r->offset % MIB == 0 && far >= 4096 * 4 && r->offset >= lo && r->offset < hi && p->length <= hi - r->offset;
    }
    case DISK_OP_SPLIT: return split_ok(r);
    case DISK_OP_MERGE: return merge_from(d, p)->number == r->from;
    case DISK_OP_CLUSTER: return r->cluster && disk_cluster_ok("NTFS", p->length, d->sector, r->cluster) && stage_ok(p, r->stage);
    case DISK_OP_CONVERT: return !strcmp(r->style, d->style == DISK_MBR ? "gpt" : "mbr");
    case DISK_OP_CONVERT_FS:
        if (is_fs(r->fs, "ntfs")) return fs_is_fat(p->fs) && !r->stage[0] && !r->accept_loss;
        return is_fs(r->fs, "fat32") && is_fs(p->fs, "ntfs") && p->length <= 32 * GIB && disk_fs_fits("fat32", p->length) && stage_ok(p, r->stage);
    default: return true;
    }
}

/* The other partition style. Each partition keeps its place; the numbers follow the places. */
static bool convert_after(DiskInfo *d) {
    bool gpt = d->style == DISK_MBR, own = system_disk(d);
    d->guid[0] = 0;
    qsort(d->parts, (size_t)d->n_parts, sizeof *d->parts, info_by_start);
    int n = 0, windows = -1;
    for (int i = 0; i < d->n_parts; i++) {
        DiskPartInfo q = d->parts[i];
        if (!gpt && q.kind == DISK_PART_MSR) continue;               /* MBR has none */
        q.number = n + 1;
        q.logical = false;
        q.guid[0] = q.name[0] = 0;
        if (q.kind == DISK_PART_DATA) snprintf(q.type, sizeof q.type, "%s", gpt ? "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7" : fs_is_fat(q.fs) ? "0x0c" : "0x07");
        else q.type[0] = 0;
        if (q.system && (windows < 0 || q.length > d->parts[windows].length)) windows = n;
        d->parts[n++] = q;
    }
    d->n_parts = n;
    d->style = gpt ? DISK_GPT : DISK_MBR;
    d->usable_start = gpt ? gpt_head(d) : MIB;
    d->usable_end = gpt ? d->size - gpt_tail(d) : d->size;
    uint64_t most = 0xFFFFFFFFull * (d->sector ? d->sector : 512);
    if (!gpt && d->usable_end > most) d->usable_end = most;
    if (!own) return true;
    /* mbr2gpt takes the EFI system partition from the end of the partition with Windows */
    uint64_t esp = d->sector == 4096 ? 260 * MIB : 100 * MIB;
    if (windows < 0 || d->parts[windows].length <= esp || !set_length(&d->parts[windows], d->parts[windows].length - esp)) return false;
    DiskPartInfo *e = add_part(d, d->parts[windows].start + d->parts[windows].length, esp);
    if (!e) return false;
    e->kind = DISK_PART_EFI;
    e->system = true;
    snprintf(e->fs, sizeof e->fs, "FAT32");
    return true;
}

/* The files stay in p until the new partition is there, so all of them must fit in the smaller p. */
static bool split_after(DiskInfo *d, DiskPartInfo *p, const DiskRequest *r) {
    uint64_t q = split_size(r->size), length;
    bool space = p->has_space && r->size <= p->used;
    if (q >= p->length) return false;
    length = (p->length - q) / MIB * MIB;
    q = p->length - length;
    if (!length || !set_length(p, length)) return false;
    if (space && r->size) { p->used -= r->size; p->free += r->size; }
    DiskPartInfo *n = add_part(d, p->start + length, q);              /* p is not valid after this */
    if (!n) return false;
    snprintf(n->fs, sizeof n->fs, "NTFS");
    snprintf(n->label, sizeof n->label, "%s", r->label);
    if (drive_letter(r->letter)) snprintf(n->mount, sizeof n->mount, "%c:", drive_letter(r->letter));
    if (space && r->size) { n->has_space = true; n->used = r->size; n->free = q - r->size; }
    return true;
}

static bool merge_after(DiskInfo *d, DiskPartInfo *p, int from) {
    DiskPartInfo *q = NULL;
    for (int i = 0; i < d->n_parts; i++) if (d->parts[i].number == from) q = &d->parts[i];
    if (!q) return false;
    uint64_t length = (q->start + q->length - p->start) / MIB * MIB;
    if (length < p->length) length = p->length;
    if (p->has_space && q->has_space) p->used += q->used;
    else space_unknown(p);
    bool ok = set_length(p, length);
    memmove(q, q + 1, sizeof *q * (size_t)(d->n_parts - (int)(q - d->parts) - 1));
    d->n_parts--;
    return ok;
}

DiskInfo *disk_after(const DiskRequest *r) {
    if (!request_ok(r)) return NULL;
    const DiskInfo *d = r->disk;
    int number = r->part ? r->part->number : 0;
    if (r->op == DISK_OP_BACKUP || r->op == DISK_OP_RESUME || (r->op == DISK_OP_RESIZE && !r->size)) return NULL;

    if (r->op == DISK_OP_CLONE) {
        const DiskInfo *t = r->target;
        DiskInfo *c = disk_info_copy(t);
        if (!c) return NULL;
        free(c->parts);
        c->parts = NULL;
        c->n_parts = 0;
        c->style = d->style;
        uint64_t lo, end;
        usable(t, &lo, &end);
        if (end == t->size && end > MIB) end -= MIB;   /* the second table of a GPT disk */
        int last = -1;
        for (int i = 0; i < d->n_parts; i++) {
            const DiskPartInfo *s = &d->parts[i];
            if (s->start + s->length > end) { disk_info_free(c); return NULL; }
            DiskPartInfo *p = add_part(c, s->start, s->length);
            if (!p) { disk_info_free(c); return NULL; }
            *p = *s;
            p->mount[0] = 0;
            p->system = false;
        }
        qsort(c->parts, (size_t)c->n_parts, sizeof *c->parts, info_by_start);
        for (int i = 0; i < c->n_parts; i++)
            if (c->parts[i].kind == DISK_PART_DATA) last = i;
        if (r->grow && last >= 0) {
            DiskPartInfo *p = &c->parts[last];
            uint64_t limit = last + 1 < c->n_parts ? c->parts[last + 1].start : end;
            if (limit > p->start + p->length) set_length(p, limit - p->start);
        }
        return c;
    }

    DiskInfo *c = disk_info_copy(d);
    if (!c) return NULL;
    DiskPartInfo *p = NULL;
    for (int i = 0; number && i < c->n_parts; i++)
        if (c->parts[i].number == number) p = &c->parts[i];

    switch (r->op) {
    case DISK_OP_FORMAT:
        space_unknown(p);
        p->kind = is_fs(r->fs, "swap") ? DISK_PART_SWAP : DISK_PART_DATA;
        if (p->kind == DISK_PART_SWAP) p->mount[0] = 0;
        snprintf(p->fs, sizeof p->fs, "%s", r->fs);
        snprintf(p->label, sizeof p->label, "%s", r->label);
        if (r->encrypt) {
            p->encrypted = true;
            p->locked = false;
            snprintf(p->crypt, sizeof p->crypt, "LUKS");
        }
        break;
    case DISK_OP_LABEL:
        snprintf(p->label, sizeof p->label, "%s", r->label);
        break;
    case DISK_OP_LETTER:
#ifdef _WIN32
        if (drive_letter(r->letter)) snprintf(p->mount, sizeof p->mount, "%c:", drive_letter(r->letter));
        else p->mount[0] = 0;
#else
        if (!r->mount) p->mount[0] = 0;
#endif
        break;
    case DISK_OP_CREATE:
        p = add_part(c, r->offset, r->size);
        if (!p) goto fail;
        if (is_fs(r->fs, "swap")) p->kind = DISK_PART_SWAP;
        snprintf(p->fs, sizeof p->fs, "%s", r->fs);
        snprintf(p->label, sizeof p->label, "%s", r->label);
        if (drive_letter(r->letter)) snprintf(p->mount, sizeof p->mount, "%c:", drive_letter(r->letter));
        break;
    case DISK_OP_DELETE: {
        int i = (int)(p - c->parts);
        memmove(p, p + 1, sizeof *p * (size_t)(c->n_parts - i - 1));
        c->n_parts--;
        break;
    }
    case DISK_OP_RESIZE:
        if (!set_length(p, r->size)) goto fail;
        break;
    case DISK_OP_SETUP:
        c->style = !strcmp(r->style, "mbr") ? DISK_MBR : DISK_GPT;
        c->guid[0] = 0;
        c->usable_start = MIB;
        c->usable_end = d->size - MIB;
        c->n_parts = 0;
        p = add_part(c, MIB, d->size - 2 * MIB);
        if (!p) goto fail;
        snprintf(p->fs, sizeof p->fs, "%s", r->fs);
        snprintf(p->label, sizeof p->label, "%s", r->label);
        break;
    case DISK_OP_ALLOCATE:
        if (!allocate_after(c, number, r->from, r->size)) goto fail;
        break;
    case DISK_OP_RESTORE:
        if (!p) {
            uint64_t length = r->size;
            if (!length) {                        /* the size of the image is not known: the rest of the gap */
                int n = 0;
                DiskSeg *s = list_segments(d, &n);
                for (int i = 0; i < n; i++)
                    if (!s[i].part && r->offset >= s[i].start && r->offset < s[i].start + s[i].length)
                        length = s[i].start + s[i].length - r->offset;
                free(s);
            }
            p = add_part(c, r->offset, length);
            if (!p) goto fail;
        } else {
            space_unknown(p);
            p->fs[0] = p->label[0] = 0;
        }
        break;
    case DISK_OP_MOVE:
        p->start = r->offset;
        break;
    case DISK_OP_SPLIT:
        if (!split_after(c, p, r)) goto fail;
        break;
    case DISK_OP_MERGE:
        if (!merge_after(c, p, r->from)) goto fail;
        break;
    case DISK_OP_CONVERT:
        if (!convert_after(c)) goto fail;
        break;
    case DISK_OP_CONVERT_FS:
        snprintf(p->fs, sizeof p->fs, "%s", is_fs(r->fs, "ntfs") ? "NTFS" : "FAT32");
        break;
    case DISK_OP_CLUSTER: case DISK_OP_REPAIR:             /* the bar stays as it is */
        break;
    default:
        goto fail;
    }
    if (c->n_parts > 1) qsort(c->parts, (size_t)c->n_parts, sizeof *c->parts, info_by_start);
    return c;
fail:
    disk_info_free(c);
    return NULL;
}

char *disk_request_json(const DiskRequest *r, int id) {
    if (id <= 0 || !request_ok(r)) return NULL;
    const DiskPartInfo *p = r->part ? own_part(r->disk, r->part) : NULL;
    char letter[2] = { drive_letter(r->letter), 0 };
    Str b = {0};
    if (r->encrypt && (b.s = malloc(65536)) != NULL) b.cap = 65536;      /* no realloc, so no copy of the password stays behind */
    envelope(&b, id, "plan");
    k_str(&b, "op", disk_op_word(r->op));
    disk_object(&b, "disk", r->disk);
    if (p) {
        key(&b, "part");
        lit(&b, "{");
        k_num(&b, "number", (uint64_t)p->number);
        k_num(&b, "start", p->start);
        k_num(&b, "length", p->length);
        k_guid(&b, "guid", p->guid);
        lit(&b, "}");
    }
    key(&b, "args");
    lit(&b, "{");
    switch (r->op) {
    case DISK_OP_FORMAT:
        k_str(&b, "fs", r->fs);
        k_str(&b, "label", r->label);
        k_bool(&b, "full", r->full);
        if (r->cluster) k_num(&b, "cluster", r->cluster);
        if (r->encrypt) k_str(&b, "password", r->password);
        break;
    case DISK_OP_LABEL:
        k_str(&b, "label", r->label);
        break;
    case DISK_OP_LETTER:
#ifdef _WIN32
        k_guid(&b, "letter", letter);
#else
        k_bool(&b, "mount", r->mount);
#endif
        break;
    case DISK_OP_CREATE:
        k_num(&b, "offset", r->offset);
        k_num(&b, "size", r->size);
        k_str(&b, "fs", r->fs);
        k_str(&b, "label", r->label);
        k_str(&b, "letter", letter[0] ? letter : !strcmp(r->letter, "none") ? "none" : "auto");
        break;
    case DISK_OP_RESIZE:
        if (r->size) k_num(&b, "size", r->size);
        break;
    case DISK_OP_SETUP:
        k_str(&b, "style", r->style);
        k_str(&b, "fs", r->fs);
        k_str(&b, "label", r->label);
        break;
    case DISK_OP_ALLOCATE:
        k_num(&b, "from", (uint64_t)r->from);
        k_num(&b, "from_start", part_number(r->disk, r->from)->start);
        k_num(&b, "size", r->size);
        break;
    case DISK_OP_CLONE:
        disk_object(&b, "target", r->target);
        k_bool(&b, "grow", r->grow);
        break;
    case DISK_OP_BACKUP:
        k_str(&b, "file", r->file);
        break;
    case DISK_OP_RESTORE:
        k_str(&b, "file", r->file);
        k_num(&b, "offset", p ? p->start : r->offset);
        break;
    case DISK_OP_MOVE:
        k_num(&b, "offset", r->offset);
        break;
    case DISK_OP_SPLIT:
        key(&b, "folders");
        lit(&b, "[");
        for (int i = 0; i < r->n_folders; i++) {
            if (i) lit(&b, ",");
            str(&b, r->folders[i], false);
        }
        lit(&b, "]");
        k_str(&b, "label", r->label);
        k_str(&b, "letter", letter[0] ? letter : !strcmp(r->letter, "none") ? "none" : "auto");
        break;
    case DISK_OP_MERGE:
        k_num(&b, "from", (uint64_t)r->from);
        k_num(&b, "from_start", part_number(r->disk, r->from)->start);
        break;
    case DISK_OP_CLUSTER:
        k_num(&b, "size", r->cluster);
        k_str(&b, "stage", r->stage);
        break;
    case DISK_OP_CONVERT:
        k_str(&b, "style", r->style);
        break;
    case DISK_OP_CONVERT_FS:
        k_str(&b, "fs", is_fs(r->fs, "ntfs") ? "ntfs" : "fat32");
        if (r->stage[0]) {
            k_str(&b, "stage", r->stage);
            k_bool(&b, "accept_loss", r->accept_loss);
        }
        break;
    default: break;
    }
    lit(&b, "}}");
    return finish(&b);
}
