/* disks_doc.c: see disks_doc.h. */
#include "disks_doc.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

#define DEG "\xC2\xB0"
#ifdef _WIN32
#define T_THIS_SYSTEM "Windows"
#else
#define T_THIS_SYSTEM "the system"
#endif

/* ---- the lines ---------------------------------------------------------------------------------------------------- */

static DocLine *line_new(DiskDoc *d, DocKind kind, DocTone tone) {
    if (d->n == d->cap) {
        int cap = d->cap ? d->cap * 2 : 32;
        DocLine *v = realloc(d->line, (size_t)cap * sizeof *v);
        if (!v) { d->failed = true; return NULL; }
        d->line = v;
        d->cap = cap;
    }
    DocLine *l = &d->line[d->n++];
    memset(l, 0, sizeof *l);
    l->kind = kind;
    l->tone = tone;
    return l;
}
static void cell(DiskDoc *d, DocLine *l, const char *s) {
    size_t n = strlen(s ? s : "") + 1;
    char *c = malloc(n);
    if (!c) { d->failed = true; return; }
    memcpy(c, s ? s : "", n);
    for (char *p = c; *p; p++) if ((unsigned char)*p < 32) *p = ' ';
    l->cell[l->n++] = c;
}
static void cell_v(DiskDoc *d, DocLine *l, const char *fmt, va_list a) {
    char b[1200];
    vsnprintf(b, sizeof b, fmt, a);
    cell(d, l, b);
}

void doc_head(DiskDoc *d, const char *fmt, ...) {
    DocLine *l = line_new(d, DOC_HEAD, DOC_PLAIN);
    va_list a;
    va_start(a, fmt);
    if (l) cell_v(d, l, fmt, a);
    va_end(a);
}
void doc_note(DiskDoc *d, DocTone tone, const char *fmt, ...) {
    DocLine *l = line_new(d, DOC_NOTE, tone);
    va_list a;
    va_start(a, fmt);
    if (l) cell_v(d, l, fmt, a);
    va_end(a);
}
void doc_fact(DiskDoc *d, DocTone tone, const char *name, const char *fmt, ...) {
    DocLine *l = line_new(d, DOC_FACT, tone);
    va_list a;
    va_start(a, fmt);
    if (l) { cell(d, l, name); cell_v(d, l, fmt, a); }
    va_end(a);
}
static void cells(DiskDoc *d, DocKind kind, DocTone tone, int n, va_list a) {
    DocLine *l = line_new(d, kind, tone);
    for (int i = 0; l && i < n && i < DOC_CELLS; i++) cell(d, l, va_arg(a, const char *));
}
void doc_cols(DiskDoc *d, int n, ...) { va_list a; va_start(a, n); cells(d, DOC_COLS, DOC_PLAIN, n, a); va_end(a); }
void doc_row(DiskDoc *d, DocTone tone, int n, ...) { va_list a; va_start(a, n); cells(d, DOC_ROW, tone, n, a); va_end(a); }

void doc_add(DiskDoc *d, const DiskDoc *from) {
    for (int i = 0; i < from->n; i++) {
        DocLine *l = line_new(d, from->line[i].kind, from->line[i].tone);
        for (int k = 0; l && k < from->line[i].n; k++) cell(d, l, from->line[i].cell[k]);
    }
}
void doc_clear(DiskDoc *d) {
    for (int i = 0; i < d->n; i++) for (int k = 0; k < d->line[i].n; k++) free(d->line[i].cell[k]);
    free(d->line);
    memset(d, 0, sizeof *d);
}

/* ---- the saved forms ---------------------------------------------------------------------------------------------- */

typedef struct Out { char *p; size_t n, cap; bool failed; } Out;
static void put(Out *o, const char *s, size_t n) {
    if (o->failed) return;
    if (o->n + n + 1 > o->cap) {
        size_t cap = (o->n + n + 1) * 2 + 1024;
        char *v = realloc(o->p, cap);
        if (!v) { o->failed = true; return; }
        o->p = v;
        o->cap = cap;
    }
    memcpy(o->p + o->n, s, n);
    o->n += n;
    o->p[o->n] = 0;
}
static void puts_(Out *o, const char *s) { put(o, s, strlen(s)); }
static void put_html(Out *o, const char *s) {
    for (; *s; s++) switch (*s) {
    case '<': puts_(o, "&lt;"); break;
    case '>': puts_(o, "&gt;"); break;
    case '&': puts_(o, "&amp;"); break;
    case '"': puts_(o, "&quot;"); break;
    default: put(o, s, 1);
    }
}
static void put_json(Out *o, const char *s) {
    char b[8];
    puts_(o, "\"");
    for (; *s; s++) {
        if (*s == '"' || *s == '\\') { put(o, "\\", 1); put(o, s, 1); }
        else if ((unsigned char)*s < 32) { snprintf(b, sizeof b, "\\u%04x", (unsigned)(unsigned char)*s); puts_(o, b); }
        else put(o, s, 1);
    }
    puts_(o, "\"");
}
static int width_of(const char *s) {   /* characters, not bytes */
    int n = 0;
    for (; *s; s++) n += ((unsigned char)*s & 0xC0) != 0x80;
    return n;
}
static void put_pad(Out *o, const char *s, int w) {
    puts_(o, s);
    for (int i = width_of(s); i < w; i++) put(o, " ", 1);
}
static int block_end(const DiskDoc *d, int i) {   /* the end of a table or of a run of facts that starts at i */
    DocKind k = d->line[i].kind == DOC_COLS ? DOC_ROW : d->line[i].kind;
    int e = i + 1;
    while (e < d->n && d->line[e].kind == k) e++;
    return e;
}

static void as_text(Out *o, const DiskDoc *d) {
    for (int i = 0; i < d->n;) {
        const DocLine *l = &d->line[i];
        if (l->kind == DOC_HEAD || l->kind == DOC_NOTE) {
            if (l->kind == DOC_HEAD) puts_(o, "\n");
            puts_(o, l->n ? l->cell[0] : "");
            puts_(o, "\n");
            if (l->kind == DOC_HEAD && l->n) { for (int k = width_of(l->cell[0]); k > 0; k--) put(o, "-", 1); puts_(o, "\n"); }
            i++;
            continue;
        }
        int e = block_end(d, i), w[DOC_CELLS] = { 0 };
        for (int k = i; k < e; k++) for (int c = 0; c + 1 < d->line[k].n; c++) {
            int n = width_of(d->line[k].cell[c]);
            if (n > 60) n = 60;
            if (n > w[c]) w[c] = n;
        }
        for (; i < e; i++) {
            for (int c = 0; c < d->line[i].n; c++) {
                if (c + 1 < d->line[i].n) { put_pad(o, d->line[i].cell[c], w[c]); puts_(o, "  "); }
                else puts_(o, d->line[i].cell[c]);
            }
            while (o->n && !o->failed && o->p[o->n - 1] == ' ') o->p[--o->n] = 0;
            puts_(o, "\n");
        }
    }
}

static void as_html(Out *o, const DiskDoc *d) {
    static const char *const tone[] = { "", " class=\"good\"", " class=\"watch\"", " class=\"bad\"", " class=\"faint\"" };
    for (int i = 0; i < d->n;) {
        const DocLine *l = &d->line[i];
        if (l->kind == DOC_HEAD || l->kind == DOC_NOTE) {
            puts_(o, l->kind == DOC_HEAD ? "<h2" : "<p");
            puts_(o, tone[l->tone]);
            puts_(o, ">");
            put_html(o, l->n ? l->cell[0] : "");
            puts_(o, l->kind == DOC_HEAD ? "</h2>\n" : "</p>\n");
            i++;
            continue;
        }
        int e = block_end(d, i);
        puts_(o, "<table>\n");
        for (; i < e; i++) {
            l = &d->line[i];
            puts_(o, "<tr");
            puts_(o, tone[l->tone]);
            puts_(o, ">");
            for (int c = 0; c < l->n; c++) {
                bool th = l->kind == DOC_COLS || (l->kind == DOC_FACT && !c);
                puts_(o, th ? "<th>" : "<td>");
                put_html(o, l->cell[c]);
                puts_(o, th ? "</th>" : "</td>");
            }
            puts_(o, "</tr>\n");
        }
        puts_(o, "</table>\n");
    }
}

/* {"title":..,"date":..,"sections":[{"title":..,"facts":{..},"notes":[..],"tables":[{"columns":[..],"rows":[[..]]}]}]} */
static void as_json(Out *o, const DiskDoc *d) {
    bool first = true;
    puts_(o, "\"sections\":[");
    for (int i = 0; i < d->n;) {
        int e = i + 1;
        while (e < d->n && d->line[e].kind != DOC_HEAD) e++;
        puts_(o, first ? "\n{\"title\":" : ",\n{\"title\":");
        first = false;
        put_json(o, d->line[i].kind == DOC_HEAD && d->line[i].n ? d->line[i].cell[0] : "");
        static const DocKind kinds[] = { DOC_FACT, DOC_NOTE };
        for (int m = 0; m < 2; m++) {
            bool some = false;
            for (int k = i; k < e; k++) {
                const DocLine *l = &d->line[k];
                if (l->kind != kinds[m] || !l->n) continue;
                puts_(o, some ? "," : m ? ",\"notes\":[" : ",\"facts\":[");
                some = true;
                if (!m) puts_(o, "[");
                for (int c = 0; c < l->n; c++) { if (c) puts_(o, ","); put_json(o, l->cell[c]); }
                if (!m) puts_(o, "]");
            }
            if (some) puts_(o, "]");
        }
        bool tables = false;
        for (int k = i; k < e; k++) {
            if (d->line[k].kind != DOC_COLS) continue;
            puts_(o, tables ? "," : ",\"tables\":[");
            tables = true;
            puts_(o, "{\"columns\":[");
            for (int c = 0; c < d->line[k].n; c++) { if (c) puts_(o, ","); put_json(o, d->line[k].cell[c]); }
            puts_(o, "],\"rows\":[");
            for (int r = k + 1; r < e && d->line[r].kind == DOC_ROW; r++) {
                puts_(o, r > k + 1 ? ",[" : "[");
                for (int c = 0; c < d->line[r].n; c++) { if (c) puts_(o, ","); put_json(o, d->line[r].cell[c]); }
                puts_(o, "]");
            }
            puts_(o, "]}");
        }
        if (tables) puts_(o, "]");
        puts_(o, "}");
        i = e;
    }
    puts_(o, "\n]");
}

char *doc_export(const DiskDoc *d, const char *title, const char *when, DocFormat f) {
    Out o = { 0 };
    if (f == DOC_TEXT) {
        puts_(&o, title);
        puts_(&o, "\n");
        if (when) { puts_(&o, when); puts_(&o, "\n"); }
        as_text(&o, d);
    } else if (f == DOC_HTML) {
        puts_(&o, "<!doctype html>\n<html lang=\"en\"><head><meta charset=\"utf-8\"><meta name=\"viewport\" content=\"width=device-width\"><title>");
        put_html(&o, title);
        puts_(&o, "</title>\n<style>\nbody{font:15px/1.5 'Segoe UI',system-ui,sans-serif;max-width:60em;margin:2em auto;padding:0 1em;color:#1c1c1c;background:#fff}\n"
                  "h1{font-size:1.5em}h2{font-size:1.15em;margin-top:2em}table{border-collapse:collapse;margin:.6em 0}\n"
                  "th,td{text-align:left;padding:.25em 1.2em .25em 0;border-bottom:1px solid #ddd;vertical-align:top;overflow-wrap:anywhere}\n"
                  "tr.bad td,p.bad{color:#b3261e}tr.watch td,p.watch{color:#8a5300}tr.good td,p.good{color:#1b6e35}tr.faint td,p.faint{color:#666}\n"
                  "@media (prefers-color-scheme:dark){body{color:#eee;background:#1b1b1b}th,td{border-color:#444}tr.bad td,p.bad{color:#ff9d94}"
                  "tr.watch td,p.watch{color:#f2c063}tr.good td,p.good{color:#8fd8a4}tr.faint td,p.faint{color:#aaa}}\n</style></head><body>\n<h1>");
        put_html(&o, title);
        puts_(&o, "</h1>\n");
        if (when) { puts_(&o, "<p class=\"faint\">"); put_html(&o, when); puts_(&o, "</p>\n"); }
        as_html(&o, d);
        puts_(&o, "</body></html>\n");
    } else {
        puts_(&o, "{\"title\":");
        put_json(&o, title);
        if (when) { puts_(&o, ",\"date\":"); put_json(&o, when); }
        puts_(&o, ",");
        as_json(&o, d);
        puts_(&o, "}\n");
    }
    if (o.failed || d->failed) { free(o.p); return NULL; }
    return o.p;
}

/* ---- numbers and names --------------------------------------------------------------------------------------------- */

void disk_number_text(char *out, size_t cap, uint64_t v) {   /* 2,310 */
    char raw[32], b[48];
    snprintf(raw, sizeof raw, "%" PRIu64, v);
    size_t n = strlen(raw), k = 0;
    for (size_t i = 0; i < n && k + 2 < sizeof b; i++) {
        b[k++] = raw[i];
        if (i + 1 < n && (n - i - 1) % 3 == 0) b[k++] = ',';
    }
    b[k] = 0;
    snprintf(out, cap, "%s", b);
}
static void size_exact(char *out, size_t cap, uint64_t v) {   /* 2.00 TB (2,000,398,934,016 bytes) */
    char a[32], b[48];
    disk_size_text(v, a, sizeof a);
    disk_number_text(b, sizeof b, v);
    snprintf(out, cap, "%s (%s bytes)", a, b);
}
static uint64_t u64_of(const JsonNode *o, const char *key) {
    double v = json_get_num(o, key, 0);
    return v > 0 && v < 1.8e19 ? (uint64_t)v : 0;
}
static bool has(const JsonNode *o, const char *key) {
    const JsonNode *n = json_get(o, key);
    return n && n->type != JSON_NULL;
}
static const char *str(const JsonNode *o, const char *key) { const char *s = json_get_str(o, key); return s ? s : ""; }
static bool yes(const JsonNode *o, const char *key) { const JsonNode *n = json_get(o, key); return n && n->type == JSON_TRUE; }
/* A number that can have a fraction: 3.4, 12, 1,240. */
static void decimal(char *out, size_t cap, double v) {
    if (v < 10) snprintf(out, cap, "%.1f", v);
    else disk_number_text(out, cap, (uint64_t)(v + 0.5));
}

uint64_t disk_label_capacity(const char *model) {
    uint64_t best = 0;
    for (const char *p = model; *p; p++) {
        if (!isdigit((unsigned char)*p) || (p > model && (isalnum((unsigned char)p[-1]) || p[-1] == '.'))) continue;
        char *end;
        double v = strtod(p, &end);
        const char *u = end;
        while (*u == ' ') u++;
        uint64_t k = (u[0] | 32) == 't' ? 1000000000000ull : (u[0] | 32) == 'g' ? 1000000000ull : 0;
        bool word = k && ((u[1] | 32) == 'b' ? !isalnum((unsigned char)u[2]) : false);
        if (word && v > 0 && v < 10000) best = (uint64_t)(v * (double)k + 0.5);
        while (p + 1 < end) p++;
    }
    return best;
}

int disk_alignment(const DiskInfo *disk, const DiskPartInfo *p) {
    uint32_t phys = disk->physical_sector ? disk->physical_sector : disk->sector;
    if (phys < 4096) phys = 4096;      /* many disks report 512 and write 4,096 */
    return p->start % phys ? 2 : p->start % (1u << 20) ? 1 : 0;
}

/* pool: 1 a member of a pool or a RAID, 2 encrypted */
static const struct { const char *type, *name; int pool; } types[] = {
    { "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7", "Basic data", 0 },
    { "c12a7328-f81f-11d2-ba4b-00a0c93ec93b", "EFI system", 0 },
    { "e3c9e316-0b5c-4db8-817d-f92df00215ae", "Microsoft reserved", 0 },
    { "de94bba4-06d1-4d40-a16a-bfd50179d6ac", "Windows recovery", 0 },
    { "5808c8aa-7e8f-42e0-85d2-e1e90434cfb3", "Dynamic disk, records", 1 },
    { "af9b60a0-1431-4f62-bc68-3311714a69ad", "Dynamic disk, data", 1 },
    { "e75caf8f-f680-4cee-afa3-b001e56efc2d", "Storage Spaces", 1 },
    { "0fc63daf-8483-4772-8e79-3d69d8477de4", "Linux file system", 0 },
    { "0657fd6d-a4ab-43c4-84e5-0933c84b4f4f", "Linux swap", 0 },
    { "a19d880f-05fc-4d3b-a006-743f0f84911e", "Linux RAID", 1 },
    { "e6d6d379-f507-44c2-a23c-238f2a3df928", "Linux LVM", 1 },
    { "ca7d7ccb-63ed-4c53-861c-1742536059cc", "LUKS", 2 },
    { "7ffec5c9-2d00-49b7-8941-3ea10a5586b7", "Encrypted with dm-crypt", 2 },
    { "4f68bce3-e8cd-4db1-96e7-fbcaf984b709", "Linux root (x64)", 0 },
    { "933ac7e1-2eb4-4f13-b844-0e14e2aef915", "Linux home", 0 },
    { "6a898cc3-1dd2-11b2-99a6-080020736631", "ZFS", 1 },
    { "7c3457ef-0000-11aa-aa11-00306543ecac", "APFS", 0 },
    { "48465300-0000-11aa-aa11-00306543ecac", "HFS+", 0 },
    { "21686148-6449-6e6f-744e-656564454649", "BIOS start code", 0 },
    { "0x07", "NTFS or exFAT", 0 }, { "0x0b", "FAT32", 0 }, { "0x0c", "FAT32", 0 }, { "0x06", "FAT16", 0 }, { "0x0e", "FAT16", 0 },
    { "0x05", "Extended partition", 0 }, { "0x0f", "Extended partition", 0 }, { "0x27", "Windows recovery", 0 }, { "0x42", "Dynamic disk", 1 },
    { "0x82", "Linux swap", 0 }, { "0x83", "Linux file system", 0 }, { "0x8e", "Linux LVM", 1 }, { "0xfd", "Linux RAID", 1 }, { "0xef", "EFI system", 0 },
};
const char *disk_type_name(const DiskPartInfo *p) {
    for (size_t i = 0; i < sizeof types / sizeof *types; i++) if (!strcmp(types[i].type, p->type)) return types[i].name;
    return "";
}
const char *disk_pool_name(const DiskPartInfo *p) {
    for (size_t i = 0; i < sizeof types / sizeof *types; i++) if (types[i].pool && !strcmp(types[i].type, p->type)) return types[i].name;
    if (!p->encrypted) return "";
#ifdef _WIN32
    return "BitLocker";
#else
    return !strcmp(p->crypt, "BitLocker") || !strcmp(p->fs, "BitLocker") ? "BitLocker" : "LUKS";
#endif
}

/* ---- the documents from the list ------------------------------------------------------------------------------------ */

void doc_disk(DiskDoc *d, const DiskInfo *k) {
    char a[96], b[96];
    doc_fact(d, DOC_PLAIN, "Model", "%s", k->model[0] ? k->model : "Not known");
    doc_fact(d, DOC_PLAIN, "Serial number", "%s", k->serial[0] ? k->serial : "Not known");
    doc_fact(d, DOC_PLAIN, "Connection", "%s", disk_bus_name(k->bus)[0] ? disk_bus_name(k->bus) : "Not known");
    size_exact(a, sizeof a, k->size);
    doc_fact(d, DOC_PLAIN, "Size", "%s", a);
    uint64_t label = disk_label_capacity(k->model);
    if (label && k->size) {
        double r = (double)k->size / (double)label;
        disk_size_text(label, b, sizeof b);
        if (r < 0.9) doc_fact(d, DOC_WATCH, "Size in the name", "%s. The disk reports less", b);
        else if (r > 1.12) doc_fact(d, DOC_WATCH, "Size in the name", "%s. The disk reports more", b);
        else doc_fact(d, DOC_PLAIN, "Size in the name", "%s, as reported", b);
        if (k->bus == DISK_BUS_USB || k->bus == DISK_BUS_SD) doc_note(d, DOC_FAINT, "A false stick reports a size that it doesn't have. Only a test with files can show that.");
    }
    doc_fact(d, DOC_PLAIN, "Layout", "%s", k->style == DISK_GPT ? "GPT" : k->style == DISK_MBR ? "MBR" : k->style == DISK_BLANK ? "Not set up" : "Managed by the system");
    if (k->guid[0]) doc_fact(d, DOC_PLAIN, "Disk ID", "%s", k->guid);
    if (k->physical_sector && k->physical_sector != k->sector) doc_fact(d, DOC_PLAIN, "Sector size", "%u bytes, %u inside the disk", k->sector, k->physical_sector);
    else doc_fact(d, DOC_PLAIN, "Sector size", "%u bytes", k->sector);
    int bad = 0;
    for (int i = 0; i < k->n_parts; i++) bad += disk_alignment(k, &k->parts[i]) == 2;
    if (bad) doc_fact(d, DOC_WATCH, "Alignment", bad == 1 ? "%d partition isn't aligned, so writes are slower" : "%d partitions aren't aligned, so writes are slower", bad);
    else if (k->n_parts) doc_fact(d, DOC_PLAIN, "Alignment", "All partitions are aligned");
    if (k->read_only) doc_fact(d, DOC_WATCH, "Write protection", "On");
    if (k->offline) doc_fact(d, DOC_WATCH, "Offline", "%s doesn't use this disk", T_THIS_SYSTEM);
}

static void part_place(char *out, size_t cap, uint64_t v, uint32_t sector) {
    char a[48];
    disk_number_text(a, sizeof a, v / (sector ? sector : 512));
    snprintf(out, cap, "%s", a);
}

void doc_part(DiskDoc *d, const DiskInfo *k, const DiskPartInfo *p) {
    char a[96];
    doc_fact(d, DOC_PLAIN, "Partition", "%d%s", p->number, p->logical ? ", in the extended partition" : "");
    if (p->name[0]) doc_fact(d, DOC_PLAIN, "Name in the table", "%s", p->name);
    doc_fact(d, DOC_PLAIN, "Type", "%s%s%s%s", disk_type_name(p), disk_type_name(p)[0] ? " (" : "", p->type[0] ? p->type : "Not known", disk_type_name(p)[0] ? ")" : "");
    if (p->guid[0]) doc_fact(d, DOC_PLAIN, "Partition ID", "%s", p->guid);
    doc_fact(d, DOC_PLAIN, "File system", "%s", p->fs[0] ? p->fs : "Not known");
    if (p->mount[0]) doc_fact(d, DOC_PLAIN, "Open at", "%s", p->mount);
    size_exact(a, sizeof a, p->length);
    doc_fact(d, DOC_PLAIN, "Size", "%s", a);
    if (p->has_space) {
        size_exact(a, sizeof a, p->used);
        doc_fact(d, DOC_PLAIN, "Used", "%s", a);
        size_exact(a, sizeof a, p->free);
        doc_fact(d, DOC_PLAIN, "Free", "%s", a);
    }
    part_place(a, sizeof a, p->start, k->sector);
    doc_fact(d, DOC_PLAIN, "First sector", "%s", a);
    part_place(a, sizeof a, p->start + p->length - (p->length ? k->sector : 0), k->sector);
    doc_fact(d, DOC_PLAIN, "Last sector", "%s", a);
    int al = disk_alignment(k, p);
    doc_fact(d, al == 2 ? DOC_WATCH : DOC_PLAIN, "Alignment", "%s", al == 2 ? "Not aligned, so writes are slower. Move the partition to correct this" : al == 1 ? "Aligned to 4 KB" : "Aligned to 1 MB");
    if (disk_pool_name(p)[0]) doc_fact(d, DOC_PLAIN, p->encrypted ? "Encryption" : "Part of", "%s%s", disk_pool_name(p), p->locked ? ", locked" : "");
}

void doc_parts(DiskDoc *d, const DiskInfo *k) {
    if (k->error) { doc_note(d, DOC_BAD, "This disk can't be read."); return; }
    if (!k->n_parts) { doc_note(d, DOC_FAINT, "No partitions."); return; }
    int n = 0;
    DiskSeg *seg = disk_segments(k, 1000, 1, 0, &n);
    doc_cols(d, 8, "No.", "Name", "File system", "Size", "Free", "First sector", "Type", "Open at");
    for (int i = 0; i < n; i++) {
        const DiskPartInfo *p = seg[i].part;
        char no[16] = "", name[260] = "Unallocated", size[32], room[32] = "", at[48];
        disk_size_text(seg[i].length, size, sizeof size);
        part_place(at, sizeof at, seg[i].start, k->sector);
        if (p) {
            snprintf(no, sizeof no, "%d", p->number);
            snprintf(name, sizeof name, "%s", p->label[0] ? p->label : p->name);
            if (p->has_space) disk_size_text(p->free, room, sizeof room);
        }
        doc_row(d, p ? DOC_PLAIN : DOC_FAINT, 8, no, name, p ? p->fs : "", size, room, at, p ? disk_type_name(p)[0] ? disk_type_name(p) : p->type : "", p ? p->mount : "");
    }
    free(seg);
}

static void count_fact(DiskDoc *d, const char *name, int64_t v, bool zero_is_good, const char *after) {
    char a[48];
    if (v < 0) return;
    disk_number_text(a, sizeof a, (uint64_t)v);
    doc_fact(d, zero_is_good && v > 0 ? DOC_WATCH : DOC_PLAIN, name, "%s%s", a, after);
}
void doc_health(DiskDoc *d, const DiskHealth *h) {
    char a[48];
    doc_fact(d, h->level == DISK_HEALTH_GOOD ? DOC_GOOD : h->level == DISK_HEALTH_WATCH ? DOC_WATCH : h->level == DISK_HEALTH_FAILING ? DOC_BAD : DOC_FAINT,
             "Health", "%s%s%s", disk_level_name(h->level), h->reason[0] ? ". " : "", h->reason);
    if (!h->detailed) return;
    if (h->celsius >= 0) doc_fact(d, h->celsius >= 70 ? DOC_WATCH : DOC_PLAIN, "Temperature", "%d " DEG "C", h->celsius);
    if (h->wear_percent >= 0) doc_fact(d, h->wear_percent >= 90 ? DOC_WATCH : DOC_PLAIN, "Life used", "%d%%", h->wear_percent);
    count_fact(d, "Time in use", h->hours, false, " hours");
    if (h->bytes_written >= 0) { disk_size_text((uint64_t)h->bytes_written, a, sizeof a); doc_fact(d, DOC_PLAIN, "Written in total", "%s", a); }
    count_fact(d, "Bad sectors", h->bad_sectors, h->level != DISK_HEALTH_GOOD, "");   /* a few on a good SSD are normal */
    count_fact(d, "Read and write errors", h->media_errors, true, "");
    count_fact(d, "Unsafe shutdowns", h->unsafe_stops, false, "");
}

/* ---- the documents from the reader ------------------------------------------------------------------------------------ */

static DocTone tone_of(const char *state) { return !strcmp(state, "bad") || !strcmp(state, "error") ? DOC_BAD : !strcmp(state, "watch") || !strcmp(state, "warning") ? DOC_WATCH : DOC_PLAIN; }

static void place(char *out, size_t cap, const JsonNode *o, const DiskInfo *disk) {   /* the sector of an offset */
    uint64_t v = u64_of(o, "offset");
    uint32_t s = disk && disk->sector ? disk->sector : 512;
    char a[48];
    disk_number_text(a, sizeof a, v / s);
    if (v % s) snprintf(out, cap, "%s + %u", a, (unsigned)(v % s)); else snprintf(out, cap, "%s", a);
}

static void table_row(DiskDoc *d, const DiskInfo *disk, const JsonNode *row, const JsonNode *prev) {
    const char *area = str(row, "area");
    bool fresh = !prev || strcmp(str(prev, "area"), area);
    char at[64], len[32];
    if (!strcmp(area, "entry")) {
        char n[16], a[48], b[48];
        if (fresh) { doc_head(d, "Partitions in the table"); doc_cols(d, 7, "No.", "Name", "Type", "First sector", "Last sector", "Flags", "Partition ID"); }
        snprintf(n, sizeof n, "%d", (int)json_get_num(row, "n", 0));
        disk_number_text(a, sizeof a, u64_of(row, "first"));
        disk_number_text(b, sizeof b, u64_of(row, "last"));
        doc_row(d, DOC_PLAIN, 7, n, str(row, "name"), str(row, "type_name")[0] ? str(row, "type_name") : str(row, "type"), a, b, str(row, "flags"), str(row, "guid"));
        return;
    }
    if (fresh) {
        doc_head(d, "%s", !strcmp(area, "mbr") ? "MBR" : !strcmp(area, "gpt") ? "Main GPT" : !strcmp(area, "gpt_copy") ? "Copy of the GPT" : "Boot sector");
        doc_cols(d, 4, "Field", "Value", "Sector", "Bytes");
    }
    place(at, sizeof at, row, disk);
    snprintf(len, sizeof len, "%d", (int)json_get_num(row, "length", 0));
    doc_row(d, DOC_PLAIN, 4, str(row, "name"), str(row, "value"), at, len);
}

static void when_text(char *out, size_t cap, double unix_s) { fmt_time(out, (int)cap, unix_s > 0 ? ((uint64_t)unix_s + 11644473600ull) * 10000000ull : 0); }

void doc_answer_row(DiskDoc *d, const char *op, const DiskInfo *disk, const JsonNode *row, const JsonNode *prev) {
    char a[96], b[64], c[64], e[64];
    if (!strcmp(op, "table") || !strcmp(op, "boot")) { table_row(d, disk, row, prev); return; }
    if (!strcmp(op, "identify")) {
        if (!prev) doc_cols(d, 3, "Partition", "Content", "First sector");
        snprintf(a, sizeof a, "%d", (int)json_get_num(row, "part", 0));
        disk_number_text(b, sizeof b, u64_of(row, "start") / (disk && disk->sector ? disk->sector : 512));
        doc_row(d, DOC_PLAIN, 3, a, str(row, "text"), b);
    } else if (!strcmp(op, "who")) {
        const char *what = str(row, "what");
        if (!prev) doc_cols(d, 4, "Sector", "Size", "What is there", "File");
        place(a, sizeof a, row, disk);
        disk_size_text(u64_of(row, "length"), b, sizeof b);
        doc_row(d, !strcmp(what, "file") ? DOC_PLAIN : DOC_FAINT, 4, a, b,
                !strcmp(what, "file") ? "A file" : !strcmp(what, "system") ? "Data of the file system" : !strcmp(what, "free") ? "Free space"
                : !strcmp(what, "table") ? "The partition table" : !strcmp(what, "unallocated") ? "Unallocated" : what, str(row, "path"));
    } else if (!strcmp(op, "file")) {
        if (!prev) doc_cols(d, 3, "Place in the file", "First sector", "Size");
        disk_number_text(a, sizeof a, u64_of(row, "at"));
        place(b, sizeof b, row, disk);
        disk_size_text(u64_of(row, "length"), c, sizeof c);
        doc_row(d, DOC_PLAIN, 3, a, has(row, "offset") ? b : "No space on the disk", c);
    } else if (!strcmp(op, "smart")) {
        if (!prev) doc_cols(d, 7, "No.", "Value", "Now", "Worst", "Limit", "Raw", "State");
        const char *s = str(row, "state");
        snprintf(a, sizeof a, "%d", (int)json_get_num(row, "n", 0));
        b[0] = c[0] = e[0] = 0;
        if (has(row, "value")) snprintf(b, sizeof b, "%d", (int)json_get_num(row, "value", 0));
        if (has(row, "worst")) snprintf(c, sizeof c, "%d", (int)json_get_num(row, "worst", 0));
        if (has(row, "limit")) snprintf(e, sizeof e, "%d", (int)json_get_num(row, "limit", 0));
        char raw[64] = "";
        if (has(row, "raw")) disk_number_text(raw, sizeof raw, u64_of(row, "raw"));
        doc_row(d, tone_of(s), 7, json_get_num(row, "n", 0) ? a : "", str(row, "name"), b, c, e, str(row, "raw_text")[0] ? str(row, "raw_text") : raw,
                !strcmp(s, "bad") ? "Bad" : !strcmp(s, "watch") ? "Watch" : "OK");
    } else if (!strcmp(op, "selftest")) {
        if (!prev) doc_cols(d, 4, "Test", "Result", "At", "First error");
        a[0] = b[0] = 0;
        if (has(row, "hours")) { disk_number_text(c, sizeof c, u64_of(row, "hours")); snprintf(a, sizeof a, "%s hours in use", c); }
        if (has(row, "offset")) { place(b, sizeof b, row, disk); }
        doc_row(d, yes(row, "ok") ? DOC_PLAIN : DOC_BAD, 4, !strcmp(str(row, "kind"), "long") ? "Long" : !strcmp(str(row, "kind"), "short") ? "Short" : "Other", str(row, "result"), a, b);
    } else if (!strcmp(op, "check")) {
        doc_note(d, DOC_PLAIN, "%s", str(row, "text"));
    } else if (!strcmp(op, "events")) {
        const char *level = str(row, "level");
        if (!prev) doc_cols(d, 4, "Time", "Kind", "Source", "Text");
        when_text(a, sizeof a, json_get_num(row, "time", 0));
        const char *src = str(row, "source");
        if (!strncmp(src, "Microsoft-Windows-", 18)) src += 18;
        doc_row(d, tone_of(level), 4, a, !strcmp(level, "error") ? "Error" : !strcmp(level, "warning") ? "Warning" : "Information", src, str(row, "text"));
    } else if (!strcmp(op, "users")) {
        int files = (int)json_get_num(row, "files", 0), watch = (int)json_get_num(row, "watchers", 0);
        if (!prev) doc_cols(d, 3, "Program", "What it does", "Drive");
        if (files) snprintf(a, sizeof a, files == 1 ? "%d open file" : "%d open files", files); else snprintf(a, sizeof a, "%s", watch ? "Watches for changes" : "Uses the drive");
        doc_row(d, DOC_PLAIN, 3, str(row, "name"), a, str(row, "mount"));
    }
}

static void size_fact(DiskDoc *d, const char *name, const JsonNode *o, const char *key) {
    char a[96];
    if (!has(o, key)) return;
    disk_size_text(u64_of(o, key), a, sizeof a);
    doc_fact(d, DOC_PLAIN, name, "%s", a);
}

static void facts_end(DiskDoc *d, const DiskInfo *disk, const JsonNode *o) {
    const JsonNode *link = json_get(o, "link");
    char a[96];
    if (str(o, "firmware")[0]) doc_fact(d, DOC_PLAIN, "Firmware", "%s", str(o, "firmware"));
    if (has(o, "rpm")) {
        int rpm = (int)json_get_num(o, "rpm", 0);
        if (rpm) { disk_number_text(a, sizeof a, (uint64_t)rpm); doc_fact(d, DOC_PLAIN, "Kind", "Hard disk, %s turns each minute", a); }
        else doc_fact(d, DOC_PLAIN, "Kind", "No moving parts");
    }
    if (str(link, "now")[0]) {
        const char *max = str(link, "max");
        if (max[0] && strcmp(max, str(link, "now"))) doc_fact(d, DOC_PLAIN, "Speed of the link", "%s. The disk can do %s", str(link, "now"), max);
        else doc_fact(d, DOC_PLAIN, "Speed of the link", "%s", str(link, "now"));
    }
    if (str(link, "slow")[0]) doc_note(d, DOC_WATCH, "%s", str(link, "slow"));
    if (str(o, "bridge")[0]) doc_fact(d, DOC_PLAIN, "USB adapter", "%s", str(o, "bridge"));
    if (has(o, "trim")) doc_fact(d, DOC_PLAIN, "TRIM", "%s", yes(o, "trim") ? "The disk supports it" : "The disk doesn't support it");
    if (has(o, "hpa")) {
        uint64_t all = u64_of(o, "native_size"), dco = u64_of(o, "dco_size");
        if (dco > all) all = dco;
        if (disk && all > disk->size + (1u << 20)) {
            disk_size_text(all - disk->size, a, sizeof a);
            doc_fact(d, DOC_WATCH, "Hidden area", "%s at the end of the disk. %s can't use it", a, T_THIS_SYSTEM);
        } else doc_fact(d, DOC_PLAIN, "Hidden area", "None");
    }
}

/* ---- the certificate of an erase ---- */

static const char *erase_method(const char *m) {
    static const struct { const char *id, *text; } t[] = {
        { "zeros", "Overwritten with zeros" }, { "random", "Overwritten with random data" }, { "test", "Overwritten with a test pattern, read back, then with zeros" },
        { "nvme_format_user", "NVMe Format, user data erase" }, { "nvme_format_crypto", "NVMe Format, cryptographic erase" }, { "nvme_sanitize_block", "NVMe Sanitize, block erase" },
        { "nvme_sanitize_crypto", "NVMe Sanitize, cryptographic erase" }, { "nvme_sanitize_overwrite", "NVMe Sanitize, overwrite" }, { "ata_secure", "ATA Secure Erase" },
        { "ata_enhanced", "ATA Enhanced Secure Erase" }, { "bitlocker_key", "The keys of BitLocker overwritten" }, { "luks_key", "The keys of LUKS overwritten" },
    };
    for (int i = 0; m && i < (int)(sizeof t / sizeof *t); i++) if (!strcmp(m, t[i].id)) return t[i].text;
    return m ? m : "Not known";
}
static void utc_text(char *out, size_t cap, const char *s) {     /* 2026-12-24T01:02:03Z as 2026-12-24 01:02:03 UTC */
    if (!s || strlen(s) < 20 || s[10] != 'T') { snprintf(out, cap, "%s", s ? s : "Not known"); return; }
    snprintf(out, cap, "%.10s %.8s UTC", s, s + 11);
}
void doc_erase(DiskDoc *d, const JsonNode *result) {
    const JsonNode *all = json_get(result, "targets");
    char a[96], z[48], n[48];
    int bad_rows = 0;
    for (const JsonNode *x = all && all->type == JSON_ARRAY ? all->child : NULL; x; x = x->next) {
        const char *model = json_get_str(x, "model"), *serial = json_get_str(x, "serial"), *word = json_get_str(x, "result"), *level = json_get_str(x, "level"), *note = json_get_str(x, "note"), *verify = json_get_str(x, "verify");
        const JsonNode *f = json_get(x, "failed"), *checked = json_get(x, "checked"), *list = json_get(x, "bad");
        bool ok = word && !strcmp(word, "complete") && !(f && f->type == JSON_OBJECT), stopped = word && !strcmp(word, "stopped");
        doc_head(d, "%s", model && model[0] ? model : "Disk");
        doc_fact(d, ok ? DOC_GOOD : DOC_BAD, "Result", "%s", ok ? "Erased completely" : stopped ? "Stopped. Only a part is erased" : "Not erased completely");
        doc_fact(d, serial && serial[0] ? DOC_PLAIN : DOC_WATCH, "Serial number", "%s", serial && serial[0] ? serial : "The disk gives none");
        disk_size_text((uint64_t)json_get_num(x, "size", 0), z, sizeof z);
        disk_number_text(n, sizeof n, (uint64_t)json_get_num(x, "size", 0));
        doc_fact(d, DOC_PLAIN, "Size", "%s (%s bytes)", z, n);
        doc_fact(d, DOC_PLAIN, "Method", "%s", erase_method(json_get_str(x, "method")));
        if (json_get_num(x, "passes", 0) > 1) doc_fact(d, DOC_PLAIN, "Passes", "%d", (int)json_get_num(x, "passes", 1));
        if (ok && level && !strcmp(level, "purge")) doc_fact(d, DOC_PLAIN, "Level", "Purge");
        else if (ok && level && !strcmp(level, "clear")) doc_fact(d, DOC_PLAIN, "Level", "Clear");
        else if (ok && level) doc_fact(d, DOC_PLAIN, "Level", "Only the keys are gone. The locked data is still there");
        disk_number_text(n, sizeof n, (uint64_t)json_get_num(x, "bytes_written", 0));
        doc_fact(d, DOC_PLAIN, "Bytes written", "%s", n);
        disk_number_text(n, sizeof n, (uint64_t)json_get_num(x, "bytes_read", 0));
        doc_fact(d, DOC_PLAIN, "Bytes read back", "%s", n);
        disk_number_text(n, sizeof n, (uint64_t)json_get_num(x, "samples", 0));
        if (checked && checked->type == JSON_TRUE && verify && !strcmp(verify, "sample")) doc_fact(d, DOC_GOOD, "Check", "%s samples have no old data", n);
        else if (checked && checked->type == JSON_TRUE) doc_fact(d, DOC_GOOD, "Check", "All of it was read back");
        else doc_fact(d, DOC_WATCH, "Check", "No complete check");
        utc_text(a, sizeof a, json_get_str(x, "start"));
        doc_fact(d, DOC_PLAIN, "Start", "%s", a);
        utc_text(a, sizeof a, json_get_str(x, "end"));
        doc_fact(d, DOC_PLAIN, "End", "%s", a);
        if (f && f->type == JSON_OBJECT) doc_note(d, DOC_BAD, "%s", json_get_str(f, "message") ? json_get_str(f, "message") : "The disk stopped answering.");
        uint64_t bad = (uint64_t)json_get_num(x, "bad_bytes", 0);
        if (bad) {
            disk_size_text(bad, z, sizeof z);
            doc_note(d, DOC_BAD, "%s couldn't be erased. Old data can still be there.", z);
            doc_cols(d, 2, "Place", "Length");
            for (const JsonNode *b = list && list->type == JSON_ARRAY ? list->child : NULL; b && bad_rows < 200; b = b->next, bad_rows++) {
                char p[48], l[48];
                disk_number_text(p, sizeof p, (uint64_t)json_get_num(b, "offset", 0));
                disk_number_text(l, sizeof l, (uint64_t)json_get_num(b, "length", 0));
                doc_row(d, DOC_BAD, 2, p, l);
            }
        }
        if (note && !strcmp(note, "ssd")) doc_note(d, DOC_WATCH, "This is an SSD. It keeps spare areas that a normal write can't reach, so small parts of old data can stay there. Only the drive's own erase command clears them.");
        else if (note && !strcmp(note, "maybe_ssd")) doc_note(d, DOC_WATCH, "This can be an SSD. An SSD keeps spare areas that a normal write can't reach, so small parts of old data can stay there.");
        if (json_get_str(x, "password")) doc_note(d, DOC_BAD, "The disk still has the password %s. Without it, no PC can use the disk. Remove it with a tool such as hdparm.", json_get_str(x, "password"));
    }
    if (json_get_str(result, "program")) doc_fact(d, DOC_FAINT, "Program", "%s", json_get_str(result, "program"));
}

static DiskLevel level_of(const char *s) {
    return !strcmp(s, "good") ? DISK_HEALTH_GOOD : !strcmp(s, "watch") ? DISK_HEALTH_WATCH : !strcmp(s, "failing") ? DISK_HEALTH_FAILING : DISK_HEALTH_NONE;
}
bool disk_point_of(const JsonNode *o, DiskHealthPoint *p) {
    memset(p, 0, sizeof *p);
    if (!o) return false;
    p->level = level_of(str(o, "level"));
    p->celsius = (int)json_get_num(o, "celsius", -1);
    p->wear_percent = (int)json_get_num(o, "wear_percent", -1);
    p->life_left_percent = (int)json_get_num(o, "life_left_percent", -1);
    p->hours = (int64_t)json_get_num(o, "hours", -1);
    p->starts = (int64_t)json_get_num(o, "starts", -1);
    p->bad_sectors = (int64_t)json_get_num(o, "bad_sectors", -1);
    p->media_errors = (int64_t)json_get_num(o, "media_errors", -1);
    p->cable_errors = (int64_t)json_get_num(o, "cable_errors", -1);
    p->unsafe_stops = (int64_t)json_get_num(o, "unsafe_stops", -1);
    p->bytes_written = (int64_t)json_get_num(o, "bytes_written", -1);
    p->bytes_read = (int64_t)json_get_num(o, "bytes_read", -1);
    return p->level != DISK_HEALTH_NONE || p->celsius >= 0 || p->hours >= 0;
}

static void smart_end(DiskDoc *d, const JsonNode *o) {
    DiskHealthPoint p;
    disk_point_of(o, &p);
    DiskHealth h = { .detailed = true, .level = p.level, .celsius = p.celsius, .wear_percent = p.wear_percent, .hours = p.hours, .bad_sectors = p.bad_sectors,
                     .media_errors = p.media_errors, .unsafe_stops = p.unsafe_stops, .bytes_written = p.bytes_written };
    snprintf(h.reason, sizeof h.reason, "%s", str(o, "reason"));
    doc_health(d, &h);
    size_fact(d, "Read in total", o, "bytes_read");
    count_fact(d, "Starts", (int64_t)json_get_num(o, "starts", -1), false, "");
    if (has(o, "spare_percent")) doc_fact(d, json_get_num(o, "spare_percent", 100) < 20 ? DOC_WATCH : DOC_PLAIN, "Spare blocks", "%d%%", (int)json_get_num(o, "spare_percent", 0));
    if (has(o, "life_left_percent") && !has(o, "wear_percent")) doc_fact(d, DOC_PLAIN, "Life left", "%d%%", (int)json_get_num(o, "life_left_percent", 0));
    int64_t cable = (int64_t)json_get_num(o, "cable_errors", -1);
    count_fact(d, "Errors of the cable", cable, true, "");
    if (cable > 0) doc_note(d, DOC_WATCH, "The number never goes down. If it goes up, use a different cable or port.");
}

static void parts_state(DiskDoc *d, const char *name, const char *s, bool copy) {
    bool bad = !strcmp(s, "bad") || !strcmp(s, "different");
    if (!s[0]) return;
    doc_fact(d, bad ? DOC_BAD : !strcmp(s, "none") ? DOC_FAINT : DOC_GOOD, name, "%s",
             !strcmp(s, "ok") ? "Correct" : !strcmp(s, "same") ? "The same as the first one" : !strcmp(s, "different") ? "Different from the first one"
             : !strcmp(s, "bad") ? "Damaged" : copy ? "There is no copy" : "None");
}

void doc_answer_end(DiskDoc *d, const char *op, const DiskInfo *disk, const JsonNode *o) {
    char a[96], b[96];
    if (!strcmp(op, "facts")) facts_end(d, disk, o);
    else if (!strcmp(op, "smart")) smart_end(d, o);
    else if (!strcmp(op, "table")) {
        bool gpt = !strcmp(str(o, "style"), "gpt");
        parts_state(d, gpt ? "Main GPT" : "Table", str(o, "main"), false);
        if (gpt) parts_state(d, "Copy of the GPT", str(o, "copy"), true);
        const JsonNode *n = json_get(o, "differences");
        for (n = n ? n->child : NULL; n; n = n->next) if (json_str(n)) doc_note(d, DOC_WATCH, "%s", json_str(n));
        if (gpt && !strcmp(str(o, "main"), "ok") && !strcmp(str(o, "copy"), "ok") && !(json_get(o, "differences") && json_get(o, "differences")->count))
            doc_note(d, DOC_PLAIN, "Both tables have the same partitions.");
    } else if (!strcmp(op, "boot")) {
        doc_fact(d, DOC_PLAIN, "File system", "%s", !strcmp(str(o, "fs"), "none") ? "Not known" : str(o, "fs"));
        parts_state(d, "Boot sector", str(o, "main"), false);
        parts_state(d, "Its copy", str(o, "copy"), true);
    } else if (!strcmp(op, "map")) {
        uint64_t cluster = u64_of(o, "cluster"), clusters = u64_of(o, "clusters"), used = u64_of(o, "used"), files = u64_of(o, "files"), frag = u64_of(o, "fragmented");
        doc_fact(d, DOC_PLAIN, "File system", "%s", str(o, "fs"));
        disk_number_text(a, sizeof a, cluster);
        doc_fact(d, DOC_PLAIN, "Cluster size", "%s bytes", a);
        disk_size_text(used * cluster, a, sizeof a);
        disk_size_text(clusters * cluster, b, sizeof b);
        doc_fact(d, DOC_PLAIN, "Used", "%s of %s", a, b);
        if (has(o, "files")) {
            disk_number_text(a, sizeof a, frag);
            disk_number_text(b, sizeof b, files);
            doc_fact(d, DOC_PLAIN, "Files in pieces", "%s of %s (%.1f%%)", a, b, files ? 100.0 * (double)frag / (double)files : 0.0);
        }
        if (has(o, "largest_free")) { disk_size_text(u64_of(o, "largest_free") * cluster, a, sizeof a); doc_fact(d, DOC_PLAIN, "Largest free space in one piece", "%s", a); }
        const JsonNode *w = json_get(o, "worst");
        if (w && w->count) {
            doc_head(d, "Files with the most pieces");
            doc_cols(d, 2, "Pieces", "File");
            for (w = w->child; w; w = w->next) { disk_number_text(a, sizeof a, u64_of(w, "pieces")); doc_row(d, DOC_PLAIN, 2, a, str(w, "path")); }
        }
    } else if (!strcmp(op, "file")) {
        size_exact(a, sizeof a, u64_of(o, "size"));
        doc_fact(d, DOC_PLAIN, "Size", "%s", a);
        disk_number_text(a, sizeof a, u64_of(o, "pieces"));
        doc_fact(d, DOC_PLAIN, "Pieces on the disk", "%s", a);
        if (!u64_of(o, "pieces")) doc_note(d, DOC_FAINT, "The file has no place of its own: it's empty, very small or online only.");
    } else if (!strcmp(op, "scan")) {
        static const char *const under[] = { "Under 5 ms", "5 to 20 ms", "20 to 50 ms", "50 to 150 ms", "150 to 500 ms", "Over 500 ms" };
        const JsonNode *c = json_get(o, "counts");
        double s = json_get_num(o, "seconds", 0);
        uint64_t bad = u64_of(o, "bad_bytes");
        disk_size_text(u64_of(o, "read"), a, sizeof a);
        doc_fact(d, DOC_PLAIN, "Read", "%s", a);
        doc_fact(d, DOC_PLAIN, "Time", "%d min %02d s", (int)(s / 60), (int)s % 60);
        if (bad) { disk_size_text(bad, a, sizeof a); doc_fact(d, DOC_BAD, "Can't be read", "%s in %d places", a, (int)json_get_num(o, "bad", 0)); }
        else doc_fact(d, DOC_GOOD, "Can't be read", "Nothing");
        if (c) {
            doc_head(d, "Time of the blocks");
            doc_cols(d, 2, "Time", "Blocks");
            for (int i = 0; i < 6 && i < c->count; i++) { disk_number_text(b, sizeof b, (uint64_t)json_num(json_at(c, i), 0)); doc_row(d, i >= 4 && strcmp(b, "0") ? DOC_WATCH : DOC_PLAIN, 2, under[i], b); }
        }
    } else if (!strcmp(op, "check")) {
        const char *r = str(o, "result");
        if (!strcmp(r, "ok")) doc_fact(d, DOC_GOOD, "Result", "No errors");
        else if (!strcmp(r, "errors")) doc_fact(d, DOC_BAD, "Result", "The file system has errors");
        else doc_fact(d, DOC_WATCH, "Result", "The check didn't give a clear answer");
    } else if (!strcmp(op, "media_check")) {
        const JsonNode *u = json_get(o, "uefi"), *old = json_get(o, "bios"), *s = json_get(o, "secure"), *why = json_get(o, "reasons");
        bool uefi = u && u->type == JSON_TRUE, bios = old && old->type == JSON_TRUE, secure = s && s->type == JSON_TRUE;
        doc_fact(d, uefi ? DOC_GOOD : DOC_WATCH, "New PCs (UEFI)", uefi ? "Has the start files" : "No start files");
        if (uefi) doc_fact(d, secure ? DOC_GOOD : DOC_WATCH, "Secure Boot", secure ? "Has a signature of Microsoft" : "Turn off Secure Boot to start it");
        doc_fact(d, bios ? DOC_GOOD : DOC_WATCH, "Old PCs (BIOS)", bios ? "Has the start code" : "No start code");
        for (why = why && why->type == JSON_ARRAY ? why->child : NULL; why; why = why->next) if (json_str(why)) doc_note(d, DOC_FAINT, "%s", json_str(why));
        doc_note(d, DOC_FAINT, "Conqueror looks at the files. Only a start of a PC proves that it works.");
    } else if (!strcmp(op, "speed")) {
        if (has(o, "rate")) { disk_size_text(u64_of(o, "rate"), a, sizeof a); doc_fact(d, DOC_PLAIN, "Speed", "%s/s", a); }
        if (has(o, "iops")) { disk_number_text(a, sizeof a, u64_of(o, "iops")); doc_fact(d, DOC_PLAIN, "Reads each second", "%s", a); }
        static const struct { const char *key, *name; } us[] = {
            { "us_avg", "Average time" }, { "us_50", "Half of the reads are under" }, { "us_95", "95% are under" }, { "us_99", "99% are under" }, { "us_max", "Longest time" } };
        for (int i = 0; i < 5; i++) if (has(o, us[i].key)) { double v = json_get_num(o, us[i].key, 0) / 1000; if (v < 10) snprintf(a, sizeof a, "%.2f", v); else decimal(a, sizeof a, v); doc_fact(d, DOC_PLAIN, us[i].name, "%s ms", a); }
        const JsonNode *w = json_get(o, "slowest");
        if (w && w->count) {
            doc_head(d, "Slowest reads");
            doc_cols(d, 2, "Sector", "Time");
            for (w = w->child; w; w = w->next) {
                place(a, sizeof a, w, disk);
                decimal(b, sizeof b, json_get_num(w, "us", 0) / 1000);
                char t[80];
                snprintf(t, sizeof t, "%s ms", b);
                doc_row(d, DOC_PLAIN, 2, a, t);
            }
        }
    } else if (!strcmp(op, "users")) { if (!json_get_num(o, "count", 0)) doc_note(d, DOC_FAINT, "No program uses this disk."); }
    else if (!strcmp(op, "events")) { if (!json_get_num(o, "count", 0)) doc_note(d, DOC_FAINT, "The system log has no events for this disk."); }
    else if (!strcmp(op, "identify")) { if (!json_get_num(o, "count", 0)) doc_note(d, DOC_FAINT, "No partitions."); }
}
