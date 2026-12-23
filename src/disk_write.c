/* disk_write.c: see disk_write.h. */
#include "disk_write.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

#define MIB 1048576ull
#define DOT "  \xC2\xB7  "

const char *const write_op_word[WRITE_OPS] = { "clone", "clone_part", "restore", "restore_part", "compare", "table_write" };

static uint64_t up(uint64_t v) { return (v + MIB - 1) / MIB * MIB; }
static uint64_t down(uint64_t v) { return v / MIB * MIB; }
static bool one_part(const WriteAsk *a) { return a->op == WRITE_CLONE_PART || a->op == WRITE_RESTORE_PART; }
/* Linux shows a file system without a partition table as one partition from the start of the disk. */
static bool no_table(const DiskInfo *d) { return d->style == DISK_BLANK || (d->n_parts == 1 && !d->parts[0].start); }
static bool has_layout(const WriteAsk *a) { return a->op == WRITE_CLONE || a->op == WRITE_RESTORE; }
static bool is_fs(const char *fs, const char *name) { return u8_starts_with_ci(fs, name) && strlen(fs) == strlen(name); }

/* The smallest length that can work. Only NTFS and FAT volumes can become smaller. The plan of the writer has the exact value. */
static uint64_t least(const WritePart *p) {
    bool can = is_fs(p->fs, "NTFS") || is_fs(p->fs, "FAT32") || is_fs(p->fs, "FAT16");
    if (!can || !p->used || p->used >= p->length) return p->length;
    uint64_t v = up(p->used + p->used / 50 + 64 * MIB);
    return v < p->length ? v : p->length;
}

/* ---- the request -------------------------------------------------------------------------------------------------------------- */

void write_ask_init(WriteAsk *a, WriteOp op) {
    memset(a, 0, sizeof *a);
    a->op = op;
}
static void targets_free(WriteAsk *a) {
    for (int i = 0; i < a->n_targets; i++) disk_info_free(a->target[i]);
    memset(a->target, 0, sizeof a->target);
    a->n_targets = 0;
    a->place = a->room = 0;
    a->into = 0;
}
void write_ask_free(WriteAsk *a) {
    targets_free(a);
    disk_info_free(a->disk);
    memset(a, 0, sizeof *a);
}

static void part_add(WriteAsk *a, int number, uint64_t start, uint64_t length, uint64_t used, const char *fs, const char *label, const char *mount, bool on) {
    if (a->n == WRITE_PARTS) return;
    WritePart *p = &a->part[a->n++];
    memset(p, 0, sizeof *p);
    p->number = number;
    p->start = start;
    p->length = length;
    p->used = used;
    snprintf(p->fs, sizeof p->fs, "%s", fs);
    snprintf(p->label, sizeof p->label, "%s", label);
    snprintf(p->mount, sizeof p->mount, "%s", mount);
    p->min = least(p);
    p->on = on;
}

void write_ask_disk(WriteAsk *a, const DiskInfo *d, int part) {
    DiskInfo *copy = d ? disk_info_copy(d) : NULL;
    disk_info_free(a->disk);
    a->disk = copy;
    a->n = a->grow = 0;
    a->fixed = false;
    a->file[0] = 0;
    targets_free(a);
    if (!copy) return;
    a->size = copy->size;
    a->sector = copy->sector;
    a->style = no_table(copy) ? DISK_BLANK : copy->style;
    for (int i = 0; i < copy->n_parts && a->style != DISK_BLANK; i++) {      /* without a table, the disk goes over as it is */
        const DiskPartInfo *p = &copy->parts[i];
        char name[300];
        disk_part_title(p, name, sizeof name);
        part_add(a, p->number, p->start, p->length, p->has_space ? p->used : 0, p->locked ? "" : p->fs, name, p->mount, !part || p->number == part);
        a->fixed = a->fixed || p->logical;
    }
}

void write_ask_table(WriteAsk *a, const char *file, const DiskInfo *d) {
    write_ask_free(a);
    a->op = WRITE_TABLE;
    snprintf(a->file, sizeof a->file, "%s", file);
    if (d) { a->sector = d->sector; write_target(a, d, true); }
}

bool write_ask_image(WriteAsk *a, const ImageInfo *i, const char *password, int part) {
    disk_info_free(a->disk);
    a->disk = NULL;
    a->n = a->grow = 0;
    targets_free(a);
    snprintf(a->file, sizeof a->file, "%s", i->path);
    snprintf(a->from, sizeof a->from, "%s", i->from);
    snprintf(a->password, sizeof a->password, "%s", password ? password : "");
    a->format = i->format;
    a->size = i->size;
    a->sector = i->sector > 0 ? (uint32_t)i->sector : 512;
    a->style = !strcmp(i->style, "gpt") ? DISK_GPT : !strcmp(i->style, "mbr") ? DISK_MBR : DISK_BLANK;
    a->fixed = false;
    for (int k = 0; k < i->n_parts && a->style != DISK_BLANK; k++) {
        const ImagePart *p = &i->part[k];
        char name[200];
        if (p->label[0]) snprintf(name, sizeof name, "%s", p->label); else snprintf(name, sizeof name, "Partition %d", p->number);
        part_add(a, p->number, p->start, p->length, p->used, p->fs, name, "", !part || p->number == part);
        a->fixed = a->fixed || (a->style == DISK_MBR && p->number > 4);
    }
    return a->size > 0;
}

/* ---- the targets --------------------------------------------------------------------------------------------------------------- */

static bool same_disk(const DiskInfo *a, const DiskInfo *b) { return a && b && a->number == b->number && a->size == b->size && !strcmp(a->path, b->path) && !strcmp(a->serial, b->serial); }

const char *write_target_no(const WriteAsk *a, const DiskInfo *d) {
    if (d->error) return "Couldn't read this disk";
    if (same_disk(a->disk, d) && !one_part(a)) return "This is the source";
    if (a->op == WRITE_COMPARE) return NULL;
    if (d->system) return "This PC runs from it";
    if (d->read_only || d->offline) return "Read-only";
    if (d->health.level == DISK_HEALTH_FAILING) return "It's failing";
    if (!d->serial[0] && !d->guid[0]) return "It has no serial number";
    if (disk_can(d, NULL, DISK_OP_SETUP) != DISK_CAN) return "Conqueror can't write to it";
    if (a->sector && d->sector != a->sector) return "Another sector size";
    if (one_part(a) && no_table(d)) return "It has no partition table";
    if (has_layout(a) && d->size < write_least(a)) return "Too small";
    return NULL;
}
bool write_has_target(const WriteAsk *a, const DiskInfo *d) {
    for (int i = 0; i < a->n_targets; i++) if (same_disk(a->target[i], d)) return true;
    return false;
}
void write_target(WriteAsk *a, const DiskInfo *d, bool on) {
    if (!on) {
        for (int i = 0; i < a->n_targets; i++) if (same_disk(a->target[i], d)) {
            disk_info_free(a->target[i]);
            memmove(a->target + i, a->target + i + 1, (size_t)(--a->n_targets - i) * sizeof *a->target);
            a->target[a->n_targets] = NULL;
            break;
        }
    } else if (!write_has_target(a, d) && !write_target_no(a, d)) {
        if (!has_layout(a)) targets_free(a);
        if (a->n_targets < WRITE_TARGETS && (a->target[a->n_targets] = disk_info_copy(d)) != NULL) a->n_targets++;
    }
    for (int i = 0; i < a->n; i++) a->part[i].want = 0;         /* sizes of another disk */
    if (!on || a->n_targets == 1) a->grow = write_room(a) > up(a->size) ? write_grower(a) : 0;
    write_layout(a);
}
void write_place(WriteAsk *a, uint64_t start, uint64_t length, int into) {
    a->into = into;
    a->place = into ? start : up(start);                          /* a partition that is there keeps its place */
    a->room = into ? length : start + length > a->place ? down(start + length - a->place) : 0;
    write_layout(a);
}

/* ---- the layout ------------------------------------------------------------------------------------------------------------------- */

uint64_t write_room(const WriteAsk *a) {
    uint64_t size = 0;
    for (int i = 0; i < a->n_targets; i++) if (!i || a->target[i]->size < size) size = a->target[i]->size;
    return size > 2 * MIB ? down(size - MIB) : 0;                 /* the last MiB has the second GPT */
}
uint64_t write_least(const WriteAsk *a) {
    uint64_t end = MIB;
    if (!a->n || a->style == DISK_BLANK) return a->size;
    if (a->fixed) {
        for (int i = 0; i < a->n; i++) if (a->part[i].start + a->part[i].length > end) end = a->part[i].start + a->part[i].length;
        return end + MIB;
    }
    for (int i = 0; i < a->n; i++) if (a->part[i].on) end = up(end) + a->part[i].min;
    return up(end) + MIB;
}
bool write_can_resize(const WriteAsk *a, int i) {
    if (i < 0 || i >= a->n || a->fixed || !has_layout(a) || !a->part[i].on) return false;
    const char *fs = a->part[i].fs;                               /* a larger partition with a file system that can't grow helps nobody */
#ifdef _WIN32
    return is_fs(fs, "NTFS") || (a->part[i].min < a->part[i].length);
#else
    return is_fs(fs, "NTFS") || is_fs(fs, "ext4") || is_fs(fs, "ext3") || is_fs(fs, "ext2") || is_fs(fs, "btrfs") || is_fs(fs, "xfs") || a->part[i].min < a->part[i].length;
#endif
}
int write_grower(const WriteAsk *a) {
    int best = -1;
    for (int i = 0; i < a->n; i++) {
#ifdef _WIN32
        bool grows = write_can_resize(a, i) && !u8_starts_with_ci(a->part[i].fs, "FAT");
#else
        bool grows = write_can_resize(a, i) && u8_starts_with_ci(a->part[i].fs, "ext");      /* the writer grows only ext there. The others stay, and Resize gives them the free space */
#endif
        if (grows && (best < 0 || a->part[i].length > a->part[best].length)) best = i;
    }
    return best < 0 ? 0 : a->part[best].number;
}

/* One partition after the other. tight: without the gaps of the source. The end of the last one. */
static uint64_t pack(WriteAsk *a, bool tight) {
    uint64_t end = MIB;
    for (int i = 0; i < a->n; i++) {
        WritePart *p = &a->part[i];
        if (!p->on) continue;
        p->to = up(tight || p->start < end ? end : p->start);
        end = p->to + p->size;
    }
    return end;
}

bool write_layout(WriteAsk *a) {
    if (one_part(a)) {
        for (int i = 0; i < a->n; i++) if (a->part[i].on) {
            WritePart *p = &a->part[i];
            p->to = a->place;
            p->size = a->into || p->length > a->room ? a->room : p->length;
            return a->room > 0 && p->size >= p->min;
        }
        return false;
    }
    if (!has_layout(a)) return a->n_targets > 0;
    uint64_t room = write_room(a);
    if (!room) return false;
    if (!a->n) return true;                                       /* a disk without a table goes over as it is */
    if (a->fixed) {
        for (int i = 0; i < a->n; i++) { a->part[i].to = a->part[i].start; a->part[i].size = a->part[i].length; }
        return write_least(a) <= room + MIB;
    }
    bool own = false;
    WritePart *grow = NULL;
    for (int i = 0; i < a->n; i++) {
        WritePart *p = &a->part[i];
        p->size = p->want ? p->want < p->min ? p->min : p->want : p->length;
        own = own || (p->on && p->want);
        if (p->on && p->number == a->grow) grow = p;
    }
    if (!own && !grow && pack(a, false) <= room) return true;     /* as on the source */
    uint64_t end = pack(a, true);
    while (end > room) {                                          /* the space comes from the partition that has the most of it to spare */
        WritePart *best = NULL;
        for (int i = 0; i < a->n; i++) {
            WritePart *p = &a->part[i];
            if (p->on && p->size > p->min && (!best || p->size - p->min > best->size - best->min)) best = p;
        }
        if (!best) return false;
        uint64_t over = up(end - room), spare = best->size - best->min;
        best->size = spare > over ? down(best->size - over) : best->min;
        if (best->size < best->min) best->size = best->min;
        uint64_t now = pack(a, true);
        if (now >= end) return false;
        end = now;
    }
    if (grow) { grow->size = down(grow->size + (room - end)); end = pack(a, true); if (end > room) { grow->size -= MIB; pack(a, true); } }
    return true;
}

uint64_t write_most(const WriteAsk *a, int i) {
    if (i < 0 || i >= a->n) return 0;
    uint64_t end = MIB, room = write_room(a);
    for (int k = 0; k < a->n; k++) if (a->part[k].on) end = up(end) + (k == i ? 0 : a->part[k].size);
    /* the places are rounded one time for each partition */
    uint64_t left = room > end ? down(room - end) : 0;
    return left > a->part[i].min ? left : a->part[i].min;
}
void write_resize(WriteAsk *a, int i, uint64_t size) {
    if (!write_can_resize(a, i)) return;
    uint64_t most = write_most(a, i), was = a->part[i].length;
    for (int k = 0; k < a->n; k++) if (a->part[k].on && k != i) a->part[k].want = a->part[k].size;     /* the others keep what they have */
    a->grow = 0;
    size = down(size);
    if (u8_starts_with_ci(a->part[i].fs, "FAT") && most > was) most = was;
    if (size > most) size = most;
    if (size < a->part[i].min) size = a->part[i].min;
    a->part[i].want = size;
    write_layout(a);
}

/* ---- the texts and the JSON of the request ----------------------------------------------------------------------------------------- */

static bool say(char *why, size_t cap, const char *fmt, ...) {
    va_list v;
    va_start(v, fmt);
    vsnprintf(why, cap, fmt, v);
    va_end(v);
    return true;
}

bool write_ask_wrong(const WriteAsk *a, char *why, size_t cap) {
    int on = 0;
    char z[32];
    why[0] = 0;
    if (!a->disk && !a->file[0]) return say(why, cap, "Choose what to copy.");
    for (int i = 0; i < a->n; i++) on += a->part[i].on;
    if (a->n && !on && a->op != WRITE_TABLE) return say(why, cap, "Choose at least one partition.");
    if (one_part(a) && on != 1) return say(why, cap, "Choose one partition.");
    if (!a->n_targets) return say(why, cap, "Choose the disk to write to.");
    for (int i = 0; i < a->n_targets; i++) {
        const char *no = write_target_no(a, a->target[i]);
        char name[160];
        disk_title(a->target[i], name, sizeof name);
        if (no) return say(why, cap, "%s can't be the target. %s.", name, no);
    }
    if (one_part(a) && !a->room) return say(why, cap, "Choose a place on the disk.");
    WriteAsk *t = malloc(sizeof *t);                              /* the layout changes only places: a flat copy is enough */
    if (!t) return say(why, cap, "Not enough memory.");
    *t = *a;
    bool fits = write_layout(t);
    memset(t->password, 0, sizeof t->password);
    free(t);
    if (fits) return false;
    if (!one_part(a)) {
        disk_size_text(write_least(a), z, sizeof z);
        return say(why, cap, "These partitions need a disk of at least %s.", z);
    }
    for (int i = 0; i < a->n; i++) if (a->part[i].on) disk_size_text(a->part[i].min, z, sizeof z);
    return say(why, cap, "The partition needs at least %s. This place is smaller.", z);
}

typedef struct Buf { char *s; size_t n, cap; bool bad; } Buf;
static void add(Buf *b, const char *fmt, ...) {
    va_list v;
    va_start(v, fmt);
    int k = vsnprintf(NULL, 0, fmt, v);
    va_end(v);
    if (k < 0 || b->bad) { b->bad = true; return; }
    if (b->n + (size_t)k + 1 > b->cap) {
        size_t cap = (b->n + (size_t)k + 1) * 2;
        char *s = realloc(b->s, cap);
        if (!s) { b->bad = true; return; }
        b->s = s;
        b->cap = cap;
    }
    va_start(v, fmt);
    vsnprintf(b->s + b->n, (size_t)k + 1, fmt, v);
    va_end(v);
    b->n += (size_t)k;
}
static void add_owned(Buf *b, char *s) { if (s) add(b, "%s", s); else b->bad = true; free(s); }

char *write_ask_json(const WriteAsk *a) {
    Buf b = { 0 };
    add(&b, "{\"op\":\"%s\",\"source\":{", write_op_word[a->op]);
    if (a->disk) { add(&b, "\"disk\":"); add_owned(&b, disk_ref_json(a->disk)); }
    else if (a->op == WRITE_TABLE) { add(&b, "\"table\":"); add_owned(&b, image_quote(a->file)); }
    else { add(&b, "\"image\":"); add_owned(&b, image_ref_json(a->file, a->password, NULL)); }
    add(&b, "},\"targets\":[");
    for (int i = 0; i < a->n_targets; i++) { add(&b, i ? "," : ""); add_owned(&b, disk_ref_json(a->target[i])); }
    add(&b, "]");
    if (a->disk && a->n_snap) {
        add(&b, ",\"volumes\":[");
        for (int i = 0; i < a->n_snap; i++) { add(&b, "%s{\"number\":%d,\"path\":", i ? "," : "", a->snap[i].number); add_owned(&b, image_quote(a->snap[i].path)); add(&b, "}"); }
        add(&b, "]");
    }
    if (one_part(a) || (has_layout(a) && a->n && !a->fixed)) {
        bool first = true;
        add(&b, ",\"parts\":[");
        for (int i = 0; i < a->n; i++) {
            const WritePart *p = &a->part[i];
            if (!p->on) continue;
            add(&b, "%s{\"from\":%d,\"start\":%" PRIu64 ",\"length\":%" PRIu64 "}", first ? "" : ",", p->number, p->to, p->size);
            first = false;
        }
        add(&b, "]");
    }
    add(&b, ",\"options\":{\"mode\":\"%s\",\"check\":%s", a->all ? "all" : "used", a->no_check ? "false" : "true");
    if (a->clean && !a->all) add(&b, ",\"clean\":true");
    if (a->new_ids) add(&b, ",\"new_ids\":true");
    if (a->delta) add(&b, ",\"delta\":true");
    if (a->skip_bad) add(&b, ",\"skip_bad\":true");
    add(&b, "}}");
    if (b.bad) { if (b.s) memset(b.s, 0, b.n); free(b.s); return NULL; }
    return b.s;
}

DiskInfo *write_after(const WriteAsk *a) {
    if (!a->n_targets || (!has_layout(a) && !one_part(a))) return NULL;
    int small = 0;
    for (int i = 1; i < a->n_targets; i++) if (a->target[i]->size < a->target[small]->size) small = i;
    DiskInfo *d = disk_info_copy(a->target[small]);
    if (!d) return NULL;
    DiskPartInfo *old = d->parts, *now = calloc((size_t)(a->n + d->n_parts + 1), sizeof *now);
    if (!now) { disk_info_free(d); return NULL; }
    int n = 0;
    if (one_part(a)) for (int i = 0; i < d->n_parts; i++) if (!a->into || old[i].number != a->into) now[n++] = old[i];
    for (int i = 0; i < a->n; i++) {
        const WritePart *p = &a->part[i];
        if (!p->on || !p->size) continue;
        DiskPartInfo q = { 0 };
        if (a->disk) for (int k = 0; k < a->disk->n_parts; k++) if (a->disk->parts[k].number == p->number) q = a->disk->parts[k];
        q.number = one_part(a) ? a->into : p->number;
        q.start = p->to;
        q.length = p->size;
        q.system = false;
        q.mount[0] = 0;
        q.used = p->used;
        q.has_space = p->used > 0;
        q.free = q.has_space && p->size > p->used ? p->size - p->used : 0;
        if (!a->disk) { q.kind = DISK_PART_DATA; snprintf(q.fs, sizeof q.fs, "%s", p->fs); snprintf(q.label, sizeof q.label, "%s", p->label); }
        int at = n++;
        while (at > 0 && now[at - 1].start > q.start) { now[at] = now[at - 1]; at--; }
        now[at] = q;
    }
    free(old);
    d->parts = now;
    d->n_parts = n;
    if (has_layout(a)) d->style = a->style;
    return d;
}

/* ---- the plan of the writer --------------------------------------------------------------------------------------------------------- */

static uint64_t num(const JsonNode *o, const char *key) { double v = json_get_num(o, key, 0); return v > 0 ? (uint64_t)v : 0; }
static bool yes(const JsonNode *o, const char *key) { const JsonNode *x = json_get(o, key); return x && x->type == JSON_TRUE; }

bool write_plan_read(WritePlan *p, WriteAsk *a, const JsonNode *done) {
    memset(p, 0, sizeof *p);
    const JsonNode *o = json_get(done, "plan"), *checks = json_get(o, "checks"), *parts = json_get(o, "parts"), *steps = json_get(o, "steps");
    p->number = (int)json_get_num(done, "write", 0);
    p->can_apply = yes(done, "can_apply");
    p->loses_data = !o || !json_get(o, "loses_data") || yes(o, "loses_data");       /* not known counts as a loss */
    p->least = num(o, "min");
    for (const JsonNode *x = steps ? steps->child : NULL; x; x = x->next) if (json_get_str(x, "kind") && !strcmp(json_get_str(x, "kind"), "copy")) p->bytes += num(x, "length");
    int battery = (int)json_get_num(done, "battery", -1);
    if (battery >= 0) {
        WriteCheck *c = &p->check[p->n_checks++];
        snprintf(c->id, sizeof c->id, "battery");
        c->status = DISK_CHECK_FAIL;
        snprintf(c->text, sizeof c->text, "The battery is at %d%%. Connect the charger.", battery);
    }
    for (const JsonNode *x = checks ? checks->child : NULL; x; x = x->next) {
        const char *id = json_get_str(x, "id"), *s = json_get_str(x, "status"), *t = json_get_str(x, "detail"), *f = json_get_str(x, "fix");
        if (!s || p->n_checks == (int)(sizeof p->check / sizeof *p->check)) continue;
        WriteCheck *c = &p->check[p->n_checks++];
        snprintf(c->id, sizeof c->id, "%s", id ? id : "");
        c->status = !strcmp(s, "ok") ? DISK_CHECK_OK : !strcmp(s, "warn") ? DISK_CHECK_WARN : DISK_CHECK_FAIL;
        snprintf(c->text, sizeof c->text, "%s", t ? t : "");
        snprintf(c->fix, sizeof c->fix, "%s", f ? f : "");
        if (c->status == DISK_CHECK_FAIL) p->can_apply = false;
    }
    for (const JsonNode *x = parts ? parts->child : NULL; x; x = x->next)
        for (int i = 0; i < a->n; i++) if (a->part[i].number == (int)json_get_num(x, "from", -1) && a->part[i].on) {
            if (num(x, "min")) a->part[i].min = num(x, "min");
            if (num(x, "length")) { a->part[i].to = num(x, "start"); a->part[i].size = num(x, "length"); }
        }
    if (!p->number) p->can_apply = false;
    return o != NULL;
}

void write_check_text(const WriteCheck *c, char *out, size_t cap) {
    static const struct { const char *id, *text; bool more; } t[] = {        /* more: the text of the writer has a name or a number that helps */
        { "same_disk", "The target is the source.", false },
        { "image_here", "The image is on the target. Copy it to another disk first.", false },
        { "system_disk", "This PC runs from the target.", false },
        { "twice", "The same disk is in the list two times.", false },
        { "unique", "Two disks look the same. Disconnect one of them, then check again.", false },
        { "read_only", "The target is read-only.", false },
        { "sector", "The disks have different sector sizes. Conqueror can't copy between them.", false },
        { "mounted", "", true },
        { "size", "The target is too small.", false },
        { "same_ids", "The copy gets the same disk ID as the source. Don't connect both at the same time, or turn on \"New IDs\".", false },
        { "boot", "With new IDs, a system on the copy may not start.", false },
    };
    out[0] = 0;
    if (c->status != DISK_CHECK_OK) for (size_t i = 0; i < sizeof t / sizeof *t; i++) if (!t[i].more && !strcmp(c->id, t[i].id)) { snprintf(out, cap, "%s", t[i].text); return; }
    snprintf(out, cap, "%s%s%s", c->text, c->fix[0] ? " " : "", c->fix);
}

/* ---- the end -------------------------------------------------------------------------------------------------------------------------- */

void write_end_read(WriteEnd *e, const WriteAsk *a, const JsonNode *done) {
    memset(e, 0, sizeof *e);
    const JsonNode *o = json_get(done, "result"), *all = json_get(o, "targets"), *bad = json_get(o, "bad");
    e->seconds = num(done, "seconds");
    e->written = num(o, "written");
    e->checked = yes(o, "checked");
    e->same = yes(o, "same");
    e->different = num(o, "different");
    for (const JsonNode *x = bad ? bad->child : NULL; x; x = x->next) e->bad += num(x, "length");
    int i = 0;
    for (const JsonNode *x = all ? all->child : NULL; x; x = x->next, i++) {
        const JsonNode *f = json_get(x, "failed"), *left = json_get(json_get(x, "start_files"), "left");
        for (const JsonNode *l = left ? left->child : NULL; l; l = l->next) if (l->type == JSON_STRING && l->string[0] == '/') e->start_left++;
        if (!f || f->type != JSON_OBJECT) { e->good++; continue; }
        e->failed++;
        if (e->why[0]) continue;
        char name[160] = "A disk";
        if (i < a->n_targets) disk_title(a->target[i], name, sizeof name);
        snprintf(e->why, sizeof e->why, "%s isn't complete: %s", name, write_fail_text(json_get_str(f, "code"), json_get_str(f, "message")));
    }
}

void write_end_text(const WriteEnd *e, const WriteAsk *a, char *out, size_t cap) {
    char z[32], line[500];
    disk_size_text(e->written, z, sizeof z);
    if (a->op == WRITE_COMPARE) {
        if (e->same) { snprintf(out, cap, "Both are the same."); return; }
        disk_size_text(e->different, z, sizeof z);
        snprintf(out, cap, "They're different in %s.", z);
        return;
    }
    if (a->op == WRITE_TABLE) { snprintf(out, cap, "The partition table is back."); return; }
    bool restore = a->op == WRITE_RESTORE || a->op == WRITE_RESTORE_PART;
    const char *what = restore ? "Restored" : "Cloned";
    if (e->failed && !e->good) { snprintf(out, cap, "%s", e->why); return; }
    if (e->good > 1) snprintf(line, sizeof line, "%s to %d disks", what, e->good);
    else snprintf(line, sizeof line, "%s", what);
    snprintf(out, cap, "%s%s. %s written.", line, e->checked ? " and checked" : "", z);
    size_t n = strlen(out);
    if (e->bad) {
        disk_size_text(e->bad, z, sizeof z);
        snprintf(out + n, cap - n, " %s of the source couldn't be read. It's empty in the copy.", z);
        n = strlen(out);
    }
    if (e->start_left) {
        snprintf(out + n, cap - n, " Its start files still have the old IDs, so the copy may not start.");
        n = strlen(out);
    }
    if (e->failed) snprintf(out + n, cap - n, " %s", e->why);
}

const char *write_fail_text(const char *code, const char *message) {
    static const struct { const char *code, *text; } t[] = {
        { "cancelled", "You didn't give permission. Nothing changed." },
        { "identity", "This isn't the disk that you chose. Nothing changed. Check the cables, then try again." },
        { "changed", "The disk changed after the check. Nothing changed. Check again." },
        { "denied", "The system didn't permit it. Nothing changed." },
        { "busy", "Another disk job is running. Try again when it ends." },
        { "read", "A part of the source can't be read. The target isn't complete. \"Go on when a part can't be read\" is in More options." },
        { "verify", "The target didn't keep what was written. It's damaged, or it isn't as large as it says." },
        { "io", "A disk stopped answering. The target isn't complete. Check the cable, then continue." },
        { "damaged", "The image is damaged. The target isn't complete." },
        { "password", "The password isn't correct." },
        { "format", "Conqueror can't read this file." },
    };
    for (size_t i = 0; code && i < sizeof t / sizeof *t; i++) if (!strcmp(code, t[i].code)) return t[i].text;
    if (code && (!strcmp(code, "locked") || !strcmp(code, "check") || !strcmp(code, "unsupported")) && message && *message) return message;
    return "It didn't work. The target may not be complete.";
}
