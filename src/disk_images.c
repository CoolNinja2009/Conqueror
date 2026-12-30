/* disk_images.c: see disk_images.h. */
#include "disk_images.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disks_doc.h"
#include "plat/plat_file.h"
#include "util.h"

const char *const image_format_word[IMAGE_FORMATS] = { "cqimg", "vhdx", "vhd", "raw", "vmdk", "qcow2", "iso", "vdi", "ewf", "partclone", "clonezilla" };
const char *const image_format_end[IMAGE_FORMATS] = { ".cqimg", ".vhdx", ".vhd", ".img", ".vmdk", ".qcow2", ".iso", ".vdi", ".e01", ".partclone", "clonezilla-img" };
/* FAT32 holds less than 4 GB in one file. A DVD and a Blu-ray disc have some space for their file system. */
const uint64_t image_part_size[IMAGE_PARTS] = { 0, 4000000000ull, 4600000000ull, 24900000000ull };

#define VHD_MOST (2040ull * 1024 * 1024 * 1024)

/* ---- text ---------------------------------------------------------------------------------------------------------------- */

typedef struct Buf { char *s; size_t n, cap; bool bad; } Buf;

static void put(Buf *b, const char *s, size_t n) {
    if (b->bad) return;
    if (b->n + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 512;
        while (cap < b->n + n + 1) cap *= 2;
        char *v = realloc(b->s, cap);
        if (!v) { b->bad = true; return; }
        b->s = v;
        b->cap = cap;
    }
    memcpy(b->s + b->n, s, n);
    b->s[b->n += n] = 0;
}
static void say(Buf *b, const char *fmt, ...) {
    char t[400];
    va_list a;
    va_start(a, fmt);
    int n = vsnprintf(t, sizeof t, fmt, a);
    va_end(a);
    if (n < 0 || n >= (int)sizeof t) b->bad = true; else put(b, t, (size_t)n);
}
static void quoted(Buf *b, const char *s) {
    put(b, "\"", 1);
    for (; *s; s++) {
        char c = *s, e[8];
        if (c == '"' || c == 0x5C) { e[0] = 0x5C; e[1] = c; put(b, e, 2); }
        else if ((uint8_t)c < 32) say(b, "\\u%04x", (uint8_t)c);
        else put(b, &c, 1);
    }
    put(b, "\"", 1);
}
/* The text, or NULL. A text that isn't complete goes away, with its passwords. */
static char *end(Buf *b) {
    if (!b->bad) return b->s;
    if (b->s) { memset(b->s, 0, b->n); free(b->s); }
    return NULL;
}
static char *copy(const char *s) {
    size_t n = strlen(s) + 1;
    char *c = malloc(n);
    if (c) memcpy(c, s, n);
    return c;
}
char *image_quote(const char *s) { Buf b = { 0 }; quoted(&b, s); return end(&b); }

/* ---- the request ----------------------------------------------------------------------------------------------------------- */

void image_ask_init(ImageAsk *a) {
    memset(a, 0, sizeof *a);
    a->level = IMAGE_NORMAL;
}
/* The compiler must keep this write. */
static void wipe(void *p, size_t n) { volatile char *c = p; while (n--) *c++ = 0; }
void image_ask_free(ImageAsk *a) {
    disk_info_free(a->disk);
    free(a->file);
    wipe(a, sizeof *a);
}

/* A name that was cut must not end with a part of a character. */
static void whole_chars(char *s) {
    size_t n = strlen(s), k = n;
    while (k && n - k < 3 && ((uint8_t)s[k - 1] & 0xC0) == 0x80) k--;
    if (!k || (uint8_t)s[k - 1] < 0xC0) return;
    size_t need = (uint8_t)s[k - 1] >= 0xF0 ? 3 : (uint8_t)s[k - 1] >= 0xE0 ? 2 : 1;
    if (n - k < need) s[k - 1] = 0;
}
static void file_name(char *s) {
    for (; *s; s++) if (strchr("/:*?\"<>|", *s) || *s == 0x5C || (uint8_t)*s < 32) *s = '_';
}
void image_ask_disk(ImageAsk *a, const DiskInfo *d, const DiskPartInfo *p) {
    char t[160];
    disk_info_free(a->disk);
    free(a->file);
    a->file = NULL;
    a->disk = disk_info_copy(d);
    memset(a->part, 0, sizeof a->part);
    a->behind = p != NULL;
    for (int i = 0; a->disk && p && i < d->n_parts && i < IMAGE_ASK_PARTS; i++) if (&d->parts[i] == p) { a->part[i] = true; a->behind = false; }
    if (!p) disk_title(d, t, sizeof t);
    else if (p->label[0] || !p->mount[0]) { DiskPartInfo q = *p; q.mount[0] = 0; disk_part_title(&q, t, sizeof t); }      /* a file name has no ':' */
    else snprintf(t, sizeof t, "Drive %.60s", p->mount[1] == ':' && !p->mount[2] ? (char[2]){ p->mount[0] } : p->mount);
    snprintf(a->name, sizeof a->name, "%.150s", t);
    whole_chars(a->name);
    file_name(a->name);
}
bool image_ask_file(ImageAsk *a, const char *path) {
    const char *leaf = path;
    for (const char *s = path; *s; s++) if (plat_is_sep((unsigned char)*s)) leaf = s + 1;
    char *c = copy(path);
    if (!c) return false;
    disk_info_free(a->disk);
    free(a->file);
    a->disk = NULL;
    a->behind = false;
    a->file = c;
    const char *dot = strrchr(leaf, '.');
    snprintf(a->name, sizeof a->name, "%.*s", dot && dot != leaf ? (int)(dot - leaf) : 150, leaf);
    whole_chars(a->name);
    if (!a->folder[0]) snprintf(a->folder, sizeof a->folder, "%.*s", (int)(leaf - path), path);
    return true;
}
bool image_ask_target(const ImageAsk *a, char *out, size_t cap) {
    size_t n = strlen(a->folder);
    if (!n || !a->name[0]) return false;
    int k = snprintf(out, cap, "%s%s%s%s", a->folder, plat_is_sep((unsigned char)a->folder[n - 1]) ? "" : PLAT_SEPS, a->name, image_format_end[a->format]);
    return k > 0 && (size_t)k < cap;
}
bool image_ask_uses(const ImageAsk *a, int i) {
    bool some = false;
    if (!a->disk || i < 0 || i >= a->disk->n_parts) return false;
    for (int k = 0; k < IMAGE_ASK_PARTS; k++) some = some || a->part[k];
    return !some || (i < IMAGE_ASK_PARTS && a->part[i]);
}
uint64_t image_ask_size(const ImageAsk *a) {
    uint64_t n = 0;
    if (!a->disk) return 0;
    if (a->all && image_ask_uses(a, 0) && !a->part[0]) return a->disk->size;
    for (int i = 0; i < a->disk->n_parts; i++) {
        const DiskPartInfo *p = &a->disk->parts[i];
        if (image_ask_uses(a, i)) n += !a->all && p->used && p->used < p->length ? p->used : p->length;
    }
    return n;
}
bool image_ask_wrong(const ImageAsk *a, char *why, size_t cap) {
    const char *w = NULL;
    uint64_t size = a->disk ? a->disk->size : 0;
    if (!a->disk && !a->file) w = "Choose what goes into the image.";
    else if (a->behind) w = "Conqueror can choose only from the first 128 partitions of a disk.";
    else if (!a->folder[0]) w = "Choose a folder for the image.";
    else if (!a->name[0]) w = "Give the image a name.";
    else if (strpbrk(a->name, "/:*?\"<>|") || strchr(a->name, 0x5C)) w = "The name has a character that a file name can't have.";
    else if (a->format == IMAGE_VHD && size > VHD_MOST) w = "A VHD file holds at most 2 TB. Choose VHDX.";
    else if (a->format == IMAGE_VHD && a->disk && a->disk->sector == 4096) w = "A VHD file can't hold a disk with sectors of 4 KB. Choose VHDX.";
    else if (a->format == IMAGE_CQ && a->password[0] && strcmp(a->password, a->again)) w = "The two passwords aren't the same.";
    else if (a->format == IMAGE_CQ && a->password[0] && strlen(a->password) < 8) w = "Use a password with 8 or more characters.";
    else if (a->disk)
        for (int i = 0; i < a->disk->n_parts && !w; i++) {     /* the image would grow while it is read */
            const char *m = a->disk->parts[i].mount;
            size_t n = strlen(m);
            if (n && image_ask_uses(a, i) && !_strnicmp(m, a->folder, n) && (n > 1 || !a->folder[1]) &&
                (m[n - 1] == ':' || plat_is_sep((unsigned char)m[n - 1]) || !a->folder[n] || plat_is_sep((unsigned char)a->folder[n]))) w = "The folder is on a partition that goes into the image. Choose a folder on another disk.";
        }
    if (w) snprintf(why, cap, "%s", w);
    return w != NULL;
}

char *image_ref_json(const char *path, const char *password, const char *more) {
    Buf b = { 0 };
    say(&b, "{\"path\":");
    quoted(&b, path);
    if (password && *password) { say(&b, ",\"password\":"); quoted(&b, password); }
    if (more) put(&b, more, strlen(more));
    say(&b, "}");
    return end(&b);
}
char *image_ask_json(const ImageAsk *a) {
    static const int level[IMAGE_LEVELS] = { 1, 3, 12, 0 };
    char why[200], path[2400];
    Buf b = { 0 };
    if (image_ask_wrong(a, why, sizeof why) || !image_ask_target(a, path, sizeof path)) return NULL;
    say(&b, "{\"source\":");
    if (a->file) {
        char *r = image_ref_json(a->file, a->file_password, NULL);
        if (r) { put(&b, r, strlen(r)); wipe(r, strlen(r)); } else b.bad = true;
        free(r);
    } else {
        char *d = disk_ref_json(a->disk);
        say(&b, "{\"disk\":");
        if (d) put(&b, d, strlen(d)); else b.bad = true;
        free(d);
        bool some = false, first = true;
        for (int i = 0; i < IMAGE_ASK_PARTS && i < a->disk->n_parts; i++) some = some || a->part[i];
        if (some) {
            say(&b, ",\"parts\":[");
            for (int i = 0; i < a->disk->n_parts && i < IMAGE_ASK_PARTS; i++) if (a->part[i]) { say(&b, "%s%d", first ? "" : ",", a->disk->parts[i].number); first = false; }
            say(&b, "]");
        }
        /* the engine has its own numbers: it finds each partition by its start */
        say(&b, ",\"numbers\":[");
        for (int i = 0; i < a->disk->n_parts; i++) say(&b, "%s{\"number\":%d,\"start\":%" PRIu64 "}", i ? "," : "", a->disk->parts[i].number, a->disk->parts[i].start);
        say(&b, "]");
        if (a->n_snap) {
            say(&b, ",\"volumes\":[");
            for (int i = 0; i < a->n_snap; i++) { say(&b, "%s{\"number\":%d,\"path\":", i ? "," : "", a->snap[i].number); quoted(&b, a->snap[i].path); say(&b, "}"); }
            say(&b, "]");
        }
        if (a->live) say(&b, ",\"lock\":false");
        say(&b, "}");
    }
    say(&b, ",\"target\":{\"path\":");
    quoted(&b, path);
    say(&b, ",\"format\":\"%s\"", image_format_word[a->format]);
    if (a->format == IMAGE_VHD || a->format == IMAGE_VHDX) say(&b, ",\"kind\":\"%s\"", a->fixed ? "fixed" : "dynamic");
    if (a->format == IMAGE_CQ) {
        say(&b, ",\"level\":%d", level[a->level]);
        if (image_part_size[a->parts]) say(&b, ",\"part_size\":%" PRIu64, image_part_size[a->parts]);
        if (a->password[0]) { say(&b, ",\"password\":"); quoted(&b, a->password); }
    }
    say(&b, "}");
    if (a->base[0] && a->format == IMAGE_CQ) { say(&b, ",\"base\":"); quoted(&b, a->base); }
    say(&b, ",\"mode\":\"%s\",\"check\":%s,\"skip_bad\":%s}", a->all ? "all" : "used", a->no_check ? "false" : "true", a->skip_bad ? "true" : "false");
    return end(&b);
}

/* ---- formats --------------------------------------------------------------------------------------------------------------- */

static bool ends(const char *s, const char *tail) {
    size_t n = strlen(s), k = strlen(tail);
    return n > k && !_strnicmp(s + n - k, tail, k);
}
bool image_is(const char *path) {
    for (int i = 0; i < IMAGE_FORMATS; i++) if (ends(path, image_format_end[i])) return true;
    return ends(path, ".dd") || ends(path, ".vhds") || ends(path, "-ptcl-img") || ends(path, "-ptcl-img.gz.aa") || ends(path, "-ptcl-img.zst.aa") || ends(path, "-pt.sf");
}
bool image_can_attach(ImageFormat f) { return f == IMAGE_VHD || f == IMAGE_VHDX || f == IMAGE_ISO; }
bool image_can_grow(ImageFormat f) { return f == IMAGE_VHD || f == IMAGE_VHDX; }
ImageFormat image_format_of(const char *word) {
    int i = 0;
    while (i < IMAGE_FORMATS && (!word || strcmp(word, image_format_word[i]))) i++;
    return (ImageFormat)i;
}
const char *image_format_name(ImageFormat f) {
    static const char *const n[] = { "Conqueror image", "VHDX", "VHD", "Raw image", "VMDK", "QCOW2", "ISO", "VDI", "E01", "Partclone image", "Clonezilla folder", "Image" };
    return n[f <= IMAGE_FORMATS ? f : IMAGE_FORMATS];
}

/* ---- answers ---------------------------------------------------------------------------------------------------------------- */

static void take(char *out, size_t cap, const JsonNode *o, const char *k) {
    const char *s = json_get_str(o, k);
    snprintf(out, cap, "%s", s ? s : "");
}
static bool yes(const JsonNode *o, const char *k) { const JsonNode *x = json_get(o, k); return x && x->type == JSON_TRUE; }
static uint64_t whole(const JsonNode *o, const char *k) {
    double v = json_get_num(o, k, 0);
    return v > 0 && v < 1.8e19 ? (uint64_t)v : 0;
}
const char *image_fs_name(const char *fs) {
    static const char *const t[][2] = { { "ntfs", "NTFS" }, { "refs", "ReFS" }, { "fat12", "FAT12" }, { "fat16", "FAT16" }, { "fat32", "FAT32" }, { "exfat", "exFAT" }, { "iso9660", "ISO 9660" }, { "bitlocker", "BitLocker" }, { "xfs", "XFS" }, { "btrfs", "Btrfs" }, { "hfs+", "HFS+" }, { "apfs", "APFS" } };
    for (int i = 0; i < countof(t); i++) if (!strcmp(fs, t[i][0])) return t[i][1];
    return fs;
}
bool image_info_part(ImageInfo *i, const JsonNode *row) {
    if (i->n_parts == countof(i->part) || json_get_num(row, "number", -1) < 0) return false;      /* 0: a disc, or a disk without a table */
    ImagePart *p = &i->part[i->n_parts++];
    p->number = (int)json_get_num(row, "number", 0);
    p->start = whole(row, "start");
    p->length = whole(row, "length");
    p->used = whole(row, "used");
    char fs[sizeof p->fs];
    take(fs, sizeof fs, row, "fs");
    snprintf(p->fs, sizeof p->fs, "%s", image_fs_name(fs));
    take(p->label, sizeof p->label, row, "label");
    return true;
}
bool image_info_read(ImageInfo *i, const JsonNode *o) {
    i->format = image_format_of(json_get_str(o, "format"));
    const char *kind = json_get_str(o, "kind"), *parent = json_get_str(o, "parent");
    i->dynamic = kind && strcmp(kind, "fixed");
    i->has_parent = parent && *parent;
    i->is_protected = yes(o, "protected");
    const JsonNode *chain = json_get(o, "chain"), *out = json_get(json_get(o, "meta"), "without");
    i->chain = chain && chain->type == JSON_ARRAY ? chain->count : 0;
    take(i->before, sizeof i->before, json_at(chain, 1), "file");
    i->without[0] = 0;
    size_t n = 0;
    for (int k = 0; out && out->type == JSON_ARRAY && k < out->count && n < sizeof i->without; k++) {
        const char *s = json_get_str(json_at(out, k), "name");
        if (s) n += (size_t)snprintf(i->without + n, sizeof i->without - n, "%s%s", n ? ", " : "", s);
    }
    i->encrypted = yes(o, "encrypted");
    i->size = whole(o, "size");
    i->file_size = whole(o, "file_size");
    i->files = (int)json_get_num(o, "parts", 1);
    i->sector = (int)json_get_num(o, "sector", 512);
    i->time = (int64_t)json_get_num(o, "time", 0);
    take(i->style, sizeof i->style, o, "style");
    const JsonNode *disk = json_get(json_get(o, "meta"), "disk");
    take(i->from, sizeof i->from, disk, "model");
    return i->format != IMAGE_FORMATS && i->size;
}
char *image_diff_json(const char *old_path, const char *path, const char *password, int number) {
    char *a = image_ref_json(old_path, password, NULL), *b = image_ref_json(path, password, NULL);
    size_t n = (a ? strlen(a) : 0) + (b ? strlen(b) : 0) + 80;
    char *j = a && b ? malloc(n) : NULL;
    if (j) snprintf(j, n, "{\"old\":%s,\"new\":%s,\"part\":%d,\"most\":20000}", a, b, number);
    if (a) memset(a, 0, strlen(a));
    if (b) memset(b, 0, strlen(b));
    free(a);
    free(b);
    return j;
}
void image_end_read(ImageEnd *e, const JsonNode *o) {
    memset(e, 0, sizeof *e);
    e->size = whole(o, "size");
    e->file_size = whole(o, "file_size");
    e->files = (int)json_get_num(o, "parts", 1);
    e->seconds = whole(o, "seconds");
    e->written = yes(o, "written");
    e->checked = yes(o, "checked");
    const JsonNode *bad = json_get(o, "bad");
    e->bad = json_num(bad, 0) > 0 ? (uint64_t)json_num(bad, 0) : 0;
}
void image_end_text(const ImageEnd *e, char *out, size_t cap) {
    char size[32], bad[32];
    disk_size_text(e->file_size, size, sizeof size);
    disk_size_text(e->bad, bad, sizeof bad);
    size_t n = (size_t)snprintf(out, cap, e->checked ? "The image is complete and checked, %s." : "The image is complete, %s. It isn't checked.", size);
    if (e->bad && n < cap) snprintf(out + n, cap - n, " %s couldn't be read and is empty in the image.", bad);
}
const char *image_fail_text(const char *code, const char *message) {
    static const struct { const char *code, *text; } t[] = {
        { "password", "That password doesn't open this image." },
        { "parent_gone", "An image before this one isn't in the folder. Put it back, then try again." },
        { "parent_changed", "An image before this one was changed, so this one can't be read." },
        { "choose", "This folder has more than one disk. Open the file that ends with -pt.sf of the disk that you want." },
        { "exists", "A file with this name exists. Choose another name." },
        { "no_space", "The target drive doesn't have enough space." },
        { "too_large", "The target drive can't hold a file of this size. Save the image in parts of 4 GB." },
        { "in_use", "Another program uses this file. Close it, then try again." },
        { "attached", "It's attached already." },
        { "not_attached", "It isn't attached." },
        { "denied", "Conqueror can't open this file. Check its permissions." },
        { "cancelled", "Nothing changed, because the question about rights got no yes." } };
    for (int i = 0; code && i < countof(t); i++) if (!strcmp(code, t[i].code)) return t[i].text;
    if (message && *message) return message;
    return code && !strcmp(code, "damaged") ? "This image is damaged." : "That didn't work.";
}

/* ---- the recent images -------------------------------------------------------------------------------------------------------- */

static char *recent(const char *list, const char *path, bool add) {
    Buf b = { 0 };
    int n = 0;
    put(&b, "", 0);
    if (add && *path && !strchr(path, '\n')) { put(&b, path, strlen(path)); n++; }
    for (const char *s = list ? list : ""; *s && n < IMAGE_RECENT;) {
        const char *e = strchr(s, '\n');
        size_t k = e ? (size_t)(e - s) : strlen(s);
        if (k && !(k == strlen(path) && !_strnicmp(s, path, k))) {
            if (n) put(&b, "\n", 1);
            put(&b, s, k);
            n++;
        }
        s += k + (e != NULL);
    }
    return end(&b);
}
char *image_recent_add(const char *list, const char *path) { return recent(list, path, true); }
char *image_recent_drop(const char *list, const char *path) { return recent(list, path, false); }
