/* ui_disks_sample.c: made-up disks and a made-up job for captures of the Disks view (ui_disks_sample.h). It has no system calls
 * for disks, and a release build compiles it to nothing. */
#include "ui_disks_sample.h"
#include "rodrives.h"
#include "db.h"

#ifdef CONQUEROR_DEV_TOOLS
#include <stdarg.h>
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

/* ---- the reads ---- */

typedef struct Lines { char **v; int n, cap; } Lines;
static bool erase_plan;                 /* the last plan was of an erase: its end has a certificate */
static void line(Lines *l, const char *fmt, ...) {
    char b[16000];
    va_list a;
    va_start(a, fmt);
    vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 64;
        char **v = realloc(l->v, (size_t)cap * sizeof *v);
        if (!v) return;
        l->v = v;
        l->cap = cap;
    }
    l->v[l->n++] = dup(b);
}
static unsigned rnd(void) { static unsigned s = 77; s = s * 1664525u + 1013904223u; return s >> 8; }

/* The files of a drive that only Conqueror reads (the word "mac", ui_rodrives.c). */
static void sample_drive(Lines *l, const char *op, const char *args, bool apfs) {
    static const struct { const char *name; int size; } mac[] = { { "Applications", -1 }, { "Library", -1 }, { "Photos", -1 }, { "Projects", -1 }, { "Goa trip.mov", 912000000 }, { "House plan.pdf", 2410000 }, { "Letter to Sam.txt", 2100 }, { ".DS_Store", 6148 } },
        lin[] = { { "backup", -1 }, { "etc", -1 }, { "home", -1 }, { "srv", -1 }, { "notes.txt", 2100 } }, in[] = { { "2025", -1 }, { "2026", -1 }, { "IMG_4410.jpg", 5200000 }, { "IMG_4411.jpg", 4900000 }, { "Read me.txt", 2100 } };
    if (!strcmp(op, "fs_read")) {
        static const char text[] = "VGhpcyBpcyBhIHNhbXBsZSBmaWxlLiAg";     /* "This is a sample file.  ", 24 bytes */
        double offset = 0, length = 0;
        const char *at = args ? strstr(args, "\"offset\":") : NULL;
        if (at) sscanf(at, "\"offset\":%lf,\"length\":%lf", &offset, &length);
        char b[2800];
        size_t n = 0;
        if (offset == 0 && length > 0) for (int i = 0; i < 80; i++) { memcpy(b + n, text, sizeof text - 1); n += sizeof text - 1; }
        b[n] = 0;
        if (n) line(l, "{\"event\":\"row\",\"offset\":0,\"data\":\"%s\"}", b);
        line(l, "{\"event\":\"done\",\"kind\":\"file\",\"size\":1920,\"time\":1797000000000,\"attributes\":0}");
        return;
    }
    bool top = args && (strstr(args, "\"folder\":\"\"") || strstr(args, "\"folder\":\"/\""));
    int n = !top ? 5 : apfs ? 8 : 5;
    for (int i = 0; i < n; i++) {
        const char *name = !top ? in[i].name : apfs ? mac[i].name : lin[i].name;
        int size = !top ? in[i].size : apfs ? mac[i].size : lin[i].size;
        line(l, "{\"event\":\"row\",\"name\":\"%s\",\"kind\":\"%s\",\"size\":%d,\"time\":%lld}", name, size < 0 ? "folder" : "file", size < 0 ? 0 : size, 1797000000000ll - i * 700000000ll);
    }
    line(l, "{\"event\":\"done\",\"total\":%d,\"fs\":\"%s\",\"note\":\"\"}", n, apfs ? "apfs" : "ext4");
}

/* Storage pools: two pools, one with a failed disk. */
static void sample_pool(Lines *l, const char *args) {
    if (strstr(args, "\"step\":\"plan\"")) {
        if (disks_sample_has("fail")) line(l, "{\"event\":\"error\",\"code\":\"check\",\"check\":\"count\",\"message\":\"Parity needs three healthy disks in the pool.\"}");
        else line(l, "{\"event\":\"done\",\"plan\":\"0123456789abcdef\",\"loses\":%s,\"warn\":\"%s\",\"most\":1960000000000}", strstr(args, "new_pool") || strstr(args, "add_disk") || strstr(args, "delete_space") ? "true" : "false",
                  strstr(args, "\"simple\"") ? "no_copy" : "");
        return;
    }
    if (strstr(args, "\"step\":\"apply\"")) { line(l, "{\"event\":\"done\",\"runs\":false}"); return; }
#define P_DISK(id, name, serial, number, size, used, usage, health, lost) "{\"id\":\"" id "\",\"name\":\"" name "\",\"serial\":\"" serial "\",\"number\":" number ",\"size\":" size ",\"used\":" used ",\"usage\":" usage ",\"health\":" health ",\"lost\":" lost ",\"media\":3}"
    const char *free_disks = P_DISK("f1", "WDC WD40EFRX", "WD-WCC4E1AA77", "7", "4000787030016", "0", "1", "0", "false") "," P_DISK("f2", "ST4000VN008", "ZDH4K2QT", "8", "4000787030016", "0", "1", "0", "false");
    if (disks_sample_has("nopools")) { line(l, "{\"event\":\"done\",\"pools\":[],\"free\":[%s],\"work\":-1}", free_disks); return; }
    line(l, "{\"event\":\"done\",\"work\":%s,\"free\":[%s],\"pools\":[{\"id\":\"p1\",\"name\":\"Photos and video\",\"size\":7998000000000,\"used\":3100000000000,\"health\":1,\"read_only\":false,\"disks\":[%s,%s,%s],"
            "\"spaces\":[{\"id\":\"s1\",\"name\":\"Family archive\",\"layout\":\"Mirror\",\"size\":1500000000000,\"used\":3000000000000,\"health\":1,\"detached\":false,\"number\":9,\"system\":false},"
            "{\"id\":\"s2\",\"name\":\"Scratch\",\"layout\":\"Simple\",\"size\":100000000000,\"used\":100000000000,\"health\":0,\"detached\":false,\"number\":10,\"system\":false}]}]}", disks_sample_has("slow") ? "42" : "-1", free_disks,
         P_DISK("d1", "WDC WD40EFRX", "WD-WCC4E0BB12", "5", "3999000000000", "1550000000000", "1", "0", "false"), P_DISK("d2", "WDC WD40EFRX", "WD-WCC4E0CC34", "6", "3999000000000", "1550000000000", "1", "0", "false"),
         P_DISK("d3", "HGST HDN724040", "PK1334PEJ", "-1", "3999000000000", "900000000000", "4", "1", "true"));
}
/* Network disks of a NAS. */
static void sample_net(Lines *l, const char *args) {
    if (disks_sample_has("ioerror") && !strstr(args, "\"list\"")) { line(l, "{\"event\":\"error\",\"code\":\"%s\",\"message\":\"The connection failed.\"}", strstr(args, "secret") ? "password" : "network"); return; }
    line(l, "{\"event\":\"done\",\"service\":true,\"portals\":[{\"address\":\"nas.local\",\"port\":3260}],\"targets\":["
            "{\"name\":\"iqn.2005-10.org.freenas.ctl:photos\",\"address\":\"nas.local\",\"port\":3260,\"connected\":%s,\"disks\":[{\"number\":11,\"size\":2199023255552}],\"start\":true,\"system\":false},"
            "{\"name\":\"iqn.2005-10.org.freenas.ctl:backup\",\"address\":\"nas.local\",\"port\":3260,\"connected\":%s,\"disks\":[],\"start\":false,\"system\":false}]}", strstr(args, "disconnect") ? "false" : "true", strstr(args, "\"connect\"") ? "true" : "false");
}
static void sample_map(Lines *l) {
    for (int at = 0; at < 4096; at += 512) {
        char u[2600] = "", s[2600] = "", b[2600] = "";
        size_t n = 0, m = 0, k = 0;
        for (int i = 0; i < 512; i++) {
            int c = at + i, run = (c / 37) * 7919 % 100;
            int used = c < 2400 ? run < 86 ? 100 - (int)(rnd() % 12) : (int)(rnd() % 40) : c < 3100 ? run < 40 ? 90 : 0 : run < 6 ? 60 : 0;
            int sys = c < 40 || (c > 1300 && c < 1420) ? 100 : 0;
            n += (size_t)snprintf(u + n, sizeof u - n, "%s%d", i ? "," : "", used);
            m += (size_t)snprintf(s + m, sizeof s - m, "%s%d", i ? "," : "", sys);
            k += (size_t)snprintf(b + k, sizeof b - k, "%s%d", i ? "," : "", used && run > 60 && run < 72 ? used * 3 / 4 : 0);
        }
        line(l, "{\"event\":\"row\",\"at\":%d,\"used\":[%s],\"system\":[%s],\"broken\":[%s]}", at, u, s, b);
    }
    line(l, "{\"event\":\"done\",\"fs\":\"NTFS\",\"cluster\":4096,\"clusters\":242000000,\"used\":151000000,\"files\":812431,\"fragmented\":20118,\"pieces\":918220,\"largest_free\":31000000,"
            "\"worst\":[{\"path\":\"/Games/Library/world.pak\",\"pieces\":4120},{\"path\":\"/Videos/Trip to Iceland.mkv\",\"pieces\":988},{\"path\":\"/Users/Sam/mail.db\",\"pieces\":611}]}");
}

static void sample_scan(Lines *l, const DiskInfo *d, const char *args) {
    const char *p = args ? strstr(args, "\"length\":") : NULL, *q = args ? strstr(args, "\"block\":") : NULL;
    uint64_t length = p ? strtoull(p + 9, NULL, 10) : d->size, block = q ? strtoull(q + 8, NULL, 10) : 1048576, total = length / block;
    bool part = disks_sample_has("slow");
    uint64_t rows = 60, each = 900, end = part ? rows * 6 / 10 : rows;
    for (uint64_t r = 0; r < end; r++) {
        char b[9000];
        size_t n = 0;
        for (uint64_t i = 0; i < each; i++) {
            double ms = 3 + rnd() % 60 / 10.0 + (rnd() % 60 == 0 ? 40 : 0) + (rnd() % 400 == 0 ? 180 : 0);
            if (r == 17 && i > 300 && i < 340) ms = i > 315 && i < 326 ? -1 : 320;
            n += (size_t)snprintf(b + n, sizeof b - n, "%s%.1f", i ? "," : "", ms);
        }
        /* each value stands for more blocks than one: the picture is the same */
        line(l, "{\"event\":\"row\",\"at\":%llu,\"block\":%llu,\"ms\":[%s]}", (unsigned long long)(r * each), (unsigned long long)(block * (total / (rows * each) ? total / (rows * each) : 1)), b);
        if (r == 17) for (int i = 0; i < 3; i++) line(l, "{\"event\":\"row\",\"bad\":{\"offset\":%llu,\"length\":%d}}", 298337652736ull + (unsigned long long)i * 1048576, 4096 << i);
        line(l, "{\"event\":\"progress\",\"phase\":\"scan\",\"done\":%llu,\"total\":%llu,\"rate\":182000000}", (unsigned long long)(length / rows * (r + 1)), (unsigned long long)length);
    }
    if (part) for (int i = 0; i < 4000; i++) line(l, "{\"event\":\"progress\",\"phase\":\"scan\",\"done\":%llu,\"total\":%llu,\"rate\":182000000}", (unsigned long long)(length / rows * end), (unsigned long long)length);
    line(l, "{\"event\":\"done\",\"read\":%llu,\"seconds\":10980,\"counts\":[1890300,16200,820,96,30,8],\"bad\":3,\"bad_bytes\":28672}", (unsigned long long)length);
}

/* The copies (docs/notes/disks-copy-protocol.md) */
static uint32_t sample_copy(Lines *l, const char *op, const char *args) {
    static const char *const file[] = { "DCIM\\\\100CANON\\\\IMG_0412.CR3", "2026\\\\Lisbon\\\\IMG_2207.jpg", "2026\\\\Lisbon\\\\clip 04.mp4", "Letters\\\\Rent.docx", "2025\\\\Harbor.jpg", "Music\\\\Side B.flac" };
    if (!strcmp(op, "copy_jobs")) {
        const char *f = "\"check\":\"read_back\",\"eject\":false,\"hash_file\":false,\"made\":1798000000000";
        line(l, "{\"event\":\"row\",\"job\":\"00000000000000a1\",\"title\":\"Photos\",\"mode\":\"copy\",\"state\":\"interrupted\",\"sources\":[\"D:\\\\Photos\"],\"targets\":[\"E:\\\\Backup\",\"F:\\\\Backup\"],\"files\":12480,\"bytes\":184000000000,\"done_files\":5120,\"done_bytes\":70000000000,\"failed\":0,\"deletes\":0,\"ended\":0,%s}", f);
        line(l, "{\"event\":\"row\",\"job\":\"00000000000000a2\",\"title\":\"Documents and 2 more\",\"mode\":\"changes\",\"state\":\"done\",\"sources\":[\"C:\\\\Users\\\\Alex\\\\Documents\",\"b\",\"c\"],\"targets\":[\"E:\\\\Backup\"],\"files\":862,\"bytes\":2100000000,\"done_files\":859,\"done_bytes\":2090000000,\"failed\":3,\"in_use\":2,\"deletes\":0,\"ended\":1797990000000,%s}", f);
        line(l, "{\"event\":\"row\",\"job\":\"00000000000000a3\",\"title\":\"EOS_DIGITAL\",\"mode\":\"card\",\"state\":\"done\",\"sources\":[\"G:\\\\\"],\"targets\":[\"D:\\\\Photos\"],\"files\":412,\"bytes\":14800000000,\"done_files\":412,\"done_bytes\":14800000000,\"failed\":0,\"deletes\":0,\"ended\":1797900000000,%s}", f);
        line(l, "{\"event\":\"done\",\"count\":3}");
    } else if (!strcmp(op, "copy_plan")) {
        for (int i = 1; i < 9; i++) line(l, "{\"event\":\"progress\",\"phase\":\"look\",\"done\":0,\"total\":0,\"rate\":0,\"files\":%d}", i * 1560);
        line(l, "{\"event\":\"row\",\"problem\":\"too_large\",\"level\":\"error\",\"path\":\"2026\\\\Lisbon\\\\Full day.mov\",\"text\":\"This file is larger than 4 GB, and FAT32 can't hold it. The other files can go.\"}");
        line(l, "{\"event\":\"done\",\"job\":\"00000000000000b1\",\"files\":12480,\"folders\":214,\"bytes\":184000000000,\"same\":310,\"conflicts\":6,\"deletes\":%d,\"delete_bytes\":81000000,\"errors\":1,"
                "\"targets\":[{\"path\":\"E:\\\\Backup\",\"free\":611000000000,\"needs\":184000000000,\"fs\":\"NTFS\",\"disk\":\"2\",\"removable\":true}]}", args && strstr(args, "mirror") ? 6 : 0);
        return 60;
    } else if (!strcmp(op, "copy_items")) {
        bool failed = args && strstr(args, "\"failed\""), del = args && (strstr(args, "\"delete\"") || strstr(args, "\"remove\"")), clash = args && strstr(args, "\"conflict\"");
        int n = failed ? 3 : del || clash ? 6 : 500;
        static const char *const code[] = { "in_use", "damaged", "denied" };
        for (int i = 0; i < n; i++)
            line(l, "{\"event\":\"row\",\"n\":%d,\"kind\":\"%s\",\"path\":\"%s\",\"to\":\"\",\"size\":%d,\"time\":0,\"action\":\"%s\",\"state\":\"%s\",\"code\":\"%s\",\"hash\":\"\"}", i, del ? "delete" : "file", file[i % 6],
                 (int)(rnd() % 90000000) + 1000, del ? "delete" : clash ? i & 1 ? "replace" : "skip" : "copy", failed ? "failed" : "", failed ? code[i] : "");
        line(l, "{\"event\":\"done\",\"total\":%d}", n == 500 ? 12480 : n);
    } else if (!strcmp(op, "copy_run")) {
        for (int i = 0; i < 400; i++)
            line(l, "{\"event\":\"progress\",\"phase\":\"%s\",\"done\":%llu,\"total\":368000000000,\"rate\":%u,\"files\":%d,\"file\":\"%s\",\"left_ms\":%d}", i % 9 > 6 ? "check" : "copy", 140000000000ull + (unsigned long long)i * 90000000, 402000000 + rnd() % 9000000, 5120 + i, file[i / 5 % 6], 560000 - i * 200);
        line(l, "{\"event\":\"done\",\"copied\":12479,\"checked\":12479,\"bytes\":184000000000,\"skipped\":310,\"same\":310,\"failed\":1,\"in_use\":1,\"deletes\":0,\"seconds\":920}");
        return 200;
    } else if (!strcmp(op, "hash_check")) {
        for (int i = 1; i < 20; i++) line(l, "{\"event\":\"progress\",\"phase\":\"check\",\"done\":%d00000000,\"total\":2000000000,\"rate\":500000000,\"files\":%d,\"file\":\"%s\"}", i, i * 10, file[i % 6]);
        line(l, "{\"event\":\"row\",\"path\":\"%s\",\"state\":\"different\",\"text\":\"\"}", file[1]);
        line(l, "{\"event\":\"row\",\"path\":\"%s\",\"state\":\"missing\",\"text\":\"\"}", file[3]);
        line(l, "{\"event\":\"row\",\"path\":\"%s\",\"state\":\"new\",\"text\":\"\"}", file[5]);
        line(l, "{\"event\":\"done\",\"same\":1202,\"different\":1,\"missing\":1,\"failed\":0,\"new\":1,\"bytes\":2000000000}");
        return 40;
    } else if (!strcmp(op, "hash_make")) line(l, "{\"event\":\"done\",\"files\":1204,\"bytes\":2000000000,\"failed\":0}");
    else line(l, "{\"event\":\"done\",\"count\":0,\"parts\":0}");
    return 1;
}

/* The images (docs/notes/disks-image-protocol.md) */
static uint32_t sample_backup(Lines *l, const char *op, const char *args) {
    if (!strcmp(op, "backup_list")) {
        for (int i = 0; i < 14; i++) line(l, "{\"event\":\"row\",\"version\":\"%08d-a\",\"made\":%lld,\"files\":%d,\"bytes\":%lld,\"new_bytes\":%d,\"failed\":%d,\"complete\":%s,\"damaged\":%s}", 40 - i, 1798050000000ll - i * 86400000ll,
            18204 - i * 13, 96400000000ll - i * 80000000ll, 20000000 + (int)(rnd() % 90000000) * 3, i == 3 ? 2 : 0, i == 3 ? "false" : "true", i == 9 ? "true" : "false");
        line(l, "{\"event\":\"done\",\"count\":14}");
    } else if (!strcmp(op, "backup_browse")) {
        bool top = args && strstr(args, "\"path\":null");
        static const char *const n[] = { "Letters", "House", "Taxes 2026", "Budget.xlsx", "Garden plan.pdf", "Letter to Sam.docx", "Notes.txt", "Recipes.docx" };
        if (top) for (int i = 0; i < 2; i++) line(l, "{\"event\":\"row\",\"name\":\"%s\",\"path\":\"%s\",\"kind\":\"folder\",\"size\":0,\"time\":1797000000000}", i ? "Pictures" : "Documents", i ? "Pictures" : "Documents");
        else for (int i = 0; i < 8; i++) line(l, "{\"event\":\"row\",\"name\":\"%s\",\"path\":\"Documents\\\\%s\",\"kind\":\"%s\",\"size\":%d,\"time\":%lld}", n[i], n[i], i < 3 ? "folder" : "file", i < 3 ? 0 : (int)(rnd() % 9000000), 1797000000000ll - i * 700000000ll);
        line(l, "{\"event\":\"done\",\"total\":%d}", top ? 2 : 8);
    } else if (!strcmp(op, "backup_versions")) {
        for (int i = 0; i < 5; i++) line(l, "{\"event\":\"row\",\"version\":\"%08d-a\",\"made\":%lld,\"kind\":\"file\",\"size\":%d,\"state\":\"%s\"}", 40 - i * 3, 1798050000000ll - i * 3 * 86400000ll, 84000 - i * 2100, i == 4 ? "new" : i == 2 ? "deleted" : "changed");
        line(l, "{\"event\":\"done\",\"count\":5}");
    } else if (!strcmp(op, "backup_diff")) {
        static const char *const f[] = { "Budget.xlsx", "Notes.txt", "Letters\\\\Rent.docx", "House\\\\Offer 2.pdf", "House\\\\Offer 1.pdf" }, *const s[] = { "changed", "changed", "new", "new", "deleted" };
        for (int i = 0; i < 5; i++) line(l, "{\"event\":\"row\",\"path\":\"Documents\\\\%s\",\"state\":\"%s\",\"kind\":\"file\",\"size\":%d,\"time\":1798000000000}", f[i], s[i], (int)(rnd() % 900000));
        line(l, "{\"event\":\"done\",\"total\":5}");
    } else if (!strcmp(op, "backup_restore")) {
        for (int i = 0; i < 20; i++) line(l, "{\"event\":\"progress\",\"phase\":\"copy\",\"done\":%d,\"total\":200000000,\"rate\":210000000,\"left_ms\":1000}", i * 10000000);
        line(l, "{\"event\":\"done\",\"files\":12,\"failed\":0,\"complete\":true}");
        return 60;
    } else if (!strcmp(op, "backup_prune")) line(l, "{\"event\":\"done\",\"deleted\":[],\"kept\":14}");
    else if (!strcmp(op, "backup_check")) line(l, "{\"event\":\"done\",\"result\":\"ok\",\"versions\":14}");
    else {
        for (int i = 0; i < 200; i++) line(l, "{\"event\":\"progress\",\"phase\":\"%s\",\"done\":%llu,\"total\":96400000000,\"rate\":%u,\"left_ms\":%d}", i < 8 ? "scan" : i > 150 ? "check" : "copy", (unsigned long long)i * 480000000, 410000000 + rnd() % 90000000, (200 - i) * 1200);
        line(l, "{\"event\":\"done\",\"version\":\"00000041-a\",\"files\":18210,\"new_bytes\":31000000,\"failed\":0,\"complete\":true}");
        return 100;
    }
    return 1;
}
static uint32_t sample_image(Lines *l, const char *op, const char *args) {
    bool iso = args && strstr(args, ".iso"), vhd = args && strstr(args, ".vhd");
    if (!strcmp(op, "image_info")) {
        static const struct { const char *fs, *label; double start, length, used; } p[] = { { "FAT32", "", 1048576, 104857600, 30000000 }, { "NTFS", "Windows", 122683392, 780000000000.0, 470000000000.0 }, { "NTFS", "Data", 780122683392.0, 219000000000.0, 91000000000.0 } };
        if (args && strstr(args, "Windows") && disks_sample_has("password") && !strstr(args, "\"password\"")) { line(l, "{\"event\":\"error\",\"code\":\"password\",\"message\":\"\"}"); return 1; }
        for (int i = iso ? 3 : 0; i < 3; i++) line(l, "{\"event\":\"row\",\"number\":%d,\"start\":%.0f,\"length\":%.0f,\"fs\":\"%s\",\"label\":\"%s\",\"used\":%.0f}", i + 1, p[i].start, p[i].length, p[i].fs, p[i].label, p[i].used);
        if (iso) line(l, "{\"event\":\"row\",\"number\":1,\"start\":0,\"length\":1200000000,\"fs\":\"ISO 9660\",\"label\":\"ARCH_202612\",\"used\":1200000000}");
        line(l, "{\"event\":\"done\",\"style\":\"gpt\",\"format\":\"%s\",\"kind\":\"%s\",\"size\":%s,\"file_size\":%s,\"parts\":1,\"encrypted\":%s,\"time\":1797700000000,\"parent\":%s,\"meta\":%s}", iso ? "iso" : vhd ? strstr(args, ".vhdx") ? "vhdx" : "vhd" : "cqimg", iso ? "fixed" : "dynamic",
             iso ? "1200000000" : "1000204886016", iso ? "1200000000" : vhd ? "64000000000" : "318000000000", iso || vhd ? "false" : "true", iso || vhd ? "null" : "\"Windows 2026-12-01.cqimg\",\"protected\":true,\"chain\":[{\"file\":\"Windows 2026-12.cqimg\"},{\"file\":\"Windows 2026-12-01.cqimg\"},{\"file\":\"Windows.cqimg\"}]", iso || vhd ? "null" : "{\"disk\":{\"model\":\"Samsung SSD 980 PRO\"}}");
    } else if (!strcmp(op, "image_list") || !strcmp(op, "fs_list")) {
        static const char *const n[] = { "$Recycle.Bin", "PerfLogs", "Program Files", "Program Files (x86)", "ProgramData", "Users", "Windows", "bootmgr", "Letter to Sam.docx", "pagefile.sys" };
        for (int i = 0; i < 10; i++) line(l, "{\"event\":\"row\",\"name\":\"%s\",\"kind\":\"%s\",\"size\":%d,\"time\":1797000000000}", n[i], i < 7 ? "folder" : "file", i < 7 ? 0 : (int)(rnd() % 90000000));
        line(l, "{\"event\":\"done\",\"total\":10,\"fs\":\"ntfs\"}");
    } else if (!strcmp(op, "image_protect")) line(l, "{\"event\":\"done\",\"protected\":%s,\"files\":1}", args && strstr(args, "true") ? "true" : "false");
    else if (!strcmp(op, "image_diff")) {
        static const char *const f[][2] = { { "changed", "Users/Alex/Documents/Budget.xlsx" }, { "new", "Users/Alex/Pictures/IMG_4410.JPG" }, { "new", "Users/Alex/Pictures/IMG_4411.JPG" }, { "renamed", "Users/Alex/Documents/Letter to Sam.docx" }, { "gone", "Windows/Temp/setup.log" } };
        for (int i = 0; i < 5; i++) line(l, "{\"event\":\"row\",\"part\":2,\"change\":\"%s\",\"path\":\"%s\",\"kind\":\"file\",\"size\":%d,\"time\":1797600000000}", f[i][0], f[i][1], (int)(rnd() % 9000000));
        line(l, "{\"event\":\"done\",\"rows\":5}");
    } else if (!strcmp(op, "image_verify")) line(l, "{\"event\":\"done\",\"result\":\"ok\",\"blocks\":953870,\"bad\":0}");
    else {
        for (int i = 0; i < 200; i++) line(l, "{\"event\":\"progress\",\"phase\":\"%s\",\"done\":%llu,\"total\":561000000000,\"rate\":%u,\"left_ms\":%d}", i > 150 ? "check" : "write", 190000000000ull + (unsigned long long)i * 1000000000, 940000000 + rnd() % 9000000, 390000 - i * 1000);
        line(l, "{\"event\":\"done\",\"written\":true,\"checked\":true,\"size\":1000204886016,\"file_size\":318000000000,\"parts\":1,\"files\":12,\"bad\":0,\"mount\":\"K:\"}");
        return 100;
    }
    return 1;
}

DiskRead *disks_sample_read(const char *op, const DiskInfo *d, const DiskPartInfo *p, const char *args, void (*wake)(void)) {
    Lines l = { 0 };
    uint32_t ms = 1;
    if (p && !strncmp(op, "fs_", 3) && rodrives_wanted(d, p, NULL)) sample_drive(&l, op, args, !strcmp(p->type, "7c3457ef-0000-11aa-aa11-00306543ecac"));
    else if (!strncmp(op, "backup_", 7)) ms = sample_backup(&l, op, args);
    else if (!strncmp(op, "copy_", 5) || !strncmp(op, "hash_", 5)) ms = sample_copy(&l, op, args);
    else if (!strncmp(op, "image_", 6) || !strncmp(op, "fs_", 3) || !strncmp(op, "vdisk_", 6) || !strncmp(op, "iso_", 4)) ms = sample_image(&l, op, args);
    else if (!strcmp(op, "media_info")) {
        bool win = args && strstr(args, "Win"), pi = args && strstr(args, "rasp");
        ms = 400;
        line(&l, win ? "{\"event\":\"done\",\"kind\":\"windows\",\"name\":\"Windows 11\",\"version\":\"25H2\",\"arch\":\"x64\",\"label\":\"WIN11_25H2\",\"size\":6100000000,\"file_size\":6100000000,\"pack\":\"none\",\"uefi\":false,\"bios\":false,\"secure\":false,\"hybrid\":false,\"needs_split\":true,\"persist\":null,\"sum\":null,\"reasons\":[],"
               "\"by_files\":{\"uefi\":true,\"bios\":false,\"secure\":true,\"reasons\":[]},"
               "\"editions\":[{\"index\":1,\"name\":\"Windows 11 Home\",\"size\":18200000000},{\"index\":6,\"name\":\"Windows 11 Pro\",\"size\":18500000000},{\"index\":4,\"name\":\"Windows 11 Education\",\"size\":18400000000}]}"
             : pi ? "{\"event\":\"done\",\"kind\":\"pi\",\"name\":\"Raspberry Pi OS\",\"version\":\"\",\"arch\":\"arm64\",\"label\":\"bootfs\",\"size\":5800000000,\"uefi\":false,\"bios\":false,\"secure\":false,\"hybrid\":true,\"needs_split\":false,\"persist\":null,\"sum\":null}"
             : "{\"event\":\"done\",\"kind\":\"linux\",\"name\":\"Ubuntu\",\"version\":\"26.04\",\"arch\":\"x64\",\"label\":\"Ubuntu 26.04\",\"size\":6200000000,\"uefi\":true,\"bios\":true,\"secure\":true,\"hybrid\":true,\"needs_split\":false,\"persist\":\"casper\","
               "\"by_files\":{\"uefi\":true,\"bios\":false,\"secure\":true,\"reasons\":[]},"
               "\"sum\":\"9f2c41d8e07b6a35c1d4f8e2b7a09c6d5e3f1a2b4c6d8e0f1a3b5c7d9e1f2a4b\"}");
    }
    else if (!strcmp(op, "start_entries")) {
        if (disks_sample_has("bios")) line(&l, "{\"event\":\"done\",\"uefi\":false,\"timeout\":null}");
        else {
            line(&l, "{\"event\":\"row\",\"number\":0,\"name\":\"Windows Boot Manager\",\"active\":true,\"order\":0,\"next\":false,\"current\":true,\"partition\":\"00000001-0000-4000-8000-000000000001\",\"file\":\"\\\\EFI\\\\Microsoft\\\\Boot\\\\bootmgfw.efi\",\"readable\":true}");
            line(&l, "{\"event\":\"row\",\"number\":4,\"name\":\"ubuntu\",\"active\":true,\"order\":1,\"next\":true,\"current\":false,\"partition\":\"5a7a0001-0000-4000-8000-0000000000ff\",\"file\":\"\\\\EFI\\\\ubuntu\\\\shimx64.efi\",\"readable\":true}");
            line(&l, "{\"event\":\"row\",\"number\":2,\"name\":\"UEFI: Network\",\"active\":false,\"order\":2,\"next\":false,\"current\":false,\"partition\":null,\"file\":null,\"readable\":true}");
            line(&l, "{\"event\":\"row\",\"number\":9,\"name\":\"\",\"active\":false,\"order\":null,\"next\":false,\"current\":false,\"partition\":null,\"file\":null,\"readable\":false}");
            line(&l, "{\"event\":\"done\",\"uefi\":true,\"timeout\":1}");
        }
    }
    else if (!strcmp(op, "rescue_report")) {
        static const struct { const char *path; unsigned size, missing; } f[] = { { "/Photos/2019/IMG_2204.JPG", 6200000, 65536 }, { "/Photos/2019/IMG_2207.JPG", 5900000, 4096 }, { "/Video/Goa trip.mp4", 2100000000, 12582912 },
            { "/Documents/Taxes 2021.pdf", 812000, 812000 }, { "/Music/Mixtape.flac", 48000000, 131072 } };
        for (int i = 0; i < (int)(sizeof f / sizeof *f); i++) line(&l, "{\"event\":\"row\",\"area\":\"file\",\"part\":1,\"kind\":\"file\",\"path\":\"%s\",\"size\":%u,\"missing\":%u,\"at\":0}", f[i].path, f[i].size, f[i].missing);
        line(&l, "{\"event\":\"done\",\"files\":5,\"missing\":13594560,\"unread\":16777216,\"fs\":[\"ntfs\"],\"listed\":5}");
    }
    else if (!strcmp(op, "rescue")) {
        for (int i = 0; i < (disks_sample_has("slow") ? 3000 : 150); i++) {
            char m[601];
            int at = disks_sample_has("slow") ? 372 : i * 4;
            for (int k = 0; k < 600; k++) m[k] = k >= at ? '?' : (k > 118 && k < 124) || k == 251 || k == 252 || (k > 305 && k < 309) ? (k & 1 ? '-' : '/') : k == 180 || k == 181 ? '*' : '+';
            m[600] = 0;
            line(&l, "{\"event\":\"row\",\"area\":\"map\",\"cells\":\"%s\"}", m);
            line(&l, "{\"event\":\"progress\",\"phase\":\"copy\",\"pass\":1,\"tier\":1,\"done\":%llu,\"total\":4000787030016,\"rescued\":%llu,\"rate\":%u,\"left_ms\":21400000,\"bad\":4194304,\"failed\":29360128,\"untried\":1,\"errors\":214}",
                 (unsigned long long)at * 6667978383ull, (unsigned long long)at * 6667978383ull, 71000000 + rnd() % 3000000);
        }
        line(&l, "{\"event\":\"done\",\"ended\":\"complete\",\"size\":4000787030016,\"rescued\":4000770252800,\"bad\":16777216,\"failed\":0,\"untried\":0,\"errors\":514,\"seconds\":61204}");
        ms = 16;
    } else if (!strcmp(op, "find_partitions")) {
        line(&l, "{\"event\":\"row\",\"id\":1,\"start\":1048576,\"length\":1200000000000,\"fs\":\"ntfs\",\"label\":\"Family\",\"score\":94,\"why\":[],\"overlaps\":[]}");
        line(&l, "{\"event\":\"row\",\"id\":2,\"start\":1200001048576,\"length\":800000000000,\"fs\":\"exfat\",\"label\":\"\",\"score\":61,\"why\":[],\"overlaps\":[]}");
        line(&l, "{\"event\":\"done\",\"count\":2}");
        ms = 300;
    } else if (!strcmp(op, "find_files")) {
        static const char *const f[][3] = { { "Pictures/2024 Norway", "IMG_%04d.JPG", "complete" }, { "Pictures/2024 Norway", "IMG_%04d.CR3", "complete" }, { "Documents/House", "Invoice %d.pdf", "complete" }, { "Videos", "MVI_%04d.MP4", "partly" }, { "", "f%06d.docx", "unknown" }, { "Music/Live", "Track %d.flac", "gone" } };
        for (int i = 0; i < 200; i++) {
            char all[3000] = "";
            size_t n = 0;
            for (int k = 0; k < 8; k++) {
                const char *const *y = f[(i * 7 + k * 5) % 6];
                char name[60];
                snprintf(name, sizeof name, y[1], (i * 8 + k) * 37 % 9000 + 10);
                n += (size_t)snprintf(all + n, sizeof all - n, "%s{\"id\":\"%d\",\"path\":\"%s\",\"name\":\"%s\",\"size\":%u,\"modified\":%llu,\"state\":\"%s\",\"lost\":%s}", k ? "," : "", i * 8 + k, y[0], name, 90000 + rnd() % 24000000,
                                      1719800000000ull + (unsigned long long)rnd() * 60000 % 40000000000ull, y[2], y[0][0] ? "false" : "true");
            }
            line(&l, "{\"event\":\"row\",\"files\":[%s]}", all);
            line(&l, "{\"event\":\"progress\",\"phase\":\"files\",\"done\":%d,\"total\":200,\"rate\":0,\"left_ms\":90000}", i + 1);
        }
        line(&l, "{\"event\":\"done\",\"count\":1600,\"trim\":%s}", d && d->bus != DISK_BUS_USB ? "true" : "false");
        ms = disks_sample_has("slow") ? 60 : 4;
    } else if (!strcmp(op, "peek")) {           /* a small picture (BMP), or some text */
        static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        enum { W = 48, H = 32, N = 54 + W * H * 3 };
        static unsigned char b[N + 2];
        static char t[N * 4 / 3 + 8];
        int n = N, k = 0;
        memset(b, 0, sizeof b);
        b[0] = 'B'; b[1] = 'M'; b[2] = N & 255; b[3] = N >> 8; b[10] = 54; b[14] = 40; b[18] = W; b[22] = H; b[26] = 1; b[28] = 24;
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
            unsigned char *px = b + 54 + (y * W + x) * 3;
            bool sky = y > 11 + (x > 14 && x < 34 ? 9 - (x > 24 ? x - 24 : 24 - x) : 0);
            px[0] = (unsigned char)(sky ? 150 + y * 3 : 60); px[1] = (unsigned char)(sky ? 120 + y * 2 : 80 + y * 3); px[2] = (unsigned char)(sky ? 90 + y : 40 + x);
        }
        for (int i = 0; i < n; i += 3) { unsigned v = (unsigned)b[i] << 16 | (unsigned)b[i + 1] << 8 | b[i + 2]; for (int q = 18; q >= 0; q -= 6) t[k++] = b64[v >> q & 63]; }
        t[k] = 0;
        line(&l, "{\"event\":\"done\",\"size\":%d,\"data\":\"%s\"}", n, t);
        ms = 80;
    } else if (!strcmp(op, "recover_files")) {
        for (int i = 1; i <= 100; i++) line(&l, "{\"event\":\"progress\",\"done\":%d,\"total\":100,\"files\":%d,\"file\":\"Pictures/2024 Norway/IMG_%04d.JPG\"}", i * 4000000, i, i);
        line(&l, "{\"event\":\"done\",\"files\":1580,\"bytes\":19100000000,\"bad\":0}");
        ms = 16;
    }
    else if (!strcmp(op, "wipe_plan")) {
        bool more = args && strstr(args, "\"all\"");
        if (!more) line(&l, "{\"event\":\"row\",\"path\":\"D:\\\\Old taxes\\\\Shared.xlsx\",\"problem\":\"hard_link\",\"text\":\"x\"}");
        line(&l, "{\"event\":\"row\",\"path\":\"D:\\\\Old taxes\\\\2019\\\\Receipts.zip\",\"problem\":\"not_in_place\",\"text\":\"x\"}");
        line(&l, "{\"event\":\"done\",\"plan\":\"s1\",\"can_run\":true,\"files\":%d,\"folders\":4,\"links\":0,\"bytes\":182000000,\"delete_only\":0,\"skipped\":%d,\"refused\":0,\"hard_links\":1,\"not_in_place\":1,\"errors\":0}", more ? 213 : 212, more ? 1 : 2);
        ms = 100;
    } else if (!strcmp(op, "wipe_files") || !strcmp(op, "wipe_free")) {
        bool space = !strcmp(op, "wipe_free");
        unsigned long long all = space ? 96700000000ull : 182000000ull;
        for (int i = 1; i <= 100; i++) line(&l, "{\"event\":\"progress\",\"phase\":\"%s\",\"done\":%llu,\"total\":%llu,\"rate\":%u,\"left_ms\":%d,\"file\":\"%s\"}", space ? "fill" : "wipe", all / 100 * (unsigned)i, all, 410000000 + rnd() % 9000000, (100 - i) * 4000, space ? "" : "D:\\\\Old taxes\\\\2021\\\\Letter.pdf");
        if (space) line(&l, "{\"event\":\"done\",\"result\":\"complete\",\"written\":96690000000,\"removed\":true}");
        else line(&l, "{\"event\":\"done\",\"result\":\"not_complete\",\"files\":212,\"folders\":2,\"skipped\":2,\"folders_left\":2,\"errors\":0,\"written\":182000000}");
        ms = disks_sample_has("slow") ? 200 : 16;
    }
    else if (!strcmp(op, "write_plan")) {
        ms = 60;
        const char *what = args ? args : "";
        if (strstr(what, "\"rescue_menu\"")) {          /* ui_disks_bootmenu.c */
            line(&l, "{\"event\":\"done\",\"write\":1,\"can_apply\":true,\"battery\":-1,\"plan\":{\"op\":\"rescue_menu\",\"checks\":["
                     "{\"id\":\"secureboot\",\"status\":\"warn\",\"detail\":\"Some PCs start only from their EFI system partition, or refuse other start programs. Then Windows starts as before.\"}]}}");
        } else
        erase_plan = strstr(what, "\"op\":\"erase\"") != NULL;
        if (strstr(what, "\"op\":\"newpc\"")) {        /* ui_disks_newpc.c */
            line(&l, "{\"event\":\"done\",\"write\":1,\"can_apply\":true,\"battery\":-1,\"plan\":{\"op\":\"newpc\",\"checks\":[],\"changes\":[\"ControlSet001: stornvme starts with Windows (it was 3).\",\"ControlSet001: storahci loses the value that stops it on other hardware.\"]}}");
        } else {
        bool layout = strstr(what, "\"op\":\"layout\"") != NULL, fix = strstr(what, "\"undo\"") != NULL;
        if (layout || fix || strstr(what, "\"op\":\"edit\"") || strstr(what, "\"op\":\"serial\"") || strstr(what, "\"op\":\"logical\"") || strstr(what, "\"op\":\"clear\"") || strstr(what, "\"op\":\"format_fat32\"") || strstr(what, "\"op\":\"erase\"") || strstr(what, "\"op\":\"media_") || strstr(what, "\"op\":\"win_usb\"")) {      /* ui_disks_edit.c */
            bool keeps = fix || strstr(what, "\"op\":\"logical\"") || strstr(what, "\"op\":\"edit\"") || strstr(what, "\"op\":\"serial\"");
            line(&l, "{\"event\":\"done\",\"write\":1,\"can_apply\":true,\"battery\":-1,\"plan\":{\"loses_data\":%s,\"min\":0,\"steps\":[],\"parts\":[%s],\"checks\":[{\"id\":\"read_only\",\"status\":\"ok\"},{\"id\":\"table\",\"status\":\"ok\"}]}}",
                 keeps ? "false" : "true", layout ? "{\"target\":0,\"from\":0,\"number\":1,\"start\":1048576,\"length\":64019759104,\"min\":0}" : "");
        } else
        line(&l, "{\"event\":\"done\",\"write\":1,\"can_apply\":%s,\"battery\":-1,\"plan\":{\"loses_data\":%s,\"min\":0,\"steps\":[{\"kind\":\"copy\",\"length\":561000000000}],\"parts\":[],\"checks\":[{\"id\":\"same_disk\",\"status\":\"ok\"},{\"id\":\"unique\",\"status\":\"%s\"},"
             "{\"id\":\"read_only\",\"status\":\"ok\"},{\"id\":\"sector\",\"status\":\"ok\"},{\"id\":\"fit\",\"status\":\"ok\"}%s]}}", disks_sample_has("fail") ? "false" : "true", args && strstr(args, "\"compare\"") ? "false" : "true",
             disks_sample_has("fail") ? "fail" : "ok", args && !strstr(args, "new_ids") && strstr(args, "\"clone\"") ? ",{\"id\":\"same_ids\",\"status\":\"warn\"}" : "");
        }
    } else if (!strcmp(op, "write_apply")) {
        for (int i = 0; i < (disks_sample_has("slow") ? 4000 : 120); i++)
            line(&l, "{\"event\":\"progress\",\"phase\":\"%s\",\"done\":%llu,\"total\":561000000000,\"rate\":%u,\"left_ms\":%d}", i > 90 && !disks_sample_has("slow") ? "check" : "copy",
                 disks_sample_has("slow") ? 238000000000ull : (unsigned long long)i * 4600000000ull, 940000000 + rnd() % 9000000, 390000);
        if (disks_sample_has("ioerror")) line(&l, "{\"event\":\"error\",\"code\":\"io\",\"message\":\"write at 238000000000: error 1117\"}");
        else if (erase_plan)
            line(&l, "{\"event\":\"done\",\"seconds\":604,\"result\":{\"result\":\"complete\",\"program\":\"ConquerorDiskWrite 0.1.0\",\"written\":64023257088,\"checked\":true,\"bad\":[],\"targets\":[{\"model\":\"SanDisk Ultra USB 3.0\",\"serial\":\"4C530001230817\",\"size\":64023257088,"
                 "\"method\":\"zeros\",\"passes\":1,\"verify\":\"sample\",\"level\":\"clear\",\"result\":\"complete\",\"bytes_written\":64023257088,\"bytes_read\":2230321152,\"samples\":2000,\"checked\":true,\"bad\":[],\"bad_bytes\":0,\"start\":\"2026-12-24T01:02:03Z\",\"end\":\"2026-12-24T01:12:07Z\"}]}}");
        else line(&l, "{\"event\":\"done\",\"seconds\":604,\"result\":{\"written\":561000000000,\"checked\":true,\"same\":true,\"bad\":[],\"targets\":[{}]}}");
        ms = 16;
    } else if (!strcmp(op, "facts")) {
        line(&l, d->bus == DISK_BUS_USB
             ? "{\"event\":\"done\",\"firmware\":\"1.00\",\"rpm\":null,\"link\":{\"now\":\"USB 480 Mb/s\",\"max\":\"USB 5 Gb/s\",\"slow\":\"This disk can do USB 5 Gb/s. Use a faster port or cable.\"},\"trim\":false,\"native_size\":null,\"dco_size\":null,\"hpa\":null,\"bridge\":\"SAT\"}"
             : "{\"event\":\"done\",\"firmware\":\"4B2QJXD7\",\"rpm\":0,\"link\":{\"now\":\"PCIe 4.0 x4\",\"max\":\"PCIe 4.0 x4\",\"slow\":null},\"trim\":true,\"native_size\":null,\"dco_size\":null,\"hpa\":null,\"bridge\":null}");
    } else if (!strcmp(op, "smart")) {
        static const char *const a[] = {
            "1,\"name\":\"Read errors\",\"value\":100,\"worst\":100,\"limit\":50,\"raw\":0,\"raw_text\":\"0\",\"state\":\"ok\"", "5,\"name\":\"Replaced sectors\",\"value\":99,\"worst\":99,\"limit\":10,\"raw\":3,\"raw_text\":\"3\",\"state\":\"watch\"",
            "9,\"name\":\"Time in use\",\"value\":96,\"worst\":96,\"limit\":0,\"raw\":18452,\"raw_text\":\"18,452 hours\",\"state\":\"ok\"", "12,\"name\":\"Starts\",\"value\":99,\"worst\":99,\"limit\":0,\"raw\":1204,\"raw_text\":\"1,204\",\"state\":\"ok\"",
            "177,\"name\":\"Wear of the flash memory\",\"value\":79,\"worst\":79,\"limit\":0,\"raw\":412,\"raw_text\":\"412\",\"state\":\"ok\"", "194,\"name\":\"Temperature\",\"value\":62,\"worst\":45,\"limit\":0,\"raw\":38,\"raw_text\":\"38 C\",\"state\":\"ok\"",
            "197,\"name\":\"Sectors that wait\",\"value\":100,\"worst\":100,\"limit\":0,\"raw\":0,\"raw_text\":\"0\",\"state\":\"ok\"", "199,\"name\":\"Errors of the cable\",\"value\":100,\"worst\":100,\"limit\":0,\"raw\":2,\"raw_text\":\"2\",\"state\":\"watch\"" };
        for (size_t i = 0; i < sizeof a / sizeof *a; i++) line(&l, "{\"event\":\"row\",\"n\":%s}", a[i]);
        line(&l, "{\"event\":\"done\",\"level\":\"watch\",\"detailed\":true,\"celsius\":38,\"wear_percent\":21,\"hours\":18452,\"bad_sectors\":3,\"media_errors\":0,\"unsafe_stops\":41,\"bytes_written\":64000000000000,"
                 "\"bytes_read\":81000000000000,\"starts\":1204,\"cable_errors\":2,\"spare_percent\":100,\"life_left_percent\":79,\"reason\":\"3 bad sectors were replaced.\",\"kind\":\"ata\"}");
    } else if (!strcmp(op, "table")) {
        static const char *const area[] = { "gpt", "gpt_copy" };
        for (int k = 0; k < 2; k++) {
            unsigned long long at = k ? d->size - 512 : 512;
            line(&l, "{\"event\":\"row\",\"area\":\"%s\",\"name\":\"Signature\",\"value\":\"EFI PART\",\"offset\":%llu,\"length\":8}", area[k], at);
            line(&l, "{\"event\":\"row\",\"area\":\"%s\",\"name\":\"Checksum of the header\",\"value\":\"0x8f21c4aa, correct\",\"offset\":%llu,\"length\":4}", area[k], at + 16);
            line(&l, "{\"event\":\"row\",\"area\":\"%s\",\"name\":\"First usable sector\",\"value\":\"34\",\"offset\":%llu,\"length\":8}", area[k], at + 40);
            line(&l, "{\"event\":\"row\",\"area\":\"%s\",\"name\":\"Disk ID\",\"value\":\"%s\",\"offset\":%llu,\"length\":16}", area[k], d->guid, at + 56);
        }
        for (int i = 0; i < d->n_parts; i++)
            line(&l, "{\"event\":\"row\",\"area\":\"entry\",\"n\":%d,\"type\":\"ebd0a0a2-b9e5-4433-87c0-68b6b72699c7\",\"type_name\":\"Basic data\",\"guid\":\"%s\",\"first\":%llu,\"last\":%llu,\"flags\":\"0x0000000000000000\",\"name\":\"%s\"}", d->parts[i].number, d->parts[i].guid,
                 (unsigned long long)(d->parts[i].start / 512), (unsigned long long)((d->parts[i].start + d->parts[i].length) / 512 - 1), d->parts[i].label);
        line(&l, "{\"event\":\"done\",\"style\":\"gpt\",\"main\":\"ok\",\"copy\":\"ok\",\"differences\":[],\"saved\":\"{}\"}");
    } else if (!strcmp(op, "boot")) {
        static const char *const f[][2] = { { "OEM name", "NTFS" }, { "Bytes in a sector", "512" }, { "Sectors in a cluster", "8" }, { "First cluster of the MFT", "786432" }, { "Serial number", "8C2A-11F0-7731-0A4E" } };
        for (int i = 0; i < 5; i++) line(&l, "{\"event\":\"row\",\"area\":\"boot\",\"name\":\"%s\",\"value\":\"%s\",\"offset\":%llu,\"length\":8}", f[i][0], f[i][1], (unsigned long long)((p ? p->start : 0) + 3 + (unsigned)i * 11));
        line(&l, "{\"event\":\"done\",\"fs\":\"ntfs\",\"main\":\"ok\",\"copy\":\"same\"}");
    } else if (!strcmp(op, "sectors")) {
        char h[8200];
        static const unsigned char head[] = { 0xEB, 0x52, 0x90, 'N', 'T', 'F', 'S', ' ', ' ', ' ', ' ', 0, 2, 8, 0, 0, 0, 0, 0, 0, 0, 0xF8, 0, 0, 0x3F, 0, 0xFF, 0 };
        for (int i = 0; i < 4096; i++) snprintf(h + i * 2, 3, "%02x", i < (int)sizeof head ? head[i] : i < 200 ? rnd() & 255 : i == 510 ? 0x55 : i == 511 ? 0xAA : 0);
        line(&l, "{\"event\":\"done\",\"offset\":0,\"hex\":\"%s\"}", h);
    } else if (!strcmp(op, "map")) sample_map(&l);
    else if (!strcmp(op, "scan")) { ms = 40; sample_scan(&l, d, args); }
    else if (!strcmp(op, "who")) {
        line(&l, "{\"event\":\"row\",\"offset\":298337652736,\"length\":4096,\"what\":\"file\",\"path\":\"/Photos/2019/Summer/IMG_2210.CR2\",\"size\":28400120}");
        line(&l, "{\"event\":\"row\",\"offset\":298338701312,\"length\":8192,\"what\":\"file\",\"path\":\"/Backups/laptop-2023.zip\",\"size\":91400120000}");
        line(&l, "{\"event\":\"row\",\"offset\":298339749888,\"length\":16384,\"what\":\"free\",\"path\":null,\"size\":null}");
        line(&l, "{\"event\":\"done\",\"count\":3}");
    } else if (!strcmp(op, "file")) {
        line(&l, "{\"event\":\"row\",\"at\":0,\"offset\":298337652736,\"length\":20971520}");
        line(&l, "{\"event\":\"row\",\"at\":20971520,\"offset\":401337652736,\"length\":7428600}");
        line(&l, "{\"event\":\"done\",\"size\":28400120,\"pieces\":2}");
    } else if (!strcmp(op, "care") && args && strstr(args, "bitlocker")) {
        ms = 40;
        bool made = strstr(args, "prepare") || strstr(args, "\"key\""), windows = p && p->system, on = p && p->encrypted;
        const char *state = strstr(args, "unlock") ? "on" : p && p->locked ? "locked" : strstr(args, "\"encrypt\"") ? "encrypting" : strstr(args, "decrypt") ? "decrypting" : on ? "on" : "off";
        if (disks_sample_has("ioerror")) line(&l, "{\"event\":\"error\",\"code\":\"password\",\"message\":\"The unlock failed (0x80310027).\"}");
        else line(&l, "{\"event\":\"done\",\"state\":\"%s\",\"percent\":37,\"stands\":false,\"protects\":%s,\"restart\":false,\"drive\":\"%s\",\"tpm\":%s,\"password\":%s,\"keys\":[%s%s%s]}", state, on && !strstr(args, "pause") ? "true" : "false",
                  windows ? "windows" : "fixed", windows ? "true" : "false", on && !windows ? "true" : "false", on || made ? "{\"id\":\"{6B1F0A2C-93D4-4E57-8A10-2F6C5D3B7E91}\"" : "",
                  made ? ",\"key\":\"104281-337546-092873-518639-440220-271964-385077-611292\"" : "", on || made ? "}" : "");
    } else if (!strcmp(op, "pool")) sample_pool(&l, args ? args : "");
    else if (!strcmp(op, "iscsi")) sample_net(&l, args ? args : "");
    else if (!strcmp(op, "care")) {
        ms = 40;
        bool defrag = args && strstr(args, "\"do\":\"defrag\""), keeps = args && strstr(args, "\"do\":\"keeps\""), cache = args && strstr(args, "\"do\":\"cache\"");
        for (int i = 0; i < (disks_sample_has("slow") ? 4000 : 10); i++) line(&l, "{\"event\":\"progress\",\"phase\":\"care\",\"done\":%d,\"total\":%d}", defrag ? 42 : 0, defrag ? 100 : 0);
        if (disks_sample_has("ioerror")) line(&l, "{\"event\":\"error\",\"code\":\"locked\",\"message\":\"The volume is in use.\"}");
        else if (keeps) line(&l, "{\"event\":\"done\",\"used\":8400000000,\"most\":20000000000}");
        else if (cache) line(&l, "{\"event\":\"done\",\"on\":%s}", strstr(args, "\"on\":false") ? "false" : "true");
        else line(&l, "{\"event\":\"done\",\"apm\":%d,\"aam\":%d}", args && strstr(args, "\"apm\":1}") ? 1 : 128, args && strstr(args, "\"aam\":128") ? 128 : 254);
    } else if (!strcmp(op, "users")) {
        line(&l, "{\"event\":\"row\",\"name\":\"Code.exe\",\"files\":12,\"watchers\":0,\"mount\":\"D:\"}");
        line(&l, "{\"event\":\"row\",\"name\":\"Everything.exe\",\"files\":0,\"watchers\":1,\"mount\":\"D:\"}");
        line(&l, "{\"event\":\"done\",\"count\":2}");
    } else if (!strcmp(op, "identify")) {
        for (int i = 0; i < d->n_parts; i++) line(&l, "{\"event\":\"row\",\"part\":%d,\"start\":%llu,\"kind\":\"fs\",\"text\":\"%s\"}", d->parts[i].number, (unsigned long long)d->parts[i].start, d->parts[i].encrypted ? "BitLocker" : d->parts[i].fs[0] ? d->parts[i].fs : "Nothing that is known");
        line(&l, "{\"event\":\"done\",\"count\":%d}", d->n_parts);
    } else if (!strcmp(op, "events")) {
        line(&l, "{\"event\":\"row\",\"time\":1787000000,\"level\":\"warning\",\"source\":\"disk\",\"code\":153,\"text\":\"The IO operation at logical block address 0x22b8c0 was retried.\"}");
        line(&l, "{\"event\":\"row\",\"time\":1786800000,\"level\":\"info\",\"source\":\"Ntfs\",\"code\":98,\"text\":\"Volume D: is healthy. No action is needed.\"}");
        line(&l, "{\"event\":\"done\",\"count\":2}");
    } else if (!strcmp(op, "selftest")) {
        line(&l, "{\"event\":\"row\",\"kind\":\"short\",\"result\":\"No errors\",\"ok\":true,\"hours\":18102,\"offset\":null}");
        line(&l, "{\"event\":\"row\",\"kind\":\"long\",\"result\":\"A read failed\",\"ok\":false,\"hours\":12011,\"offset\":298337652736}");
        line(&l, "{\"event\":\"done\",\"running\":%s,\"percent_done\":%s,\"minutes\":2}", disks_sample_has("slow") ? "true" : "false", disks_sample_has("slow") ? "40" : "null");
    } else if (!strcmp(op, "check")) {
        line(&l, "{\"event\":\"row\",\"text\":\"The type of the file system is NTFS.\"}");
        line(&l, "{\"event\":\"row\",\"text\":\"Windows has scanned the file system and found no problems.\"}");
        line(&l, "{\"event\":\"done\",\"result\":\"ok\",\"exit_code\":0}");
    } else if (!strcmp(op, "media_check")) {
        line(&l, "{\"event\":\"done\",\"uefi\":true,\"bios\":false,\"secure\":true,\"reasons\":[\"The start file is EFI/BOOT/BOOTX64.EFI.\",\"The disk has a GPT, so old PCs don't start from it.\"]}");
    } else if (!strcmp(op, "speed_file")) {
        ms = 300;
        line(&l, "{\"event\":\"row\",\"kind\":\"write\",\"rate\":2910000000,\"iops\":2775,\"us_avg\":360.2}");
        line(&l, "{\"event\":\"row\",\"kind\":\"read\",\"rate\":3480000000,\"iops\":3318,\"us_avg\":301.4}");
        line(&l, "{\"event\":\"row\",\"kind\":\"random_write\",\"rate\":212000000,\"iops\":51757,\"us_avg\":19.3}");
        line(&l, "{\"event\":\"row\",\"kind\":\"random_read\",\"rate\":68000000,\"iops\":16601,\"us_avg\":60.2}");
        line(&l, "{\"event\":\"done\",\"file_removed\":true,\"written\":1342177280}");
    } else if (!strcmp(op, "speed")) {
        bool curve = args && strstr(args, "curve"), resp = args && strstr(args, "response"), seq = args && strstr(args, "sequential"), deep = args && strstr(args, "\"depth\":32");
        ms = curve ? 20 : 300;
        for (int i = 0; curve && i < 128; i++) line(&l, "{\"event\":\"row\",\"offset\":%llu,\"rate\":%d}", (unsigned long long)(d->size / 128 * (unsigned)i), 262000000 - i * i * 7900 - (int)(rnd() % 9000000));
        line(&l, "{\"event\":\"done\",\"rate\":%s,\"iops\":%s,\"us_avg\":%s,\"us_50\":71.0,\"us_95\":104.0,\"us_99\":190.5,\"us_max\":4120.0,\"slowest\":[%s]}", curve ? "214000000" : seq ? "3520000000" : deep ? "1480000000" : "61000000",
             seq ? "3357" : deep ? "361328" : "14892", seq ? "2280.0" : deep ? "88.4" : "67.1", resp ? "{\"offset\":41234432,\"us\":4120.0},{\"offset\":9912344576,\"us\":2210.0},{\"offset\":712344576,\"us\":1420.0}" : "");
    } else line(&l, "{\"event\":\"error\",\"code\":\"unsupported\",\"message\":\"\"}");
    DiskRead *r = disk_read_canned((const char *const *)l.v, l.n, ms, wake);
    for (int i = 0; i < l.n; i++) free(l.v[i]);
    free(l.v);
    return r;
}

DiskHealthPoint *disks_sample_points(int *n) {
    enum { DAYS = 200 };
    DiskHealthPoint *p = calloc(DAYS + 1, sizeof *p);      /* and room for the read of now */
    *n = p ? DAYS : 0;
    for (int i = 0; p && i < DAYS; i++) {
        p[i] = (DiskHealthPoint){ .time = db_now() - (int64_t)(DAYS - i) * 86400000, .level = i > 160 ? DISK_HEALTH_WATCH : DISK_HEALTH_GOOD, .celsius = 34 + (int)(rnd() % 5) + (i % 31 > 24 ? 7 : 0), .wear_percent = 16 + i * 5 / DAYS,
                                  .life_left_percent = 84 - i * 5 / DAYS, .hours = 18452 - (DAYS - i) * 9, .starts = 1204 - (DAYS - i), .bad_sectors = i > 160 ? 3 : i > 120 ? 1 : 0, .media_errors = 0, .cable_errors = i > 90 ? 2 : 0,
                                  .unsafe_stops = 41, .bytes_written = 64000000000000 - (int64_t)(DAYS - i) * 88000000000, .bytes_read = -1 };
    }
    return p;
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
    if (p) { p->system = true; p->encrypted = true; snprintf(p->crypt, sizeof p->crypt, PLAT_SEPC == '/' ? "LUKS" : "BitLocker"); }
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

    if (disks_sample_has("mac")) {          /* drives that Windows can't open: a disk of a Mac and one of Linux */
        d = &l->disks[l->count++];
        disk(d, l->count - 1, "Samsung T7", "S6XANS0T4", 1000204886016ull, DISK_BUS_USB, DISK_GPT);
        d->removable = true;
        p = part(d, DISK_PART_DATA, 900 * GB, "Mac backup", "", "", 0);
        if (p) snprintf(p->type, sizeof p->type, "7c3457ef-0000-11aa-aa11-00306543ecac");
        d = &l->disks[l->count++];
        disk(d, l->count - 1, "Crucial MX500", "2147E5EC", 500107862016ull, DISK_BUS_SATA, DISK_GPT);
        p = part(d, DISK_PART_DATA, 460 * GB, "", "", "", 0);
        if (p) snprintf(p->type, sizeof p->type, "0fc63daf-8483-4772-8e79-3d69d8477de4");
    }
    if (disks_sample_has("dynamic")) {      /* a dynamic disk of Windows, offline */
        d = &l->disks[l->count++];
        disk(d, l->count - 1, "Seagate Barracuda", "ZA4X91KD", 2000398934016ull, DISK_BUS_SATA, DISK_OTHER);
        d->offline = true;
        d->health.level = DISK_HEALTH_GOOD;
        p = part(d, DISK_PART_OTHER, 1800 * GB, "", "", "", 0);
        if (p) snprintf(p->type, sizeof p->type, "0x42");
    }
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
    for (int i = 0; disks_sample_has("locked") && i < l->count; i++)
        for (int k = 0; k < l->disks[i].n_parts; k++) if (!strcmp(l->disks[i].parts[k].mount, "F:")) { DiskPartInfo *q = &l->disks[i].parts[k]; q->locked = q->encrypted = true; q->has_space = false; snprintf(q->crypt, sizeof q->crypt, PLAT_SEPC == '/' ? "LUKS" : "BitLocker"); snprintf(q->fs, sizeof q->fs, "%s", q->crypt); q->label[0] = 0; }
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

static bool large(void) { return J.op == DISK_OP_ALLOCATE || J.op == DISK_OP_CLONE || J.op == DISK_OP_BACKUP || J.op == DISK_OP_RESTORE || J.op == DISK_OP_RESUME || (J.op > DISK_OP_RESUME && J.op != DISK_OP_REPAIR && J.op != DISK_OP_CONVERT); }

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
    if (J.op == DISK_OP_SPLIT) { add_step(v, "shrink", J.p.number, J.p.length, J.p.length - 100 * GB, 0); add_step(v, "create", 0, 0, 0, 100 * GB); add_step(v, "files", 0, 0, 0, 82 * GB); }
    if (J.op == DISK_OP_MERGE) { add_step(v, "files", J.from.number, 0, 0, 96 * GB); add_step(v, "delete", J.from.number, 0, 0, 0); add_step(v, "extend", J.p.number, J.p.length, J.p.length + J.from.length, 0); }
    if (J.op == DISK_OP_CLUSTER || J.op == DISK_OP_CONVERT_FS) { add_step(v, "stage", J.p.number, 0, 0, 0); add_step(v, "format", J.p.number, 0, 0, 0); add_step(v, "restore", J.p.number, 0, 0, 0); }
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
