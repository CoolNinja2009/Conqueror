/* disk_write.c: see disk_write.h. */
#include "disk_write.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

#define MIB 1048576ull
#define EFI (260 * MIB)            /* enough for FAT32 on a disk with sectors of 4096 bytes */
#define DOT "  \xC2\xB7  "

const char *const write_op_word[WRITE_OPS] = { "clone", "clone_part", "restore", "restore_part", "compare", "table_write", "edit", "serial", "clear", "layout", "format_fat32", "erase", "media_raw", "gpt_repair", "logical", "media_multi", "win_usb" };

static uint64_t up(uint64_t v) { return (v + MIB - 1) / MIB * MIB; }
static uint64_t down(uint64_t v) { return v / MIB * MIB; }
static bool one_part(const WriteAsk *a) {
    return a->op == WRITE_CLONE_PART || a->op == WRITE_RESTORE_PART || a->op == WRITE_EDIT || a->op == WRITE_SERIAL || a->op == WRITE_FAT32 || a->op == WRITE_LOGICAL ||
           (a->op == WRITE_ERASE && a->erase.what == ERASE_PART) || (a->op == WRITE_FIX && write_fix_part(a->fix.what));
}
bool write_one_part(const WriteAsk *a) { return one_part(a); }
bool write_can_pause(const WriteAsk *a) { return a->op != WRITE_USB_WINDOWS; }
static bool many(const WriteAsk *a) {                                          /* more than one target at the same time */
    return a->op == WRITE_CLONE || a->op == WRITE_RESTORE || a->op == WRITE_CLEAR || a->op == WRITE_LAYOUT || a->op == WRITE_MEDIA || a->op == WRITE_STICKS || (a->op == WRITE_ERASE && a->erase.what == ERASE_DISK);
}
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
    memset(a, 0, sizeof *a);                                   /* also the passwords */
}

static void part_add(WriteAsk *a, int number, uint64_t start, uint64_t length, uint64_t used, const char *fs, const char *label, const char *mount, bool on) {
    if (a->n == WRITE_PARTS) { a->more = true; return; }      /* a clone without a partition is not a clone of the disk */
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
    a->fixed = a->more = a->gpt = a->efi = false;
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
    a->fixed = a->more = a->gpt = a->efi = false;
    for (int k = 0; k < i->n_parts && a->style != DISK_BLANK; k++) {
        const ImagePart *p = &i->part[k];
        char name[200];
        if (p->label[0]) snprintf(name, sizeof name, "%s", p->label); else snprintf(name, sizeof name, "Partition %d", p->number);
        part_add(a, p->number, p->start, p->length, p->used, p->fs, name, "", !part || p->number == part);
        a->fixed = a->fixed || (a->style == DISK_MBR && p->number > 4);
    }
    return a->size > 0;
}

/* ---- the changes without a source ------------------------------------------------------------------------------------------------- */

bool write_is_edit(WriteOp op) { return op >= WRITE_EDIT && op < WRITE_OPS; }
static bool diff_ci(const char *a, const char *b) { return !is_fs(a, b); }
static bool edits_part(const WriteAsk *a) { return a->op == WRITE_FIX || a->op == WRITE_LOGICAL || a->op == WRITE_EDIT || a->op == WRITE_SERIAL || a->op == WRITE_FAT32; }

static const struct { const char *guid, *mbr, *name; } types[] = {
    { "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7", "0x07", "Files" },
    { NULL, "0x0c", "Files (FAT32)" },
    { "c12a7328-f81f-11d2-ba4b-00a0c93ec93b", "0xef", "Start of the PC (EFI)" },
    { "de94bba4-06d1-4d40-a16a-bfd50179d6ac", "0x27", "Recovery" },
    { "0fc63daf-8483-4772-8e79-3d69d8477de4", "0x83", "Linux" },
    { "0657fd6d-a4ab-43c4-84e5-0933c84b4f4f", "0x82", "Linux swap" },
    { "e6d6d379-f507-44c2-a23c-238f2a3df928", "0x8e", "Linux LVM" },
};
bool write_fix_part(WriteFix what) { return what >= FIX_BOOT && what <= FIX_EXT4; }
const char *write_fix_no(WriteFix what, const DiskInfo *d, const DiskPartInfo *p) {
    const char *fs = p ? p->fs : "";
    bool raw = !fs[0] || is_fs(fs, "RAW");               /* the damage can be the reason why nobody knows the file system */
    if (what == FIX_BACK) return NULL;
    if (what == FIX_BASIC) return !disk_is_dynamic(d) ? "Only for dynamic disks" : !d->offline ? "Take the disk offline first, in Windows Disk Management" : NULL;
    if (d->offline) return "The disk is offline";
    if (disk_is_dynamic(d)) return "Not for dynamic disks";
    if (what == FIX_GPT) return d->style == DISK_MBR ? "This disk has an MBR table" : NULL;
    if (what == FIX_MBR_CODE) return d->style != DISK_MBR ? "Only for MBR disks" : NULL;
    if (what == FIX_TABLE_ADD) return NULL;
    if (!p) return "Select a partition first";
    if (p->encrypted) return "The partition is encrypted";
    if (what == FIX_BOOT || what == FIX_BOOT_NEW) return raw || is_fs(fs, "NTFS") || is_fs(fs, "FAT32") || is_fs(fs, "exFAT") ? NULL : "For NTFS, FAT32 and exFAT";
    if (what == FIX_MFT) return raw || is_fs(fs, "NTFS") ? NULL : "For NTFS";
    if (what == FIX_FAT) return raw || is_fs(fs, "FAT32") || is_fs(fs, "FAT16") || is_fs(fs, "FAT12") || is_fs(fs, "FAT") ? NULL : "For FAT drives";
    return raw || is_fs(fs, "ext4") || is_fs(fs, "ext3") || is_fs(fs, "ext2") ? NULL : "For ext4";
}
void write_ask_fix(WriteAsk *a, WriteFix what, const DiskInfo *d, int part) {
    write_ask_edit(a, WRITE_FIX, d, write_fix_part(what) ? part : 0);
    a->fix.what = what;
    const uint64_t place = a->place, room = a->room;
    const int into = a->into;
    targets_free(a);                                    /* the rules for a target are different for each repair */
    write_target(a, d, true);                           /* a disk whose table is gone can be a target only for some repairs */
    a->place = place;
    a->room = room;
    a->into = into;
}
void write_ask_lost(WriteAsk *a, const DiskInfo *d, uint64_t start, uint64_t length, const char *fs, const char *label) {
    write_ask_fix(a, FIX_TABLE_ADD, d, 0);
    a->place = start;
    a->room = length;
    snprintf(a->fix.fs, sizeof a->fix.fs, "%s", fs);
    snprintf(a->fix.label, sizeof a->fix.label, "%s", label);
}
bool write_type_at(int i, bool mbr, const char **type, const char **name) {
    for (size_t k = 0; k < sizeof types / sizeof *types; k++) {
        const char *t = mbr ? types[k].mbr : types[k].guid;
        if (!t || i--) continue;
        *type = t;
        *name = types[k].name;
        return true;
    }
    return false;
}
const char *write_type_name(const char *type) {
    for (size_t k = 0; k < sizeof types / sizeof *types; k++) if ((types[k].guid && !diff_ci(types[k].guid, type)) || !diff_ci(types[k].mbr, type)) return types[k].name;
    return NULL;
}
static bool hex_only(const char *s, size_t n) { return strlen(s) == n && strspn(s, "0123456789abcdefABCDEF") == n; }
bool write_type_ok(const char *type, bool mbr) {
    if (mbr) return !strncmp(type, "0x", 2) && hex_only(type + 2, 2) && strcmp(type + 2, "00");
    if (strlen(type) != 36) return false;
    for (int i = 0; i < 36; i++) if ((i == 8 || i == 13 || i == 18 || i == 23) ? type[i] != '-' : !strchr("0123456789abcdefABCDEF", type[i])) return false;
    return true;
}

void write_ask_edit(WriteAsk *a, WriteOp op, const DiskInfo *d, int part) {
    write_ask_free(a);
    a->op = op;
    a->edit.number = part;
    a->edit.count = 2;
    a->erase = (WriteErase){ part ? ERASE_PART : ERASE_DISK, ERASE_ZEROS, 1, ERASE_SAMPLES };
    a->edit.mbr = op != WRITE_CLEAR && op != WRITE_LAYOUT && d->style == DISK_MBR;
    write_target(a, d, true);
    for (int i = 0; i < d->n_parts; i++) if (part && d->parts[i].number == part) {
        a->into = part;
        a->place = d->parts[i].start;
        a->room = d->parts[i].length;
        a->edit.to_logical = !d->parts[i].logical;
        snprintf(a->edit.was.type, sizeof a->edit.was.type, "%s", d->parts[i].type);
        snprintf(a->edit.was.name, sizeof a->edit.was.name, "%s", d->parts[i].name);
        snprintf(a->edit.label, sizeof a->edit.label, "%.11s", d->parts[i].label);
        for (const char *c = a->edit.label; *c; c++) if (*c & 0x80) { a->edit.label[0] = 0; break; }
        a->edit.now = a->edit.was;
    }
}

void write_ask_media(WriteAsk *a, const char *file) {
    write_ask_free(a);
    a->op = WRITE_MEDIA;
    snprintf(a->file, sizeof a->file, "%s", file);
    snprintf(a->media.host, sizeof a->media.host, "raspberrypi");
}
static void copy_str(char *out, size_t cap, const JsonNode *o, const char *key) { const char *s = json_get_str(o, key); snprintf(out, cap, "%s", s ? s : ""); }
static bool is_true(const JsonNode *o, const char *key) { const JsonNode *x = json_get(o, key); return x && x->type == JSON_TRUE; }
bool write_media_info(WriteMedia *m, const JsonNode *done) {
    MediaInfo *i = &m->info;
    const char *k = json_get_str(done, "kind");
    memset(i, 0, sizeof *i);
    if (!k) return false;
    i->kind = !strcmp(k, "windows") ? MEDIA_WINDOWS : !strcmp(k, "linux") ? MEDIA_LINUX : !strcmp(k, "pi") ? MEDIA_PI : MEDIA_OTHER;
    copy_str(i->name, sizeof i->name, done, "name");
    copy_str(i->version, sizeof i->version, done, "version");
    copy_str(i->arch, sizeof i->arch, done, "arch");
    copy_str(i->label, sizeof i->label, done, "label");
    copy_str(i->persist, sizeof i->persist, done, "persist");
    copy_str(i->sum, sizeof i->sum, done, "sum");
    i->size = (uint64_t)json_get_num(done, "size", 0);
    const char *pack = json_get_str(done, "pack");
    i->packed = pack && strcmp(pack, "none");
    if (i->packed && i->kind == MEDIA_WINDOWS) i->kind = MEDIA_OTHER;      /* its files can't be read, so it goes to the stick as it is */
    i->hybrid = is_true(done, "hybrid");
    i->split = is_true(done, "needs_split");
    m->files = i->kind == MEDIA_LINUX && !i->hybrid && !i->packed;
    if (i->packed) i->persist[0] = 0;
    const JsonNode *files = json_get(done, "by_files"), *how = files && files->type == JSON_OBJECT && (m->files || i->kind == MEDIA_WINDOWS) ? files : done;
    i->uefi = is_true(how, "uefi");
    i->bios = is_true(how, "bios");
    i->secure = is_true(how, "secure");
    const char *reason = json_str(json_at(json_get(how, "reasons"), 0));
    snprintf(i->reason, sizeof i->reason, "%s", reason ? reason : "");
    int n = 0;                                                 /* FAT32: 11 characters, and only simple ones */
    for (const char *c = i->label; *c && n < 11; c++) if ((*c >= '0' && *c <= '9') || (*c >= 'A' && *c <= 'Z') || (*c >= 'a' && *c <= 'z') || *c == '_' || *c == '-') m->label[n++] = *c;
    m->label[n] = 0;
    if (!m->sum[0]) snprintf(m->sum, sizeof m->sum, "%s", i->sum);
    return m->known = true;
}
/* The SHA-256 as a page shows it can have spaces and a name after it. */
static bool sum_ok(const char *s) { return strspn(s, "0123456789abcdefABCDEF") == 64 && !s[64]; }
static bool host_ok(const char *s) {
    size_t n = strlen(s);
    return n > 0 && n < 64 && strspn(s, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-") == n && s[0] != '-' && s[n - 1] != '-';
}
static bool user_ok(const char *s) {
    size_t n = strlen(s);
    return n > 0 && n < 33 && s[0] >= 'a' && s[0] <= 'z' && strspn(s, "abcdefghijklmnopqrstuvwxyz0123456789_-") == n && strcmp(s, "root");
}
/* A local account of Windows: 1 to 20 characters. Without the signs that Windows or the answer file can't have. */
static bool account_ok(const char *s) {
    static const char *const taken[] = { "administrator", "guest", "system", "defaultaccount", "wdagutilityaccount", "none", "con", "nul", "aux", "prn" };
    size_t n = 0, letters = 0;
    for (const char *c = s; *c; c++) {
        if ((unsigned char)*c < 0x20 || strchr("\"/[]:;|=,+*?<>@%&'^!()`", *c) || *c == 0x5C) return false;
        if ((*c & 0xC0) != 0x80) n++;
        letters += *c != ' ' && *c != '.';
    }
    for (size_t i = 0; i < sizeof taken / sizeof *taken; i++) if (!_stricmp(s, taken[i])) return false;
    return n > 0 && n <= 20 && letters && s[0] != ' ' && s[strlen(s) - 1] != ' ' && s[strlen(s) - 1] != '.';
}
static bool media_wrong(const WriteAsk *a, char *why, size_t cap) {
    const WriteMedia *m = &a->media;
    bool raw = m->info.kind != MEDIA_WINDOWS && !m->files, starts = m->info.uefi || m->info.bios || m->info.kind == MEDIA_PI;
    if (!a->file[0]) snprintf(why, cap, "Choose a file first.");
    else if (!m->known) snprintf(why, cap, "Conqueror reads the file first.");
    else if (m->info.packed && !m->info.hybrid) snprintf(why, cap, "The file is packed. Unpack it, then choose the file in it.");
    else if (m->info.kind != MEDIA_PI && !m->info.hybrid && !starts) snprintf(why, cap, "A PC can't start from this file. Choose another file.");
    else if (m->info.kind == MEDIA_OTHER && !m->info.hybrid) snprintf(why, cap, "Conqueror can't make a start stick from this file. Choose another file.");
    else if (m->sum[0] && !sum_ok(m->sum)) snprintf(why, cap, "A SHA-256 has 64 digits, from 0 to 9 and A to F.");
    else if (m->info.kind == MEDIA_WINDOWS && m->answers && m->local && !account_ok(m->user)) snprintf(why, cap, "Enter a user name of 1 to 20 letters, digits and spaces.");
    else if (m->info.kind == MEDIA_PI && !host_ok(m->host)) snprintf(why, cap, "The name of the device can have letters, digits and hyphens.");
    else if (m->info.kind == MEDIA_PI && (m->user[0] || m->password[0]) && !user_ok(m->user)) snprintf(why, cap, "A user name has small letters and digits, and starts with a letter.");
    else if (m->info.kind == MEDIA_PI && m->user[0] && !m->password[0]) snprintf(why, cap, "Give the user a password.");
    else if (m->info.kind == MEDIA_PI && m->ssid[0] && m->psk[0] && strlen(m->psk) < 8) snprintf(why, cap, "A Wi-Fi password has at least 8 characters.");
    else if (m->info.kind == MEDIA_PI && m->ssid[0] && strlen(m->country) != 2) snprintf(why, cap, "Wi-Fi needs the two letters of your country, for example US.");
    else if (!a->n_targets) snprintf(why, cap, "Choose a stick.");
    else for (int i = 0; i < a->n_targets; i++) if (a->target[i]->size < m->info.size + (raw ? (uint64_t)m->keep_gb << 30 : m->info.size / 50 + 64 * MIB)) {
        char t[160], z[32];
        disk_title(a->target[i], t, sizeof t);
        disk_size_text(m->info.size + ((uint64_t)m->keep_gb << 30), z, sizeof z);
        snprintf(why, cap, "%s is too small. This needs %s.", t, z);
        break;
    }
    return why[0] != 0;
}

void write_values_row(WriteAsk *a, const JsonNode *row) {
    WriteEdit *e = &a->edit;
    const char *area = json_get_str(row, "area"), *type = json_get_str(row, "type"), *flags = json_get_str(row, "flags"), *name = json_get_str(row, "name");
    /* by its place: Windows can have another number for a partition than its table */
    if (!area || strcmp(area, "entry") || !a->n_targets || (uint64_t)json_get_num(row, "first", 0) * a->target[0]->sector != a->place || !type || !flags) return;
    uint64_t f = strtoull(flags, NULL, 0);
    memset(&e->was, 0, sizeof e->was);
    snprintf(e->was.type, sizeof e->was.type, "%s", type);
    snprintf(e->was.name, sizeof e->was.name, "%s", name ? name : "");
    if (e->mbr) {
        unsigned long t = strtoul(type, NULL, 0);
        e->was.active = f == 0x80;
        e->was.hidden = t == 0x11 || t == 0x14 || t == 0x16 || t == 0x17 || t == 0x1B || t == 0x1C || t == 0x1E;
    } else {
        e->was.required = f & 1;
        e->was.read_only = f >> 60 & 1;
        e->was.hidden = (f >> 62 & 3) != 0;                 /* hidden, or without a letter */
    }
    e->now = e->was;
    e->known = true;
}

static bool same_values(const WriteValues *x, const WriteValues *y) {
    return !diff_ci(x->type, y->type) && !strcmp(x->name, y->name) && x->hidden == y->hidden && x->active == y->active && x->read_only == y->read_only && x->required == y->required;
}
/* The number of UTF-16 units, as a GPT has them. */
static int units(const char *s) {
    int n = 0;
    for (; *s; s++) n += (*s & 0xC0) == 0x80 ? 0 : (*s & 0xF8) == 0xF0 ? 2 : 1;
    return n;
}
static bool serial_ok(const char *s) {
    int n = 0;
    for (; *s; s++) if (strchr("0123456789abcdefABCDEF", *s)) n++; else if (*s != '-') return false;
    return n == 0 || n == 8 || n == 16 || n == 32;
}
static bool edit_wrong(const WriteAsk *a, char *why, size_t cap) {
    const WriteEdit *e = &a->edit;
    why[0] = 0;
    if (a->op == WRITE_MEDIA) return media_wrong(a, why, cap);
    if (a->op >= WRITE_STICKS) return multi_wrong(a, why, cap);
    if (!a->n_targets) snprintf(why, cap, "Select a disk first.");
    else if (a->op == WRITE_ERASE && a->erase.what == ERASE_PART && !a->into) snprintf(why, cap, "Choose a partition.");
    else if (a->op == WRITE_FIX) {
        const DiskPartInfo *p = NULL;
        for (int i = 0; i < a->target[0]->n_parts; i++) if (a->into && a->target[0]->parts[i].number == a->into) p = &a->target[0]->parts[i];
        const char *no = write_fix_no(a->fix.what, a->target[0], p);
        if (no) snprintf(why, cap, "%s.", no);
        else if (a->fix.what == FIX_BACK && !a->file[0]) snprintf(why, cap, "Choose the file that Conqueror saved before the repair.");
        else if (a->fix.what == FIX_TABLE_ADD && !a->room) snprintf(why, cap, "Look for lost partitions first.");
        else if (a->fix.what != FIX_BACK && !a->fix.undo[0]) snprintf(why, cap, "Conqueror has no place to save the old sectors.");
    }
    else if (a->op == WRITE_EDIT && e->known && !write_type_ok(e->now.type, e->mbr)) snprintf(why, cap, e->mbr ? "A type looks like 0x07." : "A type has 32 digits in 5 groups.");
    else if (a->op == WRITE_EDIT && units(e->now.name) > 36) snprintf(why, cap, "The name can have at most 36 characters.");
    else if (a->op == WRITE_EDIT && e->mbr && e->now.hidden != e->was.hidden && diff_ci(e->now.type, e->was.type)) snprintf(why, cap, "Change the type or hide the partition, not both at once.");
    else if (a->op == WRITE_EDIT && e->known && !e->new_guid && same_values(&e->was, &e->now)) snprintf(why, cap, "Nothing is different yet.");
    else if (a->op == WRITE_LOGICAL && !e->mbr) snprintf(why, cap, "A GPT disk has no logical partitions, and it doesn't need them.");
    else if (a->op == WRITE_SERIAL && !serial_ok(e->serial)) snprintf(why, cap, "A serial number has 8, 16 or 32 digits, from 0 to 9 and A to F.");
    else if (a->op == WRITE_LAYOUT && e->layout == LAYOUT_SAVED && !a->file[0]) snprintf(why, cap, "Choose the file with the layout.");
    else if (a->op == WRITE_LAYOUT && e->layout == LAYOUT_EQUAL && (e->count < 2 || e->count > (e->mbr ? 4 : 16))) snprintf(why, cap, e->mbr ? "An MBR disk can have 2 to 4 equal partitions." : "Choose 2 to 16 partitions.");
    return why[0] != 0;
}

/* ---- the targets --------------------------------------------------------------------------------------------------------------- */

static bool same_disk(const DiskInfo *a, const DiskInfo *b) { return a && b && a->number == b->number && a->size == b->size && !strcmp(a->path, b->path) && !strcmp(a->serial, b->serial); }

const char *write_target_no(const WriteAsk *a, const DiskInfo *d) {
    if (d->error) return "Couldn't read this disk";
    if (same_disk(a->disk, d) && !one_part(a)) return "This is the source";
    if (a->op == WRITE_COMPARE) return NULL;
    if (d->system) return "This PC runs from it";
    const bool rest = a->op == WRITE_FIX && (a->fix.what == FIX_BASIC || a->fix.what == FIX_BACK);      /* no volume of the disk is in use when it is offline */
    if (d->read_only || (d->offline && !rest)) return "Read-only";
    if (d->health.level == DISK_HEALTH_FAILING) return "It's failing";
    if (!d->serial[0] && !d->guid[0]) return "It has no serial number";
    DiskInfo now = *d;                                       /* the rules for all other values of the disk stay */
    if (rest) now.offline = false;
    if (rest && disk_is_dynamic(d)) now.style = DISK_MBR;      /* "Take back" too: a change that stopped can leave a dynamic disk */
    else if (rest && a->fix.what == FIX_BASIC) return "It isn't a dynamic disk";
    if (disk_can(&now, NULL, DISK_OP_SETUP) != DISK_CAN) return "Conqueror can't write to it";
    if (a->sector && d->sector != a->sector) {                    /* the writer makes a new table for the other sectors, but not one with logical partitions */
        bool can = has_layout(a) && a->n && a->style != DISK_BLANK && !write_fixed(a) && (d->sector == 512 || d->sector == 4096) && (a->sector == 512 || a->sector == 4096);
        if (!can) return "Another sector size";
    }
    if (a->n_targets && a->sector && !write_has_target(a, d) && d->sector != a->target[0]->sector) return "Another sector size than the first one";
    if (one_part(a) && no_table(d)) return "It has no partition table";
    if (has_layout(a) && d->size < write_least(a)) return "Too small";
    return NULL;
}
bool write_can_gpt(const WriteAsk *a) { return has_layout(a) && a->style == DISK_MBR && a->n > 0; }
bool write_can_efi(const WriteAsk *a) {
    if (!write_can_gpt(a)) return false;
    for (int i = 0; i < a->n; i++) for (int k = 0; a->disk && a->part[i].on && k < a->disk->n_parts; k++)
        if (a->disk->parts[k].number == a->part[i].number && a->disk->parts[k].kind == DISK_PART_EFI) return false;
    return true;
}
/* The copy gets a new partition for the start files. */
static bool adds_efi(const WriteAsk *a) { return a->gpt && a->efi && write_can_efi(a); }
/* A disk with sectors of 4096 bytes needs another NTFS and exFAT than one with 512, and Conqueror has no safe way to make it. */
static bool sector_bound(const char *fs) { return is_fs(fs, "NTFS") || is_fs(fs, "exFAT") || is_fs(fs, "ReFS"); }
bool write_other_sector(const WriteAsk *a) { return has_layout(a) && a->n_targets && a->sector && a->target[0]->sector != a->sector; }
bool write_fixed(const WriteAsk *a) { return a->fixed && !(a->gpt && write_can_gpt(a)); }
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
        if (!many(a)) targets_free(a);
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
/* The request names a place, and the question to the user names a partition by its number. Another program can change the table, and an
 * MBR disk then gives new numbers: both must still be the same partition. */
bool write_place_here(const WriteAsk *a) {
    if (!one_part(a) || !a->n_targets || !a->room) return true;
    const DiskInfo *d = a->target[0];
    for (int i = 0; i < d->n_parts; i++) {
        const DiskPartInfo *p = &d->parts[i];
        if (a->into ? p->number == a->into : p->start < a->place + a->room && a->place < p->start + p->length) return a->into && p->start == a->place && p->length == a->room;
    }
    return !a->into;
}

/* ---- the layout ------------------------------------------------------------------------------------------------------------------- */

uint64_t write_room(const WriteAsk *a) {
    uint64_t size = 0;
    for (int i = 0; i < a->n_targets; i++) if (!i || a->target[i]->size < size) size = a->target[i]->size;
    /* an entry of an MBR has 32 bits for a sector. The space behind that place can't be used, and the writer refuses it */
    if (a->style == DISK_MBR && !(a->gpt && write_can_gpt(a)) && !write_fixed(a)) for (int i = 0; i < a->n_targets; i++) {
        uint64_t most = (uint64_t)UINT32_MAX * (a->target[i]->sector ? a->target[i]->sector : 512) + MIB;
        if (size > most) size = most;
    }
    if (adds_efi(a)) size = size > EFI ? size - EFI : 0;      /* the new partition is behind the others */
    return size > 2 * MIB ? down(size - MIB) : 0;                 /* the last MiB has the second GPT */
}
uint64_t write_least(const WriteAsk *a) {
    uint64_t end = MIB;
    if (!a->n || a->style == DISK_BLANK) return a->size;
    if (write_fixed(a)) {
        for (int i = 0; i < a->n; i++) if (a->part[i].start + a->part[i].length > end) end = a->part[i].start + a->part[i].length;
        return end + MIB;
    }
    for (int i = 0; i < a->n; i++) if (a->part[i].on) end = up(end) + a->part[i].min;
    return up(end) + (adds_efi(a) ? EFI : 0) + MIB;
}
bool write_can_resize(const WriteAsk *a, int i) {
    if (i < 0 || i >= a->n || write_fixed(a) || !has_layout(a) || !a->part[i].on) return false;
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
    if (write_fixed(a)) {
        for (int i = 0; i < a->n; i++) { a->part[i].to = a->part[i].start; a->part[i].size = a->part[i].length; }
        return write_least(a) <= room + MIB;
    }
    bool own = false;
    WritePart *grow = NULL;
    for (int i = 0; i < a->n; i++) {
        WritePart *p = &a->part[i];
        p->size = p->want ? p->want < p->min ? p->min : p->want : p->length < p->min ? p->min : p->length;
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
    if (write_is_edit(a->op)) return edit_wrong(a, why, cap);
    int on = 0;
    char z[32];
    why[0] = 0;
    if (!a->disk && !a->file[0]) return say(why, cap, "Choose what to copy.");
    if (a->more && a->op != WRITE_COMPARE) return say(why, cap, "The source has more than %d partitions. Conqueror can't copy it.", WRITE_PARTS);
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
    for (int i = 0; write_other_sector(a) && i < a->n; i++) if (a->part[i].on && sector_bound(a->part[i].fs))
        return say(why, cap, "This target has sectors of %u bytes, and the source has %u. Conqueror can't copy %s to it. Leave out %s, then copy its files.", a->target[0]->sector, a->sector, a->part[i].fs, a->part[i].label[0] ? a->part[i].label : "this partition");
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

static void add_text(Buf *b, const char *key, const char *s) { if (s[0]) { add(b, ",\"%s\":", key); add_owned(b, image_quote(s)); } }
static void add_erase(Buf *b, const WriteAsk *a) {
    static const char *const how[ERASE_HOWS] = { "zeros", "random", "test", "auto", "bitlocker_key", "luks_key" }, *const what[] = { "disk", "partition", "gaps" }, *const check[] = { "none", "sample", "full" };
    const WriteErase *e = &a->erase;
    if (e->how < ERASE_OWN) add(b, ",\"what\":\"%s\"", what[e->what]);      /* a purge is of the full disk, or of the key of one partition */
    add(b, ",\"method\":\"%s\"", how[e->how]);
    if (e->how < ERASE_OWN) add(b, ",\"passes\":%d,\"verify\":\"%s\"", e->how == ERASE_TEST ? 1 : e->passes, check[e->how == ERASE_TEST ? ERASE_ALL : e->check]);
    if (e->what == ERASE_PART) add(b, ",\"number\":%d,\"start\":%llu", a->into, (unsigned long long)a->place);
}
char *write_answer_file(const WriteMedia *m) {
    if (m->info.kind != MEDIA_WINDOWS || !m->answers || (!m->local && !m->quiet && !m->any_pc)) return NULL;
    const char *arch = !strcmp(m->info.arch, "arm64") ? "arm64" : !strcmp(m->info.arch, "x86") ? "x86" : "amd64";
    char part[300];
    Buf b = { 0 };
    int n = 0;
#define COMPONENT(name) (snprintf(part, sizeof part, "<component name=\"" name "\" processorArchitecture=\"%s\" language=\"neutral\" publicKeyToken=\"31bf3856ad364e35\" versionScope=\"nonSxS\">\r\n", arch), part)
#define COMMAND "<RunSynchronousCommand wcm:action=\"add\"><Order>%d</Order><Path>%s</Path></RunSynchronousCommand>\r\n"
    add(&b, "<?xml version=\"1.0\" encoding=\"utf-8\"?>\r\n<unattend xmlns=\"urn:schemas-microsoft-com:unattend\" xmlns:wcm=\"http://schemas.microsoft.com/WMIConfig/2002/State\">\r\n");
    if (m->any_pc) {
        static const char *const t[] = { "BypassTPMCheck", "BypassSecureBootCheck", "BypassRAMCheck" };
        add(&b, "<settings pass=\"windowsPE\">%s<RunSynchronous>\r\n", COMPONENT("Microsoft-Windows-Setup"));
        for (int i = 0; i < 3; i++) { char c[160]; snprintf(c, sizeof c, "reg add HKLM\\SYSTEM\\Setup\\LabConfig /v %s /t REG_DWORD /d 1 /f", t[i]); add(&b, COMMAND, i + 1, c); }
        add(&b, "</RunSynchronous></component></settings>\r\n");
    }
    if (m->local) {
        add(&b, "<settings pass=\"specialize\">%s<RunSynchronous>\r\n", COMPONENT("Microsoft-Windows-Deployment"));
        add(&b, COMMAND, 1, "reg add HKLM\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\OOBE /v BypassNRO /t REG_DWORD /d 1 /f");
        add(&b, "</RunSynchronous></component></settings>\r\n");
    }
    if (m->local || m->quiet) {
        add(&b, "<settings pass=\"oobeSystem\">%s", COMPONENT("Microsoft-Windows-Shell-Setup"));
        add(&b, "<OOBE>%s%s</OOBE>\r\n", m->local ? "<HideOnlineAccountScreens>true</HideOnlineAccountScreens>" : "", m->quiet ? "<ProtectYourPC>3</ProtectYourPC>" : "");
        if (m->local) {
            /* no password in the file: it's plain text on the stick. Windows asks for one at the first sign-in */
            add(&b, "<UserAccounts><LocalAccounts><LocalAccount wcm:action=\"add\"><Name>%s</Name><DisplayName>%s</DisplayName><Group>Administrators</Group><Password><Value></Value><PlainText>true</PlainText></Password></LocalAccount></LocalAccounts></UserAccounts>\r\n", m->user, m->user);
            add(&b, "<FirstLogonCommands><SynchronousCommand wcm:action=\"add\"><Order>%d</Order><CommandLine>net user &quot;%s&quot; /logonpasswordchg:yes</CommandLine></SynchronousCommand></FirstLogonCommands>\r\n", ++n, m->user);
        }
        add(&b, "</component></settings>\r\n");
    }
    add(&b, "</unattend>\r\n");
#undef COMPONENT
#undef COMMAND
    if (b.bad) { free(b.s); return NULL; }
    return b.s;
}
static void add_media(Buf *b, const WriteAsk *a) {
    const WriteMedia *m = &a->media;
    add_text(b, "file", a->file);
    if (m->info.kind == MEDIA_WINDOWS || m->files) add_text(b, "label", m->label);
    if (m->info.kind == MEDIA_WINDOWS) {
        char *x = write_answer_file(m);
        add(b, ",\"scheme\":\"%s\"", m->mbr ? "mbr" : "gpt");
        if (x) add_text(b, "unattend", x);
        free(x);
    }
    else if (m->info.kind == MEDIA_LINUX && !m->files && m->keep_gb) { add(b, ",\"persist\":%llu", (unsigned long long)m->keep_gb << 30); add_text(b, "kind", m->info.persist); }
    else if (m->info.kind == MEDIA_PI) {
        add_text(b, "host", m->host);
        if (m->user[0]) { add_text(b, "user", m->user); add_text(b, "password", m->password); }
        if (m->ssid[0]) { add_text(b, "ssid", m->ssid); add_text(b, "psk", m->psk); add_text(b, "country", m->country); }
        add(b, ",\"ssh\":%s", m->ssh ? "true" : "false");
    }
    add_text(b, "sha256", m->sum);
}
static const char *op_word(const WriteAsk *a) {
    const WriteMedia *m = &a->media;
    if (a->op == WRITE_ERASE && a->erase.how >= ERASE_OWN) return "purge";
    static const char *const fix[FIXES] = { "table_add", "gpt_repair", "mbr_code", "boot_repair", "boot_repair", "mft_mirror", "fat_repair", "ext4_super", "undo", "to_basic" };
    if (a->op == WRITE_FIX) return fix[a->fix.what];
    if (a->op != WRITE_MEDIA) return write_op_word[a->op];
    return m->info.kind == MEDIA_WINDOWS ? "media_windows" : m->info.kind == MEDIA_PI ? "media_pi" : m->files ? "media_files" : m->info.kind == MEDIA_LINUX && m->keep_gb ? "media_linux" : "media_raw";
}
static void add_edit(Buf *b, const WriteAsk *a) {
    if (a->op == WRITE_ERASE) { add_erase(b, a); return; }
    if (a->op == WRITE_MEDIA) { add_media(b, a); return; }
    if (a->op >= WRITE_STICKS) { char *more = multi_ask_json(a); if (more) add(b, "%s", more); else b->bad = true; free(more); return; }
    if (a->op == WRITE_FIX) {
        if (a->fix.what == FIX_BACK) { add_text(b, "file", a->file); return; }
        if (a->fix.what == FIX_TABLE_ADD) add(b, ",\"start\":%llu,\"length\":%llu", (unsigned long long)a->place, (unsigned long long)a->room);
        else if (write_fix_part(a->fix.what)) add(b, ",\"number\":%d,\"start\":%llu", a->into, (unsigned long long)a->place);
        if (a->fix.what == FIX_BOOT || a->fix.what == FIX_BOOT_NEW) add(b, ",\"from\":\"%s\"", a->fix.what == FIX_BOOT ? "backup" : "values");
        if (a->fix.what == FIX_BASIC && a->fix.gpt) add(b, ",\"style\":\"gpt\"");
        if (a->fix.what == FIX_GPT && a->fix.keep) add(b, ",\"keep\":\"%s\"", a->fix.keep == 1 ? "main" : "backup");
        add_text(b, "undo", a->fix.undo);
        return;
    }
    const WriteEdit *e = &a->edit;
    const WriteValues *x = &e->was, *y = &e->now;
    if (a->op == WRITE_EDIT) {
        add(b, ",\"edits\":[{\"number\":%d,\"start\":%llu", e->number, (unsigned long long)a->place);
        if (diff_ci(x->type, y->type)) add(b, ",\"type\":\"%s\"", y->type);
        if (!e->mbr && strcmp(x->name, y->name)) { add(b, ",\"name\":"); add_owned(b, image_quote(y->name)); }
        if (!e->mbr && e->new_guid) add(b, ",\"guid\":\"new\"");
        if (e->mbr && x->active != y->active) add(b, ",\"active\":%s", y->active ? "true" : "false");
        if (x->hidden != y->hidden) add(b, ",\"hidden\":%s", y->hidden ? "true" : "false");
        if (!e->mbr && (x->read_only != y->read_only || x->required != y->required)) {
            bool ro = x->read_only != y->read_only, rq = x->required != y->required, both;
            add(b, ",\"attributes\":{\"set\":[");
            both = ro && y->read_only && rq && y->required;
            add(b, "%s%s%s],\"clear\":[", ro && y->read_only ? "\"read_only\"" : "", both ? "," : "", rq && y->required ? "\"required\"" : "");
            both = ro && !y->read_only && rq && !y->required;
            add(b, "%s%s%s]}", ro && !y->read_only ? "\"read_only\"" : "", both ? "," : "", rq && !y->required ? "\"required\"" : "");
        }
        add(b, "}]");
    } else if (a->op == WRITE_LOGICAL) add(b, ",\"number\":%d,\"start\":%llu,\"to\":\"%s\"", e->number, (unsigned long long)a->place, e->to_logical ? "logical" : "primary");
    else if (a->op == WRITE_SERIAL) add(b, ",\"number\":%d,\"start\":%llu,\"serial\":\"%s\"", e->number, (unsigned long long)a->place, e->serial[0] ? e->serial : "new");
    else if (a->op == WRITE_CLEAR) add(b, ",\"style\":\"%s\"", e->none ? "none" : e->mbr ? "mbr" : "gpt");
    else if (a->op == WRITE_FAT32) {
        add(b, ",\"number\":%d,\"start\":%llu,\"cluster\":%d,\"full\":%s", e->number, (unsigned long long)a->place, e->cluster, e->full ? "true" : "false");
        if (e->label[0]) { add(b, ",\"label\":"); add_owned(b, image_quote(e->label)); }
    } else if (e->layout == LAYOUT_SAVED) { add(b, ",\"from_table\":"); add_owned(b, image_quote(a->file)); }
    else {
        const char *fs = e->plain ? "" : ",\"fs\":\"fat32\"";
        add(b, ",\"style\":\"%s\",\"parts\":[", e->mbr ? "mbr" : "gpt");
        if (e->layout == LAYOUT_START) add(b, "{\"size\":536870912,\"type\":\"efi\",\"fs\":\"fat32\"},");
        for (int i = 0; i < (e->layout == LAYOUT_EQUAL ? e->count : 1); i++) {
            add(b, "%s{\"type\":\"data\"%s", i ? "," : "", fs);
            if (!e->plain && e->label[0]) {
                char l[32];
                if (e->layout == LAYOUT_EQUAL) snprintf(l, sizeof l, "%.9s%d", e->label, i + 1); else snprintf(l, sizeof l, "%s", e->label);
                add(b, ",\"label\":");
                add_owned(b, image_quote(l));
            }
            add(b, "}");
        }
        add(b, "]");
    }
}

char *write_ask_json(const WriteAsk *a) {
    Buf b = { 0 };
    if (write_is_edit(a->op)) {
        add(&b, "{\"op\":\"%s\",\"targets\":[", op_word(a));
        for (int i = 0; i < a->n_targets; i++) { add(&b, i ? "," : ""); add_owned(&b, disk_ref_json(a->target[i])); }
        add(&b, "]");
        add_edit(&b, a);
        add(&b, "}");
        if (b.bad) { if (b.s) memset(b.s, 0, b.n); free(b.s); return NULL; }
        return b.s;
    }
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
    if (one_part(a) || (has_layout(a) && a->n && !write_fixed(a))) {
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
    if (a->gpt && write_can_gpt(a)) add(&b, adds_efi(a) ? ",\"style\":\"gpt\",\"efi\":%llu" : ",\"style\":\"gpt\"", (unsigned long long)EFI);
    add(&b, "}}");
    if (b.bad) { if (b.s) memset(b.s, 0, b.n); free(b.s); return NULL; }
    return b.s;
}

DiskInfo *write_after(const WriteAsk *a) {
    bool erased = a->op == WRITE_ERASE && a->erase.what == ERASE_DISK, whole = a->op == WRITE_CLEAR || a->op == WRITE_LAYOUT || erased;
    if (!a->n_targets || edits_part(a) || (a->op == WRITE_ERASE && !erased) || (!has_layout(a) && !one_part(a) && !whole)) return NULL;
    int small = 0;
    for (int i = 1; i < a->n_targets; i++) if (a->target[i]->size < a->target[small]->size) small = i;
    DiskInfo *d = disk_info_copy(a->target[small]);
    if (!d) return NULL;
    DiskPartInfo *old = d->parts, *now = calloc((size_t)(a->n + d->n_parts + 2), sizeof *now);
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
    if (adds_efi(a)) {                                            /* as the writer does it: in the first space that is large enough */
        DiskPartInfo q = { .kind = DISK_PART_EFI, .start = MIB, .length = EFI };
        int at = 0;
        while (at < n && now[at].start < q.start + EFI) { q.start = up(now[at].start + now[at].length); at++; }
        snprintf(q.fs, sizeof q.fs, "FAT32");
        bool taken = true;
        while (taken) {                                           /* the first free number */
            q.number++;
            taken = false;
            for (int i = 0; i < n; i++) taken = taken || now[i].number == q.number;
        }
        memmove(now + at + 1, now + at, (size_t)(n++ - at) * sizeof *now);
        now[at] = q;
    }
    free(old);
    d->parts = now;
    d->n_parts = n;
    if (has_layout(a)) d->style = a->gpt && write_can_gpt(a) ? DISK_GPT : a->style;
    if (erased) d->style = DISK_BLANK;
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
        snprintf(c->id, sizeof c->id, "%s%s", a->op == WRITE_MEDIA || a->op >= WRITE_STICKS ? "media_" : "", id ? id : "");      /* the texts for a clone don't fit a stick */
        c->status = !strcmp(s, "ok") ? DISK_CHECK_OK : !strcmp(s, "warn") ? DISK_CHECK_WARN : DISK_CHECK_FAIL;
        snprintf(c->text, sizeof c->text, "%s", t ? t : "");
        snprintf(c->fix, sizeof c->fix, "%s", f ? f : "");
        if (c->status == DISK_CHECK_FAIL) p->can_apply = false;
    }
    if (a->op == WRITE_CLEAR || a->op == WRITE_LAYOUT) {          /* the layout that the first disk gets, for its picture */
        a->n = 0;
        for (const JsonNode *x = parts ? parts->child : NULL; x && a->n < WRITE_PARTS; x = x->next) {
            if (num(x, "target") || !num(x, "length")) continue;
            WritePart *w = &a->part[a->n++];
            memset(w, 0, sizeof *w);
            w->number = (int)num(x, "number");
            w->to = num(x, "start");
            w->size = num(x, "length");
            w->on = true;
            if (!a->edit.plain && a->edit.layout != LAYOUT_SAVED) snprintf(w->fs, sizeof w->fs, "FAT32");
        }
    } else for (const JsonNode *x = parts ? parts->child : NULL; x; x = x->next)
        for (int i = 0; i < a->n; i++) if (a->part[i].number == (int)json_get_num(x, "from", -1) && a->part[i].on) {
            if (num(x, "min")) a->part[i].min = num(x, "min");
            if (num(x, "length")) { a->part[i].to = num(x, "start"); a->part[i].size = num(x, "length"); }
        }
    if (a->op == WRITE_MEDIA) {
        const JsonNode *keep = json_get(o, "persist"), *added = json_get(keep, "added");
        copy_str(a->media.word, sizeof a->media.word, keep, "word");
        if (!added || added->type != JSON_FALSE) a->media.word[0] = 0;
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
        { "sector", "", true },
        { "mounted", "", true },
        { "size", "The target is too small.", false },
        { "same_ids", "The copy gets the same disk ID as the source. Don't connect both at the same time, or turn on \"New IDs\".", false },
        { "boot", "", true },
        { "number", "This partition isn't on the disk anymore. Read the disks again.", false },
        { "style", "", true },
        { "guid_used", "Another partition has this ID.", false },
        { "active", "Only a primary partition can be active.", false },
        { "serial_form", "NTFS needs 16 digits, FAT32 and exFAT need 8, and ext4 needs 32.", false },
        { "uuid_sums", "This file system uses its number for its own checks. Conqueror can't change it.", false },
        { "fs", "This file system has no serial number that Conqueror can change.", false },
        { "cluster", "This cluster size doesn't work here. Choose Automatic.", false },
        { "count", "There are too many partitions.", false },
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
        const char *result = json_get_str(x, "result");          /* an erase tells the truth about each target, also without an error */
        bool part = result && strcmp(result, "complete");
        if (a->op == WRITE_ERASE) {
            const char *level = json_get_str(x, "level");
            if (!i) e->purge = true;
            if (part || !level || strcmp(level, "purge") || (f && f->type == JSON_OBJECT)) e->purge = false;
            e->bad += num(x, "bad_bytes");
        }
        if ((!f || f->type != JSON_OBJECT) && !part) { e->good++; continue; }
        e->failed++;
        if (e->why[0]) continue;
        char name[160] = "A disk";
        if (i < a->n_targets) disk_title(a->target[i], name, sizeof name);
        if (!f || f->type != JSON_OBJECT) {
            snprintf(e->why, sizeof e->why, strcmp(result, "stopped") ? "%s isn't erased completely. Old data can still be there." : "%s: stopped. Only a part is erased.", name);
            continue;
        }
        snprintf(e->why, sizeof e->why, "%s isn't complete: %s", name, write_fail_text(json_get_str(f, "code"), json_get_str(f, "message")));
    }
}

static void erase_end(const WriteEnd *e, const WriteAsk *a, char *out, size_t cap) {
    char z[32];
    if (e->failed && !e->good) { snprintf(out, cap, "%s", e->why); return; }
    if (a->erase.what == ERASE_GAPS) snprintf(out, cap, "The unallocated space is erased");
    else if (a->erase.what == ERASE_PART) snprintf(out, cap, "The partition is erased");
    else if (e->good > 1) snprintf(out, cap, "%d disks are erased", e->good);
    else snprintf(out, cap, "The disk is erased");
    size_t n = strlen(out);
    n += (size_t)snprintf(out + n, cap - n, e->checked ? " and checked." : ".");
    if (e->bad) {
        disk_size_text(e->bad, z, sizeof z);
        n += (size_t)snprintf(out + n, cap - n, " %s couldn't be written, so old data can still be there.", z);
    }
    if (e->failed && n < cap) snprintf(out + n, cap - n, " %s", e->why);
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
    if (write_is_edit(a->op)) {
        static const char *const t[] = { "The partition has its new values.", "The drive has its new serial number.", "The disk has no partitions.", "The partitions are ready.", "The drive is ready.", "", "", "", "", "", "" };
        if (a->op == WRITE_LOGICAL && e->good) { snprintf(out, cap, a->edit.to_logical ? "The partition is a logical one, with all its files." : "The partition is a primary one, with all its files."); return; }
        if (a->op == WRITE_ERASE) { erase_end(e, a, out, cap); return; }
        if (a->op >= WRITE_STICKS && e->good) {
            multi_end_text(a, e->good, out, cap);
            size_t n = strlen(out);
            if (e->failed && n < cap) snprintf(out + n, cap - n, " %s", e->why);
            return;
        }
        if (a->op == WRITE_MEDIA && e->good) {
            bool pi = a->media.info.kind == MEDIA_PI;
            if (e->good > 1) snprintf(out, cap, "%d %s are ready and checked.", e->good, pi ? "cards" : "sticks");
            else snprintf(out, cap, pi ? "The card is ready and checked. Put it in the Raspberry Pi." : "The stick is ready and checked. To start from it, open the boot menu of the PC.");
            size_t n = strlen(out);
            if (a->media.word[0]) n += (size_t)snprintf(out + n, cap - n, " To keep your files on it, press E in the start menu and add the word %s to the line that starts with linux.", a->media.word);
            if (e->failed && n < cap) snprintf(out + n, cap - n, " %s", e->why);
            return;
        }
        static const char *const fixed[FIXES] = { "The partition is back in the table.", "Both partition tables are good again.", "The disk has new start code.", "The drive has its boot sector back.",
            "The drive has a new boot sector.", "The start of the file table is repaired.", "The file table is repaired.", "The drive has its superblock back.", "The old sectors are back.",
            "The disk is a basic disk now. Take it online in Windows Disk Management." };
        if (a->op == WRITE_FIX && e->good) { snprintf(out, cap, "%s", fixed[a->fix.what]); return; }
        if (e->failed && !e->good) snprintf(out, cap, "%s", e->why);
        else if (e->good > 1) snprintf(out, cap, "%d disks are ready.%s%s", e->good, e->failed ? " " : "", e->failed ? e->why : "");
        else snprintf(out, cap, "%s%s%s", a->op == WRITE_LAYOUT && (a->edit.plain || a->edit.layout == LAYOUT_SAVED) ? "The partitions are ready. Format each one before you use it." : t[a->op - WRITE_EDIT], e->failed ? " " : "", e->failed ? e->why : "");
        return;
    }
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
        { "changed", "The disk or the file changed after the check, so Conqueror stopped. Check again." },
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
