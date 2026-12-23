/* disks_queue.c: see disks_queue.h. */
#include "disks_queue.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NEAR (2ull * 1024 * 1024)      /* an engine rounds to 1 MiB, at each end */

bool disk_queue_takes(DiskOp op) {
    return op == DISK_OP_FORMAT || op == DISK_OP_LABEL || op == DISK_OP_LETTER || op == DISK_OP_CREATE || op == DISK_OP_DELETE || op == DISK_OP_RESIZE ||
           op == DISK_OP_SETUP || op == DISK_OP_ALLOCATE;
}

const DiskInfo *disk_queue_last(const DiskQueue *q) { return q->n ? q->v[q->n - 1].after : NULL; }

/* A new table gives the disk a new GUID, so an empty GUID of a planned state says nothing. */
static bool one_disk(const DiskInfo *plan, const DiskInfo *d) {
    if (plan->size != d->size || strcmp(plan->serial, d->serial) || strcmp(plan->model, d->model)) return false;
    if (plan->guid[0] && d->guid[0] && strcmp(plan->guid, d->guid)) return false;
    return plan->serial[0] || (plan->guid[0] && d->guid[0]) || !strcmp(plan->path, d->path);
}

bool disk_queue_is(const DiskQueue *q, const DiskInfo *d) { return q->n && d && (one_disk(q->v[0].before, d) || one_disk(disk_queue_last(q), d)); }

static uint64_t apart(uint64_t a, uint64_t b) { return a > b ? a - b : b - a; }

/* The partitions of two states are the same ones: as many, in the same order, and none has another GUID. A partition that the list makes
 * has no GUID before the engine makes it. */
static bool one_shape(const DiskInfo *a, const DiskInfo *b) {
    if (a->n_parts != b->n_parts) return false;
    for (int i = 0; i < a->n_parts; i++) if (a->parts[i].guid[0] && b->parts[i].guid[0] && strcmp(a->parts[i].guid, b->parts[i].guid)) return false;
    return true;
}
/* The partition p of the state `was` in another state of the disk. In a state of the same shape it has the same index. Else only the same
 * place and the same GUID (or none in both) count: a new partition can be where an old one was, and two small ones can be close together. */
static const DiskPartInfo *find(const DiskInfo *was, const DiskPartInfo *p, const DiskInfo *d, bool shape) {
    if (shape) return one_shape(was, d) ? &d->parts[p - was->parts] : NULL;
    for (int i = 0; i < d->n_parts; i++) if (!strcmp(d->parts[i].guid, p->guid) && (p->guid[0] || d->parts[i].start == p->start)) return &d->parts[i];
    return NULL;
}
static const DiskPartInfo *of_number(const DiskInfo *d, int number) {
    for (int i = 0; i < d->n_parts; i++) if (d->parts[i].number == number) return &d->parts[i];
    return NULL;
}

static void planned_free(DiskPlanned *p) {
    disk_info_free(p->before);
    disk_info_free(p->after);
    memset(p, 0, sizeof *p);
}

void disk_queue_clear(DiskQueue *q) {
    for (int i = 0; i < q->n; i++) planned_free(&q->v[i]);
    free(q->v);
    q->v = NULL;
    q->n = 0;
}

/* The same change on another state of the disk. out points into d. shape: d must have the partitions of the state of the change. */
static bool on_state(const DiskPlanned *p, const DiskInfo *d, bool shape, DiskRequest *out) {
    *out = p->r;
    out->disk = d;
    out->target = NULL;
    if (p->r.part && !(out->part = find(p->r.disk, p->r.part, d, shape))) return false;
    if (p->r.op == DISK_OP_ALLOCATE) {
        const DiskPartInfo *from = of_number(p->r.disk, p->r.from);
        if (!from || !(from = find(p->r.disk, from, d, shape))) return false;
        out->from = from->number;
    }
    if (p->r.op == DISK_OP_CREATE) {       /* the real free space can be a little smaller than the planned one */
        int n = 0;
        DiskSeg *s = disk_segments(d, 1000, 1, 0, &n);
        for (int i = 0; s && i < n; i++) {
            uint64_t end = s[i].start + s[i].length, want = out->offset + out->size;
            if (s[i].part || want <= s[i].start || out->offset >= end) continue;
            uint64_t a = out->offset < s[i].start ? s[i].start : out->offset, b = want > end ? end : want, mib = 1024 * 1024;
            a = (a + mib - 1) / mib * mib;
            if (a == out->offset && b == want) break;
            b = b / mib * mib;
            if (b > a && a - out->offset <= NEAR && want - b <= NEAR) { out->offset = a; out->size = b - a; }
            break;
        }
        free(s);
    }
    return true;
}

/* A change on a state, with its own copies. */
static bool planned_make(const DiskPlanned *like, const DiskInfo *state, bool shape, DiskPlanned *out) {
    memset(out, 0, sizeof *out);
    DiskInfo *before = disk_info_copy(state);
    DiskPlanned p = *like;
    if (!before || !on_state(like, before, shape, &p.r)) { disk_info_free(before); return false; }
    p.before = before;
    p.after = disk_after(&p.r);
    if (!p.after) { disk_info_free(before); return false; }
    *out = p;
    return true;
}

bool disk_queue_add(DiskQueue *q, const DiskRequest *r) {
    if (!r || !r->disk || r->encrypt || !disk_queue_takes(r->op) || q->n >= DISK_QUEUE_MAX) return false;   /* no password waits in a list */
    if (q->n && !disk_queue_is(q, r->disk)) return false;
    /* the caller has the newest state. An older one can have as many partitions, and they are not the same ones */
    const DiskInfo *last = disk_queue_last(q);
    for (int i = 0; last && i < last->n_parts; i++)
        if (!one_shape(last, r->disk) || last->parts[i].start != r->disk->parts[i].start || strcmp(last->parts[i].guid, r->disk->parts[i].guid)) return false;
    DiskPlanned like = { .r = *r }, made;
    if (r->part && (r->part < r->disk->parts || r->part >= r->disk->parts + r->disk->n_parts)) return false;
    DiskPlanned *v = realloc(q->v, sizeof *v * (size_t)(q->n + 1));
    if (!v) return false;
    q->v = v;
    if (!planned_make(&like, last ? last : r->disk, true, &made)) return false;
    v[q->n++] = made;
    return true;
}

/* The list in a new order (at: indexes of the list) from a state of the disk. shape: the order is the old one, and the state is the real disk. */
static bool rebuild(DiskQueue *q, const DiskInfo *first, const int *at, int n, bool shape, int *bad) {
    DiskQueue nq = { calloc((size_t)n + 1, sizeof *nq.v), 0 };
    if (!nq.v) { if (bad) *bad = 0; return false; }
    for (int i = 0; i < n; i++) {
        if (!planned_make(&q->v[at[i]], i ? nq.v[i - 1].after : first, shape, &nq.v[i])) {
            if (bad) *bad = at[i];
            disk_queue_clear(&nq);
            return false;
        }
        nq.n = i + 1;
    }
    disk_queue_clear(q);
    if (nq.n) *q = nq; else free(nq.v);
    return true;
}

bool disk_queue_remove(DiskQueue *q, int i, int *bad) {
    int at[DISK_QUEUE_MAX], n = 0;
    if (i < 0 || i >= q->n) return false;
    for (int k = 0; k < q->n; k++) if (k != i) at[n++] = k;
    return rebuild(q, q->v[0].before, at, n, false, bad);
}

bool disk_queue_move(DiskQueue *q, int i, int to, int *bad) {
    int at[DISK_QUEUE_MAX], n = 0;
    if (i < 0 || i >= q->n || to < 0 || to >= q->n) return false;
    for (int k = 0; k < q->n; k++) if (k != i) at[n++] = k;
    memmove(at + to + 1, at + to, sizeof *at * (size_t)(n - to));
    at[to] = i;
    return rebuild(q, q->v[0].before, at, q->n, false, bad);
}

bool disk_queue_fits(const DiskQueue *q, int i, const DiskInfo *real) {
    if (i < 0 || i >= q->n || !real || real->error) return false;
    const DiskInfo *b = q->v[i].before;
    if (!one_disk(b, real) || b->style != real->style || b->n_parts != real->n_parts) return false;
    for (int k = 0; k < b->n_parts; k++) {
        const DiskPartInfo *p = &b->parts[k], *o = &real->parts[k];      /* both are in the order of their start */
        if (apart(p->start, o->start) >= NEAR || apart(p->length, o->length) >= 2 * NEAR) return false;
        if (p->guid[0] && strcmp(p->guid, o->guid)) return false;
        /* the state before the first change is a read of the real disk. A stick without a serial number can be another one of its model */
        if (!i && p->fs[0] && o->fs[0] && (strcmp(p->fs, o->fs) || strcmp(p->label, o->label))) return false;
    }
    return true;
}

bool disk_queue_bind(const DiskQueue *q, int i, const DiskInfo *real, DiskRequest *out) {
    if (!disk_queue_fits(q, i, real) || !on_state(&q->v[i], real, true, out)) return false;
    DiskInfo *after = disk_after(out);
    disk_info_free(after);
    return after != NULL;
}

bool disk_queue_done(DiskQueue *q, int n, const DiskInfo *real) {
    int at[DISK_QUEUE_MAX], k = 0;
    if (n < 0) n = 0;
    bool ok = n < q->n && disk_queue_fits(q, n, real);
    for (int i = n; i < q->n; i++) at[k++] = i;
    if (ok) ok = rebuild(q, real, at, k, true, NULL);
    if (!ok) { bool empty = n >= q->n; disk_queue_clear(q); return empty; }
    return true;
}

/* Format, Delete and Set up. A partition that the list itself makes has no files of the user. p can be of another copy of the real disk. */
bool disk_queue_erases(const DiskQueue *q, const DiskPartInfo *p) {
    int number = 0;
    for (int i = 0; q->n && i < q->v[0].before->n_parts; i++) {
        const DiskPartInfo *o = &q->v[0].before->parts[i];
        if (o->start == p->start && !strcmp(o->guid, p->guid)) number = o->number;
    }
    for (int i = 0; i < q->n; i++) {
        const DiskPlanned *v = &q->v[i];
        const DiskPartInfo *o = of_number(v->before, number);      /* a change with moves keeps the number and gives a new place */
        if (v->r.op == DISK_OP_SETUP || !o) return true;
        if (o == v->r.part && (v->r.op == DISK_OP_FORMAT || v->r.op == DISK_OP_DELETE)) return true;
    }
    return false;
}

/* Set up erases also what Windows does not see: a disk without a table that it knows can have files of another system. */
bool disk_queue_loses(const DiskQueue *q) {
    for (int i = 0; i < q->n; i++) if (q->v[i].r.op == DISK_OP_SETUP) return true;
    for (int i = 0; q->n && i < q->v[0].before->n_parts; i++) if (disk_queue_erases(q, &q->v[0].before->parts[i])) return true;
    return false;
}

void disk_planned_text(const DiskPlanned *p, char *out, size_t cap) {
    char part[400] = "", size[32], from[400] = "";
    const DiskRequest *r = &p->r;
    if (r->part) disk_part_title(r->part, part, sizeof part);
    disk_size_text(r->size, size, sizeof size);
    for (int i = 0; i < p->before->n_parts; i++) if (r->op == DISK_OP_ALLOCATE && p->before->parts[i].number == r->from) disk_part_title(&p->before->parts[i], from, sizeof from);
    switch (r->op) {
    case DISK_OP_FORMAT: snprintf(out, cap, "Format %s as %s", part, r->fs); break;
    case DISK_OP_LABEL:
        if (r->label[0]) snprintf(out, cap, "Rename %s to \"%s\"", part, r->label);
        else snprintf(out, cap, "Remove the name of %s", part);
        break;
    case DISK_OP_LETTER:
#ifdef _WIN32
        if (!r->letter[0] || !strcmp(r->letter, "none")) snprintf(out, cap, "Remove the letter of %s", part);
        else snprintf(out, cap, "Change %s to %s:", part, r->letter);
#else
        snprintf(out, cap, r->mount ? "Mount %s" : "Unmount %s", part);
#endif
        break;
    case DISK_OP_CREATE:
        if (r->label[0]) snprintf(out, cap, "New partition \"%s\", %s, %s", r->label, size, r->fs);
        else snprintf(out, cap, "New partition, %s, %s", size, r->fs);
        break;
    case DISK_OP_DELETE: snprintf(out, cap, "Delete %s", part); break;
    case DISK_OP_RESIZE: snprintf(out, cap, "Resize %s to %s", part, size); break;
    case DISK_OP_SETUP: snprintf(out, cap, "Set up the disk as %s with %s", !strcmp(r->style, "mbr") ? "MBR" : "GPT", r->fs); break;
    case DISK_OP_ALLOCATE: snprintf(out, cap, "Give %s %s from %s", part, size, from); break;
    default: snprintf(out, cap, "%s", ""); break;
    }
}
