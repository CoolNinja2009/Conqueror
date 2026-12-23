/* ui_disks_fake.c: TEMPORARY. Simple versions of the functions of disks.h and plat_disks.h, so the Disks view links before the merge.
 * It reads no disk, it opens no session and it writes nothing. The merge with disks.c, disks_job.c and plat/win/disks.c removes it. */
#include "disks.h"
#include "ui_disks_sample.h"
#include "util.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const op_words[DISK_OPS] = { "format", "label", "letter", "create", "delete", "resize", "setup", "allocate", "clone",
                                                "backup", "restore", "resume" };
const char *disk_op_word(DiskOp op) { return op >= 0 && op < DISK_OPS ? op_words[op] : ""; }
int disk_op_of(const char *w) { for (int i = 0; i < DISK_OPS; i++) if (!strcmp(op_words[i], w)) return i; return -1; }

DiskSeg *disk_segments(const DiskInfo *d, float width, float min_w, float gap, int *n) {
    DiskSeg *v = calloc((size_t)d->n_parts * 2 + 1, sizeof *v);
    *n = 0;
    if (!v || !d->size) { free(v); return NULL; }
    uint64_t at = d->usable_start;
    for (int i = 0; i < d->n_parts; i++) {
        const DiskPartInfo *p = &d->parts[i];
        if (p->start > at + DISK_FREE_MIN) v[(*n)++] = (DiskSeg){ .start = at, .length = p->start - at };
        v[(*n)++] = (DiskSeg){ .part = p, .start = p->start, .length = p->length };
        at = p->start + p->length;
    }
    if (d->usable_end > at + DISK_FREE_MIN || !*n) v[(*n)++] = (DiskSeg){ .start = at, .length = d->usable_end > at ? d->usable_end - at : 0 };
    float room = width - gap * (float)(*n - 1) - min_w * (float)*n, x = 0, total = 0;
    for (int i = 0; i < *n; i++) total += (float)((double)v[i].length / (double)d->size);
    for (int i = 0; i < *n; i++) {
        v[i].x = x;
        v[i].w = room > 0 ? min_w + room * (float)((double)v[i].length / (double)d->size) / total : (width - gap * (float)(*n - 1)) / (float)*n;
        if (v[i].w < 1) v[i].w = 1;
        x += v[i].w + gap;
    }
    return v;
}

DiskWhyNot disk_can(const DiskInfo *d, const DiskSeg *seg, DiskOp op) {
    const DiskPartInfo *p = seg ? seg->part : NULL;
    if (d->error || d->style == DISK_OTHER) return DISK_NOT_STYLE;
    if (op == DISK_OP_CLONE) return d->style == DISK_GPT ? DISK_CAN : DISK_NOT_STYLE;
    if (d->read_only) return DISK_NOT_READONLY;
    if (op == DISK_OP_SETUP) return d->system ? DISK_NOT_SYSTEM : DISK_CAN;
    if (!seg) return DISK_NOT_KIND;
    if (d->style == DISK_BLANK) return DISK_NOT_STYLE;
    if (!p) {
        if (op != DISK_OP_CREATE && op != DISK_OP_RESTORE) return DISK_NOT_KIND;
        return d->system ? DISK_NOT_SYSTEM : DISK_CAN;
    }
    if (p->kind == DISK_PART_MOVING) return DISK_NOT_MOVING;
    if (op == DISK_OP_CREATE) return DISK_NOT_KIND;
    if (p->kind != DISK_PART_DATA) return p->system ? DISK_NOT_BOOT : DISK_NOT_KIND;
    if (p->locked) return DISK_NOT_LOCKED;
    if (op == DISK_OP_LABEL) return DISK_CAN;
    if (op == DISK_OP_BACKUP) return !strcmp(p->fs, "NTFS") ? DISK_CAN : DISK_NOT_FS;
    if (op == DISK_OP_ALLOCATE) {
        if (strcmp(p->fs, "NTFS")) return DISK_NOT_FS;
        for (int i = 0; i < d->n_parts; i++) if (&d->parts[i] != p && d->parts[i].has_space) return DISK_CAN;
        return DISK_NOT_ROOM;
    }
    if (d->system) return DISK_NOT_SYSTEM;
    if (op == DISK_OP_RESIZE && strcmp(p->fs, "NTFS")) return DISK_NOT_FS;
    return DISK_CAN;
}

bool disk_same(const DiskInfo *a, const DiskInfo *b) {
    if (a->size != b->size || a->n_parts != b->n_parts || strcmp(a->serial, b->serial)) return false;
    for (int i = 0; i < a->n_parts; i++) if (a->parts[i].start != b->parts[i].start || a->parts[i].length != b->parts[i].length) return false;
    return true;
}
int disk_find(const DiskList *l, const DiskInfo *like) {
    for (int i = 0; l && i < l->count; i++) if (l->disks[i].size == like->size && !strcmp(l->disks[i].serial, like->serial)) return i;
    return -1;
}

void disk_confirm_word(const DiskInfo *d, char *out, int cap) {
    size_t n = strlen(d->serial);
    snprintf(out, (size_t)cap, "%s", n ? d->serial + (n > 4 ? n - 4 : 0) : d->model);
}
bool disk_confirm_ok(const DiskInfo *d, const char *typed) {
    char w[160];
    disk_confirm_word(d, w, sizeof w);
    while (*typed == ' ') typed++;
    size_t n = strlen(typed);
    while (n && typed[n - 1] == ' ') n--;
    if (!n || n != strlen(w)) return false;
    for (size_t i = 0; i < n; i++) if (tolower((unsigned char)typed[i]) != tolower((unsigned char)w[i])) return false;
    return true;
}

DiskInfo *disk_info_copy(const DiskInfo *d) {
    DiskInfo *c = malloc(sizeof *c);
    if (!c) return NULL;
    *c = *d;
    c->parts = malloc((size_t)(d->n_parts + 2) * sizeof *c->parts);   /* room for disk_after */
    if (!c->parts) { free(c); return NULL; }
    if (d->n_parts) memcpy(c->parts, d->parts, (size_t)d->n_parts * sizeof *c->parts);
    return c;
}
void disk_info_free(DiskInfo *d) { if (d) { free(d->parts); free(d); } }

static void put(DiskInfo *d, uint64_t start, uint64_t length, const DiskRequest *r) {
    int at = 0;
    while (at < d->n_parts && d->parts[at].start < start) at++;
    memmove(&d->parts[at + 1], &d->parts[at], (size_t)(d->n_parts - at) * sizeof *d->parts);
    DiskPartInfo *p = &d->parts[at];
    memset(p, 0, sizeof *p);
    p->start = start; p->length = length; p->number = d->n_parts + 1; p->has_space = true; p->free = length;
    snprintf(p->fs, sizeof p->fs, "%s", r->fs);
    snprintf(p->label, sizeof p->label, "%s", r->label);
    if (r->letter[0] && r->letter[1] == 0) snprintf(p->mount, sizeof p->mount, "%s:", r->letter);
    d->n_parts++;
}

DiskInfo *disk_after(const DiskRequest *r) {
    const DiskInfo *of = r->op == DISK_OP_CLONE ? r->target : r->disk;
    DiskInfo *d = of ? disk_info_copy(of) : NULL;
    if (!d) return NULL;
    DiskPartInfo *p = NULL;
    int at = -1;
    for (int i = 0; r->part && i < d->n_parts; i++) if (d->parts[i].start == r->part->start) { p = &d->parts[i]; at = i; }
    switch (r->op) {
    case DISK_OP_FORMAT:
        if (p) { p->used = 0; p->free = p->length; p->has_space = true; snprintf(p->fs, sizeof p->fs, "%s", r->fs); snprintf(p->label, sizeof p->label, "%s", r->label); }
        return d;
    case DISK_OP_LABEL: if (p) snprintf(p->label, sizeof p->label, "%s", r->label); return d;
    case DISK_OP_LETTER: if (p) snprintf(p->mount, sizeof p->mount, strlen(r->letter) == 1 ? "%s:" : "", r->letter); return d;
    case DISK_OP_CREATE: put(d, r->offset, r->size, r); return d;
    case DISK_OP_DELETE:
        if (p) { memmove(&d->parts[at], &d->parts[at + 1], (size_t)(d->n_parts - at - 1) * sizeof *p); d->n_parts--; }
        return d;
    case DISK_OP_RESIZE: if (p) { p->length = r->size; p->free = p->length > p->used ? p->length - p->used : 0; } return d;
    case DISK_OP_SETUP: d->n_parts = 0; d->style = !strcmp(r->style, "mbr") ? DISK_MBR : DISK_GPT; put(d, d->usable_start, d->usable_end - d->usable_start, r); return d;
    case DISK_OP_ALLOCATE:
        for (int i = 0; p && i < d->n_parts; i++) {
            if (d->parts[i].number != r->from) continue;
            d->parts[i].length -= r->size; d->parts[i].free -= r->size; p->length += r->size; p->free += r->size;
            if (d->parts[i].start > p->start) d->parts[i].start += r->size; else p->start -= r->size;
        }
        return d;
    case DISK_OP_CLONE: {
        DiskInfo *c = disk_info_copy(r->disk);
        if (c) { snprintf(c->model, sizeof c->model, "%s", d->model); c->size = d->size; c->usable_end = d->usable_end; }
        disk_info_free(d);
        return c;
    }
    default: disk_info_free(d); return NULL;
    }
}

char *disk_request_json(const DiskRequest *r, int id) { (void)r; (void)id; return NULL; }
bool disk_label_ok(const char *fs, const char *label) {
    return strlen(label) <= (!strcmp(fs, "NTFS") ? 32u : 11u) && !strpbrk(label, "\\/:*?\"<>|");
}
bool disk_fs_fits(const char *fs, uint64_t size) { return strcmp(fs, "FAT32") || (size >= 32000000ull && size <= 2199023255552ull); }
int disk_filesystems(const char **out, int max) {
    static const char *const v[] = { "NTFS", "exFAT", "FAT32" };
    int n = max < 3 ? max : 3;
    for (int i = 0; i < n; i++) out[i] = v[i];
    return n;
}
void disk_size_text(uint64_t bytes, char *out, int cap) { fmt_size(out, cap, bytes); }

struct DisksJob { int none; };
DisksJob *disks_job_new(void (*wake)(void)) { (void)wake; return NULL; }
bool disks_job_plan(DisksJob *j, const DiskRequest *r, void *owner) { (void)j; (void)r; (void)owner; return false; }
bool disks_job_apply(DisksJob *j) { (void)j; return false; }
bool disks_job_stop(DisksJob *j) { (void)j; return false; }
bool disks_job_health(DisksJob *j, const DiskInfo *d, void *owner) { (void)j; (void)d; (void)owner; return false; }
bool disks_job_health_result(DisksJob *j, DiskHealth *out) { (void)j; (void)out; return false; }
uint32_t disks_job_revision(DisksJob *j) { (void)j; return 0; }
void disks_job_view(DisksJob *j, DiskJobView *out) { (void)j; memset(out, 0, sizeof *out); }
void disk_view_free(DiskJobView *v) {
    for (int i = 0; i < v->n_checks; i++) { free(v->checks[i].detail); free(v->checks[i].fix); }
    free(v->checks); free(v->steps); free(v->message); free(v->warnings);
    memset(v, 0, sizeof *v);
}
bool disks_job_busy(DisksJob *j) { (void)j; return false; }
void disks_job_free(DisksJob *j, uint32_t wait_ms) { (void)j; (void)wait_ms; }
bool disks_left(DiskLeft *out) { (void)out; return false; }

DiskList *plat_disks_read(uint32_t *err) { *err = 50; return NULL; }
void plat_disks_free(DiskList *l) { (void)l; }
uint32_t plat_disks_revision(void) { return 0; }
bool plat_disks_can_change(char *missing, int cap) { if (cap) missing[0] = 0; return false; }
