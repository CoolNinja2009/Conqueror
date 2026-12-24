/* disks_proto.c: the pure part of the elevated side of the disk manager (disks_engine.h). It makes no system call and touches no disk:
 * it reads the requests of Conqueror, compares identities, builds the command lines of partmove.exe and ssdclone.exe, reads their
 * JSON lines and changes the bytes of an MBR table. tests/test_disks_admin.c examines all of it. */
#include "win.h"
#include <winioctl.h>

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disks_engine.h"
#include "../../util.h"

/* disks.c: the same bytes give the same texts on both sides of the session */
bool win_disks_parse_descriptor(const uint8_t *b, size_t len, DiskInfo *d, bool *spaces);
bool win_disks_parse_layout(const uint8_t *b, size_t len, DiskInfo *d, uint64_t *active);

#define MIB (1024ull * 1024ull)
#define EXACT 9007199254740992.0   /* 2^53: a larger number of JSON is not exact in a double */

bool wd_fail(WdErr *e, const char *code, const char *fmt, ...) {
    if (e) {
        e->code = code;
        e->check[0] = 0;
        va_list a;
        va_start(a, fmt);
        vsnprintf(e->text, sizeof e->text, fmt, a);
        va_end(a);
    }
    return false;
}

/* ---- requests ---------------------------------------------------------------------------------------------------- */

/* True when each member of o is in the list and is there at most one time. `need` first names must be there. */
static bool members(const JsonNode *o, const char *const *names, int count, int need, const char *what, WdErr *e) {
    if (!o || o->type != JSON_OBJECT) return wd_fail(e, "protocol", "%s isn't an object.", what);
    int seen[16] = { 0 };
    for (const JsonNode *m = o->child; m; m = m->next) {
        int k = 0;
        while (k < count && strcmp(m->key, names[k])) k++;
        if (k == count) return wd_fail(e, "protocol", "%s has an unknown member: %.40s", what, m->key);
        if (seen[k]++) return wd_fail(e, "protocol", "%s has a member two times: %.40s", what, m->key);
    }
    for (int k = 0; k < need; k++)
        if (!seen[k]) return wd_fail(e, "protocol", "%s has no member %s.", what, names[k]);
    return true;
}

static bool num_of(const JsonNode *o, const char *key, uint64_t max, uint64_t *out, WdErr *e) {
    const JsonNode *n = json_get(o, key);
    if (!n || n->type != JSON_NUMBER || !(n->number >= 0 && n->number < EXACT) || floor(n->number) != n->number ||
        (uint64_t)n->number > max)
        return wd_fail(e, "protocol", "The value of %s isn't valid.", key);
    *out = (uint64_t)n->number;
    return true;
}

static bool int_of(const JsonNode *o, const char *key, int max, int *out, WdErr *e) {
    uint64_t v = 0;
    if (!num_of(o, key, (uint64_t)max, &v, e)) return false;
    *out = (int)v;
    return true;
}

static bool str_of(const JsonNode *o, const char *key, char *out, size_t cap, WdErr *e) {
    const JsonNode *n = json_get(o, key);
    if (!n || n->type != JSON_STRING || strlen(n->string) != n->length || n->length >= cap)
        return wd_fail(e, "protocol", "The value of %s isn't valid.", key);
    for (const unsigned char *p = (const unsigned char *)n->string; *p; p++)
        if (*p < 0x20 || *p == 0x7F) return wd_fail(e, "protocol", "The value of %s has a control character.", key);
    memcpy(out, n->string, n->length + 1);
    return true;
}

static bool bool_of(const JsonNode *o, const char *key, bool *out, WdErr *e) {
    const JsonNode *n = json_get(o, key);
    if (!n || (n->type != JSON_TRUE && n->type != JSON_FALSE)) return wd_fail(e, "protocol", "The value of %s isn't valid.", key);
    *out = n->type == JSON_TRUE;
    return true;
}

static bool guid_ok(const char *s) {
    if (strlen(s) != 36) return false;
    for (int i = 0; i < 36; i++) {
        bool dash = i == 8 || i == 13 || i == 18 || i == 23;
        bool hex = (s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f');
        if (dash ? s[i] != '-' : !hex) return false;
    }
    return true;
}

/* A GUID in lower case, or null (an empty text). */
static bool guid_of(const JsonNode *o, const char *key, char out[40], WdErr *e) {
    const JsonNode *n = json_get(o, key);
    out[0] = 0;
    if (n && n->type == JSON_NULL) return true;
    if (!str_of(o, key, out, 40, e)) return false;
    if (!guid_ok(out)) { out[0] = 0; return wd_fail(e, "protocol", "The value of %s isn't a GUID.", key); }
    return true;
}

static bool disk_of(const JsonNode *o, const char *what, WdDiskRef *d, WdErr *e) {
    static const char *const names[] = { "number", "serial", "model", "size", "guid", "style" };
    static const char *const styles[] = { "blank", "mbr", "gpt", "other" };   /* in the order of DiskStyle */
    char style[8];
    if (!members(o, names, 6, 6, what, e) || !int_of(o, "number", 1000, &d->number, e) ||
        !str_of(o, "serial", d->serial, sizeof d->serial, e) || !str_of(o, "model", d->model, sizeof d->model, e) ||
        !num_of(o, "size", UINT64_MAX, &d->size, e) || !guid_of(o, "guid", d->guid, e) || !str_of(o, "style", style, sizeof style, e))
        return false;
    int k = 0;
    while (k < 4 && strcmp(style, styles[k])) k++;
    if (k == 4 || !d->size) return wd_fail(e, "protocol", "%s isn't valid.", what);
    d->style = (DiskStyle)k;
    return true;
}

bool wd_ref_read(const JsonNode *o, WdDiskRef *d, WdErr *e) { return disk_of(o, "The disk", d, e); }

static bool fs_of(const JsonNode *o, WdReq *r, WdErr *e) {
    if (!str_of(o, "fs", r->fs, sizeof r->fs, e)) return false;
    if (strcmp(r->fs, "NTFS") && strcmp(r->fs, "exFAT") && strcmp(r->fs, "FAT32"))
        return wd_fail(e, "protocol", "The file system isn't NTFS, exFAT or FAT32.");
    return true;
}

static bool letter_ok(const char *s) { return s[0] >= 'A' && s[0] <= 'Z' && !s[1]; }

/* An absolute path on a drive letter, without a stream, a device name in the path stays an error of Windows. */
static bool path_of(const JsonNode *o, const char *key, char *f, size_t cap, WdErr *e) {
    if (!str_of(o, key, f, cap, e)) return false;
    bool drive = ((f[0] >= 'A' && f[0] <= 'Z') || (f[0] >= 'a' && f[0] <= 'z')) && f[1] == ':' && f[2] == '\\' && f[3];
    if (!drive || strpbrk(f + 2, ":*?\"<>|/") || strstr(f, "\\..\\") || strstr(f, "\\.\\"))
        return wd_fail(e, "protocol", "The %s isn't a full path on a drive.", key);
    return true;
}

/* The name of a folder in the root of the volume, each one time. */
static bool folders_of(const JsonNode *o, WdReq *r, WdErr *e) {
    const JsonNode *a = json_get(o, "folders");
    if (!a || a->type != JSON_ARRAY || a->count < 1 || a->count > DISK_FOLDERS) return wd_fail(e, "protocol", "The value of folders isn't valid.");
    for (const JsonNode *n = a->child; n; n = n->next) {
        if (n->type != JSON_STRING || strlen(n->string) != n->length || n->length >= sizeof r->folders[0] || !disk_folder_ok(n->string))
            return wd_fail(e, "protocol", "A folder isn't the name of a folder in the root of the volume.");
        memcpy(r->folders[r->n_folders++], n->string, n->length + 1);
    }
    return true;
}

static bool cluster_of(const JsonNode *o, const char *key, bool none, WdReq *r, WdErr *e) {
    int v = 0;
    if (!int_of(o, key, 65536, &v, e)) return false;
    if (!(v == 0 && none) && (v < 512 || (v & (v - 1)))) return wd_fail(e, "protocol", "The cluster size isn't valid.");
    r->cluster = (uint32_t)v;
    return true;
}

static bool new_letter_of(const JsonNode *a, WdReq *r, WdErr *e) {
    if (!str_of(a, "letter", r->letter, sizeof r->letter, e)) return false;
    return letter_ok(r->letter) || !strcmp(r->letter, "auto") || !strcmp(r->letter, "none") || wd_fail(e, "protocol", "The drive letter isn't valid.");
}

static bool style_of(const JsonNode *a, WdReq *r, WdErr *e) {
    char s[8];
    if (!str_of(a, "style", s, sizeof s, e)) return false;
    if (strcmp(s, "gpt") && strcmp(s, "mbr")) return wd_fail(e, "protocol", "The style isn't gpt or mbr.");
    r->style = s[0] == 'g' ? DISK_GPT : DISK_MBR;
    return true;
}

static bool label_of(const JsonNode *o, WdReq *r, WdErr *e) {
    if (!str_of(o, "label", r->label, sizeof r->label, e)) return false;
    /* the engine takes its switches from any place of the command line */
    if (r->label[0] == '-' && r->label[1] == '-') return wd_fail(e, "protocol", "A name can't start with two hyphens.");
    return true;
}

static bool args_of(const JsonNode *a, WdReq *r, WdErr *e) {
    const char *names[8];
    int n = 0, need = -1;
    switch (r->op) {
    case DISK_OP_FORMAT: names[n++] = "fs"; names[n++] = "label"; names[n++] = "full"; names[n++] = "cluster"; need = 3; break;
    case DISK_OP_LABEL: names[n++] = "label"; break;
    case DISK_OP_LETTER: names[n++] = "letter"; break;
    case DISK_OP_CREATE:
        names[n++] = "offset"; names[n++] = "size"; names[n++] = "fs"; names[n++] = "label"; names[n++] = "letter";
        break;
    case DISK_OP_RESIZE: names[n++] = "size"; need = 0; break;
    case DISK_OP_SETUP: names[n++] = "style"; names[n++] = "fs"; names[n++] = "label"; break;
    case DISK_OP_ALLOCATE: names[n++] = "from"; names[n++] = "from_start"; names[n++] = "size"; break;
    case DISK_OP_CLONE: names[n++] = "target"; names[n++] = "grow"; break;
    case DISK_OP_BACKUP: names[n++] = "file"; break;
    case DISK_OP_RESTORE: names[n++] = "file"; names[n++] = "offset"; break;
    case DISK_OP_MOVE: names[n++] = "offset"; break;
    case DISK_OP_SPLIT: names[n++] = "folders"; names[n++] = "label"; names[n++] = "letter"; break;
    case DISK_OP_MERGE: names[n++] = "from"; names[n++] = "from_start"; break;
    case DISK_OP_CLUSTER: names[n++] = "size"; names[n++] = "stage"; break;
    case DISK_OP_CONVERT: names[n++] = "style"; break;
    case DISK_OP_CONVERT_FS: names[n++] = "fs"; names[n++] = "stage"; names[n++] = "accept_loss"; need = 1; break;
    default: break;                                /* delete, resume, repair: none */
    }
    if (!n && !a) return true;
    if (!members(a, names, n, need < 0 ? n : need, "args", e)) return false;
    switch (r->op) {
    case DISK_OP_FORMAT:
        return fs_of(a, r, e) && label_of(a, r, e) && bool_of(a, "full", &r->full, e) && (!json_get(a, "cluster") || cluster_of(a, "cluster", true, r, e));
    case DISK_OP_LABEL: return label_of(a, r, e);
    case DISK_OP_LETTER: {
        const JsonNode *l = json_get(a, "letter");
        if (l && l->type == JSON_NULL) { strcpy(r->letter, "none"); return true; }
        if (!str_of(a, "letter", r->letter, sizeof r->letter, e)) return false;
        return letter_ok(r->letter) || wd_fail(e, "protocol", "The drive letter isn't valid.");
    }
    case DISK_OP_CREATE:
        if (!num_of(a, "offset", UINT64_MAX, &r->offset, e) || !num_of(a, "size", UINT64_MAX, &r->size, e) || !fs_of(a, r, e) ||
            !label_of(a, r, e))
            return false;
        return new_letter_of(a, r, e);
    case DISK_OP_RESIZE:
        if (!json_get(a, "size")) return true;
        if (!num_of(a, "size", UINT64_MAX, &r->size, e)) return false;
        return r->size > 0 || wd_fail(e, "protocol", "The size isn't valid.");
    case DISK_OP_SETUP: return style_of(a, r, e) && fs_of(a, r, e) && label_of(a, r, e);
    case DISK_OP_ALLOCATE: return int_of(a, "from", 1000, &r->from, e) && num_of(a, "from_start", UINT64_MAX, &r->from_start, e) && num_of(a, "size", UINT64_MAX, &r->size, e);
    case DISK_OP_CLONE: return disk_of(json_get(a, "target"), "target", &r->target, e) && bool_of(a, "grow", &r->grow, e);
    case DISK_OP_BACKUP: return path_of(a, "file", r->file, sizeof r->file, e);
    case DISK_OP_RESTORE: return path_of(a, "file", r->file, sizeof r->file, e) && num_of(a, "offset", UINT64_MAX, &r->offset, e);
    case DISK_OP_MOVE: return num_of(a, "offset", UINT64_MAX, &r->offset, e);
    case DISK_OP_SPLIT: return folders_of(a, r, e) && label_of(a, r, e) && new_letter_of(a, r, e);
    case DISK_OP_MERGE: return int_of(a, "from", 1000, &r->from, e) && num_of(a, "from_start", UINT64_MAX, &r->from_start, e);
    case DISK_OP_CLUSTER: return cluster_of(a, "size", false, r, e) && path_of(a, "stage", r->stage, sizeof r->stage, e);
    case DISK_OP_CONVERT: return style_of(a, r, e);
    case DISK_OP_CONVERT_FS: {
        if (!str_of(a, "fs", r->fs, sizeof r->fs, e)) return false;
        bool fat = !strcmp(r->fs, "fat32");
        if (!fat && strcmp(r->fs, "ntfs")) return wd_fail(e, "protocol", "The file system isn't ntfs or fat32.");
        if (!fat) return !json_get(a, "stage") && !json_get(a, "accept_loss") ? true : wd_fail(e, "protocol", "Only a change to FAT32 has stage and accept_loss.");
        return path_of(a, "stage", r->stage, sizeof r->stage, e) && (!json_get(a, "accept_loss") || bool_of(a, "accept_loss", &r->accept_loss, e));
    }
    default: return true;
    }
}

static bool parse(const JsonNode *o, WdReq *r, WdErr *e) {
    static const char *const words[] = { "plan", "apply", "stop", "resume", "status", "health", "close" };
    if (!o || o->type != JSON_OBJECT) return wd_fail(e, "protocol", "The line isn't a JSON object.");
    WdErr ignore = { 0 };
    int id = 0;
    if (int_of(o, "id", 0x7FFFFFFF, &id, &ignore)) r->id = id;
    static const char *const all[] = { "v", "id", "req", "op", "disk", "part", "args", "plan" };
    char word[16];
    int v = 0;
    if (!members(o, all, 8, 3, "The request", e) || !int_of(o, "v", 1000, &v, e) || !int_of(o, "id", 0x7FFFFFFF, &id, e) ||
        !str_of(o, "req", word, sizeof word, e))
        return false;
    if (v != 1) return wd_fail(e, "protocol", "The request has another version of the protocol.");
    if (id < 1) return wd_fail(e, "protocol", "The request has no number.");
    int k = 0;
    while (k < 7 && strcmp(word, words[k])) k++;
    if (k == 7) return wd_fail(e, "protocol", "The request isn't known: %s", word);
    r->kind = (WdReqKind)k;
    if (r->kind == WD_APPLY || r->kind == WD_RESUME) {
        static const char *const names[] = { "v", "id", "req", "plan" };
        return members(o, names, 4, 4, "The request", e) && int_of(o, "plan", 0x7FFFFFFF, &r->plan, e);
    }
    if (r->kind == WD_HEALTH) {
        static const char *const names[] = { "v", "id", "req", "disk" };
        return members(o, names, 4, 4, "The request", e) && disk_of(json_get(o, "disk"), "disk", &r->disk, e);
    }
    if (r->kind != WD_PLAN) {
        static const char *const names[] = { "v", "id", "req" };
        return members(o, names, 3, 3, "The request", e);
    }

    static const char *const names[] = { "v", "id", "req", "op", "disk", "part", "args" };
    if (!members(o, names, 7, 5, "The request", e) || !str_of(o, "op", word, sizeof word, e)) return false;
    int op = disk_op_of(word);
    if (op < 0) return wd_fail(e, "unsupported", "The operation isn't known: %s", word);
    r->op = (DiskOp)op;
    if (!disk_of(json_get(o, "disk"), "disk", &r->disk, e)) return false;
    const JsonNode *part = json_get(o, "part");
    bool full_disk = r->op == DISK_OP_SETUP || r->op == DISK_OP_CLONE || r->op == DISK_OP_RESUME || r->op == DISK_OP_CREATE || r->op == DISK_OP_CONVERT;
    if (part && full_disk) return wd_fail(e, "protocol", "This operation has no partition.");
    if (!part && !full_disk && r->op != DISK_OP_RESTORE) return wd_fail(e, "protocol", "The request has no partition.");
    if (part) {
        static const char *const pn[] = { "number", "start", "length", "guid" };
        r->has_part = true;
        if (!members(part, pn, 4, 4, "part", e) || !int_of(part, "number", 1000, &r->part.number, e) ||
            !num_of(part, "start", UINT64_MAX, &r->part.start, e) || !num_of(part, "length", UINT64_MAX, &r->part.length, e) ||
            !guid_of(part, "guid", r->part.guid, e))
            return false;
        if (r->part.number < 1 || !r->part.length) return wd_fail(e, "protocol", "The partition isn't valid.");
    }
    if (!args_of(json_get(o, "args"), r, e)) return false;
    if (r->op == DISK_OP_RESTORE && r->has_part && r->offset != r->part.start)
        return wd_fail(e, "protocol", "The offset isn't the start of the partition.");
    if (r->op == DISK_OP_ALLOCATE && (!r->size || r->from < 1 || r->from == r->part.number))
        return wd_fail(e, "protocol", "The values of allocate aren't valid.");
    if (r->op == DISK_OP_MERGE && (r->from < 1 || r->from == r->part.number)) return wd_fail(e, "protocol", "The values of merge aren't valid.");
    if (r->op == DISK_OP_CLONE && r->target.number == r->disk.number)
        return wd_fail(e, "protocol", "The source and the target are the same disk.");
    return true;
}

bool wd_parse_request(const char *line, WdReq *out, WdErr *e) {
    memset(out, 0, sizeof *out);
    JsonNode *o = json_parse(line, strlen(line));
    bool ok = parse(o, out, e);
    json_free(o);
    return ok;
}

/* ---- identities -------------------------------------------------------------------------------------------------- */

static void guid_text(const uint8_t b[16], char out[40]) {
    GUID g;
    memcpy(&g, b, sizeof g);
    snprintf(out, 40, "%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x", (unsigned long)g.Data1, g.Data2, g.Data3, g.Data4[0],
             g.Data4[1], g.Data4[2], g.Data4[3], g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
}

static bool zero16(const uint8_t *b) {
    for (int i = 0; i < 16; i++) if (b[i]) return false;
    return true;
}

bool wd_id_from(int number, uint64_t size, uint32_t sector, const uint8_t *desc, size_t desc_len, const uint8_t *layout,
                size_t layout_len, WdId *out) {
    memset(out, 0, sizeof *out);
    DiskInfo d = { 0 };
    bool spaces = false;
    if (!size || !sector || !win_disks_parse_descriptor(desc, desc_len, &d, &spaces)) return false;
    d.size = size;
    bool ok = win_disks_parse_layout(layout, layout_len, &d, NULL);
    free(d.parts);
    if (!ok) return false;
    out->number = number;
    out->size = size;
    out->sector = sector;
    memcpy(out->serial, d.serial, sizeof out->serial);
    memcpy(out->model, d.model, sizeof out->model);
    memcpy(out->guid, d.guid, sizeof out->guid);
    out->style = spaces ? DISK_OTHER : d.style;

    const size_t head = offsetof(DRIVE_LAYOUT_INFORMATION_EX, PartitionEntry);
    DRIVE_LAYOUT_INFORMATION_EX h;
    memcpy(&h, layout, head);                              /* win_disks_parse_layout examined the length */
    out->table = d.style != DISK_OTHER ? d.style : h.PartitionStyle == PARTITION_STYLE_GPT ? DISK_GPT : h.PartitionStyle == PARTITION_STYLE_MBR ? DISK_MBR : DISK_OTHER;
    if (h.PartitionStyle == PARTITION_STYLE_MBR) out->signature = h.Mbr.Signature;
    if (h.PartitionStyle == PARTITION_STYLE_RAW) return true;
    for (DWORD i = 0; i < h.PartitionCount; i++) {
        PARTITION_INFORMATION_EX p;
        memcpy(&p, layout + head + i * sizeof p, sizeof p);
        if (p.PartitionLength.QuadPart <= 0) continue;
        if (out->n == WD_ENTRIES) return false;
        WdEntry *w = &out->e[out->n++];
        w->number = p.PartitionNumber;
        w->start = (uint64_t)p.StartingOffset.QuadPart;
        w->length = (uint64_t)p.PartitionLength.QuadPart;
        if (h.PartitionStyle == PARTITION_STYLE_GPT) {
            memcpy(w->type, &p.Gpt.PartitionType, 16);
            memcpy(w->id, &p.Gpt.PartitionId, 16);
        } else {
            w->type[0] = p.Mbr.PartitionType;
            w->active = p.Mbr.BootIndicator != 0;
        }
    }
    return true;
}

const char *wd_id_diff(const WdId *a, const WdId *b) {
    if (strcmp(a->serial, b->serial)) return "serial number";
    if (strcmp(a->model, b->model)) return "model";
    if (a->size != b->size) return "size";
    if (a->sector != b->sector) return "sector size";
    if (strcmp(a->path, b->path)) return "place of the device";
    if (a->style != b->style) return "partition style";
    if (strcmp(a->guid, b->guid)) return "disk GUID";
    if (a->signature != b->signature) return "disk signature";
    if (a->n != b->n) return "number of partitions";
    for (int i = 0; i < a->n; i++) {
        const WdEntry *x = &a->e[i], *y = &b->e[i];
        if (x->number != y->number || x->start != y->start || x->length != y->length || memcmp(x->type, y->type, 16) ||
            memcmp(x->id, y->id, 16) || x->active != y->active)
            return "partition table";
    }
    return NULL;
}

const char *wd_id_diff_ref(const WdId *id, const WdDiskRef *ref) {
    if (id->number != ref->number) return "number";
    if (strcmp(id->serial, ref->serial)) return "serial number";
    if (id->model[0] && strcmp(id->model, ref->model)) return "model";   /* without one, Conqueror shows the name of the device */
    if (id->size != ref->size) return "size";
    if (id->style != ref->style) return "partition style";
    if (strcmp(id->guid, ref->guid)) return "disk GUID";
    return NULL;
}

bool wd_id_known(const WdId *id) { return id->serial[0] || id->guid[0] || id->path[0]; }

WdVolume wd_volume_where(uint32_t open_err, uint32_t extents_err, uint32_t number_err, uint32_t type, uint32_t number, int disk) {
    enum { CD_ROM = 2, DISK = 7, DVD = 0x33 };        /* FILE_DEVICE_* */
    if (open_err) return WD_VOLUME_UNKNOWN;
    if (!extents_err) return WD_VOLUME_PLACED;
    /* a CD drive has no places, and an empty card reader has no disk. Only the number of its device proves that it is another one. */
    if (number_err) return WD_VOLUME_UNKNOWN;
    if (type == CD_ROM || type == DVD) return WD_VOLUME_ELSEWHERE;
    return type == DISK && number != (uint32_t)disk ? WD_VOLUME_ELSEWHERE : WD_VOLUME_UNKNOWN;
}

const WdEntry *wd_id_part(const WdId *id, const WdPartRef *p) {
    for (int i = 0; i < id->n; i++) {
        const WdEntry *w = &id->e[i];
        char guid[40] = "";
        if (!zero16(w->id)) guid_text(w->id, guid);
        if (w->number == (uint32_t)p->number && w->start == p->start && w->length == p->length && !strcmp(guid, p->guid)) return w;
    }
    return NULL;
}

bool wd_expect(const WdId *id, char *out, size_t cap) {
    size_t n = 0;
    int k = snprintf(out, cap, "v2:%llu:", (unsigned long long)id->size);
    if (k < 0 || (n = (size_t)k) >= cap) return false;
    for (const unsigned char *p = (const unsigned char *)id->serial; *p; p++) {
        if (n + 3 > cap) return false;
        n += (size_t)snprintf(out + n, cap - n, "%02x", *p);
    }
    k = snprintf(out + n, cap - n, ":%s:%s", id->guid[0] ? id->guid : "-", id->n ? "" : "-");
    if (k < 0 || (n += (size_t)k) >= cap) return false;
    for (int i = 0; i < id->n; i++) {
        char guid[40] = "-";
        if (id->style == DISK_GPT) guid_text(id->e[i].id, guid);
        k = snprintf(out + n, cap - n, "%s%u,%llu,%llu,%s", i ? ";" : "", id->e[i].number, (unsigned long long)id->e[i].start,
                     (unsigned long long)id->e[i].length, guid);
        if (k < 0 || (n += (size_t)k) >= cap) return false;
    }
    return true;
}

/* A number of the engine, exact. */
static bool get_num(const JsonNode *o, const char *key, uint64_t *out) {
    const JsonNode *n = json_get(o, key);
    if (!n || n->type != JSON_NUMBER || !(n->number >= 0 && n->number < EXACT) || floor(n->number) != n->number) return false;
    *out = (uint64_t)n->number;
    return true;
}

static bool num_is(const JsonNode *o, const char *key, uint64_t v) {
    uint64_t got = 0;
    return get_num(o, key, &got) && got == v;
}

const char *wd_id_diff_json(const WdId *id, const JsonNode *t) {
    if (!t || t->type != JSON_OBJECT) return "identity";
    const char *serial = json_get_str(t, "serial"), *guid = json_get_str(t, "disk_guid");
    if (!num_is(t, "number", (uint64_t)id->number)) return "number";
    if (!serial || strcmp(serial, id->serial)) return "serial number";
    if (!num_is(t, "size", id->size)) return "size";
    if (strcmp(guid ? guid : "", id->guid)) return "disk GUID";
    const JsonNode *parts = json_get(t, "parts");
    if (!parts || parts->type != JSON_ARRAY || parts->count != id->n) return "number of partitions";
    int i = 0;
    for (const JsonNode *p = parts->child; p; p = p->next, i++) {
        const WdEntry *w = &id->e[i];
        char want[40] = "";
        if (id->style == DISK_GPT) guid_text(w->id, want);
        const char *got = json_get_str(p, "id");
        if (!num_is(p, "number", w->number) || !num_is(p, "start", w->start) || !num_is(p, "length", w->length) ||
            strcmp(got ? got : "", want))
            return "partition table";
    }
    return NULL;
}

/* ---- command lines ------------------------------------------------------------------------------------------------ */

typedef struct Cmd { wchar_t *s; int n, cap; bool bad; } Cmd;

static void warg(Cmd *c, const wchar_t *w) {
    if (!c->bad && !win_arg_append(c->s, c->cap, &c->n, w)) c->bad = true;
}

/* A value of the request. One that starts with "--" can become a switch of the engine. */
static void varg(Cmd *c, const char *v) {
    wchar_t w[1100];
    if (v[0] == '-' && v[1] == '-') { c->bad = true; return; }
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, v, -1, w, 1100)) { c->bad = true; return; }
    warg(c, w);
}

/* The engine knows a file system only in small letters. */
static void farg(Cmd *c, const char *fs) {
    char low[16];
    size_t n = strlen(fs);
    if (n >= sizeof low) { c->bad = true; return; }
    for (size_t i = 0; i <= n; i++) low[i] = (char)(fs[i] >= 'A' && fs[i] <= 'Z' ? fs[i] + 32 : fs[i]);
    warg(c, L"--fs");
    varg(c, low);
}

static void narg(Cmd *c, uint64_t v) {
    wchar_t w[32];
    swprintf(w, 32, L"%llu", (unsigned long long)v);
    warg(c, w);
}

static void earg(Cmd *c, const wchar_t *name, const WdId *id) {
    static const size_t cap = 24000;
    char *text = malloc(cap);
    wchar_t *w = malloc(cap * sizeof *w);
    if (!text || !w || !wd_expect(id, text, cap)) c->bad = true;
    else {
        size_t i = 0;
        for (; text[i]; i++) w[i] = (wchar_t)(unsigned char)text[i];
        w[i] = 0;
        warg(c, name);
        warg(c, w);
    }
    free(text);
    free(w);
}

wchar_t *wd_command(const WdReq *r, const WdPaths *p, bool apply, const WdId *id, const WdId *target, bool system,
                    bool alloc_journal, bool used_target) {
    Cmd c = { malloc(32000 * sizeof(wchar_t)), 0, 32000, false };
    if (!c.s) return NULL;
    c.s[0] = 0;
    bool allow = false, journal = false;
    uint64_t disk = (uint64_t)id->number, part = (uint64_t)r->part.number;
    warg(&c, p->exe);
    switch (r->op) {
    case DISK_OP_FORMAT:
        warg(&c, L"format"); narg(&c, disk); narg(&c, part);
        farg(&c, r->fs);
        if (r->label[0]) { warg(&c, L"--label"); varg(&c, r->label); }
        if (r->full) warg(&c, L"--full");
        if (r->cluster) { warg(&c, L"--cluster"); narg(&c, r->cluster); }
        break;
    case DISK_OP_CREATE:
        warg(&c, L"create"); narg(&c, disk);
        warg(&c, L"--size"); narg(&c, r->size);
        warg(&c, L"--offset"); narg(&c, r->offset);
        farg(&c, r->fs);
        if (r->label[0]) { warg(&c, L"--label"); varg(&c, r->label); }
        if (!strcmp(r->letter, "none")) warg(&c, L"--no-letter");
        else if (strcmp(r->letter, "auto")) { warg(&c, L"--letter"); varg(&c, r->letter); }
        break;
    case DISK_OP_DELETE:
        warg(&c, L"delete"); narg(&c, disk); narg(&c, part);
        break;
    case DISK_OP_RESIZE:
        warg(&c, L"resize"); narg(&c, disk); narg(&c, part);
        if (r->size) { warg(&c, L"--size"); narg(&c, r->size); }
        else if (apply) c.bad = true;                         /* only the range */
        else { warg(&c, L"--by"); warg(&c, L"0"); }
        break;
    case DISK_OP_ALLOCATE:
        warg(&c, L"allocate"); narg(&c, disk);
        warg(&c, L"--from"); narg(&c, (uint64_t)r->from);
        warg(&c, L"--to"); narg(&c, part);
        warg(&c, L"--size"); narg(&c, r->size);
        journal = true;
        allow = system;
        break;
    case DISK_OP_RESUME:
        warg(&c, L"resume");
        journal = true;
        allow = system && alloc_journal;
        break;
    case DISK_OP_BACKUP:
        warg(&c, L"backup"); narg(&c, disk); narg(&c, part);
        warg(&c, L"--to"); varg(&c, r->file);
        break;
    case DISK_OP_RESTORE:
        warg(&c, L"restore"); varg(&c, r->file); narg(&c, disk);
        if (r->has_part) { warg(&c, L"--part"); narg(&c, part); }
        else { warg(&c, L"--new"); warg(&c, L"--offset"); narg(&c, r->offset); }
        break;
    case DISK_OP_CLONE:
        if (!target) { c.bad = true; break; }
        warg(&c, L"clone"); narg(&c, disk); narg(&c, (uint64_t)target->number);
        if (r->grow) warg(&c, L"--grow-c");
        if (used_target && !apply) warg(&c, L"--plan-used-target");
        break;
    case DISK_OP_MOVE:
        warg(&c, L"move"); narg(&c, disk); narg(&c, part);
        warg(&c, L"--to"); narg(&c, r->offset);
        journal = true;
        break;
    case DISK_OP_SPLIT:
        warg(&c, L"split"); narg(&c, disk); narg(&c, part);
        for (int i = 0; i < r->n_folders; i++) { warg(&c, L"--dir"); varg(&c, r->folders[i]); }
        warg(&c, L"--label"); varg(&c, r->label);             /* also an empty one: without it the engine uses the name of a folder */
        if (!strcmp(r->letter, "none")) warg(&c, L"--no-letter");
        else if (strcmp(r->letter, "auto")) { warg(&c, L"--letter"); varg(&c, r->letter); }
        journal = true;
        break;
    case DISK_OP_MERGE:
        warg(&c, L"merge"); narg(&c, disk); narg(&c, part); narg(&c, (uint64_t)r->from);
        journal = true;
        break;
    case DISK_OP_CLUSTER:
        warg(&c, L"recluster"); narg(&c, disk); narg(&c, part);
        warg(&c, L"--cluster"); narg(&c, r->cluster);
        warg(&c, L"--stage"); varg(&c, r->stage);
        journal = true;
        break;
    case DISK_OP_CONVERT:
        warg(&c, L"convert"); narg(&c, disk);
        warg(&c, L"--to"); warg(&c, r->style == DISK_GPT ? L"gpt" : L"mbr");
        allow = system && r->style == DISK_GPT;               /* mbr2gpt of Windows makes this change */
        break;
    case DISK_OP_CONVERT_FS:
        warg(&c, L"fsconvert"); narg(&c, disk); narg(&c, part);
        warg(&c, L"--to"); varg(&c, r->fs);
        if (strcmp(r->fs, "fat32")) break;                    /* to NTFS: convert.exe of Windows, without a journal */
        warg(&c, L"--stage"); varg(&c, r->stage);
        if (r->accept_loss) warg(&c, L"--accept-loss");
        journal = true;
        break;
    case DISK_OP_REPAIR:
        warg(&c, L"check"); narg(&c, disk); narg(&c, part); warg(&c, L"--repair");
        break;
    default:                                                  /* label, letter, setup: not with the engine */
        c.bad = true;
        break;
    }
    warg(&c, L"--json");
    if (journal) { warg(&c, L"--journal"); warg(&c, p->journal); }
    if (allow) warg(&c, L"--allow-system-disk");
    if (apply) {
        warg(&c, L"--apply");
        warg(&c, L"--yes");
        warg(&c, L"--stdin-stop");
        warg(&c, L"--log"); warg(&c, p->log);
        if (r->op == DISK_OP_CLONE && target) {
            earg(&c, L"--expect-device", target);
            earg(&c, L"--expect-source", id);
        } else earg(&c, L"--expect-device", id);
    }
    if (c.bad) { free(c.s); return NULL; }
    return c.s;
}

wchar_t *wd_command_check(const WdReq *r, const WdPaths *p, const WdId *id) {
    Cmd c = { malloc(4000 * sizeof(wchar_t)), 0, 4000, false };
    if (!c.s) return NULL;
    c.s[0] = 0;
    warg(&c, p->exe);
    warg(&c, L"check"); narg(&c, (uint64_t)id->number); narg(&c, (uint64_t)r->part.number); warg(&c, L"--json");
    if (c.bad) { free(c.s); return NULL; }
    return c.s;
}

/* ---- JSON output -------------------------------------------------------------------------------------------------- */

static bool room(WdBuf *b, size_t more) {
    if (b->bad) return false;
    if (b->n + more + 1 > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 1024;
        while (cap < b->n + more + 1) cap *= 2;
        char *s = cap > 16 * MIB ? NULL : malloc(cap);           /* no realloc: it leaves the old bytes in the free memory */
        if (!s) { b->bad = true; return false; }
        if (b->s) { memcpy(s, b->s, b->n + 1); SecureZeroMemory(b->s, b->n); free(b->s); }
        b->s = s;
        b->cap = cap;
    }
    return true;
}

void wd_put(WdBuf *b, const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    int k = _vscprintf(fmt, a);
    va_end(a);
    if (k < 0 || !room(b, (size_t)k)) { b->bad = true; return; }
    va_start(a, fmt);
    vsnprintf(b->s + b->n, (size_t)k + 1, fmt, a);
    va_end(a);
    b->n += (size_t)k;
}

void wd_str(WdBuf *b, const char *text, size_t max) {
    size_t n = strlen(text);
    if (n > max) {
        n = max;
        while (n && ((unsigned char)text[n] & 0xC0) == 0x80) n--;     /* cut at a character */
    }
    if (!room(b, n * 6 + 2)) return;
    char *o = b->s + b->n;
    *o++ = '"';
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)text[i];
        if (c == '"' || c == 0x5C) { *o++ = 0x5C; *o++ = (char)c; }
        else if (c < 0x20 || c == 0x7F) o += snprintf(o, 7, "\\u%04x", c);
        else *o++ = (char)c;
    }
    *o++ = '"';
    *o = 0;
    b->n = (size_t)(o - b->s);
}

void wd_buf_free(WdBuf *b) {
    if (b->s) SecureZeroMemory(b->s, b->n);                 /* an answer can have a recovery key */
    free(b->s);
    memset(b, 0, sizeof *b);
}

bool wd_buf_ok(const WdBuf *b) { return b->s && !b->bad && b->n && b->n < WD_LINE_CAP - 1; }

void wd_check(WdChecks *c, const char *id, DiskCheckStatus status, const char *detail, const char *fix) {
    if (status == DISK_CHECK_FAIL) c->failed = true;
    if (c->count >= 64) return;
    wd_put(&c->json, "%s{\"id\":", c->count++ ? "," : "");
    wd_str(&c->json, id, 39);
    wd_put(&c->json, ",\"status\":\"%s\",\"detail\":", status == DISK_CHECK_OK ? "ok" : status == DISK_CHECK_WARN ? "warn" : "fail");
    wd_str(&c->json, detail ? detail : "", 400);
    wd_put(&c->json, ",\"fix\":");
    if (fix && fix[0]) wd_str(&c->json, fix, 400);
    else wd_put(&c->json, "null");
    wd_put(&c->json, "}");
}

void wd_step(WdBuf *s, int *n, const char *kind, int part, uint64_t from, uint64_t to, uint64_t length) {
    ++*n;
    wd_put(s, "%s{\"n\":%d,\"kind\":", *n > 1 ? "," : "", *n);
    wd_str(s, kind, 23);
    wd_put(s, ",\"partition\":%d,\"from\":%llu,\"to\":%llu,\"length\":%llu}", part, (unsigned long long)from, (unsigned long long)to,
           (unsigned long long)length);
}

void wd_error_line(WdBuf *b, int id, const WdErr *e) {
    wd_put(b, "{\"event\":\"error\"");
    if (id > 0) wd_put(b, ",\"id\":%d", id);
    wd_put(b, ",\"code\":\"%s\",\"message\":", e->code ? e->code : "engine");
    wd_str(b, e->text, sizeof e->text);
    if (e->check[0]) wd_put(b, ",\"check\":\"%s\"", e->check);
    wd_put(b, "}");
}

static void num_or_null(WdBuf *b, const char *key, int64_t v) {
    if (v < 0 || v > (int64_t)9007199254740991) wd_put(b, ",\"%s\":null", key);
    else wd_put(b, ",\"%s\":%lld", key, (long long)v);
}

void wd_health_line(WdBuf *b, int id, const DiskHealth *h) {
    static const char *const levels[] = { "none", "good", "watch", "failing" };
    wd_put(b, "{\"event\":\"health\",\"id\":%d,\"level\":\"%s\",\"detailed\":%s,\"needs_admin\":false", id,
           levels[(unsigned)h->level < 4 ? h->level : 0], h->detailed ? "true" : "false");
    num_or_null(b, "celsius", h->celsius);
    num_or_null(b, "wear_percent", h->wear_percent);
    num_or_null(b, "hours", h->hours);
    num_or_null(b, "bad_sectors", h->bad_sectors);
    num_or_null(b, "media_errors", h->media_errors);
    num_or_null(b, "unsafe_stops", h->unsafe_stops);
    num_or_null(b, "bytes_written", h->bytes_written);
    wd_put(b, ",\"reason\":");
    wd_str(b, h->reason, sizeof h->reason);
    wd_put(b, "}");
}

/* ---- the lines of the engine -------------------------------------------------------------------------------------- */

const char *wd_code_of(const char *m) {
    static const struct { const char *text, *code; } t[] = {
        { "changed since the plan", "identity" }, { "was replaced", "identity" }, { "is not the confirmed disk", "identity" },
        { "is not the partition of the plan", "identity" }, { "cannot prove the target disk identity", "identity" },
        { "exists: an earlier", "busy" }, { "cannot lock", "locked" }, { "is in use (files are open", "locked" }, { "FSCTL_LOCK_VOLUME", "locked" },
        { "is not a folder", "check" }, { "not a folder on partition", "check" }, { "drive letter", "check" }, { "stage folder", "check" },
        { "pre-check failed", "check" }, { "holds the running Windows", "check" },
        { "(Win32 error 5)", "denied" }, { "insufficient rights", "denied" }, { "(Win32 error 32)", "locked" },
        { "(Win32 error 23)", "io" }, { "(Win32 error 1117)", "io" }, { "(Win32 error 483)", "io" }, { "(Win32 error 21)", "io" },
        { "(Win32 error 1167)", "io" }, { "(Win32 error 433)", "io" }, { "verify failed", "io" },
    };
    for (size_t i = 0; m && i < sizeof t / sizeof t[0]; i++)
        if (strstr(m, t[i].text)) return t[i].code;
    return "engine";
}

static const char *text_of(const JsonNode *o, const char *key) {
    const char *s = json_get_str(o, key);
    return s ? s : "";
}

static bool flag_is(const JsonNode *o, const char *key, bool v) {
    const JsonNode *n = json_get(o, key);
    return n && n->type == (v ? JSON_TRUE : JSON_FALSE);
}

/* The word of the engine for an operation. */
static const char *engine_word(DiskOp op) {
    return op == DISK_OP_CLUSTER ? "recluster" : op == DISK_OP_CONVERT_FS ? "fsconvert" : op == DISK_OP_REPAIR ? "check" : disk_op_word(op);
}

/* A split or a merge has its values only in its steps. No step: a check failed before the engine made them. */
static bool steps_agree(const WdReq *q, const JsonNode *p) {
    const JsonNode *steps = json_get(p, "steps");
    if (!steps || steps->type != JSON_ARRAY) return false;
    int folders = 0;
    uint64_t own = (uint64_t)q->part.number, from = (uint64_t)q->from;
    for (const JsonNode *s = steps->child; s; s = s->next) {
        const char *kind = text_of(s, "kind");
        bool ok;
        if (q->op == DISK_OP_SPLIT) {
            uint64_t start = 0, length = 0;
            if (!strcmp(kind, "resize")) ok = num_is(s, "partition", own) && !strcmp(text_of(s, "part_id"), q->part.guid);
            else if (!strcmp(kind, "create")) ok = get_num(s, "start", &start) && get_num(s, "length", &length) && start > q->part.start &&
                                                   length < q->part.length && start - q->part.start == q->part.length - length;
            else ok = !strcmp(kind, "move") && num_is(s, "partition", own) && folders < q->n_folders && !strcmp(text_of(s, "src"), q->folders[folders++]);
        } else if (!strcmp(kind, "move")) ok = num_is(s, "partition", from) && num_is(s, "to_partition", own);
        else if (!strcmp(kind, "delete")) ok = num_is(s, "partition", from);
        else ok = !strcmp(kind, "resize") && num_is(s, "partition", own) && !strcmp(text_of(s, "part_id"), q->part.guid);
        if (!ok) return false;
    }
    return !steps->count || q->op != DISK_OP_SPLIT || folders == q->n_folders;
}

/* The plan of the engine must be the plan of the request, on the disk that this process read. */
static bool plan_agrees(WdRun *r, const JsonNode *p) {
    const WdReq *q = r->req;
    const char *op = json_get_str(p, "op"), *diff;
    bool named = r->op >= DISK_OP_SPLIT;       /* these plans always have their name; a move has none */
    if (r->op != DISK_OP_RESUME && (op || named) && strcmp(op ? op : "", engine_word(r->op)))
        return wd_fail(&r->error, "engine", "The plan of the engine is for another operation: %.40s", op ? op : "none");
    if (r->op == DISK_OP_CLONE) {
        diff = wd_id_diff_json(r->disk, json_get(p, "source"));
        if (!diff) diff = wd_id_diff_json(r->target, json_get(p, "target"));
    } else {
        diff = wd_id_diff_json(r->disk, json_get(p, r->op == DISK_OP_BACKUP ? "source" : "target"));
    }
    if (diff) return wd_fail(&r->error, "identity", "The disk of the engine's plan is not the disk of the request: the %s is different.", diff);

    bool same = true;
    const char *id = json_get_str(p, "part_id");
    uint64_t start = 0, length = 0;
    switch (r->op) {
    case DISK_OP_FORMAT: case DISK_OP_DELETE: case DISK_OP_RESIZE: case DISK_OP_BACKUP:
        same = num_is(p, "partition", (uint64_t)q->part.number) && num_is(p, "start", q->part.start) &&
               num_is(p, "length", q->part.length) && id && !strcmp(id, q->part.guid);
        if (r->op == DISK_OP_RESIZE && q->size) same = same && num_is(p, "new_length", q->size);
        break;
    case DISK_OP_CREATE: {
        /* without a place for it, the engine has a failed check and no start */
        const JsonNode *s = json_get(p, "start");
        if (s && s->type == JSON_NULL) break;
        same = get_num(p, "start", &start) && get_num(p, "length", &length) && start >= q->offset && length <= q->size &&
               start - q->offset <= q->size - length;
        break;
    }
    case DISK_OP_RESTORE:
        same = !strcmp(text_of(p, "mode"), q->has_part ? "part" : "new");
        if (q->has_part) same = same && num_is(p, "partition", (uint64_t)q->part.number) && num_is(p, "start", q->part.start);
        else {
            const JsonNode *s = json_get(p, "start");
            same = same && ((s && s->type == JSON_NULL) || (get_num(p, "start", &start) && start == q->offset));
        }
        break;
    case DISK_OP_ALLOCATE:
        same = num_is(p, "from", (uint64_t)q->from) && num_is(p, "to", (uint64_t)q->part.number) && num_is(p, "size", q->size);
        break;
    case DISK_OP_MOVE:
        same = num_is(p, "partition", (uint64_t)q->part.number) && id && !strcmp(id, q->part.guid) && num_is(p, "from", q->part.start) &&
               num_is(p, "to", q->offset) && num_is(p, "length", q->part.length);
        break;
    case DISK_OP_SPLIT: case DISK_OP_MERGE: same = steps_agree(q, p); break;
    case DISK_OP_CLUSTER:
        same = num_is(p, "partition", (uint64_t)q->part.number) && num_is(p, "cluster_to", q->cluster) && !strcmp(text_of(p, "stage"), q->stage);
        break;
    case DISK_OP_CONVERT: same = !strcmp(text_of(p, "to"), q->style == DISK_GPT ? "gpt" : "mbr"); break;
    case DISK_OP_CONVERT_FS:
        same = num_is(p, "partition", (uint64_t)q->part.number) && !strcmp(text_of(p, "to"), q->fs);
        if (!strcmp(q->fs, "fat32")) same = same && !strcmp(text_of(p, "stage"), q->stage) && flag_is(p, "accept_loss", q->accept_loss);
        else same = same && num_is(p, "start", q->part.start) && num_is(p, "length", q->part.length) && id && !strcmp(id, q->part.guid);
        break;
    case DISK_OP_REPAIR:
        same = num_is(p, "partition", (uint64_t)q->part.number) && num_is(p, "start", q->part.start) && num_is(p, "length", q->part.length) && id &&
               !strcmp(id, q->part.guid) && flag_is(p, "surface", false);
        break;
    default: break;
    }
    return same || wd_fail(&r->error, "engine", "The plan of the engine has other values than the request.");
}

static void take_steps(WdRun *r, const JsonNode *p) {
    const JsonNode *steps = json_get(p, "steps");
    uint64_t start = 0, length = 0, part = 0;
    get_num(p, "files", &r->files);
    get_num(p, "bytes", &r->bytes);
    if (steps && steps->type == JSON_ARRAY) {                        /* allocate, and the jobs with files */
        bool files = json_get(p, "files") != NULL;
        for (const JsonNode *s = steps->child; s && r->n_steps < 512; s = s->next) {
            uint64_t from = 0, to = 0, len = 0, old = 0, new = 0;
            const char *kind = text_of(s, "kind");
            part = 0;                                                /* null: the partition is not there yet */
            get_num(s, "partition", &part);
            get_num(s, "from", &from);
            get_num(s, "to", &to);
            get_num(s, "length", &len);
            if (get_num(s, "from_length", &old) && get_num(s, "new_length", &new)) {
                from = old;                                          /* shrink and extend: the sizes */
                to = new;
                len = old > new ? old - new : new - old;
            } else if (files && !strcmp(kind, "resize") && get_num(s, "new_length", &to)) {
                from = r->req && r->req->has_part ? r->req->part.length : 0;       /* 0: a job that continues does not know the old size */
                len = !from ? 0 : from > to ? from - to : to - from;
            } else if (files && !strcmp(kind, "create") && get_num(s, "start", &from)) to = from;
            else if (files && !strcmp(kind, "move")) kind = "files";   /* files go to another partition; no partition moves */
            wd_step(&r->steps, &r->n_steps, kind, (int)part, from, to, len);
        }
        return;
    }
    get_num(p, "partition", &part);
    get_num(p, "start", &start);
    get_num(p, "length", &length);
    switch (r->op) {
    case DISK_OP_RESIZE:
        if (r->req && r->req->size) wd_step(&r->steps, &r->n_steps, "resize", (int)part, length, r->req->size,
                                            length > r->req->size ? length - r->req->size : r->req->size - length);
        break;
    case DISK_OP_CONVERT: {
        const JsonNode *gone = json_get(p, "dropped");                /* the reserved partition of Microsoft, which MBR does not have */
        for (const JsonNode *s = gone && gone->type == JSON_ARRAY ? gone->child : NULL; s && r->n_steps < 512; s = s->next) {
            part = length = start = 0;
            get_num(s, "number", &part);
            get_num(s, "start", &start);
            get_num(s, "length", &length);
            wd_step(&r->steps, &r->n_steps, "delete", (int)part, start, start, length);
        }
        wd_step(&r->steps, &r->n_steps, "convert", 0, 0, 0, r->disk->size);
        break;
    }
    case DISK_OP_RESUME: case DISK_OP_MOVE: {
        uint64_t from = 0, to = 0;
        get_num(p, "from", &from);
        get_num(p, "to", &to);
        wd_step(&r->steps, &r->n_steps, "move", (int)part, from, to, length);
        break;
    }
    case DISK_OP_CLONE: {
        const JsonNode *parts = json_get(p, "partitions");
        for (const JsonNode *s = parts && parts->type == JSON_ARRAY ? parts->child : NULL; s && r->n_steps < 512; s = s->next) {
            uint64_t n = 0, from = 0, to = 0, len = 0;
            if (!get_num(s, "number", &n)) get_num(s, "index", &n);
            get_num(s, "offset", &from);
            get_num(s, "target_offset", &to);
            get_num(s, "length", &len);
            wd_step(&r->steps, &r->n_steps, "copy", (int)n, from, to, len);
        }
        break;
    }
    default:
        wd_step(&r->steps, &r->n_steps, disk_op_word(r->op), (int)part, start, start, length);
        break;
    }
}

static void take_plan(WdRun *r, const JsonNode *p) {
    if (r->has_plan) { wd_fail(&r->error, "engine", "The engine made two plans."); return; }
    r->has_plan = true;
    if (!plan_agrees(r, p)) return;
    const JsonNode *checks = json_get(p, "checks");
    for (const JsonNode *c = checks && checks->type == JSON_ARRAY ? checks->child : NULL; c; c = c->next) {
        const char *status = text_of(c, "status");
        /* a status that is not known stops the operation */
        wd_check(&r->checks, text_of(c, "id"),
                 !strcmp(status, "ok") ? DISK_CHECK_OK : !strcmp(status, "warn") ? DISK_CHECK_WARN : DISK_CHECK_FAIL,
                 text_of(c, "detail"), text_of(c, "fix"));
    }
    if (r->op == DISK_OP_RESIZE) {
        get_num(p, "min_length", &r->min);
        get_num(p, "max_length", &r->max);
    } else if (r->op == DISK_OP_ALLOCATE) {
        get_num(p, "max_size", &r->max);
    }
    take_steps(r, p);
}

static bool progress(WdRun *r, const JsonNode *p, WdBuf *out) {
    uint64_t done = 0, total = 0, rate = 0, step = 0;
    if (!get_num(p, "overall_done", &done) || !get_num(p, "overall_total", &total)) {
        done = total = 0;
        if (!get_num(p, "done", &done) || !get_num(p, "total", &total)) return false;
    }
    get_num(p, "rate", &rate);
    if (get_num(p, "step", &step) || get_num(p, "partition", &step)) r->step = step > 100000 ? 0 : (int)step;
    const char *phase = json_get_str(p, "phase");
    wd_put(out, "{\"event\":\"progress\",\"id\":%d,\"phase\":", r->id);
    wd_str(out, phase ? phase : json_get(p, "files") ? "files" : "copy", 23);
    wd_put(out, ",\"step\":%d,\"steps\":%d,\"done\":%llu,\"total\":%llu,\"rate\":%llu}", r->step ? r->step : 1,
           r->steps_of ? r->steps_of : 1, (unsigned long long)done, (unsigned long long)total, (unsigned long long)rate);
    return true;
}

bool wd_run_line(WdRun *r, const char *line, WdBuf *out) {
    JsonNode *o = json_parse(line, strlen(line));
    const char *name = json_get_str(o, "event");
    bool send = false;
    if (!name) {
        r->broken = true;                          /* a line of text: the end of the process decides */
    } else if (!strcmp(name, "error")) {
        const char *m = text_of(o, "message");
        if (!r->error.code) {
            wd_fail(&r->error, wd_code_of(m), "%s", m);
            const char *check = text_of(o, "check");
            if (strlen(check) < sizeof r->error.check && strspn(check, "abcdefghijklmnopqrstuvwxyz_0123456789") == strlen(check))
                memcpy(r->error.check, check, strlen(check) + 1);
        }
    } else if (!strcmp(name, "warning")) {
        wd_put(out, "{\"event\":\"warning\",\"id\":%d,\"message\":", r->id);
        wd_str(out, text_of(o, "message"), 2000);
        wd_put(out, "}");
        send = true;
    } else if (!strcmp(name, "check")) {
        uint64_t code = 0;
        r->verdict = get_num(o, "code", &code) ? wd_verdict_of(code > 3 ? 3 : (uint32_t)code) : WD_ERRORS;
        const JsonNode *lines = json_get(o, "summary");
        size_t n = 0;
        r->summary[0] = 0;
        for (const JsonNode *s = lines && lines->type == JSON_ARRAY ? lines->child : NULL; s && n < sizeof r->summary - 1; s = s->next)
            if (s->type == JSON_STRING) n += (size_t)snprintf(r->summary + n, sizeof r->summary - n, "%s%s", n ? " " : "", s->string);
    } else if (r->dry) {
        if (!strcmp(name, "plan")) take_plan(r, o);
        else if (!strcmp(name, "dry_run")) r->has_dry_run = true;
    } else if (!strcmp(name, "busy")) {
        uint64_t n = 0;
        if (get_num(o, "volume", &n) && n >= 1 && n <= 1000000) r->busy = (int)n;
    } else if (!strcmp(name, "progress")) {
        send = progress(r, o, out);
    } else if (!strcmp(name, "step")) {
        uint64_t n = 0, of = 0;
        if (get_num(o, "n", &n) && get_num(o, "of", &of) && n < 100000 && of < 100000) { r->step = (int)n; r->steps_of = (int)of; }
    } else if (!strcmp(name, "done")) {
        r->has_done = true;
        get_num(o, "seconds", &r->seconds);
    } else if (!strcmp(name, "stopped")) {
        const JsonNode *n = json_get(o, "resumable");
        r->has_stopped = true;
        r->resumable = n && n->type == JSON_TRUE;
    }
    /* other events of the engine (vss, partition_done) have no place in the protocol of Conqueror */
    json_free(o);
    return send;
}

WdVerdict wd_verdict_of(uint32_t code) { return code == 0 ? WD_CLEAN : code == 1 ? WD_REPAIRED : code == 2 ? WD_CLEANUP : WD_ERRORS; }

void wd_run_end(WdRun *r, uint32_t exit_code, WdBuf *out) {
    if (r->op == DISK_OP_REPAIR && r->has_done && !r->error.code) {
        /* the engine ends with the code of chkdsk: 1 is a repair that worked */
        if (r->verdict == WD_NO_VERDICT || r->verdict == WD_ERRORS || exit_code != (uint32_t)r->verdict - 1)
            wd_fail(&r->error, "engine", "Windows didn't repair the file system. %s", r->summary);
        else exit_code = 0;
    }
    if (r->has_stopped && !r->has_done && !r->error.code) {
        wd_put(out, "{\"event\":\"stopped\",\"id\":%d,\"resumable\":%s}", r->id, r->resumable ? "true" : "false");
        return;
    }
    if (r->has_done && !r->error.code && exit_code == 0) {
        wd_put(out, "{\"event\":\"done\",\"id\":%d,\"seconds\":%llu}", r->id, (unsigned long long)r->seconds);
        return;
    }
    if (!r->error.code) wd_fail(&r->error, "engine", "The engine ended with the code %u and gave no result.", exit_code);
    wd_error_line(out, r->id, &r->error);
}

void wd_run_free(WdRun *r) {
    wd_buf_free(&r->checks.json);
    wd_buf_free(&r->steps);
}

/* ---- the journal ------------------------------------------------------------------------------------------------- */

/* The value of the first line "key=". */
static bool value(const char *text, const char *key, char *out, size_t cap) {
    size_t k = strlen(key);
    for (const char *p = text; *p;) {
        size_t n = strcspn(p, "\r\n");
        if (n > k && !memcmp(p, key, k) && p[k] == '=') {
            if (n - k - 1 >= cap) return false;
            memcpy(out, p + k + 1, n - k - 1);
            out[n - k - 1] = 0;
            return true;
        }
        p += n;
        while (*p == '\r' || *p == '\n') p++;
    }
    return false;
}

static bool number(const char *text, const char *key, uint64_t *out) {
    char v[24];
    if (!value(text, key, v, sizeof v) || !v[0] || strlen(v) > 19) return false;
    uint64_t n = 0;
    for (const char *p = v; *p; p++) {
        if (*p < '0' || *p > '9') return false;
        n = n * 10 + (uint64_t)(*p - '0');
    }
    *out = n;
    return true;
}

/* The last line of a whole journal is "end". */
static bool whole(const char *text) {
    size_t n = strlen(text);
    return n > 5 && !strcmp(text + n - 5, "\nend\n");
}

bool wd_journal_parse(const char *text, WdJournal *out) {
    memset(out, 0, sizeof *out);
    char kind[32];
    uint64_t disk = 0;
    if (!number(text, "disk", &disk) || disk > 1000 || !value(text, "disk_guid", out->guid, sizeof out->guid) || !guid_ok(out->guid) ||
        !number(text, "done", &out->done))
        return false;
    out->disk = (int)disk;
    out->op = DISK_OP_RESUME;
    if (!value(text, "kind", kind, sizeof kind)) {
        out->kind = WD_JOURNAL_MOVE;
        return whole(text) && number(text, "length", &out->total);
    }
    static const struct { const char *word; WdJournalKind kind; DiskOp op; } kinds[] = {
        { "alloc", WD_JOURNAL_ALLOC, DISK_OP_ALLOCATE }, { "split", WD_JOURNAL_FILES, DISK_OP_SPLIT }, { "merge", WD_JOURNAL_FILES, DISK_OP_MERGE },
        { "recluster", WD_JOURNAL_STAGE, DISK_OP_CLUSTER }, { "fsconvert", WD_JOURNAL_STAGE, DISK_OP_CONVERT_FS },
    };
    for (size_t i = 0; i < sizeof kinds / sizeof kinds[0]; i++) {
        if (strcmp(kind, kinds[i].word)) continue;
        out->kind = kinds[i].kind;
        out->op = kinds[i].op;
        return whole(text) && number(text, "steps", &out->total);
    }
    return true;                                   /* an operation that Conqueror does not start */
}

char *wd_journal_renumber(const char *text, int disk) {
    WdJournal j;
    if (disk < 0 || disk > 1000 || !wd_journal_parse(text, &j)) return NULL;
    const char *line = text;
    while (strncmp(line, "disk=", 5)) {
        line = strchr(line, '\n');
        if (!line) return NULL;
        line++;
    }
    const char *rest = line + strcspn(line, "\r\n");
    size_t cap = strlen(text) + 16;
    char *out = malloc(cap);
    if (out) snprintf(out, cap, "%.*sdisk=%d%s", (int)(line - text), text, disk, rest);
    return out;
}

/* ---- tables of MBR disks ------------------------------------------------------------------------------------------- */

uint8_t wd_mbr_type(const char *fs) { return !strcmp(fs, "FAT32") ? 0x0C : 0x07; }

static DRIVE_LAYOUT_INFORMATION_EX *mbr_of(uint8_t *b, size_t len, WdErr *e) {
    DRIVE_LAYOUT_INFORMATION_EX *l = (DRIVE_LAYOUT_INFORMATION_EX *)b;
    size_t head = offsetof(DRIVE_LAYOUT_INFORMATION_EX, PartitionEntry);
    if (len < head || l->PartitionStyle != PARTITION_STYLE_MBR || l->PartitionCount < 4 || l->PartitionCount > WD_ENTRIES ||
        l->PartitionCount % 4 || len < head + l->PartitionCount * sizeof(PARTITION_INFORMATION_EX)) {
        wd_fail(e, "engine", "The partition table isn't a usable MBR table.");
        return NULL;
    }
    for (DWORD i = 0; i < l->PartitionCount; i++) {
        if (l->PartitionEntry[i].PartitionLength.QuadPart > 0 && !l->PartitionEntry[i].StartingOffset.QuadPart) {
            wd_fail(e, "engine", "The disk has a volume but no partition table.");
            return NULL;
        }
        l->PartitionEntry[i].RewritePartition = FALSE;
    }
    return l;
}

/* An MBR table without a partition can come without its four places. cap: the bytes of the block. */
size_t wd_mbr_places(uint8_t *b, size_t len, size_t cap) {
    DRIVE_LAYOUT_INFORMATION_EX *l = (DRIVE_LAYOUT_INFORMATION_EX *)b;
    size_t head = offsetof(DRIVE_LAYOUT_INFORMATION_EX, PartitionEntry), full = head + 4 * sizeof(PARTITION_INFORMATION_EX);
    if (len < head || l->PartitionStyle != PARTITION_STYLE_MBR || l->PartitionCount || !l->Mbr.Signature || cap < full) return len;
    memset(b + head, 0, full - head);
    for (int i = 0; i < 4; i++) l->PartitionEntry[i].PartitionStyle = PARTITION_STYLE_MBR;
    l->PartitionCount = 4;
    return full;
}

bool wd_mbr_add(uint8_t *b, size_t len, uint64_t disk_size, uint32_t sector, uint64_t start, uint64_t length, uint8_t type, WdErr *e) {
    DRIVE_LAYOUT_INFORMATION_EX *l = mbr_of(b, len, e);
    if (!l) return false;
    uint64_t end = start + length;
    if (!sector || start < MIB || length < MIB || start % sector || length % sector || end < start || end > disk_size)
        return wd_fail(e, "check", "The place of the new partition isn't valid.");
    if (start / sector > 0xFFFFFFFFull || length / sector > 0xFFFFFFFFull || end / sector > 0x100000000ull)
        return wd_fail(e, "check", "An MBR disk can't use the space after 2 TB.");
    int slot = -1;
    for (DWORD i = 0; i < l->PartitionCount; i++) {
        const PARTITION_INFORMATION_EX *p = &l->PartitionEntry[i];
        uint64_t s = (uint64_t)p->StartingOffset.QuadPart, n = (uint64_t)p->PartitionLength.QuadPart;
        if (!p->Mbr.PartitionType || !n) {
            if (i < 4 && slot < 0 && !p->Mbr.PartitionType) slot = (int)i;
            continue;
        }
        if (start < s + n && s < end) {
            /* also inside an extended partition: a logical partition needs a chain of tables, which this code does not write */
            return wd_fail(e, "check", "The place of the new partition isn't free.");
        }
    }
    if (slot < 0) return wd_fail(e, "check", "The disk already has four primary partitions, the most that MBR permits.");
    PARTITION_INFORMATION_EX *p = &l->PartitionEntry[slot];
    memset(p, 0, sizeof *p);
    p->PartitionStyle = PARTITION_STYLE_MBR;
    p->StartingOffset.QuadPart = (LONGLONG)start;
    p->PartitionLength.QuadPart = (LONGLONG)length;
    p->RewritePartition = TRUE;
    p->Mbr.PartitionType = type;
    p->Mbr.RecognizedPartition = TRUE;
    p->Mbr.HiddenSectors = (DWORD)(start / sector);
    return true;
}

bool wd_mbr_remove(uint8_t *b, size_t len, const WdPartRef *part, WdErr *e) {
    DRIVE_LAYOUT_INFORMATION_EX *l = mbr_of(b, len, e);
    if (!l) return false;
    for (DWORD i = 0; i < l->PartitionCount; i++) {
        PARTITION_INFORMATION_EX *p = &l->PartitionEntry[i];
        if (!p->Mbr.PartitionType || p->PartitionNumber != (DWORD)part->number || (uint64_t)p->StartingOffset.QuadPart != part->start ||
            (uint64_t)p->PartitionLength.QuadPart != part->length)
            continue;
        uint8_t t = p->Mbr.PartitionType;
        if (i >= 4 || t == 0x05 || t == 0x0F || t == 0x85)
            return wd_fail(e, "unsupported", "A partition inside an extended partition can't be deleted here.");
        memset(p, 0, sizeof *p);
        p->PartitionStyle = PARTITION_STYLE_MBR;
        p->RewritePartition = TRUE;
        return true;
    }
    return wd_fail(e, "identity", "The partition isn't in the table any more.");
}
