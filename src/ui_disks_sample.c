/* ui_disks_sample.c: made-up disks and a made-up job for captures of the Disks view (ui_disks_sample.h). It has no system calls
 * for disks, and a release build compiles it to nothing. */
#include "ui_disks_sample.h"

#ifdef CONQUEROR_DEV_TOOLS
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MB 1000000ull
#define GB 1000000000ull
#define TB 1000000000000ull
#define ALIGN(x) ((x) & ~(uint64_t)0xFFFFF)

static const char *words(void) {
    static const char *w;
    static bool read;
    if (!read) { read = true; w = getenv("CONQUEROR_DISKS_SAMPLE"); }
    return w && w[0] ? w : NULL;
}

bool disks_sample_on(void) { return words() != NULL; }

bool disks_sample_has(const char *word) {
    size_t n = strlen(word);
    for (const char *p = words(); p && (p = strstr(p, word)) != NULL; p += n)
        if ((p == words() || p[-1] == ' ') && (!p[n] || p[n] == ' ')) return true;
    return false;
}

static char *dup(const char *s) {
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

/* ---- the disks ---- */

static DiskPartInfo *part(DiskInfo *d, DiskPartKind kind, uint64_t length, const char *label, const char *fs, const char *mount, uint64_t used) {
    DiskPartInfo *v = realloc(d->parts, (size_t)(d->n_parts + 1) * sizeof *v);
    if (!v) return NULL;
    d->parts = v;
    DiskPartInfo *p = &v[d->n_parts];
    memset(p, 0, sizeof *p);
    p->number = d->n_parts + 1;
    p->start = d->n_parts ? v[d->n_parts - 1].start + v[d->n_parts - 1].length : d->usable_start;
    p->length = ALIGN(length);
    p->kind = kind;
    snprintf(p->guid, sizeof p->guid, "%08x-0000-4000-8000-%012x", (unsigned)(d->number + 1), (unsigned)p->number);
    snprintf(p->label, sizeof p->label, "%s", label);
    snprintf(p->fs, sizeof p->fs, "%s", fs);
    snprintf(p->mount, sizeof p->mount, "%s", mount);
    if (used) { p->has_space = true; p->used = used; p->free = p->length - used; }
    d->n_parts++;
    return p;
}

static void disk(DiskInfo *d, int number, const char *model, const char *serial, uint64_t size, DiskBus bus, DiskStyle style) {
    memset(d, 0, sizeof *d);
    d->number = number;
    snprintf(d->path, sizeof d->path, "\\\\.\\PhysicalDrive%d", number);
    snprintf(d->model, sizeof d->model, "%s", model);
    snprintf(d->serial, sizeof d->serial, "%s", serial);
    if (style == DISK_GPT) snprintf(d->guid, sizeof d->guid, "%08x-1111-4000-8000-000000000000", (unsigned)(number + 1));
    d->size = size;
    d->sector = 512;
    d->physical_sector = 4096;
    d->bus = bus;
    d->style = style;
    d->usable_start = 1048576;
    d->usable_end = ALIGN(size) - 1048576;
    d->health = (DiskHealth){ .celsius = -1, .wear_percent = -1, .hours = -1, .bad_sectors = -1, .media_errors = -1, .unsafe_stops = -1, .bytes_written = -1 };
}

DiskHealth disks_sample_health(void) {
    return (DiskHealth){ .level = DISK_HEALTH_WATCH, .detailed = true, .celsius = 38, .wear_percent = 21, .hours = 18452, .bad_sectors = 3,
                         .media_errors = 0, .unsafe_stops = 41, .bytes_written = 64 * (int64_t)TB, .reason = "3 bad sectors were replaced." };
}

DiskList *disks_sample_list(uint32_t *err) {
    *err = 0;
    if (disks_sample_has("error")) { *err = 5; return NULL; }
    DiskList *l = calloc(1, sizeof *l);
    if (!l) return NULL;
    if (disks_sample_has("empty")) return l;
    l->disks = calloc(16, sizeof *l->disks);
    if (!l->disks) { free(l); return NULL; }
    DiskInfo *d = &l->disks[l->count++];
    disk(d, 0, "Samsung SSD 980 PRO", "S5GXNX0T724F2A", 1000204886016ull, DISK_BUS_NVME, DISK_GPT);
    d->system = true;
    d->health = (DiskHealth){ .level = DISK_HEALTH_GOOD, .detailed = true, .celsius = 41, .wear_percent = 4, .hours = 2310, .bad_sectors = -1,
                              .media_errors = 0, .unsafe_stops = 12, .bytes_written = 18400 * (int64_t)GB };
    DiskPartInfo *p = part(d, DISK_PART_EFI, 105 * MB, "", "FAT32", "", 0);
    if (p) p->system = true;
    part(d, DISK_PART_MSR, 17 * MB, "", "", "", 0);
    p = part(d, DISK_PART_DATA, 780 * GB, "Windows", "NTFS", "C:", 470 * GB);
    if (p) { p->system = true; p->encrypted = true; }
    part(d, DISK_PART_RECOVERY, 820 * MB, "", "NTFS", "", 0);
    part(d, DISK_PART_DATA, 219 * GB - 300 * MB, "Data", "NTFS", "D:", 122 * GB);

    d = &l->disks[l->count++];
    disk(d, 1, "Crucial MX500", "2147E5C9A71B", 2000398934016ull, DISK_BUS_SATA, DISK_GPT);
    d->health = (DiskHealth){ .level = DISK_HEALTH_WATCH, .needs_admin = true, .celsius = -1, .wear_percent = -1, .hours = -1, .bad_sectors = -1,
                              .media_errors = -1, .unsafe_stops = -1, .bytes_written = -1, .reason = "Windows expects this disk to fail." };
    part(d, DISK_PART_DATA, 1200 * GB, "Games", "NTFS", "F:", 1104 * GB);
    part(d, DISK_PART_DATA, 420 * GB, "Projects", "NTFS", "G:", 96 * GB);

    d = &l->disks[l->count++];
    disk(d, 2, "SanDisk Ultra", "4C530001230817", 64023257088ull, DISK_BUS_USB, DISK_MBR);
    d->removable = true;
    p = part(d, DISK_PART_DATA, 58 * GB, "PHOTOS", "exFAT", "E:", 46 * GB);
    if (p) snprintf(p->type, sizeof p->type, "0x07");

    d = &l->disks[l->count++];
    disk(d, 3, "WD Blue", "WD-WCC4N7HP", 4000787030016ull, DISK_BUS_SATA, DISK_BLANK);
    d->error = 1117;
    d->health.level = DISK_HEALTH_FAILING;

    d = &l->disks[l->count++];
    disk(d, 4, "Seagate Portable", "NAB2Z9K4", 2000398934016ull, DISK_BUS_USB, DISK_BLANK);

    if (disks_sample_has("many")) {
        d = &l->disks[l->count++];
        disk(d, 5, "Kingston KC3000", "50026B7685A1", 4096805658624ull, DISK_BUS_NVME, DISK_GPT);
        d->health = l->disks[0].health;
        for (int i = 0; i < 22; i++) {
            char label[32], mount[8];
            snprintf(label, sizeof label, "Part %d", i + 1);
            snprintf(mount, sizeof mount, i < 14 ? "%c:" : "", 'J' + i);
            part(d, i % 7 == 6 ? DISK_PART_RECOVERY : DISK_PART_DATA, (uint64_t)(i % 5 == 0 ? 640 : 40 + i) * GB, i % 7 == 6 ? "" : label, "NTFS",
                 i % 7 == 6 ? "" : mount, (uint64_t)(20 + i) * GB);
        }
        for (int i = 6; i < 12; i++) {
            char serial[32];
            snprintf(serial, sizeof serial, "ZX40%04d", i * 731);
            d = &l->disks[l->count++];
            disk(d, i, i % 2 ? "Toshiba MG08" : "Storage pool disk", serial, 16 * TB, DISK_BUS_SATA, i % 2 ? DISK_GPT : DISK_OTHER);
            d->health.level = DISK_HEALTH_GOOD;
            part(d, DISK_PART_DATA, 16 * TB - 10 * MB, "Archive", i % 2 ? "NTFS" : "", "", i % 2 ? (uint64_t)i * TB : 0);
        }
    }
    return l;
}

void disks_sample_free(DiskList *l) {
    if (!l) return;
    for (int i = 0; i < l->count; i++) free(l->disks[i].parts);
    free(l->disks);
    free(l);
}

bool disks_sample_left(DiskLeft *out) {
    memset(out, 0, sizeof *out);
    if (disks_sample_has("unknown")) { *out = (DiskLeft){ .op = DISK_OP_RESUME, .disk = -1, .unreadable = true }; return true; }
    bool bad = disks_sample_has("unreadable");
    if (!bad && !disks_sample_has("left")) return false;
    *out = (DiskLeft){ .op = DISK_OP_ALLOCATE, .disk = 1, .done = bad ? 0 : 3, .total = bad ? 0 : 8, .unreadable = bad };
    snprintf(out->disk_guid, sizeof out->disk_guid, "00000002-1111-4000-8000-000000000000");
    return true;
}

/* ---- the job ---- */

static struct {
    DiskJobState state;
    DiskOp op;
    double at;                 /* the start of the state */
    bool loses;
    DiskPartInfo p, from;
    uint64_t size, length, offset;
} J;

void disks_sample_plan(const DiskRequest *r, double now) {
    J.state = DISK_JOB_PLANNING;
    J.at = now;
    J.op = r->op;
    J.p = r->part ? *r->part : (DiskPartInfo){ 0 };
    J.from = (DiskPartInfo){ 0 };
    for (int i = 0; r->disk && i < r->disk->n_parts; i++) if (r->disk->parts[i].number == r->from) J.from = r->disk->parts[i];
    J.size = r->size;
    J.offset = r->offset;
    J.length = r->part ? r->part->length : r->disk ? r->disk->size : 0;
    J.loses = r->op == DISK_OP_FORMAT || r->op == DISK_OP_DELETE || (r->op == DISK_OP_SETUP && r->disk && r->disk->n_parts) ||
              r->op == DISK_OP_CLONE || (r->op == DISK_OP_RESTORE && r->part);
}
void disks_sample_apply(double now) { J.state = DISK_JOB_RUNNING; J.at = now; }
void disks_sample_stop(double now) { J.state = DISK_JOB_STOPPING; J.at = now; }
void disks_sample_end(void) { J.state = DISK_JOB_IDLE; }

static bool large(void) { return J.op == DISK_OP_ALLOCATE || J.op == DISK_OP_CLONE || J.op == DISK_OP_BACKUP || J.op == DISK_OP_RESTORE || J.op == DISK_OP_RESUME; }

static void step_time(double now) {
    double t = now - J.at;
    if (J.state == DISK_JOB_PLANNING && t > 0.6) { J.state = DISK_JOB_PLANNED; J.at = now; }
    if (J.state == DISK_JOB_RUNNING && t > (large() ? 6.0 : 1.0) && !disks_sample_has("slow")) {
        J.state = disks_sample_has("ioerror") || disks_sample_has("lost") ? DISK_JOB_FAILED : DISK_JOB_DONE;
        J.at = now;
    }
    if (J.state == DISK_JOB_STOPPING && t > 1.0) { J.state = DISK_JOB_STOPPED; J.at = now; }
}

uint32_t disks_sample_revision(double now) {
    step_time(now);
    return (uint32_t)J.state * 100000u + (J.state == DISK_JOB_RUNNING ? (uint32_t)((now - J.at) * 5) : 0);
}

static void add_check(DiskJobView *v, const char *id, DiskCheckStatus s, const char *detail, const char *fix) {
    DiskCheck *c = realloc(v->checks, (size_t)(v->n_checks + 1) * sizeof *c);
    if (!c) return;
    v->checks = c;
    c = &c[v->n_checks++];
    snprintf(c->id, sizeof c->id, "%s", id);
    c->status = s;
    c->detail = dup(detail);
    c->fix = dup(fix);
}

static void add_step(DiskJobView *v, const char *kind, int partition, uint64_t from, uint64_t to, uint64_t length) {
    DiskStep *s = realloc(v->steps, (size_t)(v->n_steps + 1) * sizeof *s);
    if (!s) return;
    v->steps = s;
    s = &s[v->n_steps++];
    *s = (DiskStep){ .partition = partition, .from = from, .to = to, .length = length };
    snprintf(s->kind, sizeof s->kind, "%s", kind);
}

void disks_sample_view(DiskJobView *v, double now) {
    step_time(now);
    memset(v, 0, sizeof *v);
    v->state = J.state;
    v->op = J.op;
    if (J.state < DISK_JOB_PLANNED) return;
    v->plan = 1;
    v->loses_data = J.loses;
    v->can_apply = !disks_sample_has("fail");
    v->resumable = J.op == DISK_OP_ALLOCATE || J.op == DISK_OP_RESUME;
    if (J.op == DISK_OP_RESIZE) { v->min = J.p.used + 2 * GB; v->max = J.p.length + 300 * GB; }
    add_check(v, "size", DISK_CHECK_OK, "The size is a multiple of 1 MiB", "");
    add_check(v, "fit", DISK_CHECK_OK, "", "");
    add_check(v, "bitlocker", DISK_CHECK_OK, "not encrypted", "");
    if (disks_sample_has("fail")) {
        add_check(v, "pagefile", DISK_CHECK_FAIL, "D:\\pagefile.sys 8.00 GiB is in use", "Remove the page file from the volume and restart");
        add_check(v, "cluster_align", DISK_CHECK_WARN, "The cluster size is larger than 4 KiB", "");
    } else if (J.op == DISK_OP_ALLOCATE) add_check(v, "winre", DISK_CHECK_WARN, "WinRE is on partition 4", "");
    if (J.op == DISK_OP_ALLOCATE || J.op == DISK_OP_RESUME) {
        add_step(v, "shrink", J.from.number, J.from.length, J.from.length - J.size, 0);
        if (J.from.start > J.p.start)   /* the space comes from the right: that partition moves to the right */
            add_step(v, "move", J.from.number, J.from.start, J.from.start + J.size, J.from.used ? J.from.used : 96 * GB);
        else for (int i = J.from.number ? J.from.number + 1 : J.p.number; i <= J.p.number; i++)   /* from the left: those after it move */
            add_step(v, "move", i, J.p.start, J.p.start - J.size, i == J.p.number && J.p.used ? J.p.used : GB);
        add_step(v, "extend", J.p.number, J.p.length, J.p.length + J.size, 0);
    }
    if (J.op == DISK_OP_CLONE) { add_step(v, "table", 0, 0, 0, 0); add_step(v, "copy", 0, 0, 0, 1200 * GB); add_step(v, "verify", 0, 0, 0, 0); }
    if (J.state >= DISK_JOB_RUNNING) {
        double t = disks_sample_has("slow") ? 0.42 : (now - J.at) / (large() ? 6.0 : 1.0);
        v->total = large() ? (J.op == DISK_OP_CLONE ? 1200 : 96) * GB : 100;
        v->done = (uint64_t)((double)v->total * (t > 1 ? 1 : t));
        v->rate = large() ? 212 * MB : 0;
        v->step = large() ? 2 : 1;
        snprintf(v->phase, sizeof v->phase, "%s", large() ? "copy" : J.op == DISK_OP_FORMAT ? "format" : "");
    }
    if (J.state == DISK_JOB_FAILED) {
        bool lost = disks_sample_has("lost");
        snprintf(v->code, sizeof v->code, "%s", lost ? "protocol" : "io");
        v->message = dup(lost ? "The engine ended without an answer." : "read error at offset 734003200: the device is not ready (os error 21)");
    }
}

#else
typedef int conqueror_disks_sample_is_empty;
#endif
