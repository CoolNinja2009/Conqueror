/* ui_disks_tools.c: the page Tools of the Disks view, and the sheet of a tool (docs/plans/m24-disk-suite.md, stage 1).
 *
 * All tools only read, except the speed test with files, which writes one temporary file. A tool is one row of tools[]: its read, what it
 * needs and its words. The sheet asks for the rights first (when there is no session with rights), then for the choices of the tool,
 * then it shows the answer. The answer is a DiskDoc, so each tool can copy and save it. */
#include "ui_disks_int.h"

#include <ctype.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "db.h"
#include "disk_found.h"
#include "disks_release.h"
#include "ui_commands.h"
#include "ui_disks_sample.h"
#include "ui_storage_draw.h"
#include "util.h"
#include "words.h"
#include "plat/plat_file.h"
#include "plat/plat_paths.h"
#include "plat/plat_proc.h"
#include "plat/plat_ui.h"

#define alpha(...) dk_alpha(__VA_ARGS__)
#define text(...) dk_text(__VA_ARGS__)
#define para(...) dk_para(__VA_ARGS__)
#define label(...) dk_label(__VA_ARGS__)
#define chip(...) dk_chip(__VA_ARGS__)
#define join(...) dk_join(__VA_ARGS__)

#define ROW_H 26.0f
#define CELLS 4096
#define KIB 1024ull
#define MIB (1024ull * KIB)

typedef enum Need { NEED_NONE, NEED_DISK, NEED_PART, NEED_DRIVE } Need;      /* DRIVE: a partition that the user can open */
typedef enum Rights { RIGHTS_NO, RIGHTS_TRY, RIGHTS_YES } Rights;           /* TRY: first without rights, and then the disk decides */
typedef enum Group { G_LOOK, G_TEST, G_REPORT, G_COUNT } Group;
typedef struct Tool {
    int cmd;
    const char *op;            /* the read; NULL: the tool has its own steps */
    Group group;
    uint32_t glyph;
    const char *name, *line;   /* the tile */
    Need need;
    Rights rights;
    bool auto_start;           /* there is nothing to choose */
} Tool;

static const Tool tools[] = {
    { UC_DISKS_FACTS, "facts", G_LOOK, IC_INFO, "Facts", "Model, connection, sectors", NEED_DISK, RIGHTS_NO, true },
    { UC_DISKS_TABLE, "table", G_LOOK, 0xE8FD, "Partition table", "Its fields, and its copy", NEED_DISK, RIGHTS_YES, true },
    { UC_DISKS_BOOT, "boot", G_LOOK, 0xE8FD, "Boot sector", "The start of a partition", NEED_PART, RIGHTS_YES, true },
    { UC_DISKS_SECTORS, "sectors", G_LOOK, 0xE943, "Sector viewer", "The bytes of the disk", NEED_DISK, RIGHTS_YES, true },
    { UC_DISKS_FILES, "fs_list", G_LOOK, IC_FOLDER, "Files", "Also from Linux and Mac drives", NEED_PART, RIGHTS_YES, true },
    { UC_DISKS_MAP, "map", G_LOOK, 0xE80A, "Map", "Where the files are", NEED_PART, RIGHTS_YES, true },
    { UC_DISKS_SECTOR, "who", G_LOOK, IC_SEARCH, "What is in a sector", "The file that uses it", NEED_DISK, RIGHTS_YES, false },
    { UC_DISKS_WHERE, "file", G_LOOK, IC_SEARCH, "Where is a file", "The sectors of a file", NEED_NONE, RIGHTS_NO, false },
    { UC_DISKS_POOLS, "identify", G_LOOK, IC_TILES, "Pools and encryption", "RAID, LVM, BitLocker", NEED_DISK, RIGHTS_YES, true },
    { UC_DISKS_PROGRAMS, "users", G_LOOK, 0xE71D, "Programs", "What uses this disk", NEED_DISK, RIGHTS_YES, true },
    { UC_DISKS_LARGEST, NULL, G_LOOK, IC_TILES, "Largest files", "Opens Tree", NEED_DRIVE, RIGHTS_NO, true },
    { UC_DISKS_CLEAN, NULL, G_LOOK, 0xEA99, "Clean", "Files that you can remove", NEED_DRIVE, RIGHTS_NO, true },
    { UC_DISKS_SCAN, "scan", G_TEST, 0xE9D9, "Surface scan", "Slow and bad blocks", NEED_DISK, RIGHTS_YES, false },
    { UC_DISKS_SPEED, NULL, G_TEST, 0xEC4A, "Speed test", "How fast it reads and writes", NEED_DISK, RIGHTS_NO, false },
    { UC_DISKS_SELFTEST, "selftest", G_TEST, 0xE9D9, "Self-test", "The disk tests itself", NEED_DISK, RIGHTS_TRY, true },
    { UC_DISKS_VALUES, "smart", G_TEST, 0xEB51, "All health values", "Each value with its limit", NEED_DISK, RIGHTS_TRY, true },
    { UC_DISKS_CHECK, "check", G_TEST, IC_CHECK, "Check the file system", "Looks for errors, changes nothing", NEED_PART, RIGHTS_YES, false },
    { UC_DISKS_STARTS, "media_check", G_TEST, IC_PLAY, "Start check", "Can a PC start from this disk?", NEED_DISK, RIGHTS_YES, true },
    { UC_DISKS_EVENTS, "events", G_TEST, IC_HISTORY, "System events", "What the system log says", NEED_DISK, RIGHTS_NO, true },
    { UC_DISKS_REPORT, NULL, G_REPORT, 0xE8A5, "Report", "All disks as text, HTML or JSON", NEED_NONE, RIGHTS_NO, true },
    { UC_DISKS_HISTORY, NULL, G_REPORT, IC_HISTORY, "Changes of the partitions", "What changed, and when", NEED_DISK, RIGHTS_NO, true },
    { UC_DISKS_LOG, NULL, G_REPORT, IC_HISTORY, "Disk jobs", "What Conqueror changed, step by step", NEED_NONE, RIGHTS_NO, true },
};

/* ---- a map of cells --------------------------------------------------------------------------------------------------- */

typedef struct Grid {
    uint8_t kind[CELLS], level[CELLS];      /* kind: index in the colours of the caller; level 0 to 255: how strong it is */
    float ms[CELLS];                        /* scan: the slowest block of the cell */
    int n;
    uint32_t rev, drawn;
    BareImage img;
    int w, h, cols, side;                   /* pixels. h: the height that was given */
    BareColor ink[8];
    double at;
} Grid;

typedef struct SpeedRow { char name[48], kind[16]; uint32_t block, depth; uint64_t rate, iops; double us_avg, us_99; bool done; } SpeedRow;
typedef struct Range { uint64_t offset, length; } Range;

static struct {
    bool open;
    const Tool *tool;
    DiskInfo *disk;            /* NULL: a tool for all disks */
    int part;                  /* index in disk->parts, -1: the full disk */
    DiskRead *read;
    DiskReadInfo info;
    char *saved;               /* the partition table as a file, from the read */
    JsonNode *prev;            /* the last row, for the headings */
    char op[16];
    bool up;                   /* the Enter key that opened the sheet is up again */
    bool ask, started, ended, admin;     /* ask: the rights must come first. ended: an answer or an error is there */
    char error[400], detail[300];
    DiskDoc sum, rows, doc;    /* doc: all, for the sheet */
    double began;
    int format;
    /* the choices */
    int mode, where;           /* scan: how, and what. speed: the test */
    char from[32], to[32], sector[32];
    char file[ADDR_MAX * 3];
    /* sectors */
    uint64_t at;
    uint8_t bytes[4096];
    int n_bytes;
    /* scan and map */
    Grid grid;
    uint64_t base, length, block;
    Range *bad;
    int n_bad, cap_bad;
    /* speed and the report: the steps */
    int step;
    SpeedRow speed[8];
    int n_speed;
    float curve[256];
    uint64_t curve_at[256];
    int n_curve;
    SgCanvas canvas;
    /* a self-test */
    bool testing, asked_stop;
    int percent;
    int n_plain;               /* events of normal work that the list leaves out */
    double next;
    DiskHist *hist;
    float body_h;
} T;

static const DiskPartInfo *part_now(void) { return T.disk && T.part >= 0 && T.part < T.disk->n_parts ? &T.disk->parts[T.part] : NULL; }
static uint32_t sector_size(void) { return T.disk && T.disk->sector ? T.disk->sector : 512; }

bool dk_tool_open(void) { return T.open; }

static void read_end(void) {
    disk_read_free(T.read);
    json_free(T.prev);
    T.read = NULL;
    T.prev = NULL;
}
static void answer_clear(void) {
    read_end();
    doc_clear(&T.sum);
    doc_clear(&T.rows);
    doc_clear(&T.doc);
    dk_doc_forget();
    T.error[0] = T.detail[0] = 0;
    T.ended = false;
    T.n_bytes = 0;
}
void dk_tool_free(void) {
    BareImage img = T.grid.img;
    answer_clear();
    disks_hist_free(T.hist);
    if (img) bare_image_free(img);
    sg_free(&T.canvas);
    free(T.bad);
    free(T.saved);
    disk_info_free(T.disk);
    memset(&T, 0, sizeof T);
}

/* ---- words --------------------------------------------------------------------------------------------------------------- */

const char *dk_fail_text(const char *code, const DiskInfo *d) {
    static const struct { const char *code, *text; } t[] = {
        { "busy", "The disk is busy with another job. Try again when it finishes." },
        { "identity", "This isn't the disk that was in the list. Refresh the disks." },
        { "denied", "This disk can only be read with administrator rights." },
        { "cancelled", "Without administrator rights, the disk can't be read directly." },
        { "damaged", "The data on the disk is damaged, so it can't be shown." },
        { "gone", "The disk is gone. Connect it again." },
        { "unsupported", "This disk or its file system doesn't support that." },
        { "engine", "The program that reads disks isn't here. Install Conqueror again." },
        { "check", "There isn't enough free space for the test file." },
        { "io", "The disk couldn't be read." },
    };
    if (d && d->bus == DISK_BUS_USB && !strcmp(code, "unsupported")) return "This disk or its USB adapter doesn't support that.";
    for (int i = 0; i < countof(t); i++) if (!strcmp(t[i].code, code)) return t[i].text;
    return "The read didn't work.";
}

/* ---- the document in a sheet ----------------------------------------------------------------------------------------------- */

static struct { const DiskDoc *doc; int n; float w; float (*cols)[DOC_CELLS]; int cap; } M;   /* the widths of the columns, for each line of COLS */

void dk_doc_forget(void) { M.doc = NULL; }

static void measure(const DiskDoc *d, float w) {
    if (M.doc == d && M.n == d->n && M.w == w) return;
    if (M.cap < d->n) {
        void *v = realloc(M.cols, (size_t)d->n * 2 * sizeof *M.cols);
        if (!v) return;
        M.cols = v;
        M.cap = d->n * 2;
    }
    BareTextStyle st = { .font = app.font, .size = L.font };
    for (int i = 0; i < d->n; i++) {
        if (d->line[i].kind != DOC_COLS) continue;
        float *c = M.cols[i], sum = 0;
        int n = d->line[i].n;
        for (int k = 0; k < n; k++) c[k] = bare_text_width(d->line[i].cell[k], &st) + 22;
        for (int r = i + 1; r < d->n && d->line[r].kind == DOC_ROW && r < i + 200; r++)
            for (int k = 0; k < n && k < d->line[r].n; k++) { float x = bare_text_width(d->line[r].cell[k], &st) + 22 + (!k && d->line[r].tone >= DOC_WATCH ? 18 : 0); if (x > c[k]) c[k] = x; }
        for (int k = 0; k < n; k++) { if (c[k] > 420) c[k] = 420; sum += c[k]; }
        if (sum > w) {   /* the wide columns give the space */
            for (int pass = 0; pass < 24 && sum > w; pass++) {
                int big = 0;
                for (int k = 1; k < n; k++) if (c[k] > c[big]) big = k;
                float cut = sum - w < c[big] * 0.2f ? sum - w : c[big] * 0.2f;
                c[big] -= cut;
                sum -= cut;
            }
        } else c[n - 1] += w - sum;
    }
    M.doc = d;
    M.n = d->n;
    M.w = w;
}

static BareColor tone_ink(DocTone t) {
    return t == DOC_BAD ? L.danger : t == DOC_FAINT ? L.muted : L.text;
}
static float line_h(const DocLine *l) { return l->kind == DOC_HEAD ? 40.0f : l->kind == DOC_COLS ? 28.0f : ROW_H; }

void dk_doc(const DiskDoc *d, const char *id, float w, float top, float h) {
    float y = 0, skip = 0;
    const float *cols = NULL;
    if (w < 60) return;
    measure(d, w);
    if (M.doc != d) return;
    for (int i = 0; i < d->n; i++) {
        const DocLine *l = &d->line[i];
        float lh = line_h(l);
        if (l->kind == DOC_COLS) cols = M.cols[i];
        bool out = h > 0 && (y + lh < top - 500 || y > top + h + 500);
        y += lh;
        if (out) { skip += lh; continue; }
        if (skip > 0) { bare_box(.width = 1, .height = skip); skip = 0; }
        if (l->kind == DOC_HEAD) {
            bare_row(.width = BARE_GROW, .height = 40, .pad = { 14, 0, 0, 0 }, .align = BARE_CENTER, .a11y = { .role = BARE_ROLE_GROUP, .label = l->cell[0] }) text(l->cell[0], L.font + 1, L.text, true);
        } else if (l->kind == DOC_NOTE) {
            bare_row(.width = BARE_GROW, .min_height = ROW_H, .gap = 9, .pad = { 4, 0, 4, 0 }) {
                if (l->tone == DOC_WATCH || l->tone == DOC_BAD) ui_icon(IC_WARN, 13, l->tone == DOC_BAD ? L.danger : L.warn);
                bare_row(.width = BARE_GROW) para(l->cell[0], tone_ink(l->tone));
            }
        } else if (l->kind == DOC_FACT) {
            bare_row(.width = BARE_GROW, .height = ROW_H, .gap = 10, .align = BARE_CENTER, .a11y = { .role = BARE_ROLE_GROUP, .label = l->cell[0], .value = l->cell[1] }) {
                bare_row(.width = w < 420 ? w * 0.42f : 190.0f, .clip = true) text(l->cell[0], L.font, L.muted, false);
                if (l->tone == DOC_WATCH || l->tone == DOC_BAD) ui_icon(IC_WARN, 12, l->tone == DOC_BAD ? L.danger : L.warn);
                bare_row(.width = BARE_GROW, .clip = true) text(l->cell[1], L.font, tone_ink(l->tone), false);
            }
        } else if (cols) {
            bool head = l->kind == DOC_COLS;
            bare_row(.id = BARE_IDI(id, (uint32_t)i), .width = BARE_GROW, .height = lh, .align = BARE_CENTER, .radius = head ? 0 : 4.0f, .hover = { .color = head ? BARE_CLEAR : L.hover },
                     .a11y = { .role = head ? BARE_ROLE_HEADER : BARE_ROLE_ROW, .label = l->n ? l->cell[l->n > 1] : "" }) {
                for (int k = 0; k < l->n; k++)
                    bare_row(.width = cols[k], .pad = { 0, 12, 0, 0 }, .gap = 6, .align = BARE_CENTER, .clip = true) {
                        if (!k && (l->tone == DOC_WATCH || l->tone == DOC_BAD)) ui_icon(IC_WARN, 11, l->tone == DOC_BAD ? L.danger : L.warn);
                        text(l->cell[k], head ? 12.0f : L.font, head ? L.muted : tone_ink(l->tone), false);
                    }
            }
            if (head) y += 1, bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
        }
    }
    if (skip > 0) bare_box(.width = 1, .height = skip);
}

/* The document in a scroll box that takes the space of the sheet. */
static void doc_box(const DiskDoc *d, float most) {
    float all = 0;
    for (int i = 0; i < d->n; i++) all += line_h(&d->line[i]) + (d->line[i].kind == DOC_NOTE && strlen(d->line[i].cell[0]) > 90 ? 18.0f : 0);
    bare_column(.id = BARE_ID("dt_doc"), .width = BARE_GROW, .height = all < most ? BARE_FIT : most, .scroll = BARE_SCROLL_Y) {
        BareState s = bare_this();
        dk_doc(d, "dt_row", s.rect.w - (all > most ? 12 : 0), s.scroll.y, s.rect.h > 0 ? s.rect.h : most);
    }
}

static void doc_make(void) {   /* the summary first */
    doc_clear(&T.doc);
    doc_add(&T.doc, &T.sum);
    doc_add(&T.doc, &T.rows);
    dk_doc_forget();
}

/* ---- save and copy ------------------------------------------------------------------------------------------------------------ */

static void now_text(char *out, int cap) { fmt_time(out, cap, ((uint64_t)db_now() + 11644473600000ull) * 10000ull); }

static bool save_text(const char *data, const char *name, const char *ext, const char *not_on) {
    static wchar_t dir[ADDR_MAX], file[ADDR_MAX];
    char clean[200], leaf[260];
    if (!shell_pick_folder(NULL, dir, ADDR_MAX)) return false;
    if (not_on && disk_same_drive(not_on, dir)) { app_toast("Choose a folder on another drive."); return false; }
    snprintf(clean, sizeof clean, "%.150s", name);
    size_t cut = strlen(clean);
    while (cut && ((uint8_t)clean[cut - 1] & 0xC0) == 0x80) cut--;      /* no half of a character at the end */
    if (cut && strlen(name) > 150 && (uint8_t)clean[cut - 1] >= 0xC0) clean[cut - 1] = 0;
    for (char *c = clean; *c; c++) if (strchr("\\/:*?\"<>|", *c) || (uint8_t)*c < 32) *c = '_';
    PlatFile *f = NULL;
    for (int i = 1; !f && i < 100; i++) {        /* never over a file that exists */
        wchar_t w[300];
        if (i == 1) snprintf(leaf, sizeof leaf, "%s%s", clean, ext); else snprintf(leaf, sizeof leaf, "%s (%d)%s", clean, i, ext);
        w_from_u8(w, countof(w), leaf, -1);
        if (!path_join(file, ADDR_MAX, dir, w)) break;
        f = plat_file_open(file, PLAT_OPEN_WRITE | PLAT_CREATE_NEW);
    }
    bool ok = f && plat_file_write_all(f, data, (uint32_t)strlen(data));
    if (f) plat_file_close(f);
    if (ok) app_toast("Saved %s", leaf); else app_toast("Couldn't save the file. Check the permissions and free space.");
    return ok;
}

bool dk_save_doc(const DiskDoc *d, const char *title, DocFormat f) { return dk_save_doc_away(d, title, f, NULL); }
bool dk_save_doc_away(const DiskDoc *d, const char *title, DocFormat f, const char *not_on) {
    char when[96];
    now_text(when, sizeof when);
    char *t = doc_export(d, title, when, f);
    bool ok = t && save_text(t, title, f == DOC_HTML ? ".html" : f == DOC_JSON ? ".json" : ".txt", not_on);
    if (!t) app_toast("Couldn't make the report. Close some apps, then try again.");
    if (t) plat_secure_zero(t, strlen(t));                   /* a recovery key */
    free(t);
    return ok;
}

static void title_text(char *out, size_t cap) {
    char n[400] = "";
    if (part_now() && T.tool->need >= NEED_PART) disk_part_title(part_now(), n, sizeof n);
    else if (T.disk) disk_title(T.disk, n, sizeof n);
    if (n[0]) snprintf(out, cap, "%s" DOT "%s", T.tool->name, n); else snprintf(out, cap, "%s", T.tool->cmd == UC_DISKS_REPORT ? "Report of all disks" : T.tool->name);
}

/* ---- the reads ------------------------------------------------------------------------------------------------------------------- */

static void json_text(char *out, size_t cap, const char *s) {   /* a JSON string with its marks */
    size_t n = 0;
    if (cap < 3) { if (cap) out[0] = 0; return; }
    out[n++] = '"';
    for (; *s && n + 8 < cap; s++) {
        if (*s == '"' || *s == '\\') { out[n++] = '\\'; out[n++] = *s; }
        else if ((unsigned char)*s < 32) n += (size_t)snprintf(out + n, cap - n, "\\u%04x", (unsigned)(unsigned char)*s);
        else out[n++] = *s;
    }
    out[n++] = '"';
    out[n] = 0;
}

static void begin(const char *op, const char *args, bool admin) {
    read_end();
    snprintf(T.op, sizeof T.op, "%s", op);
    T.error[0] = T.detail[0] = 0;
    T.ended = false;
    T.started = true;
    T.admin = admin;
    T.began = bare_time();
    memset(&T.info, 0, sizeof T.info);
    T.read = dk_read(op, T.disk, strcmp(op, "facts") && strcmp(op, "smart") && strcmp(op, "selftest") && strcmp(op, "table") && strcmp(op, "identify") && strcmp(op, "sectors") && strcmp(op, "media_check")
                     && strcmp(op, "speed_file") && strcmp(op, "file") && !(!strcmp(op, "scan") && T.where != 1) && !(!strcmp(op, "speed") && T.where != 1) ? part_now() : NULL, args, admin);
    if (!T.read) { T.ended = true; snprintf(T.error, sizeof T.error, "%s", "There isn't enough memory. Close some apps, then try again."); }
}

static void grid_reset(int n) {
    memset(T.grid.kind, 0, sizeof T.grid.kind);
    memset(T.grid.level, 255, sizeof T.grid.level);
    for (int i = 0; i < CELLS; i++) T.grid.ms[i] = 0;
    T.grid.n = n;
    T.grid.rev++;
}

static void sectors_read(void) {
    char a[80];
    uint32_t s = sector_size();
    uint64_t end = T.disk->size / s * s, len = sizeof T.bytes;
    if (T.at >= end) T.at = end > len ? end - len : 0;
    T.at -= T.at % s;
    if (len > end - T.at) len = end - T.at;
    snprintf(a, sizeof a, "{\"offset\":%" PRIu64 ",\"length\":%" PRIu64 "}", T.at, len);
    begin("sectors", a, true);
}

/* "12.5" GB or a number with a unit. False: not a number. */
static bool size_of(const char *s, uint64_t *out) {
    char *end;
    double v = strtod(s, &end);
    if (end == s || v < 0 || v > 1e9) return false;
    while (*end == ' ') end++;
    double k = 1e9;
    if ((*end | 32) == 't') k = 1e12;
    else if ((*end | 32) == 'm') k = 1e6;
    else if (*end && (*end | 32) != 'g') return false;
    *out = (uint64_t)(v * k);
    return true;
}
static bool number_of(const char *s, uint64_t *out) {   /* a sector: 2048, 2,048 or 0x800 */
    char b[40];
    int n = 0;
    for (; *s && n < 38; s++) if (*s != ',' && *s != ' ') b[n++] = *s;
    b[n] = 0;
    char *end;
    if (!n || b[0] == '-') return false;
    *out = strtoull(b, &end, b[0] == '0' && (b[1] | 32) == 'x' ? 16 : 10);
    return !*end;
}

static void scan_start(void) {
    char a[200];
    const DiskPartInfo *p = part_now();
    uint32_t s = sector_size();
    T.base = 0;
    T.length = T.disk->size;
    if (T.where == 1 && p) { T.base = p->start; T.length = p->length; }
    if (T.where == 2) {
        uint64_t f, t;
        if (!size_of(T.from, &f) || !size_of(T.to, &t) || f >= t || f >= T.disk->size) { snprintf(T.error, sizeof T.error, "Enter two places in GB, the smaller one first."); return; }
        if (t > T.disk->size) t = T.disk->size;
        T.base = f - f % s;
        T.length = t - T.base;
        T.length -= T.length % s;
    }
    T.block = MIB;
    while (T.block > 65536 && T.length / T.block < 2048) T.block /= 2;
    T.n_bad = 0;
    int n = (int)(T.length / T.block < CELLS ? T.length / T.block : CELLS);
    grid_reset(n < 1 ? 1 : n);
    doc_clear(&T.sum);
    doc_clear(&T.rows);
    doc_clear(&T.doc);
    static const char *const modes[] = { "read", "verify", "butterfly" };
    if (T.where == 1) snprintf(a, sizeof a, "{\"mode\":\"%s\",\"block\":%" PRIu64 "}", modes[T.mode], T.block);
    else snprintf(a, sizeof a, "{\"mode\":\"%s\",\"block\":%" PRIu64 ",\"offset\":%" PRIu64 ",\"length\":%" PRIu64 "}", modes[T.mode], T.block, T.base, T.length);
    begin("scan", a, true);
}

static void who_start(void) {
    static char a[24000];
    if (T.n_bad) {
        size_t n = (size_t)snprintf(a, sizeof a, "{\"ranges\":[");
        for (int i = 0; i < T.n_bad && i < 256; i++) n += (size_t)snprintf(a + n, sizeof a - n, "%s{\"offset\":%" PRIu64 ",\"length\":%" PRIu64 "}", i ? "," : "", T.bad[i].offset, T.bad[i].length);
        snprintf(a + n, sizeof a - n, "]}");
    } else {
        uint64_t s;
        if (!number_of(T.sector, &s) || s >= T.disk->size / sector_size()) { snprintf(T.error, sizeof T.error, "Enter the number of a sector on this disk."); return; }
        snprintf(a, sizeof a, "{\"ranges\":[{\"offset\":%" PRIu64 ",\"length\":%u}]}", s * sector_size(), sector_size());
    }
    answer_clear();
    T.part = -1;
    if (T.n_bad > 256) doc_note(&T.sum, DOC_FAINT, "The list has the first 256 of %d bad places.", T.n_bad);
    begin("who", a, true);
}

static void file_start(void) {
    static char a[ADDR_MAX * 6 + 32], path[ADDR_MAX * 6];
    if (!T.file[0]) return;
    json_text(path, sizeof path, T.file);
    snprintf(a, sizeof a, "{\"path\":%s}", path);
    answer_clear();
    begin("file", a, false);
}

/* ---- the speed test: one read after the other ------------------------------------------------------------------------------------ */

typedef struct SpeedStep { const char *name, *kind; uint32_t block, depth, seconds; } SpeedStep;
static const SpeedStep quick[] = {
    { "One large file", "sequential", 1048576, 8, 5 },
    { "Small reads, one at a time", "random", 4096, 1, 4 },
    { "Small reads, 32 at a time", "random", 4096, 32, 4 },
    { "Response time", "response", 4096, 1, 4 },
};
enum { SPEED_QUICK = 0, SPEED_CURVE, SPEED_FILES };

static void speed_step(void) {
    char a[200];
    const SpeedStep *q = &quick[T.step];
    snprintf(a, sizeof a, "{\"kind\":\"%s\",\"seconds\":%u,\"block\":%u,\"depth\":%u}", q->kind, q->seconds, q->block, q->depth);
    begin("speed", a, true);
}
static bool speed_folder(char *out, size_t cap) {   /* where the test file goes */
    const DiskPartInfo *p = part_now();
    if (!p || !p->mount[0]) return false;
    if (p->system) {
        wchar_t w[ADDR_MAX];
        if (!plat_temp_dir(w, ADDR_MAX)) return false;
        u8_from_w(out, (int)cap, w, -1);
        return true;
    }
    size_t n = strlen(p->mount);
    snprintf(out, cap, "%s%s", p->mount, n && plat_is_sep((wchar_t)p->mount[n - 1]) ? "" : PLAT_SEPS);
    return true;
}
static void speed_start(void) {
    answer_clear();
    T.step = T.n_speed = T.n_curve = 0;
    memset(T.speed, 0, sizeof T.speed);
    if (T.mode == SPEED_QUICK) {
        for (int i = 0; i < countof(quick); i++) {
            SpeedRow *r = &T.speed[T.n_speed++];
            snprintf(r->name, sizeof r->name, "%s", quick[i].name);
            snprintf(r->kind, sizeof r->kind, "%s", quick[i].kind);
            r->block = quick[i].block;
            r->depth = quick[i].depth;
        }
        speed_step();
    } else if (T.mode == SPEED_CURVE) begin("speed", "{\"kind\":\"curve\",\"points\":128,\"block\":1048576}", true);
    else {
        char dir[ADDR_MAX * 3], j[ADDR_MAX * 4], a[ADDR_MAX * 4 + 80];
        static const struct { const char *name, *kind; uint32_t block; } f[] = {
            { "Write one large file", "write", 1048576 }, { "Read one large file", "read", 1048576 }, { "Write small parts", "random_write", 4096 }, { "Read small parts", "random_read", 4096 } };
        if (!speed_folder(dir, sizeof dir)) { snprintf(T.error, sizeof T.error, "Select a drive that you can open first."); T.ended = true; return; }
        for (int i = 0; i < 4; i++) {
            SpeedRow *r = &T.speed[T.n_speed++];
            snprintf(r->name, sizeof r->name, "%s", f[i].name);
            snprintf(r->kind, sizeof r->kind, "%s", f[i].kind);
            r->block = f[i].block;
            r->depth = 1;
        }
        json_text(j, sizeof j, dir);
        snprintf(a, sizeof a, "{\"folder\":%s,\"size\":1073741824,\"seconds\":5}", j);
        begin("speed_file", a, false);
    }
}
static void speed_keep(const SpeedRow *r) {
    DiskSpeedPoint p = { .block = r->block, .depth = r->depth, .rate = r->rate, .iops = r->iops, .us_avg = (uint32_t)r->us_avg, .us_99 = (uint32_t)r->us_99 };
    snprintf(p.kind, sizeof p.kind, "%s", r->kind);
    if (!dk_sample()) disks_hist_speed(T.disk, &p);
}
static const char *speed_kind(const char *k, uint32_t depth) {
    for (int i = 0; i < countof(quick); i++) if (!strcmp(quick[i].kind, k) && quick[i].depth == depth) return quick[i].name;
    return !strcmp(k, "write") ? "Write one large file" : !strcmp(k, "read") ? "Read one large file" : !strcmp(k, "random_write") ? "Write small parts" : !strcmp(k, "random_read") ? "Read small parts" : "Full disk";
}
static void earlier_results(void) {   /* all disks, so two disks can be compared */
    const DiskHistData *h = T.hist ? disks_hist_take(T.hist) : NULL;
    if (!h) return;
    if (h->n_speed) {
        doc_head(&T.rows, "Earlier results");
        doc_cols(&T.rows, 6, "Time", "Disk", "Test", "Speed", "Each second", "Average time");
        for (int i = 0; i < h->n_speed && i < 100; i++) {
            const DiskSpeedPoint *p = &h->speed[i];
            char when[96], rate[40], size[32], n[32], us[32];
            fmt_time(when, sizeof when, ((uint64_t)p->time + 11644473600000ull) * 10000ull);
            disk_size_text(p->rate, size, sizeof size);
            snprintf(rate, sizeof rate, "%s/s", size);
            disk_number_text(n, sizeof n, p->iops);
            snprintf(us, sizeof us, "%.2f ms", p->us_avg / 1000.0);
            doc_row(&T.rows, DOC_PLAIN, 6, when, p->model, speed_kind(p->kind, p->depth), rate, p->iops ? n : "", p->us_avg ? us : "");
        }
        doc_make();
    }
    disks_hist_free(T.hist);
    T.hist = NULL;
}

/* ---- the report of all disks, and the history ------------------------------------------------------------------------------------- */

static void report_disk(void) {   /* the facts of disk T.step of the list, then its health */
    const DiskList *l = dk_list();
    disk_info_free(T.disk);
    T.disk = NULL;
    if (!l || T.step / 2 >= l->count) {
        read_end();
        T.ended = true;
        doc_make();
        return;
    }
    T.disk = disk_info_copy(&l->disks[T.step / 2]);
    if (!T.disk) { T.ended = true; return; }
    if (T.step % 2 == 0) {
        char n[200];
        disk_title(T.disk, n, sizeof n);
        doc_head(&T.rows, "%s", n);
        doc_disk(&T.rows, T.disk);
        begin("facts", NULL, dk_rights());
    } else begin("smart", NULL, dk_rights());
}
static void report_next(bool good) {
    if (T.step % 2 == 0) { if (good) doc_answer_end(&T.rows, "facts", T.disk, disk_read_result(T.read)); }
    else {
        if (good) doc_answer_end(&T.rows, "smart", T.disk, disk_read_result(T.read)); else doc_health(&T.rows, &T.disk->health);
        doc_parts(&T.rows, T.disk);
    }
    T.step++;
    report_disk();
}

static void change_text(char *out, size_t cap, const DiskLayoutChange *c) {
    char a[32], b[32];
    disk_size_text(c->old_length, a, sizeof a);
    disk_size_text(c->new_length, b, sizeof b);
    switch (c->kind) {
    case DISK_LAYOUT_ADDED: snprintf(out, cap, "Partition %d is new: %s%s%s", c->number, b, c->new_fs[0] ? ", " : "", c->new_fs); break;
    case DISK_LAYOUT_REMOVED: snprintf(out, cap, "Partition %d is gone: %s%s%s", c->number, a, c->old_label[0] ? ", " : "", c->old_label); break;
    case DISK_LAYOUT_MOVED: snprintf(out, cap, "Partition %d is at another place", c->number); break;
    case DISK_LAYOUT_LARGER: snprintf(out, cap, "Partition %d is larger: %s, before %s", c->number, b, a); break;
    case DISK_LAYOUT_SMALLER: snprintf(out, cap, "Partition %d is smaller: %s, before %s", c->number, b, a); break;
    case DISK_LAYOUT_RENAMED: snprintf(out, cap, "Partition %d has a new name: %s, before %s", c->number, c->new_label[0] ? c->new_label : "none", c->old_label[0] ? c->old_label : "none"); break;
    case DISK_LAYOUT_OTHER_FS: snprintf(out, cap, "Partition %d has a new file system: %s, before %s", c->number, c->new_fs[0] ? c->new_fs : "none", c->old_fs[0] ? c->old_fs : "none"); break;
    case DISK_LAYOUT_OTHER_TYPE: snprintf(out, cap, "Partition %d has another type", c->number); break;
    default: snprintf(out, cap, "The disk has a new partition table"); break;
    }
}
static void history_take(void) {
    const DiskHistData *h = T.hist ? disks_hist_take(T.hist) : NULL;
    if (!h) return;
    doc_parts(&T.sum, T.disk);
    if (h->n_layouts > 1) doc_cols(&T.rows, 2, "Seen", "What changed");
    for (int i = 0; i + 1 < h->n_layouts; i++) {
        DiskLayoutChange c[64];
        char when[96], t[400];
        int n = disks_layout_diff(h->layouts[i + 1].json, h->layouts[i].json, c, countof(c));
        fmt_time(when, sizeof when, ((uint64_t)h->layouts[i].time + 11644473600000ull) * 10000ull);
        for (int k = 0; k < n; k++) { change_text(t, sizeof t, &c[k]); doc_row(&T.rows, DOC_PLAIN, 2, k ? "" : when, t); }
    }
    if (h->n_layouts) {
        char when[96];
        fmt_time(when, sizeof when, ((uint64_t)h->layouts[h->n_layouts - 1].time + 11644473600000ull) * 10000ull);
        doc_note(&T.rows, DOC_FAINT, h->n_layouts > 1 ? "Conqueror saw this disk first on %s." : "No changes since %s, when Conqueror saw this disk first.", when);
    } else doc_note(&T.rows, DOC_FAINT, "This disk has no serial number, so Conqueror can't follow its changes.");
    if (h->n_layouts > 1) doc_head(&T.sum, "Changes");
    doc_make();
    T.ended = true;
    disks_hist_free(T.hist);
    T.hist = NULL;
}

/* The log of the disk jobs */
static void log_rows(const DiskHistJob *v, int n) {
    if (!n) doc_note(&T.rows, DOC_FAINT, "No disk jobs yet. Each format, resize, clone or other change of a disk gets a row here.");
    for (int i = 0; i < n; i++) {
        const DiskHistJob *j = &v[i];
        char when[96];
        fmt_time(when, sizeof when, ((uint64_t)j->at + 11644473600000ull) * 10000ull);
        bool done = !strcmp(j->result, "done"), bad = !strcmp(j->result, "failed");
        doc_head(&T.rows, "%s", j->title);
        doc_fact(&T.rows, DOC_PLAIN, "Disk", "%s", j->disk);
        doc_fact(&T.rows, DOC_PLAIN, "Started", "%s", when);
        char *s = j->steps;
        for (int k = 1; s && *s; k++) {
            char *e = strchr(s, '\n'), name[24];
            snprintf(name, sizeof name, "Step %d", k);
            doc_fact(&T.rows, DOC_PLAIN, name, "%.*s", e ? (int)(e - s) : (int)strlen(s), s);
            s = e ? e + 1 : NULL;
        }
        doc_fact(&T.rows, done ? DOC_PLAIN : bad ? DOC_BAD : DOC_WATCH, "Result", "%s", j->ended ? j->detail[0] ? j->detail : done ? "Finished" : bad ? "Failed" : "Stopped" : "Not finished, or Conqueror closed during it");
        if (j->ended > j->at) { int sec = (int)((j->ended - j->at) / 1000); if (sec < 60) doc_fact(&T.rows, DOC_PLAIN, "Time", "%d s", sec); else doc_fact(&T.rows, DOC_PLAIN, "Time", "%d min %d s", sec / 60, sec % 60); }
    }
    doc_make();
    T.ended = true;
}
static void log_take(void) {
    const DiskHistData *h = T.hist ? disks_hist_take(T.hist) : NULL;
    if (!h) return;
    log_rows(h->jobs, h->n_jobs);
    disks_hist_free(T.hist);
    T.hist = NULL;
}

/* ---- rows and ends ------------------------------------------------------------------------------------------------------------------- */

static void bad_add(uint64_t offset, uint64_t length) {
    if (T.n_bad == T.cap_bad) {
        int cap = T.cap_bad ? T.cap_bad * 2 : 64;
        Range *v = cap <= 100000 ? realloc(T.bad, (size_t)cap * sizeof *v) : NULL;
        if (!v) return;
        T.bad = v;
        T.cap_bad = cap;
    }
    T.bad[T.n_bad++] = (Range){ offset, length };
}
enum { SC_NONE = 0, SC_FAST, SC_OK, SC_SLOW, SC_VERY, SC_BAD };
static uint8_t scan_kind(double ms) { return ms < 0 ? SC_BAD : ms < 20 ? SC_FAST : ms < 50 ? SC_OK : ms < 150 ? SC_SLOW : SC_VERY; }

static void scan_row(const JsonNode *o) {
    const JsonNode *ms = json_get(o, "ms"), *bad = json_get(o, "bad");
    if (bad) {
        uint64_t off = (uint64_t)json_get_num(bad, "offset", 0), len = (uint64_t)json_get_num(bad, "length", 0);
        char a[48], b[32];
        if (!T.n_bad) { doc_head(&T.rows, "Bad places"); doc_cols(&T.rows, 2, "Sector", "Size"); }
        bad_add(off, len);
        disk_number_text(a, sizeof a, off / sector_size());
        disk_size_text(len, b, sizeof b);
        if (T.n_bad <= 5000) doc_row(&T.rows, DOC_BAD, 2, a, b);
        return;
    }
    if (!ms) return;
    uint64_t at = (uint64_t)json_get_num(o, "at", 0), block = (uint64_t)json_get_num(o, "block", (double)T.block);
    for (const JsonNode *n = ms->child; n; n = n->next, at++) {
        double v = json_num(n, 0);
        uint64_t c = T.length ? (uint64_t)((double)(at * block) / (double)T.length * T.grid.n) : 0;
        if (c >= (uint64_t)T.grid.n) continue;
        uint8_t k = scan_kind(v);
        if (k > T.grid.kind[c]) T.grid.kind[c] = k;
        if (v < 0) T.grid.ms[c] = -1;
        else if (T.grid.ms[c] >= 0 && v > T.grid.ms[c]) T.grid.ms[c] = (float)v;
    }
    T.grid.rev++;
}
enum { MC_FREE = 0, MC_USED, MC_BROKEN, MC_SYSTEM };
static void map_row(const JsonNode *o) {
    int at = (int)json_get_num(o, "at", 0);
    const JsonNode *u = json_get(o, "used"), *s = json_get(o, "system"), *b = json_get(o, "broken");
    const JsonNode *un = u ? u->child : NULL, *sn = s ? s->child : NULL, *bn = b ? b->child : NULL;
    for (; un && at >= 0 && at < CELLS; at++, un = un->next, sn = sn ? sn->next : NULL, bn = bn ? bn->next : NULL) {
        double used = json_num(un, 0), sys = json_num(sn, 0), br = json_num(bn, 0);
        T.grid.kind[at] = used < 0.5 && sys < 0.5 ? MC_FREE : sys >= 50 ? MC_SYSTEM : br * 2 >= used && br >= 5 ? MC_BROKEN : MC_USED;
        double v = used > sys ? used : sys;
        T.grid.level[at] = (uint8_t)(90 + 165 * (v > 100 ? 100 : v) / 100);
        if (at + 1 > T.grid.n) T.grid.n = at + 1;
    }
    T.grid.rev++;
}

static void on_row(JsonNode *o) {
    if (!strcmp(T.op, "scan")) { scan_row(o); json_free(o); return; }
    if (!strcmp(T.op, "map")) { map_row(o); json_free(o); return; }
    if (T.tool->cmd == UC_DISKS_REPORT) { json_free(o); return; }          /* the values are too long for a report of all disks */
    if (T.tool->cmd == UC_DISKS_SPEED) {
        if (!strcmp(T.op, "speed_file")) {
            const char *k = json_get_str(o, "kind");
            for (int i = 0; k && i < T.n_speed; i++) if (!strcmp(T.speed[i].kind, k)) {
                SpeedRow *r = &T.speed[i];
                r->rate = (uint64_t)json_get_num(o, "rate", 0);
                r->iops = (uint64_t)json_get_num(o, "iops", 0);
                r->us_avg = json_get_num(o, "us_avg", 0);
                r->done = true;
                speed_keep(r);
            }
        } else if (json_get(o, "offset") && T.n_curve < countof(T.curve)) {
            T.curve_at[T.n_curve] = (uint64_t)json_get_num(o, "offset", 0);
            T.curve[T.n_curve++] = (float)json_get_num(o, "rate", 0);
        }
        json_free(o);
        return;
    }
    if (!strcmp(T.op, "events") && !T.mode) {   /* messages of normal work hide the ones that count */
        const char *l = json_get_str(o, "level");
        if (l && !strcmp(l, "info")) { T.n_plain++; json_free(o); return; }
    }
    doc_answer_row(&T.rows, T.op, T.disk, o, T.prev);
    json_free(T.prev);
    T.prev = o;
}

static int hex_of(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : 0; }

static void on_done(const JsonNode *o) {
    if (!strcmp(T.op, "sectors")) {
        const char *h = json_get_str(o, "hex");
        T.n_bytes = 0;
        for (; h && h[0] && h[1] && T.n_bytes < (int)sizeof T.bytes; h += 2) T.bytes[T.n_bytes++] = (uint8_t)(hex_of(h[0]) << 4 | hex_of(h[1]));
        return;
    }
    if (T.tool->cmd == UC_DISKS_SPEED) {
        if (!strcmp(T.op, "speed_file")) {
            const JsonNode *gone = json_get(o, "file_removed");
            if (gone && gone->type == JSON_FALSE) doc_note(&T.sum, DOC_WATCH, "The test file couldn't be removed. Delete it from the drive.");
        } else if (T.mode == SPEED_CURVE) {
            SpeedRow r = { .kind = "curve", .block = 1048576, .depth = 1, .rate = (uint64_t)json_get_num(o, "rate", 0), .us_avg = json_get_num(o, "us_avg", 0) };
            float lo = 0, hi = 0;
            for (int i = 0; i < T.n_curve; i++) { if (!i || T.curve[i] < lo) lo = T.curve[i]; if (T.curve[i] > hi) hi = T.curve[i]; }
            char a[32];
            disk_size_text((uint64_t)hi, a, sizeof a);
            doc_fact(&T.sum, DOC_PLAIN, "Fastest place", "%s/s", a);
            disk_size_text((uint64_t)lo, a, sizeof a);
            doc_fact(&T.sum, DOC_PLAIN, "Slowest place", "%s/s", a);
            disk_size_text(r.rate, a, sizeof a);
            doc_fact(&T.sum, DOC_PLAIN, "Average", "%s/s", a);
            speed_keep(&r);
        } else {
            SpeedRow *r = &T.speed[T.step];
            r->rate = (uint64_t)json_get_num(o, "rate", 0);
            r->iops = (uint64_t)json_get_num(o, "iops", 0);
            r->us_avg = json_get_num(o, "us_avg", 0);
            r->us_99 = json_get_num(o, "us_99", 0);
            r->done = true;
            speed_keep(r);
            if (!strcmp(r->kind, "response")) { doc_head(&T.sum, "Response time"); doc_answer_end(&T.sum, "speed", T.disk, o); }
        }
        return;
    }
    if (!strcmp(T.op, "facts")) {
        doc_disk(&T.sum, T.disk);
        doc_answer_end(&T.sum, T.op, T.disk, o);
        if (part_now()) { char n[400]; disk_part_title(part_now(), n, sizeof n); doc_head(&T.sum, "%s", n[0] ? n : "Partition"); doc_part(&T.sum, T.disk, part_now()); }
        return;
    }
    if (!strcmp(T.op, "selftest")) {
        const JsonNode *r = json_get(o, "running");
        T.testing = r && r->type == JSON_TRUE;
        T.percent = (int)json_get_num(o, "percent_done", -1);
        T.next = bare_time() + 5;
        if (!T.rows.n) doc_note(&T.rows, DOC_FAINT, "The disk has no results yet.");
        return;
    }
    if (!strcmp(T.op, "events") && !T.mode) {
        if (!T.rows.n) doc_note(&T.sum, DOC_GOOD, "No warnings in the last 90 days.");
        if (T.n_plain) doc_note(&T.sum, DOC_FAINT, T.n_plain == 1 ? "%d message of normal work isn't in the list." : "%d messages of normal work aren't in the list.", T.n_plain);
        return;
    }
    if (!strcmp(T.op, "map")) T.length = (uint64_t)json_get_num(o, "clusters", 0) * (uint64_t)json_get_num(o, "cluster", 0);
    if (!strcmp(T.op, "smart")) {
        DiskHealthPoint p = { 0 };
        if (disk_point_of(o, &p)) dk_watch_health(T.disk, &p);
    }
    if (!strcmp(T.op, "identify")) for (int i = 0; i < T.disk->n_parts; i++) {
        const DiskPartInfo *p = &T.disk->parts[i];
        if (disk_pool_name(p)[0]) doc_fact(&T.sum, DOC_PLAIN, p->encrypted ? "Encrypted" : "Part of a pool", "Partition %d: %s%s", p->number, disk_pool_name(p), p->locked ? ", locked" : p->encrypted ? ", unlocked" : "");
    }
    if (!strcmp(T.op, "table")) {
        const char *s = json_get_str(o, "saved");
        free(T.saved);
        T.saved = s ? malloc(strlen(s) + 1) : NULL;
        if (T.saved) strcpy(T.saved, s);
    }
    doc_answer_end(&T.sum, T.op, T.disk, o);
}

static void tool_start(void);

void dk_tool_frame(void) {
    if (!T.open) return;
    if (T.hist) { if (T.tool->cmd == UC_DISKS_HISTORY) history_take(); else if (T.tool->cmd == UC_DISKS_LOG) log_take(); else if (T.ended || !T.started) earlier_results(); }
    if (T.testing && !T.read && bare_time() > T.next) begin("selftest", "{\"action\":\"status\"}", T.admin);
    else if (T.testing) bare_wake_in(1.0f);
    if (!T.read) return;
    if (dk_sample()) bare_wake_in(0.05f);
    JsonNode *o;
    int budget = 4000;
    bool some = false;
    if (!strcmp(T.op, "selftest")) {   /* a new status takes the place of the old one, all at once */
        disk_read_info(T.read, &T.info);
        if (T.info.state < DISK_READ_DONE) return;
        doc_clear(&T.rows);
        json_free(T.prev);
        T.prev = NULL;
    }
    while (budget-- > 0 && (o = disk_read_row(T.read)) != NULL) { on_row(o); some = true; }
    disk_read_info(T.read, &T.info);
    if (some && T.info.state < DISK_READ_DONE && T.rows.n && (T.rows.n < 200 || bare_time() - T.grid.at > 0.5)) { T.grid.at = bare_time(); doc_make(); }
    if (budget <= 0) { bare_wake(); return; }
    if (T.info.state < DISK_READ_DONE) return;
    o = disk_read_row(T.read);          /* a row that came between the two calls */
    if (o) { on_row(o); bare_wake(); return; }
    bool good = T.info.state == DISK_READ_DONE;
    if (T.tool->cmd == UC_DISKS_REPORT) { report_next(good); return; }
    if (T.info.state == DISK_READ_FAILED && !T.admin && !strcmp(T.info.code, "denied") && T.tool->rights != RIGHTS_NO) {
        read_end();
        if (dk_rights()) { T.admin = true; tool_start(); return; }
        T.ask = true;
        T.started = false;
        return;
    }
    if (good) on_done(disk_read_result(T.read));
    else if (T.info.state == DISK_READ_FAILED) {
        snprintf(T.error, sizeof T.error, "%s", dk_fail_text(T.info.code, T.disk));
        snprintf(T.detail, sizeof T.detail, "%s", T.info.message);
        T.testing = false;
    }
    if (good && T.tool->cmd == UC_DISKS_SPEED && T.mode == SPEED_QUICK && T.step + 1 < countof(quick)) { T.step++; speed_step(); return; }
    if (T.tool->cmd == UC_DISKS_SPEED && !T.hist && !dk_sample()) T.hist = disks_hist_ask(NULL, app_wake);
    if (T.info.state == DISK_READ_STOPPED) doc_note(&T.sum, DOC_FAINT, "You stopped it before the end.");
    read_end();
    T.ended = true;
    doc_make();
}

/* ---- open and start ------------------------------------------------------------------------------------------------------------------- */

static const Tool *tool_of(int cmd) {
    for (int i = 0; i < countof(tools); i++) if (tools[i].cmd == cmd) return &tools[i];
    return NULL;
}
bool dk_is_tool(int cmd) { return tool_of(cmd) != NULL; }

static bool possible(const Tool *t, char *why, size_t cap) {
    const DiskInfo *d = dk_disk();
    const DiskPartInfo *p = dk_part();
    why[0] = 0;
    if (t->need == NEED_NONE) return true;
    if (!d) snprintf(why, cap, "Select a disk first.");
    else if (d->error) snprintf(why, cap, "Couldn't read this disk (" W_ERR_TEXT ").", W_ERR_ARG(d->error));
    else if (t->need >= NEED_PART && !p) snprintf(why, cap, "Select a partition first.");
    else if (t->need >= NEED_PART && p->locked) snprintf(why, cap, "This drive is locked. Unlock it first.");
    else if (t->need == NEED_DRIVE && !p->mount[0]) snprintf(why, cap, "Select a drive that you can open first.");
    return !why[0];
}

static void tool_start(void) {
    bool admin = T.tool->rights == RIGHTS_YES || dk_rights();
    T.ask = false;
    switch (T.tool->cmd) {
    case UC_DISKS_SECTORS: sectors_read(); break;
    case UC_DISKS_MAP: {
        char a[40];
        const DiskPartInfo *p = part_now();
        T.base = p->start;
        T.length = p->length;
        grid_reset(0);
        snprintf(a, sizeof a, "{\"cells\":%d}", CELLS);
        begin("map", a, true);
        break;
    }
    case UC_DISKS_SCAN: scan_start(); break;
    case UC_DISKS_SECTOR: who_start(); break;
    case UC_DISKS_WHERE: file_start(); break;
    case UC_DISKS_SPEED: speed_start(); break;
    case UC_DISKS_SELFTEST: begin("selftest", "{\"action\":\"status\"}", admin); break;
    case UC_DISKS_EVENTS: answer_clear(); T.n_plain = 0; begin("events", "{\"days\":90}", false); break;
    case UC_DISKS_REPORT: answer_clear(); T.started = true; T.step = 0; report_disk(); break;
    case UC_DISKS_HISTORY: {
        char key[DISK_KEY_CAP];
        T.started = true;
        if (dk_sample() || !disk_key(T.disk, key, sizeof key)) {
            doc_parts(&T.sum, T.disk);
            doc_note(&T.sum, DOC_FAINT, "This disk has no serial number, so Conqueror can't follow its changes.");
            doc_make();
            T.ended = true;
        } else T.hist = disks_hist_ask(key, app_wake);
        break;
    }
    case UC_DISKS_LOG:
        T.started = true;
        if (dk_sample()) {
            int64_t now = db_now();
            DiskHistJob j[2] = {
                { now - 7200000, now - 7188000, "Samsung SSD 990 PRO 2TB", "Resize Data (D:)", "Make Data (D:) smaller, to 1.1 TB", "done", "Data (D:) is 1.1 TB now." },
                { now - 90000000, now - 89000000, "SanDisk Ultra", "Format Stick (F:)", "Format Stick (F:) as exFAT", "failed", "The disk was removed during the job." } };
            log_rows(j, 2);
        } else T.hist = disks_hist_ask(NULL, app_wake);
        break;
    case UC_DISKS_TABLE: begin("table", "{\"save\":true}", admin); break;
    default: begin(T.tool->op, NULL, admin); break;
    }
}

static void in_new_tab(int cmd, const DiskPartInfo *p) {   /* Tree and Clean take the place of a folder: the Disks view stays in its tab */
    wchar_t w[300];
    int n = w_from_u8(w, 296, p->mount, -1);
    if (n < 1) return;
    if (!plat_is_sep(w[n - 1])) { w[n] = PLAT_SEPC; w[n + 1] = 0; }
    app_new_tab(LOC_DIR, w, true);
    if (cmd == UC_DISKS_CLEAN) ui_clean_open(active_tab(), w); else ui_tools_map(active_tab(), w);
}

static bool open_for(const Tool *t, const DiskInfo *d, const DiskPartInfo *p) {
    dk_tool_free();
    T.tool = t;
    T.part = -1;
    if (t->need != NEED_NONE) {
        T.disk = disk_info_copy(d);
        if (!T.disk) { memset(&T, 0, sizeof T); return false; }
        for (int i = 0; p && i < T.disk->n_parts; i++) if (T.disk->parts[i].start == p->start) T.part = i;
    }
    T.open = true;
    T.percent = -1;
    app_end_edit();
    return true;
}

bool dk_tool_cmd(int cmd, const char *arg) {
    const Tool *t = tool_of(cmd);
    char why[260];
    if (!t) return false;
    if (dk_change_open()) { app_toast("Close the sheet of the disk job first."); return false; }
    if (!possible(t, why, sizeof why)) { app_toast("%s", why); return false; }
    if (cmd == UC_DISKS_LARGEST || cmd == UC_DISKS_CLEAN) { in_new_tab(cmd, dk_part()); return true; }
    if (!open_for(t, dk_disk(), dk_part())) return false;
    if (cmd == UC_DISKS_SECTORS && T.part >= 0) T.at = T.disk->parts[T.part].start;
    if (cmd == UC_DISKS_SCAN) T.where = 0;
    if (cmd == UC_DISKS_SPEED) {
        T.mode = part_now() && part_now()->mount[0] && !dk_rights() ? SPEED_FILES : SPEED_QUICK;
        if (!dk_sample()) T.hist = disks_hist_ask(NULL, app_wake);
    }
    if (arg) { snprintf(T.file, sizeof T.file, "%s", arg); }
    T.ask = t->rights == RIGHTS_YES && !dk_rights();
    if (cmd == UC_DISKS_SECTOR) bare_focus(BARE_ID("dt_sector"));
    if (cmd == UC_DISKS_WHERE) bare_focus(BARE_ID("dt_file"));
    if ((t->auto_start && !T.ask) || arg) tool_start();
    return true;
}

/* The answer as a file or as text: the tiles of a speed test and the bytes of a sector are not in the document of the sheet. */
static void whole_doc(DiskDoc *d) {
    char a[40], b[60];
    if (T.tool->cmd == UC_DISKS_SPEED) {
        for (int i = 0; i < T.n_speed; i++) {
            const SpeedRow *r = &T.speed[i];
            if (!r->done || !strcmp(r->kind, "response")) continue;
            disk_size_text(r->rate, a, sizeof a);
            disk_number_text(b, sizeof b, r->iops);
            doc_fact(d, DOC_PLAIN, r->name, r->block < 65536 ? "%s/s, %s each second" : "%s/s", a, b);
        }
        for (int i = 0; i < T.n_curve; i++) {
            char c[40];
            if (!i) { doc_head(d, "Speed at each place"); doc_cols(d, 2, "Place", "Speed"); }
            disk_size_text(T.curve_at[i], a, sizeof a);
            disk_size_text((uint64_t)T.curve[i], b, sizeof b);
            snprintf(c, sizeof c, "%s/s", b);
            doc_row(d, DOC_PLAIN, 2, a, c);
        }
    }
    doc_add(d, &T.doc);
}
static bool has_answer(void) { return T.ended && !T.error[0] && (T.doc.n || T.n_speed); }

/* ---- the parts of the sheet --------------------------------------------------------------------------------------------------------------- */

static void grid_draw(const BareColor *ink, int inks, float h, const char *name) {
    Grid *g = &T.grid;
    float room = h;
    if (g->img && g->cols) { float k = bare_pixel_scale(); int rows = (g->n + g->cols - 1) / g->cols; if ((float)(rows * g->side) / k < h) h = (float)(rows * g->side) / k; }
    bare_stack(.id = BARE_ID("dt_grid"), .width = BARE_GROW, .height = h, .a11y = { .role = BARE_ROLE_IMAGE, .label = name }) {
        BareState s = bare_this();
        int w = (int)(s.rect.w * bare_pixel_scale()), hh = (int)(room * bare_pixel_scale());
        if (w < 40 || g->n < 1) continue;
        bool ink_new = memcmp(g->ink, ink, (size_t)inks * sizeof *ink) != 0;
        if ((g->rev != g->drawn && (!T.read || bare_time() - g->at > 0.15 || !g->img)) || g->w != w || g->h != hh || ink_new) {
            int side = (int)sqrtf((float)w * (float)hh / (float)g->n);
            if (side > 40) side = 40;
            while (side > 2 && (w / side) * (hh / side) < g->n) side--;
            if (side < 2) side = 2;
            int cols = w / side, gap = side >= 9 ? 2 : side >= 4 ? 1 : 0;
            uint8_t *px = calloc((size_t)w * (size_t)hh, 4);
            if (px) {
                for (int i = 0; i < g->n; i++) {
                    int x0 = i % cols * side, y0 = i / cols * side;
                    BareColor c = ink[g->kind[i] < inks ? g->kind[i] : 0];
                    uint8_t a = (uint8_t)((unsigned)c.a * g->level[i] / 255);
                    for (int y = y0; y < y0 + side - gap && y < hh; y++) for (int x = x0; x < x0 + side - gap && x < w; x++) {
                        uint8_t *p = px + ((size_t)y * (size_t)w + (size_t)x) * 4;
                        p[0] = c.r; p[1] = c.g; p[2] = c.b; p[3] = a;
                    }
                }
                if (g->img && g->w == w && g->h == hh) bare_image_update(g->img, px);
                else { if (g->img) bare_image_free(g->img); g->img = bare_image_from_pixels(w, hh, px); }
                free(px);
            }
            g->w = w;
            g->h = hh;
            g->cols = cols;
            g->side = side;
            g->drawn = g->rev;
            g->at = bare_time();
            memcpy(g->ink, ink, (size_t)inks * sizeof *ink);
        } else if (g->rev != g->drawn) bare_wake_in(0.15f);
        bare_row(.width = BARE_GROW, .height = h, .clip = true) bare_box(.width = BARE_GROW, .height = room, .image = g->img);
        if (s.hovered && g->side) {   /* what is below the mouse */
            BareVec2 m = bare_mouse();
            int c = (int)((m.x - s.rect.x) * bare_pixel_scale()) / g->side, r = (int)((m.y - s.rect.y) * bare_pixel_scale()) / g->side, i = r * g->cols + c;
            if (c >= 0 && c < g->cols && i >= 0 && i < g->n) {
                char t[160], a[32];
                uint64_t at = T.base + (uint64_t)((double)i / g->n * (double)T.length);
                disk_size_text(at, a, sizeof a);
                char k[32];
                disk_number_text(k, sizeof k, at / sector_size());
                snprintf(t, sizeof t, "Sector %s (%s)", k, a);
                if (!strcmp(T.tool->op, "scan")) {
                    if (g->kind[i] == SC_BAD) join(t, sizeof t, "Can't be read");
                    else if (g->kind[i]) { snprintf(a, sizeof a, "%.1f ms", g->ms[i]); join(t, sizeof t, a); }
                    else join(t, sizeof t, "Not read yet");
                }
                bare_row(.position = BARE_ABSOLUTE, .x = m.x - s.rect.x + 14 > s.rect.w - 250 ? m.x - s.rect.x - 250 : m.x - s.rect.x + 14, .y = m.y - s.rect.y > h - 40 ? m.y - s.rect.y - 34 : m.y - s.rect.y + 16,
                         .pad = { 5, 10, 5, 10 }, .radius = L.liquid ? 9.0f : 4.0f, .color = L.bar, .border = 1, .border_color = L.edge, .shadow = L.float_shadow) text(t, 12, L.text, false);
            }
        }
    }
}
static void legend(const BareColor *ink, const char *const *names, int from, int n) {
    bare_row(.width = BARE_GROW, .gap = 16, .align = BARE_CENTER, .clip = true)
        for (int i = from; i < n; i++) bare_row(.gap = 6, .align = BARE_CENTER) {
            bare_box(.width = 10, .height = 10, .radius = 3, .color = ink[i], .border = i ? 0.0f : 1.0f, .border_color = L.hairline);
            label(names[i]);
        }
}

static void scan_inks(BareColor *c) {
    c[SC_NONE] = alpha(L.text, L.dark ? 26 : 20);
    c[SC_FAST] = alpha(L.good, 120);
    c[SC_OK] = L.good;
    c[SC_SLOW] = L.warn;
    c[SC_VERY] = (BareColor){ (uint8_t)((L.warn.r + L.danger.r) / 2), (uint8_t)((L.warn.g + L.danger.g) / 2), (uint8_t)((L.warn.b + L.danger.b) / 2), 255 };
    c[SC_BAD] = L.danger;
}

static void ranges_choice(void) {   /* the full disk, the partition, a range */
    char n[400] = "";
    if (part_now()) disk_part_title(part_now(), n, sizeof n);
    label("What to scan");
    bare_row(.gap = 6, .align = BARE_CENTER) {
        if (chip(BARE_ID("dt_w0"), "Full disk", "Full disk", T.where == 0, true, 0)) T.where = 0;
        if (part_now() && chip(BARE_ID("dt_w1"), n[0] ? n : "Partition", n, T.where == 1, true, 0)) T.where = 1;
        if (chip(BARE_ID("dt_w2"), "A range", "A range", T.where == 2, true, 0)) T.where = 2;
    }
    if (T.where == 2) {
        BareBox b = dk_field_box();
        bare_row(.gap = 8, .align = BARE_CENTER) {
            text("From", L.font, L.text, false);
            bare_input(T.from, sizeof T.from, .id = BARE_ID("dt_from"), .style = &b, .width = 90, .caret = L.accent, .placeholder = "0", .label = "From, in GB");
            text("GB to", L.font, L.text, false);
            bare_input(T.to, sizeof T.to, .id = BARE_ID("dt_to"), .style = &b, .width = 90, .caret = L.accent, .placeholder = "100", .label = "To, in GB");
            text("GB", L.font, L.text, false);
        }
    }
}

static void progress_line(void) {
    char t[200] = "", a[32], b[32];
    float part = T.info.total ? (float)((double)T.info.done / (double)T.info.total) : 0;
    bool bytes = !strcmp(T.op, "scan");
    if (T.info.state == DISK_READ_ASKING) snprintf(t, sizeof t, "Waiting for permission" ELL);
    else if (T.info.total && bytes) {
        disk_size_text(T.info.done, a, sizeof a);
        disk_size_text(T.info.total, b, sizeof b);
        snprintf(t, sizeof t, "%s of %s", a, b);
        if (T.info.rate) {
            disk_size_text(T.info.rate, a, sizeof a);
            snprintf(b, sizeof b, "%s/s", a);
            join(t, sizeof t, b);
            uint64_t s = (T.info.total - T.info.done) / T.info.rate;
            if (s < 90) snprintf(b, sizeof b, "%d s left", (int)s); else if (s < 5400) snprintf(b, sizeof b, "%d min left", (int)((s + 30) / 60)); else snprintf(b, sizeof b, "%.1f hours left", (double)s / 3600);
            join(t, sizeof t, b);
        }
    } else snprintf(t, sizeof t, "%s", T.tool->cmd == UC_DISKS_SPEED ? "Measuring" ELL : "Reading" ELL);
    if (!T.info.total && bare_time() - T.began < 0.35) { bare_wake_in(0.36f); bare_box(.width = 1, .height = 18); return; }   /* a quick answer needs no line */
    bare_column(.width = BARE_GROW, .gap = 7, .a11y = { .role = BARE_ROLE_PROGRESS, .label = t }) {
        text(t, L.font, L.muted, false);
        if (T.info.total) bare_row(.id = BARE_ID("dt_prog"), .width = BARE_GROW, .height = 5, .radius = 3, .color = L.track) {
            float w = bare_this().rect.w * part;
            bare_box(.width = w < 5 ? 5 : w, .height = 5, .radius = 3, .color = L.accent);
        }
    }
}

static void hex_line(char *line, size_t cap, int i) {
    int n = snprintf(line, cap, "%012" PRIX64 "  ", T.at + (uint64_t)i);
    for (int k = 0; k < 16; k++) n += snprintf(line + n, cap - (size_t)n, k == 7 ? "%02X  " : "%02X ", i + k < T.n_bytes ? T.bytes[i + k] : 0);
    line[n++] = ' ';
    for (int k = 0; k < 16; k++) { uint8_t c = i + k < T.n_bytes ? T.bytes[i + k] : 0; line[n++] = c >= 32 && c < 127 ? (char)c : '.'; }
    line[n] = 0;
}

static void hex_body(float most) {
    uint32_t s = sector_size();
    uint64_t last = T.disk->size / s;
    char line[160], t[120];
    BareBox b = dk_field_box();
    bare_row(.width = BARE_GROW, .gap = 6, .align = BARE_CENTER) {
        bool idle = !T.read;
        uint64_t step = sizeof T.bytes;
        if (ui_icon_button(BARE_ID("dt_prev"), IC_BACK, idle && T.at > 0, "Previous sectors").clicked) { T.at = T.at > step ? T.at - step : 0; sectors_read(); }
        if (ui_icon_button(BARE_ID("dt_next"), IC_FORWARD, idle && T.at + step < T.disk->size, "Next sectors").clicked) { T.at += step; sectors_read(); }
        text("Sector", L.font, L.text, false);
        BareState f = bare_input(T.sector, sizeof T.sector, .id = BARE_ID("dt_goto"), .style = &b, .width = 150, .caret = L.accent, .placeholder = "0", .label = "Number of a sector");
        bool go = ui_button(BARE_ID("dt_go"), 0, "Go", idle, false).clicked || (f.submitted && idle);
        if (go) {
            uint64_t v;
            if (number_of(T.sector, &v) && v < last) { T.at = v * s; sectors_read(); }
            else snprintf(T.error, sizeof T.error, "Enter the number of a sector on this disk.");
        }
        if (part_now() && ui_button(BARE_ID("dt_ps"), 0, "Start of the partition", idle, false).clicked) { T.at = part_now()->start; sectors_read(); }
        if (ui_button(BARE_ID("dt_end"), 0, "End of the disk", idle, false).clicked) { T.at = T.disk->size; sectors_read(); }
    }
    char n1[32], n2[32], n3[32];
    disk_number_text(n1, sizeof n1, T.at / s);
    disk_number_text(n2, sizeof n2, (T.at + (T.n_bytes ? (uint64_t)T.n_bytes : 1) - 1) / s);
    disk_number_text(n3, sizeof n3, last);
    snprintf(t, sizeof t, "Sectors %s to %s of %s", n1, n2, n3);
    label(t);
    bare_column(.id = BARE_ID("dt_hex"), .width = BARE_GROW, .height = most, .scroll = BARE_SCROLL_Y, .pad = { 8, 12, 8, 12 }, .radius = L.liquid ? 12.0f : 4.0f, .color = L.field) {
        for (int i = 0; i < T.n_bytes; i += 16) {
            hex_line(line, sizeof line, i);
            bool edge = i && (T.at + (uint64_t)i) % s == 0;
            if (edge) bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
            bare_text(line, .font = BARE_MONO, .size = 12.5f, .color = L.text, .nowrap = true);
        }
    }
}

static void speed_tiles(void) {
    bare_row(.width = BARE_GROW, .gap = 10) for (int i = 0; i < T.n_speed; i++) {
        const SpeedRow *r = &T.speed[i];
        char big[40] = "", small[60] = "", a[32];
        bool resp = !strcmp(r->kind, "response"), many = r->block < 65536 && !resp;
        if (r->done && resp) snprintf(big, sizeof big, "%.2f ms", r->us_avg / 1000);
        else if (r->done) { disk_size_text(r->rate, a, sizeof a); snprintf(big, sizeof big, "%s/s", a); }
        else snprintf(big, sizeof big, "%s", T.read && (T.mode == SPEED_FILES ? !i || r[-1].done : i == T.step) ? ELL : "");
        if (r->done && many) { disk_number_text(a, sizeof a, r->iops); snprintf(small, sizeof small, "%s each second", a); }
        else if (r->done && resp) snprintf(small, sizeof small, "99%% under %.2f ms", r->us_99 / 1000);
        bare_column(.width = BARE_GROW, .pad = { 12, 14, 12, 14 }, .gap = 5, .radius = L.liquid ? 14.0f : 4.0f, .color = L.field, .a11y = { .role = BARE_ROLE_GROUP, .label = r->name, .value = big }) {
            text(r->name, 12, L.muted, false);
            text(big[0] ? big : " ", 19, L.text, true);
            text(small[0] ? small : " ", 12, L.muted, false);
        }
    }
}
static void speed_curve(float h) {
    float hi = 1;
    char a[32], t[40];
    for (int i = 0; i < T.n_curve; i++) if (T.curve[i] > hi) hi = T.curve[i];
    disk_size_text((uint64_t)hi, a, sizeof a);
    snprintf(t, sizeof t, "%s/s", a);
    bare_column(.width = BARE_GROW, .gap = 4) {
        label(t);
        bare_stack(.id = BARE_ID("dt_curve"), .width = BARE_GROW, .height = h, .radius = L.liquid ? 12.0f : 4.0f, .color = L.field, .a11y = { .role = BARE_ROLE_IMAGE, .label = "Speed from the start to the end of the disk" }) {
            BareState s = bare_this();
            if (s.rect.w < 60 || T.n_curve < 1) continue;
            sg_begin(&T.canvas, s.rect.w, h, h);
            float px = 0, py = 0;
            for (int i = 0; i < T.n_curve; i++) {
                float x = (float)((double)T.curve_at[i] / (double)(T.disk->size ? T.disk->size : 1)) * s.rect.w, y = h - 4 - T.curve[i] / hi * (h - 14);
                if (i) { sg_area(&T.canvas, px, py, x, y, h, h, L.accent, 0.05f, 0.35f); sg_line(&T.canvas, px, py, x, y, 2, L.accent, 1, 0, 0); }
                px = x;
                py = y;
            }
            if (T.n_curve == 1) sg_dot(&T.canvas, px, py, 3, L.accent, 1);
            sg_end(&T.canvas, BARE_ID("dt_curve_c"), 0, 0, 1);
        }
        bare_row(.width = BARE_GROW) { label("Start of the disk"); bare_box(.width = BARE_GROW); label("End"); }
    }
}

/* What the tool asks before it starts. True: start. */
static bool choices(void) {
    static const char *const scan_note[] = { "Reads all data of the range, in order.", "The disk checks itself and sends no data, so the cable can't slow it down.",
                                             "Reads from both ends in turn. It moves the heads of a hard disk a lot." };
    static const char *const speed_note[] = { "Reads for about 20 seconds. It writes nothing.", "Reads 128 places from the start to the end. A hard disk is slower at the end.",
                                              "Writes and reads one file of 1 GB on this drive, then removes it." };
    bool go = false;
    BareBox b = dk_field_box();
    switch (T.tool->cmd) {
    case UC_DISKS_SCAN:
        ranges_choice();
        label("How");
        bare_row(.gap = 6) {
            static const char *const m[] = { "Read", "Verify", "Butterfly" };
            for (int i = 0; i < 3; i++) if (chip(BARE_IDI("dt_mode", (uint32_t)i), m[i], m[i], T.mode == i, i != 1 || T.disk->bus != DISK_BUS_NVME, 0)) T.mode = i;
        }
        label(scan_note[T.mode]);
        break;
    case UC_DISKS_SPEED:
        bare_row(.gap = 6) {
            static const char *const m[] = { "Quick test", "Full disk", "With a file" };
            for (int i = 0; i < 3; i++) if (chip(BARE_IDI("dt_mode", (uint32_t)i), m[i], m[i], T.mode == i, i != SPEED_FILES || (part_now() && part_now()->mount[0] && !part_now()->locked), 0)) T.mode = i;
        }
        label(speed_note[T.mode]);
        if (T.mode != SPEED_FILES && !dk_rights()) label(T_ASK_RIGHTS);
        break;
    case UC_DISKS_SECTOR:
        if (T.n_bad) break;
        bare_row(.gap = 8, .align = BARE_CENTER) {
            text("Sector", L.font, L.text, false);
            BareState f = bare_input(T.sector, sizeof T.sector, .id = BARE_ID("dt_sector"), .style = &b, .width = 170, .caret = L.accent, .placeholder = "2048", .label = "Number of a sector");
            go = f.submitted;
        }
        break;
    case UC_DISKS_WHERE:
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            BareState f = bare_input(T.file, sizeof T.file, .id = BARE_ID("dt_file"), .style = &b, .width = BARE_GROW, .caret = L.accent, .placeholder = "Path of a file", .label = "Path of a file");
            go = f.submitted;
            if (ui_button(BARE_ID("dt_pick"), IC_OPEN, "Choose" ELL, true, false).clicked) {
                wchar_t **v = NULL;
                int n = shell_pick_files(NULL, L"Choose a file", &v);
                if (n > 0) { u8_from_w(T.file, sizeof T.file, v[0], -1); go = true; }
                for (int i = 0; i < n; i++) free(v[i]);
                free(v);
            }
        }
        break;
    case UC_DISKS_CHECK:
        para("Reads the file system and changes nothing. You can use the drive meanwhile, and then the check can report small errors that aren't there.", L.text);
        break;
    }
    return go;
}

static const char *start_label(void) {
    switch (T.tool->cmd) {
    case UC_DISKS_SCAN: return "Scan";
    case UC_DISKS_SPEED: return "Measure";
    case UC_DISKS_SECTOR: case UC_DISKS_WHERE: return "Find";
    case UC_DISKS_CHECK: return "Check";
    default: return "Continue";
    }
}

static void answer(float most) {
    const char *op = T.tool->op ? T.tool->op : "";
    if (T.tool->cmd == UC_DISKS_SECTORS) { hex_body(most - 80); return; }
    if (!strcmp(op, "scan") && (T.read || T.ended) && T.grid.n) {
        static const char *const names[] = { "Not read", "Under 20 ms", "20 to 50 ms", "50 to 150 ms", "Slower", "Bad" };
        BareColor ink[6];
        scan_inks(ink);
        grid_draw(ink, 6, most * (T.ended && T.doc.n ? 0.4f : 0.62f), "Map of the scan");
        legend(ink, names, T.ended ? 1 : 0, 6);
        if (T.ended && T.doc.n) doc_box(&T.doc, most * 0.52f);
        else if (T.n_bad) { char t[60]; snprintf(t, sizeof t, T.n_bad == 1 ? "%d bad place" : "%d bad places", T.n_bad); text(t, L.font, L.danger, true); }
        return;
    }
    if (!strcmp(op, "map")) {
        static const char *const names[] = { "Free", "Files", "Files in pieces", "File system" };
        BareColor ink[4] = { alpha(L.text, L.dark ? 26 : 20), L.accent, L.warn, L.hue[4] };
        if (T.grid.n && T.ended && !T.error[0]) {
            grid_draw(ink, 4, most * 0.52f, "Map of the drive");
            legend(ink, names, 0, 4);
            doc_box(&T.doc, most * 0.4f);
        }
        return;
    }
    if (T.tool->cmd == UC_DISKS_SPEED) {
        if (T.n_speed && (T.read || T.ended)) speed_tiles();
        if (T.mode == SPEED_CURVE && T.n_curve) speed_curve(most * 0.4f);
        if (!T.read && T.doc.n) doc_box(&T.doc, most * 0.5f);
        return;
    }
    if (T.tool->cmd == UC_DISKS_SELFTEST && T.testing) {
        char t[80];
        if (T.percent >= 0) snprintf(t, sizeof t, "A self-test is running" DOT "%d%%", T.percent); else snprintf(t, sizeof t, "A self-test is running");
        bare_row(.gap = 9, .align = BARE_CENTER) { ui_icon(IC_REFRESH, 14, L.accent); text(t, L.font, L.text, true); }
        label("You can use the disk and close this sheet. The disk goes on by itself.");
    }
    if (T.doc.n) doc_box(&T.doc, most);
}

void dk_tool_sheet(bool esc) {
    char title[700];
    bool close = false, busy = T.read != NULL, own = false;
    const Tool *t = T.tool;
    title_text(title, sizeof title);
    if (esc) {
        if (busy && (!strcmp(T.op, "scan") || t->cmd == UC_DISKS_SPEED)) { disk_read_stop(T.read); return; }
        dk_tool_free();
        return;
    }
    float most = app.win.y - 300;
    if (most < 160) most = 160;
    if (most > 560) most = 560;
    bool wide = t->cmd == UC_DISKS_SECTORS || t->cmd == UC_DISKS_SCAN || t->cmd == UC_DISKS_MAP || t->cmd == UC_DISKS_TABLE || t->cmd == UC_DISKS_EVENTS || t->cmd == UC_DISKS_REPORT || t->cmd == UC_DISKS_SPEED || t->cmd == UC_DISKS_HISTORY || t->cmd == UC_DISKS_LOG || t->cmd == UC_DISKS_SELFTEST || t->cmd == UC_DISKS_VALUES;
    SHEET("dt_sheet", title, wide ? 860.0f : 640.0f) {
        bare_row(.width = BARE_GROW, .gap = 11, .align = BARE_CENTER) {
            ui_icon(t->glyph, 18, L.accent);
            bare_row(.width = BARE_GROW, .clip = true) text(title, 17, L.text, true);
        }
        bool go = false;
        own = !t->auto_start && !busy;
        if (!bare_key_down(BARE_KEY_ENTER)) T.up = true;
        if ((own || T.ask) && T.up && !bare_focused() && bare_key_pressed(BARE_KEY_ENTER)) go = true;     /* the main button */
        if (own && !(t->cmd == UC_DISKS_SECTOR && T.n_bad)) go |= choices();
        if (T.ask && t->cmd != UC_DISKS_SPEED) {
            if (t->auto_start) para("Conqueror needs to read the disk directly for this. It only reads.", L.text);
            label(T_ASK_RIGHTS);
        }
        if (t->cmd == UC_DISKS_EVENTS) bare_row(.gap = 6) {
            static const char *const m[] = { "Warnings and errors", "All messages" };
            for (int i = 0; i < 2; i++) if (chip(BARE_IDI("dt_mode", (uint32_t)i), m[i], m[i], T.mode == i, !busy, 0) && T.mode != i) { T.mode = i; tool_start(); }
        }
        answer(most - (own ? 90.0f : t->cmd == UC_DISKS_EVENTS ? 40.0f : 0));
        if (busy) progress_line();
        if (T.error[0]) {
            bare_row(.width = BARE_GROW, .gap = 9) { ui_icon(IC_WARN, 14, L.danger); bare_row(.width = BARE_GROW) para(T.error, L.danger); }
            if (T.detail[0]) label(T.detail);
        }
        if (t->cmd == UC_DISKS_FACTS && T.ended && !T.admin && T.disk->bus == DISK_BUS_SATA && !dk_rights()) label("With administrator rights, Conqueror also looks for a hidden area.");
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            if (has_answer() && t->cmd != UC_DISKS_SECTORS) {
                if (ui_button(BARE_ID("dt_copy"), IC_COPY, "Copy", true, false).clicked) {
                    DiskDoc w = { 0 };
                    whole_doc(&w);
                    char *c = doc_export(&w, title, NULL, DOC_TEXT);
                    doc_clear(&w);
                    if (c) { bare_set_clipboard(c); app_toast("Copied"); }
                    free(c);
                }
                if (t->cmd == UC_DISKS_HISTORY) {
                    if (ui_button(BARE_ID("dt_layout"), 0xE74E, "Save layout" ELL, true, false).clicked) {
                        char *j = disk_layout_json(T.disk), n[300], d[200];
                        disk_title(T.disk, d, sizeof d);
                        snprintf(n, sizeof n, "Layout of %s", d);
                        if (j) save_text(j, n, ".json", NULL);
                        free(j);
                    }
                } else {
                    static const char *const f[] = { "Text", "HTML", "JSON" };
                    if (ui_button(BARE_ID("dt_save"), 0xE74E, "Save" ELL, true, false).clicked) { DiskDoc w = { 0 }; whole_doc(&w); dk_save_doc(&w, title, (DocFormat)T.format); doc_clear(&w); }
                    for (int i = 0; i < 3; i++) if (chip(BARE_IDI("dt_fmt", (uint32_t)i), f[i], f[i], T.format == i, true, 0)) T.format = i;
                }
            }
            if (t->cmd == UC_DISKS_SECTORS && T.n_bytes && ui_button(BARE_ID("dt_copy"), IC_COPY, "Copy", true, false).clicked) {
                char all[4096 / 16 * 90 + 1], one[160];
                size_t n = 0;
                for (int i = 0; i < T.n_bytes; i += 16) { hex_line(one, sizeof one, i); n += (size_t)snprintf(all + n, sizeof all - n, "%s\n", one); }
                bare_set_clipboard(all);
                app_toast("Copied");
            }
            if (t->cmd == UC_DISKS_TABLE && T.saved && ui_button(BARE_ID("dt_keep"), 0xE74E, "Save table" ELL, true, false).clicked) {
                char n[300], d[200];
                disk_title(T.disk, d, sizeof d);
                snprintf(n, sizeof n, "Partition table of %s", d);
                save_text(T.saved, n, ".json", NULL);
            }
            if (t->cmd == UC_DISKS_TABLE && T.ended && ui_button(BARE_ID("dt_back"), IC_HISTORY, "Restore" ELL, true, false).clicked) {
                wchar_t **v = NULL;
                wchar_t dir[ADDR_MAX];
                int n = shell_pick_files(dk_tables_folder(dir, ADDR_MAX) && plat_attrs(dir) != PLAT_ATTR_INVALID ? dir : NULL, L"Choose a saved partition table", &v);
                char *file = n > 0 ? u8_dup_w(v[0]) : NULL;
                for (int i = 0; i < n; i++) free(v[i]);
                free(v);
                bool on = file && dk_clone_table(T.disk, file);
                free(file);
                if (on) { dk_tool_free(); return; }
            }
            bare_box(.width = BARE_GROW);
            if (t->cmd == UC_DISKS_SCAN && T.ended && T.n_bad && ui_button(BARE_ID("dt_files"), IC_SEARCH, "Files there", true, false).clicked) {   /* the list of the scan goes to the other tool */
                Range *bad = T.bad;
                int n = T.n_bad;
                T.bad = NULL;
                T.n_bad = T.cap_bad = 0;
                DiskInfo *d = T.disk;
                T.disk = NULL;
                if (open_for(tool_of(UC_DISKS_SECTOR), d, NULL)) { T.bad = bad; T.n_bad = T.cap_bad = n; who_start(); } else free(bad);
                disk_info_free(d);
                return;
            }
            if (t->cmd == UC_DISKS_SELFTEST && !T.ask && !busy && !T.error[0]) {
                const char *a = T.testing ? "{\"action\":\"stop\"}" : NULL;
                if (T.testing) { if (!ui_button(BARE_ID("dt_tstop"), 0, "Stop the test", true, false).clicked) a = NULL; }
                else {
                    if (ui_button(BARE_ID("dt_short"), 0, "Short test", true, false).clicked) a = "{\"action\":\"start\",\"kind\":\"short\"}";
                    if (ui_button(BARE_ID("dt_long"), 0, "Long test", true, false).clicked) a = "{\"action\":\"start\",\"kind\":\"long\"}";
                }
                if (a) { begin("selftest", a, T.admin); T.next = bare_time() + 1; T.testing = !strstr(a, "stop"); }
            }
            if (busy && (!strcmp(T.op, "scan") || t->cmd == UC_DISKS_SPEED)) { if (ui_button(BARE_ID("dt_stop"), 0, "Stop", true, false).clicked) disk_read_stop(T.read); }
            else if (ui_button(BARE_ID("dt_close"), 0, "Close", true, !own && !T.ask).clicked) close = true;
            if ((own && !(t->cmd == UC_DISKS_SECTOR && T.n_bad)) || T.ask) {
                bool shield = (t->rights == RIGHTS_YES || T.ask || (t->cmd == UC_DISKS_SPEED && T.mode != SPEED_FILES)) && !dk_rights();
                if (ui_button(BARE_ID("dt_start"), shield ? IC_SHIELD : 0, start_label(), !busy, true).clicked || go) {
                    if (t->rights == RIGHTS_TRY) { T.ask = false; begin(t->op, !strcmp(t->op, "selftest") ? "{\"action\":\"status\"}" : NULL, true); }
                    else tool_start();
                }
            }
        }
    }
    if (close) dk_tool_free();
}

/* ---- the page ------------------------------------------------------------------------------------------------------------------------------ */

/* Chips in as many rows as they need. */
typedef struct Flow { float w, x; bool open; } Flow;
static bool flow_new_row(Flow *f, const char *s) {
    float w = bare_text_width(s, &(BareTextStyle){ .font = app.font, .size = L.font, .weight = BARE_SEMIBOLD }) + 36;
    bool fresh = f->x > 0 && f->x + w > f->w;
    f->x = fresh ? w : f->x + w;
    return fresh;
}
int dk_chips(const char *id, const char *name, float w, int n, const char *(*of)(int, char *, size_t), int on) {
    char b[400];
    int hit = -1;
    bare_column(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = name }) for (int i = 0; i < n;) {
        Flow f = { .w = w };
        bare_row(.width = BARE_GROW, .gap = 6) for (; i < n; i++) {
            const char *s = of(i, b, sizeof b);
            if (!s) continue;
            if (flow_new_row(&f, s)) break;
            if (dk_chip(BARE_IDI(id, (uint32_t)i), s, s, i == on, true, 0)) hit = i;
        }
    }
    return hit;
}
static const char *disk_chip(int i, char *b, size_t cap) { disk_title(&dk_list()->disks[i], b, cap); return b; }
static const char *part_chip(int i, char *b, size_t cap) { disk_part_title(&dk_disk()->parts[i], b, cap); return b[0] ? b : "Partition"; }

void dk_picker(bool parts, float w) {
    const DiskList *l = dk_list();
    const DiskInfo *d = dk_disk();
    if (!l || !d) return;
    int hit = dk_chips("dt_disk", "Disk", w, l->count, disk_chip, (int)(d - l->disks));
    if (hit >= 0) dk_pick(hit, l->disks[hit].n_parts ? l->disks[hit].parts[0].start : 0);
    d = dk_disk();
    if (!parts || !d->n_parts) return;
    int on = -1;
    for (int i = 0; i < d->n_parts; i++) if (dk_part() && dk_part()->start == d->parts[i].start) on = i;
    hit = dk_chips("dt_part", "Partition", w, d->n_parts, part_chip, on);
    if (hit >= 0) dk_pick((int)(d - l->disks), d->parts[hit].start);
}

static bool tile(const Tool *t, int i, float w) {
    char why[260], all[400];
    bool ok = possible(t, why, sizeof why), shield = t->rights == RIGHTS_YES && !dk_rights();
    BareState s = { 0 };
    snprintf(all, sizeof all, "%s. %s", t->name, why[0] ? why : t->line);
    BareId id = BARE_IDI("dt_tile", (uint32_t)i);
    bare_row(.id = id, .width = w, .height = 58, .pad = { 0, 12, 0, 14 }, .gap = 13, .align = BARE_CENTER, .radius = L.liquid ? 14.0f : 5.0f, .color = L.field, .border = 1,
             .border_color = app.high_contrast ? L.edge : BARE_CLEAR, .hover = { .color = ok ? L.hover : L.field }, .focus = { .border_color = L.accent }, .focusable = true,
             .cursor = ok ? BARE_CURSOR_DEFAULT : BARE_CURSOR_NOT_ALLOWED, .animate = L.fast, .a11y = { .role = BARE_ROLE_BUTTON, .label = all, .disabled = !ok }) {
        s = bare_this();
        ui_icon(t->glyph, 17, ok ? L.accent : L.faint);
        bare_column(.width = BARE_GROW, .gap = 2, .clip = true) {
            text(t->name, L.font, ok ? L.text : L.faint, true);
            text(t->line, 12, ok ? L.muted : L.faint, false);
        }
        if (shield) ui_icon(IC_SHIELD, 12, L.faint);
    }
    if (!ok) ui_arc_tip(id, s, why);
    else if (shield) ui_arc_tip(id, s, T_ASK_RIGHTS);
    return ok && (s.clicked || (s.focused && (bare_key_pressed(BARE_KEY_ENTER) || bare_key_pressed(BARE_KEY_SPACE))));
}

void dk_tools_page(float w) {
    static const char *const names[G_COUNT] = { "Look", "Test", "Reports" };
    float side = L.liquid ? 14.0f : 12.0f, room = w - 2 * side - 14;
    int cols = (int)(room / 250), run = -1;
    if (cols < 1) cols = 1;
    if (cols > 4) cols = 4;
    float tw = (room - (float)(cols - 1) * 8) / (float)cols;
    bare_column(.id = BARE_ID("dt_page"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .pad = { 6, side, 14, side }, .gap = 8) {
        dk_picker(true, room);
        for (int g = 0; g < G_COUNT; g++) {
            bare_row(.pad = { 10, 0, 0, 2 }) text(names[g], L.font + 0.5f, L.text, true);
            for (int i = 0; i < countof(tools);) {
                bool some = false;
                bare_row(.width = BARE_GROW, .gap = 8) for (int k = 0; k < cols && i < countof(tools); i++) {
                    if ((int)tools[i].group != g || !ui_cmd_here(tools[i].cmd)) continue;
                    if (tile(&tools[i], i, tw)) run = i;
                    some = true;
                    k++;
                }
                if (!some) break;
            }
        }
        if (disks_look_only()) dk_label(DISKS_LOOK_TEXT);      /* the tiles below are changes */
        else {
        bare_row(.pad = { 10, 0, 0, 2 }) text("Recover", L.font + 0.5f, L.text, true);
        dk_recover_tiles(tw, cols);
        bare_row(.pad = { 10, 0, 0, 2 }) text("Change", L.font + 0.5f, L.text, true);
        dk_change_tiles(tw, cols);
        bare_row(.pad = { 10, 0, 0, 2 }) text("Erase and start", L.font + 0.5f, L.text, true);
        dk_media_tiles(tw, cols);
        dk_wipe_tiles(tw, cols);
#ifdef _WIN32
        bare_row(.pad = { 10, 0, 0, 2 }) text("Network", L.font + 0.5f, L.text, true);
        dk_netboot_tiles(tw, cols);
#endif
        dk_trial_tiles(tw);
        bare_row(.pad = { 10, 0, 0, 2 }) text("Care", L.font + 0.5f, L.text, true);
        dk_care_tiles(tw, cols);
        bare_row(.pad = { 10, 0, 0, 2 }) text("Guides", L.font + 0.5f, L.text, true);
        dk_guide_tiles(tw, cols);
        }
    }
    if (run >= 0) ui_cmd(tools[run].cmd, active_tab());
}
