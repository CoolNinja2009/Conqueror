/* ui_storage_big.c: the large view of the storage graph (see ui_storage.h, docs/plans/m25-storage-graph.md, section 6).
 *
 * It has its own place, so a row can open the graph of a subfolder or a drive and Back returns. From the top: the title and the
 * forms, the ranges, the graph, the figures, and the lists. The lists show the selected period, or the part of the time that
 * the graph shows. */
#include "ui_storage_int.h"
#include "db.h"
#include "ui_commands.h"
#include "util.h"
#include "plat/plat_file.h"
#include "plat/plat_shell.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DAY 86400.0
#define ROW_H 36.0f
#define SUB_H 28.0f
#define MAX_ROWS 6000
#define MAX_FILES 500
#define STACK 7

struct SgBig sg_b = { .step = -1, .type = -1, .part = -1, .future = true };

const char *const sg_type_name[ST_TYPES] = { "Other", "Video", "Audio", "Pictures", "Archives", "Documents", "Apps", "Other", "Code", "Other" };
static const char *const form_name[SF_COUNT] = { "Total", "Folders", "Types", "Changes", "Calendar" };
static const char *const list_name[SL_COUNT] = { "Log", "Folders", "Types", "Largest files" };

typedef enum RowKind { RK_STEP, RK_FILE, RK_PART, RK_NOTE, RK_MORE } RowKind;
typedef struct Row { RowKind kind; int i; float y; } Row;     /* i: an index of G.steps, the items, the changes or the notes */

static struct {
    struct { StoreKind kind; wchar_t *path; } back[16];
    int back_n;
    bool loaded;
    /* the list of the period. It is made again when `key` changes */
    uint64_t key;
    const StoreData *data;
    int list;                           /* the list that the rows and the groups are of */
    double p0, p1;                      /* the period */
    StStats stats;
    StBucket *steps;
    int step_n;
    StStep step;
    Row *rows;
    int row_n;
    float rows_h;
    int files[MAX_FILES];
    int file_n;
    StGroup *groups;
    int group_n;
    StJump jumps[6];
    int jump_n;
    int64_t open[24];                   /* the rows of the log that show their files */
    int open_n;
    char filter[120];
    bool filter_focus;
    bool by_size;                       /* Folders and Types: by size, else by what came */
    bool forecast;
    double per_day, full_at;
    /* the stack */
    uint64_t stack_key;
    float *stack;
    int stack_n, stack_k;
    int stack_id[STACK];
    char stack_name[STACK][80], stack_rest[80];   /* stack_rest: one drive is the rest */
    double stack_peak;
    /* the calendar */
    int year;
    /* a drag over the graph */
    double drag0;
    float scroll;
} G;

static void t_(const char *s, float size, BareColor c, bool bold) {
    bare_text(s, .font = bold ? app.font_semibold : app.font, .size = size, .color = c, .nowrap = true, .ellipsis = true);
}

/* ---- the state ---------------------------------------------------------------------------------------------- */

static void load(void) {
    if (G.loaded) return;
    G.loaded = true;
    char v[80];
    int form = 0, list = 0, fit = 0, fut = 1;
    if (db_get_text("storage.view", v, sizeof v)) sscanf(v, "form=%d list=%d fit=%d future=%d", &form, &list, &fit, &fut);
    sg_b.form = form >= 0 && form < SF_COUNT ? form : 0;
    sg_b.list = list >= 0 && list < SL_COUNT ? list : 0;
    sg_b.fit = fit != 0;
    sg_b.future = fut != 0;
}

void sg_big_keep(void) {
    char v[80];
    snprintf(v, sizeof v, "form=%d list=%d fit=%d future=%d", sg_b.form, sg_b.list, sg_b.fit, sg_b.future);
    db_set_text("storage.view", v);
}

static void fresh(void) {
    sg_b.sel = false;
    sg_b.type = sg_b.part = -1;
    sg_b.dialog = SD_NONE;
    G.open_n = 0;
    G.filter[0] = 0;
    G.key = G.stack_key = 0;
    G.year = 0;
    bare_scroll_to(BARE_ID("sb_list"), -1, 0, true);
}

void sg_big_go(StoreKind kind, const wchar_t *path) {
    load();
    if (sg_b.on && sg_big.kind == kind && sg_big.path && !wcscmp(sg_big.path, path ? path : L"")) return;
    if (sg_b.on) {
        if (G.back_n == countof(G.back)) {
            free(G.back[0].path);
            memmove(&G.back[0], &G.back[1], sizeof G.back[0] * (countof(G.back) - 1));
            G.back_n--;
        }
        wchar_t *p = w_dup(sg_big.path);
        if (p) { G.back[G.back_n].kind = sg_big.kind; G.back[G.back_n++].path = p; }
    }
    wchar_t *copy = w_dup(path ? path : L"");       /* path can be the one of the view */
    sg_place(&sg_big, kind, copy ? copy : L"");
    free(copy);
    sg_b.on = true;
    if (app_reduced_motion()) sg_b.p = 1;
    fresh();
    bare_focus(0);
    bare_wake();
}

bool sg_big_back(void) {
    if (!G.back_n) return false;
    G.back_n--;
    sg_place(&sg_big, G.back[G.back_n].kind, G.back[G.back_n].path);
    free(G.back[G.back_n].path);
    fresh();
    bare_wake();
    return true;
}

void sg_big_close(bool now) {
    sg_b.on = false;
    sg_b.dialog = SD_NONE;
    if (now || app_reduced_motion()) sg_b.p = 0;
    while (G.back_n) free(G.back[--G.back_n].path);
    store_show(1, STORE_NONE, NULL, false);
    bare_wake();
}

void sg_big_select(double t0, double t1) {
    sg_b.sel = t1 > t0;
    sg_b.t0 = t0, sg_b.t1 = t1;
    bare_scroll_to(BARE_ID("sb_list"), -1, 0, true);
    bare_wake();
}

void sg_big_form(int form) {
    sg_b.form = form;
    sg_big_keep();
    sg_pull(&sg_big);                   /* the forecast needs room after now only in Total */
    if (!sg_big.custom) sg_set_range(&sg_big, sg_big.range, 0.25f);
    bare_wake();
}
void sg_big_list(int list, int type, int part) {
    sg_b.list = list;
    sg_b.type = type;
    sg_b.part = part;
    bare_scroll_to(BARE_ID("sb_list"), -1, 0, true);
    sg_big_keep();
    bare_wake();
}

void sg_note(int64_t at) {
    const StoreData *d = sg_big.in.data;
    sg_b.dialog = SD_NOTE;
    sg_b.note_at = at;
    sg_b.field[0] = sg_b.err[0] = 0;
    for (int i = 0; d && i < d->note_n; i++) if (d->notes[i].at == at) snprintf(sg_b.field, sizeof sg_b.field, "%s", d->notes[i].text);
    sg_b.field_focus = true;
}

void sg_limit(void) {
    const StoreData *d = sg_big.in.data;
    sg_b.dialog = SD_LIMIT;
    sg_b.field[0] = sg_b.err[0] = 0;
    if (d && d->limit) fmt_size(sg_b.field, sizeof sg_b.field, d->limit);
    sg_b.field_focus = true;
}

/* ---- the numbers of a frame --------------------------------------------------------------------------------- */

static void part_name(const StScan *s, int part, char *out, int cap) {
    if (part == 0) snprintf(out, (size_t)cap, "Files in this folder");
    else u8_for_view(out, cap, s->names + s->parts[part].name);
}

/* The path of a part: a subfolder, or a drive in This PC. */
static bool part_path(const StoreData *d, int part, wchar_t *out, int cap) {
    if (part <= 0) return false;
    const wchar_t *name = d->scan->names + d->scan->parts[part].name;
    if (d->kind == STORE_PC) {
        if (wcslen(name) >= (size_t)cap) return false;
        wcscpy(out, name);
        return true;
    }
    return path_join(out, cap, d->path, name);
}

static bool matches(const char *name) { return !G.filter[0] || u8_contains_ci(name, (int)strlen(name), G.filter, (int)strlen(G.filter)); }

static void row_add(RowKind k, int i, float h) {
    if (G.row_n >= MAX_ROWS) return;
    G.rows[G.row_n++] = (Row){ k, i, G.rows_h };
    G.rows_h += h;
}

static bool is_open(int64_t t0) {
    for (int i = 0; i < G.open_n; i++) if (G.open[i] == t0) return true;
    return false;
}
static void toggle_open(int64_t t0) {
    for (int i = 0; i < G.open_n; i++) if (G.open[i] == t0) { G.open[i] = G.open[--G.open_n]; G.key = 0; return; }
    if (G.open_n == countof(G.open)) memmove(G.open, G.open + 1, sizeof G.open[0] * (countof(G.open) - 1)), G.open_n--;
    G.open[G.open_n++] = t0;
    G.key = 0;
}

static uint64_t mix(uint64_t h, uint64_t v) { return (h ^ v) * 1099511628211ull; }

/* The step of the log for a period: the one that the user chose, else one that fits. */
static StStep log_step(double t0, double t1) {
    if (sg_b.step >= 0) return (StStep)sg_b.step;
    return t1 - t0 <= DAY * 1.01 ? ST_HOUR : st_step_for(t1 - t0);
}

static void build_log(const StoreData *d) {
    enum { CAP = 3000 };
    if (!G.steps) G.steps = malloc(sizeof *G.steps * CAP);
    if (!G.steps) return;
    G.step = log_step(G.p0, G.p1);
    G.step_n = st_buckets(d->pts, d->n, d->scan, G.p0, G.p1, G.step, sg_utc_off(), G.steps, CAP);
    for (int i = G.step_n - 1; i >= 0; i--) {       /* the newest first */
        const StBucket *b = &G.steps[i];
        for (int k = d->note_n - 1; k >= 0; k--)
            if (d->notes[k].at >= b->t0 && d->notes[k].at < b->t1 && matches(d->notes[k].text)) row_add(RK_NOTE, k, SUB_H);
        if (fabs(b->end - b->start) < 1 && !b->files) continue;
        if (G.filter[0]) {
            char nm[600], pt[300] = "";
            nm[0] = 0;
            if (d->scan && b->item >= 0) u8_for_view(nm, sizeof nm, d->scan->names + d->scan->items[b->item].name);
            if (d->scan && b->part >= 0) part_name(d->scan, b->part, pt, sizeof pt);
            if (!matches(nm) && !matches(pt)) continue;
        }
        row_add(RK_STEP, i, ROW_H);
        if (!is_open(b->t0)) continue;
        for (int k = 0; k < d->change_n; k++)
            if (d->changes[k].at >= b->t0 && d->changes[k].at < b->t1) row_add(RK_PART, k, SUB_H);
        int f[12], n = st_files(d->scan, (double)b->t0, (double)b->t1, -1, -1, f, countof(f));
        for (int k = 0; k < n; k++) row_add(RK_FILE, f[k], SUB_H);
        if (n == countof(f)) row_add(RK_MORE, i, SUB_H);
    }
}

static void numbers(SgView *v) {
    const StoreData *d = v->in.data;
    TlView a = tl_axis_target(&v->ax);
    G.p0 = sg_b.sel ? sg_b.t0 : a.t0;
    G.p1 = sg_b.sel ? sg_b.t1 : fmin(a.t1, v->now + 1);
    /* Whole minutes: the clock goes on, and the lists must not be made again in each frame. */
    uint64_t key = mix(mix(mix(1469598103934665603ull, (uint64_t)(uintptr_t)d), (uint64_t)(int64_t)(G.p0 / 60)), (uint64_t)(int64_t)(G.p1 / 60));
    key = mix(mix(mix(mix(key, (uint64_t)(sg_b.list + 10)), (uint64_t)(sg_b.step + 3)), (uint64_t)(sg_b.type + 2)), (uint64_t)(sg_b.part + 2));
    for (const char *c = G.filter; *c; c++) key = mix(key, (uint8_t)*c);
    key = mix(key, G.by_size);
    if (key == G.key && G.data == d) return;
    G.key = key;
    G.data = d;
    G.list = sg_b.list;
    G.row_n = G.file_n = G.group_n = G.jump_n = 0;
    G.rows_h = 0;
    memset(&G.stats, 0, sizeof G.stats);
    if (!d || !d->n) return;
    if (!G.rows) G.rows = malloc(sizeof *G.rows * MAX_ROWS);
    if (!G.groups) G.groups = malloc(sizeof *G.groups * 65536);
    if (!G.rows || !G.groups) return;
    st_stats(d->pts, d->n, d->scan, fmax(G.p0, v->first), G.p1, sg_utc_off(), &G.stats);
    G.forecast = st_forecast(d->pts, d->n, v->now, d->total, &G.per_day, &G.full_at);
    G.jump_n = st_jumps(d->pts, d->n, a.t0, fmin(a.t1, v->now), sg_utc_off(), G.jumps, countof(G.jumps));
    if (sg_b.list == SL_LOG) build_log(d);
    else if (sg_b.list == SL_FILES) {
        if (!G.filter[0]) G.file_n = st_files(d->scan, G.p0, G.p1, sg_b.part, sg_b.type, G.files, MAX_FILES);
        else if (d->scan) {             /* the filter first, then the size: the list has the largest files that match */
            int *all = malloc(sizeof *all * (size_t)(d->scan->n ? d->scan->n : 1));
            int n = all ? st_files(d->scan, G.p0, G.p1, sg_b.part, sg_b.type, all, d->scan->n) : 0;
            for (int i = 0; i < n && G.file_n < MAX_FILES; i++) {
                char nm[800];
                u8_for_view(nm, sizeof nm, d->scan->names + d->scan->items[all[i]].name);
                if (matches(nm)) G.files[G.file_n++] = all[i];
            }
            free(all);
        }
    } else {
        int n = st_groups(d->scan, sg_b.list == SL_TYPES, G.p0, G.p1, !G.by_size, G.groups, 65536);
        for (int i = 0; i < n; i++) {
            char nm[600];
            if (sg_b.list == SL_TYPES) snprintf(nm, sizeof nm, "%s", sg_type_name[G.groups[i].id]);
            else part_name(d->scan, G.groups[i].id, nm, sizeof nm);
            if (matches(nm)) G.groups[G.group_n++] = G.groups[i];
        }
    }
}

/* ---- the graph ---------------------------------------------------------------------------------------------- */

/* A round step for the scale: 1, 2, 2.5 or 5 times a power of 10 of the unit. */
static double nice_step(double span, int lines) {
    double base = fmt_size_is_binary() ? 1024 : 1000, unit = 1, want = span / lines;
    while (want >= base && unit < 1e15) want /= base, unit *= base;
    double p = pow(10, floor(log10(fmax(want, 1e-9)))), m = want / p;
    return unit * p * (m <= 1 ? 1 : m <= 2 ? 2 : m <= 2.5 ? 2.5 : m <= 5 ? 5 : 10);
}

static void gridlines(SgView *v, double max_line, double limit) {
    double span = v->ymax - v->ymin;
    if (span <= 0) return;
    double step = fmax(nice_step(span, v->base - v->top > 260 ? 5 : 4), 1000);     /* the labels have no part of a KB */
    for (double y = ceil(v->ymin / step) * step; y <= v->ymax * 1.0001; y += step) {
        float py = sg_y(v, y);
        if (py > v->base + 1 || py < v->top - 4) continue;
        if (y > 0) sg_line(&v->cv, v->x0, py, v->x0 + v->xw, py, 1, app.high_contrast ? L.text : L.muted, 0.16f, 0, 0);
        if (max_line > 0 && fabsf(py - sg_y(v, max_line)) < 13) continue;   /* the label of the maximum is there */
        if (limit > 0 && fabsf(py - sg_y(v, limit)) < 13) continue;
        char s[32];
        if (y < 1) snprintf(s, sizeof s, "0");
        else fmt_size(s, sizeof s, (uint64_t)y);
        bare_row(.position = BARE_ABSOLUTE, .x = 0, .y = py - 8, .width = v->x0 - 8, .height = 16, .justify = BARE_END, .align = BARE_CENTER,
                 .passthrough = true) { t_(s, 11, L.muted, false); }
    }
}

/* push: how far the label goes down, so it is not over the label of the maximum. */
static void flag_line(SgView *v, double at, BareColor c, const char *label, float dash, float push) {
    if (at > v->yhi * 1.001 || at < v->ylo) return;
    float y = sg_y(v, at);
    sg_line(&v->cv, v->x0, y, v->x0 + v->xw, y, 1.25f, c, 0.8f, 0, dash);
    bare_row(.position = BARE_ABSOLUTE, .x = 0, .y = y - 8 + push, .width = v->x0 - 8, .height = 16, .justify = BARE_END, .align = BARE_CENTER,
             .passthrough = true) { t_(label, 11, L.text, true); }
}

static void view_range(SgView *v, double *lo, double *hi) {
    const StoreData *d = v->in.data;
    TlView a = tl_axis_target(&v->ax);
    double from = fmax(a.t0, v->first), to = fmin(a.t1, v->now);
    *lo = *hi = st_value(d->pts, d->n, from);
    double e = st_value(d->pts, d->n, to);
    *lo = fmin(*lo, e), *hi = fmax(*hi, e);
    for (int i = 0; i < d->n; i++) {
        if ((double)d->pts[i].at < from || (double)d->pts[i].at > to) continue;
        *lo = fmin(*lo, (double)d->pts[i].used), *hi = fmax(*hi, (double)d->pts[i].used);
    }
}

static void period_band(SgView *v) {
    if (!sg_b.sel) return;
    float a = sg_clamp(sg_x(v, sg_b.t0), v->x0, v->x0 + v->xw), b = sg_clamp(sg_x(v, sg_b.t1), v->x0, v->x0 + v->xw);
    if (b - a < 2) b = a + 2;
    sg_box(&v->cv, a, v->top - 6, b - a, v->base - v->top + 6, 3, 0, L.text, L.dark ? 0.10f : 0.07f);
    sg_line(&v->cv, a, v->top - 6, a, v->base, 1, L.text, 0.45f, 0, 0);
    sg_line(&v->cv, b, v->top - 6, b, v->base, 1, L.text, 0.45f, 0, 0);
}

static void number_mark(SgView *v, float x, float y, int k, double t0, double t1) {
    char s[4], label[80], when[64];
    snprintf(s, sizeof s, "%d", k + 1);
    sg_step_text(when, sizeof when, (int64_t)t0, ST_DAY);
    snprintf(label, sizeof label, "Jump %d, %s", k + 1, when);
    bare_stack(.id = BARE_IDI("sb_jump", (uint32_t)k), .position = BARE_ABSOLUTE, .x = x - 9, .y = y - 9, .width = 18, .height = 18, .radius = 9,
               .color = L.dark ? BARE_RGB(40, 46, 58) : BARE_RGB(255, 255, 255), .border = 1.25f, .border_color = L.muted, .align = BARE_CENTER,
               .justify = BARE_CENTER, .hover = { .scale = 1.12f }, .animate = L.fast, .cursor = BARE_CURSOR_HAND, .focusable = true,
               .a11y = { .role = BARE_ROLE_BUTTON, .label = label }) {
        if (bare_this().clicked) {
            sg_big_list(SL_LOG, -1, -1);
            sg_big_select(t0, t1);
            int64_t row = st_step_start((int64_t)t0, log_step(t0, t1), sg_utc_off());
            if (!is_open(row)) toggle_open(row);
        }
        bare_text(s, .font = app.font_semibold, .size = 10.5f, .color = L.text, .nowrap = true);
    }
    (void)v;
}

static void form_total(SgView *v) {
    const StoreData *d = v->in.data;
    double lo, hi, end = tl_axis_target(&v->ax).t1;
    view_range(v, &lo, &hi);
    if (sg_b.future && G.forecast && end > v->now) {       /* the forecast must fit too */
        double f = fmax((double)d->used + G.per_day * (end - v->now) / DAY, 0);
        if (d->total) f = fmin(f, (double)d->total);
        lo = fmin(lo, f), hi = fmax(hi, f);
    }
    if (sg_b.fit) {
        double pad = fmax((hi - lo) * 0.12, hi * 0.002 + 1);
        sg_scale(v, fmax(0, lo - pad), hi + pad);
    } else sg_scale(v, 0, d->total ? (double)d->total : fmax(hi, d->limit < hi * 2 ? (double)d->limit : 0) * 1.12 + 1);
    char s[40];
    bool max_on = d->total && (double)d->total <= v->ymax * 1.001;
    gridlines(v, max_on ? (double)d->total : 0, (double)d->limit);
    period_band(v);
    sg_total(v, 2, sg_b.future);
    if (max_on) {
        char t[32];
        fmt_size(t, sizeof t, d->total);
        snprintf(s, sizeof s, "Max %s", t);
        flag_line(v, (double)d->total, L.muted, s, 0, 0);
    }
    if (d->limit) {
        float under = max_on ? sg_y(v, (double)d->limit) - sg_y(v, (double)d->total) : 99;
        flag_line(v, (double)d->limit, L.danger, "Limit", 5, under >= 0 && under < 15 ? 15 - under : 0);
    }
    if (v->tmax > v->now && v->ax.view.t1 > v->now) {     /* where the forecast starts */
        float x = sg_x(v, v->now);
        sg_line(&v->cv, x, v->top - 4, x, v->base, 1, L.muted, 0.4f, 0, 4);
    }
    for (int i = 0; i < d->note_n; i++) {
        float x = sg_x(v, (double)d->notes[i].at);
        if (x < v->x0 || x > v->x0 + v->xw) continue;
        sg_line(&v->cv, x, v->top + 4, x, v->base, 1, L.warn, 0.7f, 0, 0);
        sg_dot(&v->cv, x, v->top + 4, 4, L.warn, 1);
    }
}

/* Folders (the largest seven and the others) or Types, one over the other. */
static void stack_make(SgView *v, int samples) {
    const StoreData *d = v->in.data;
    bool types = sg_b.form == SF_TYPES, pc = v->kind == STORE_PC && !types;
    TlView a = v->ax.view;
    uint64_t dr = pc ? store_revision() : 0;
    uint64_t key = mix(mix(mix(mix(mix(7, (uint64_t)(uintptr_t)d), (uint64_t)(int64_t)a.t0), (uint64_t)(int64_t)a.t1), (uint64_t)samples), types + 2 * dr);
    if (key == G.stack_key) return;
    G.stack_key = key;
    G.stack_k = 0;
    snprintf(G.stack_rest, sizeof G.stack_rest, "Everything else");
    int rest = 0;
    G.stack_n = samples;
    G.stack_peak = 0;
    float *f = realloc(G.stack, sizeof *f * (size_t)samples * (STACK + 1));
    if (!f) return;
    G.stack = f;
    double t0 = a.t0, step = (a.t1 - a.t0) / (samples - 1);
    memset(f, 0, sizeof *f * (size_t)samples * (STACK + 1));
    if (pc) {                           /* each drive has its own graph */
        Drive dv[DRIVES_MAX];
        int n = shell_drives(dv, DRIVES_MAX);
        for (int i = 0; i < n; i++) {
            StoreInfo in;
            if (dv[i].type == PLAT_DRIVE_REMOTE || dv[i].type == PLAT_DRIVE_CDROM) continue;    /* not a part of This PC (storescan.c) */
            store_get(STORE_DRIVE, dv[i].root, &in);
            if (in.data && in.data->n) {
                int row = G.stack_k < STACK ? G.stack_k : STACK;
                for (int x = 0; x < samples; x++) f[row * samples + x] += (float)st_value(in.data->pts, in.data->n, t0 + step * x);
                if (row < STACK) {
                    G.stack_id[row] = row;
                    snprintf(G.stack_name[row], sizeof G.stack_name[row], "%s", dv[i].label);
                    G.stack_k++;
                } else snprintf(G.stack_rest, sizeof G.stack_rest, "%s", rest++ ? "Everything else" : dv[i].label);
            }
            store_data_free(in.data);
        }
    } else if (d->scan) {
        if (types) {
            static const int order[STACK] = { 1, 2, 3, 4, 5, 6, 8 };
            memcpy(G.stack_id, order, sizeof order);
            G.stack_k = STACK;
            for (int i = 0; i < STACK; i++) snprintf(G.stack_name[i], sizeof G.stack_name[i], "%s", sg_type_name[order[i]]);
        } else {
            StGroup g[STACK];
            G.stack_k = st_groups(d->scan, false, 0, 0, false, g, STACK);
            for (int i = 0; i < G.stack_k; i++) {
                G.stack_id[i] = g[i].id;
                part_name(d->scan, g[i].id, G.stack_name[i], sizeof G.stack_name[i]);
            }
        }
        st_stack(d->scan, types, G.stack_id, G.stack_k, t0, a.t1, samples, f);
        /* st_stack puts the others after the last group: move them to the row of the others */
        if (G.stack_k < STACK) {
            memcpy(f + STACK * samples, f + G.stack_k * samples, sizeof *f * (size_t)samples);
            memset(f + G.stack_k * samples, 0, sizeof *f * (size_t)samples * (size_t)(STACK - G.stack_k));
        }
    }
    for (int x = 0; x < samples; x++) {
        double sum = 0, t = t0 + step * x, used = t < v->first ? 0 : st_value(d->pts, d->n, fmin(t, v->now));
        for (int g = 0; g <= STACK; g++) sum += f[g * samples + x];
        if (t > v->now) { for (int g = 0; g <= STACK; g++) f[g * samples + x] = 0; continue; }
        /* The parts must add to the used space. What no file explains is a part of the others. */
        if (sum > used && sum > 0) for (int g = 0; g <= STACK; g++) f[g * samples + x] *= (float)(used / sum);
        else if (!pc) f[STACK * samples + x] += (float)(used - sum);
        if (used > G.stack_peak) G.stack_peak = used;
    }
}

static BareColor stack_color(int row) {
    if (row >= STACK) return sg_hue(-1);
    return sg_hue(row);
}

static void form_stack(SgView *v) {
    const StoreData *d = v->in.data;
    int samples = (int)(v->xw / 2) + 1;
    if (samples < 2) return;
    if (samples > 2000) samples = 2000;
    stack_make(v, samples);
    if (!G.stack || G.stack_n != samples) return;
    sg_scale(v, 0, d->total && !sg_b.fit ? (double)d->total : G.stack_peak * 1.1 + 1);
    bool max_on = d->total && (double)d->total <= v->ymax * 1.001;
    gridlines(v, max_on ? (double)d->total : 0, 0);
    float dx = v->xw / (samples - 1);
    float *low = calloc((size_t)samples, sizeof *low);
    if (!low) return;
    int live = (int)((v->now - v->ax.view.t0) / (v->ax.view.t1 - v->ax.view.t0) * (samples - 1)) + 1;
    if (live > samples) live = samples;
    for (int r = 0; r <= STACK; r++) {
        const float *f = G.stack + r * samples;
        BareColor c = stack_color(r);
        int from = 0;                   /* a run with the same slope is one shape */
        for (int x = 1; x < live; x++) {
            bool same = x + 1 < live && fabsf((f[x + 1] - f[x]) - (f[x] - f[x - 1])) < 1 && fabsf((low[x + 1] - low[x]) - (low[x] - low[x - 1])) < 1;
            if (same) continue;
            float a0 = sg_y(v, low[from] + f[from]), a1 = sg_y(v, low[x] + f[x]), b0 = sg_y(v, low[from]), b1 = sg_y(v, low[x]);
            if (b0 - a0 > 0.2f || b1 - a1 > 0.2f) {
                float gap = r ? 1.0f : 0;       /* a thin space between two parts */
                sg_area(&v->cv, v->x0 + from * dx, a0, v->x0 + x * dx, a1, fmaxf(b0 - gap, a0), fmaxf(b1 - gap, a1), c, 0.92f, 0.92f);
            }
            from = x;
        }
        for (int x = 0; x < samples; x++) low[x] += f[x];
    }
    free(low);
    if (max_on) {
        char t[32], s[40];
        fmt_size(t, sizeof t, d->total);
        snprintf(s, sizeof s, "Max %s", t);
        flag_line(v, (double)d->total, L.muted, s, 0, 0);
    }
    period_band(v);
}

static void form_changes(SgView *v) {
    enum { CAP = 800 };
    static StBucket b[CAP];
    const StoreData *d = v->in.data;
    TlView a = tl_axis_target(&v->ax), now = v->ax.view;
    StStep step = st_step_for(a.t1 - a.t0);
    int n = st_buckets(d->pts, d->n, NULL, fmax(now.t0, v->first), fmin(now.t1, v->now + 1), step, sg_utc_off(), b, CAP);
    double up = 1, down = 0;
    for (int i = 0; i < n; i++) up = fmax(up, b[i].end - b[i].start), down = fmax(down, b[i].start - b[i].end);
    sg_scale(v, -down * 1.1, up * 1.1);
    double span = v->ymax - v->ymin, s = fmax(nice_step(span, 4), 1000);
    for (double y = ceil(v->ymin / s) * s; y <= v->ymax; y += s) {
        float py = sg_y(v, y);
        char t[40];
        sg_line(&v->cv, v->x0, py, v->x0 + v->xw, py, 1, app.high_contrast ? L.text : L.muted, fabs(y) < 1 ? 0.5f : 0.16f, 0, 0);
        if (fabs(y) < 1) snprintf(t, sizeof t, "0");
        else sg_delta(t, sizeof t, y);
        bare_row(.position = BARE_ABSOLUTE, .x = 0, .y = py - 8, .width = v->x0 - 8, .height = 16, .justify = BARE_END, .align = BARE_CENTER,
                 .passthrough = true) { t_(t, 11, L.muted, false); }
    }
    period_band(v);
    float zero = sg_y(v, 0);
    for (int i = 0; i < n; i++) {
        double ch = b[i].end - b[i].start;
        if (fabs(ch) < 1) continue;
        float x0 = fmaxf(sg_x(v, (double)b[i].t0) + 1, v->x0), x1 = fminf(sg_x(v, (double)b[i].t1) - 1, v->x0 + v->xw), y = sg_y(v, ch);
        if (x1 - x0 < 1) x1 = x0 + 1;
        if (x1 - x0 > 26) { float m = (x0 + x1) * 0.5f; x0 = m - 13, x1 = m + 13; }
        float h = fmaxf(fabsf(zero - y), 1.5f);
        sg_box(&v->cv, x0, ch > 0 ? zero - h : zero, x1 - x0, h, 3, 0, ch > 0 ? sg_grow() : sg_shrink(), 1);
    }
}

static BareColor lerp_color(BareColor a, BareColor b, float t) {
    return BARE_RGBA((uint8_t)(a.r + (b.r - a.r) * t), (uint8_t)(a.g + (b.g - a.g) * t), (uint8_t)(a.b + (b.b - a.b) * t), 255);
}

/* A year of days: a column for each week, Monday at the top. */
static void form_calendar(SgView *v) {
    const StoreData *d = v->in.data;
    char s[40];
    int off = sg_utc_off();
    st_date(s, sizeof s, (int64_t)v->now, false, off);
    int now_year = atoi(s);
    if (!G.year) G.year = now_year;
    /* the first day: search from the middle of the year */
    int64_t mid = (int64_t)(((double)G.year - 1970) * 365.2425 * DAY), t0 = st_step_start(mid + 2 * 86400, ST_MONTH, off);
    st_date(s, sizeof s, t0, false, off);
    if (atoi(s) < G.year) t0 = st_step_next(t0, ST_MONTH, off);
    else if (s[5] != '0' || s[6] != '1') t0 = st_step_start(t0 - 86400, ST_MONTH, off);
    int64_t week0 = st_step_start(t0, ST_WEEK, off);
    double peak = 1;
    static double ch[366];
    int days = 0;
    int64_t t = t0;
    for (; days < 366; days++, t += 86400) {
        st_date(s, sizeof s, t, false, off);
        if (atoi(s) != G.year) break;
        double a = st_value(d->pts, d->n, (double)t), b = st_value(d->pts, d->n, (double)(t + 86400));
        ch[days] = (double)t > v->now || (double)(t + 86400) < v->first ? 0 : b - a;
        if (fabs(ch[days]) > peak) peak = fabs(ch[days]);
    }
    float cell = fminf((v->xw - 4) / 54, (v->base - v->top - 34) / 7.4f), gx = v->x0, gy = v->top + 34;
    gy += fmaxf((v->base - gy - cell * 7) * 0.4f, 0);
    BareColor empty = L.dark ? BARE_RGB(52, 58, 68) : BARE_RGB(226, 229, 234);
    BareVec2 m = bare_mouse();
    int hot = -1;
    for (int i = 0; i < days; i++) {
        int64_t day = t0 + (int64_t)i * 86400;
        int slot = (int)((day - week0) / 86400);
        float x = gx + (float)(slot / 7) * cell, y = gy + (float)(slot % 7) * cell;
        bool future = (double)day > v->now;
        float k = future ? 0 : (float)pow(fabs(ch[i]) / peak, 0.35);
        BareColor c = fabs(ch[i]) < 1000 ? empty : lerp_color(empty, ch[i] > 0 ? sg_grow() : sg_shrink(), 0.15f + 0.85f * k);
        sg_box(&v->cv, x + 1, y + 1, cell - 2, cell - 2, 3, 0, c, future ? 0.35f : 1);
        bool in = sg_b.sel && (double)day >= sg_b.t0 && (double)day < sg_b.t1;
        if (in) sg_box(&v->cv, x, y, cell, cell, 4, 1.5f, L.text, 0.9f);
        float mx = m.x - v->rect.x, my = m.y - v->rect.y;
        if (!future && mx >= x && mx < x + cell && my >= y && my < y + cell && v->hover) hot = i;
        char dt[24];
        st_date(dt, sizeof dt, day, false, off);
        if (!strcmp(dt + 8, "01")) {
            static const char *const mon[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
            bare_text(mon[(atoi(dt + 5) - 1 + 12) % 12], .font = app.font, .size = 11, .color = L.muted, .nowrap = true,
                      .position = BARE_ABSOLUTE, .x = gx + (float)((slot + 6) / 7) * cell + 1, .y = gy - 17);
        }
    }
    static const char *const wd[3] = { "Mon", "Wed", "Fri" };
    for (int i = 0; i < 3; i++)
        bare_text(wd[i], .font = app.font, .size = 11, .color = L.muted, .nowrap = true, .position = BARE_ABSOLUTE, .x = gx - 32,
                  .y = gy + (float)(i * 2) * cell + cell * 0.5f - 8);
    if (hot >= 0) {
        int64_t day = t0 + (int64_t)hot * 86400;
        int slot = (int)((day - week0) / 86400);
        sg_box(&v->cv, gx + (float)(slot / 7) * cell, gy + (float)(slot % 7) * cell, cell, cell, 4, 1.5f, L.text, 1);
        v->cur = (double)day + DAY / 2;
        if (v->drag_end || bare_this().clicked) {
            sg_big_list(SL_LOG, -1, -1);
            sg_big_select((double)day, (double)day + DAY);
        }
    }
    /* the year, over the days */
    bare_row(.position = BARE_ABSOLUTE, .x = gx - 6, .y = gy - 46, .gap = 4, .align = BARE_CENTER) {
        st_date(s, sizeof s, (int64_t)v->first, false, off);
        if (ui_icon_button(BARE_ID("sb_y0"), IC_BACK, G.year > atoi(s), "The year before").clicked) G.year--;
        snprintf(s, sizeof s, "%d", G.year);
        bare_text(s, .font = app.font_semibold, .size = 13, .color = L.text, .nowrap = true);
        if (ui_icon_button(BARE_ID("sb_y1"), IC_FORWARD, G.year < now_year, "The next year").clicked) G.year++;
        bare_box(.width = 14);
        bare_box(.width = 10, .height = 10, .radius = 2, .color = sg_grow());
        t_("More space used", 11, L.muted, false);
        bare_box(.width = 8);
        bare_box(.width = 10, .height = 10, .radius = 2, .color = sg_shrink());
        t_("Less space used", 11, L.muted, false);
    }
}

static void graph_input(SgView *v, BareState s) {
    BareVec2 m = bare_mouse();
    bool cal = sg_b.form == SF_CALENDAR;
    v->hover = s.hovered && !v->drag && !sg_b.dialog;
    v->drag_end = false;
    if (!cal) sg_wheel(v, s);
    double at = sg_time(v, sg_clamp(m.x - s.rect.x, v->x0, v->x0 + v->xw));
    if (s.pressed && !v->down) { v->down = true; v->drag = false; v->down_x = m.x; G.drag0 = at; }
    else if (v->down && s.pressed) {
        if (!v->drag && fabsf(m.x - v->down_x) > 4 && !cal) v->drag = true;
        if (v->drag) sg_big_select(fmin(G.drag0, at), fmin(fmax(G.drag0, at), v->now + 1));
    } else if (v->down) {
        v->down = false;
        if (v->drag) v->drag = false, v->drag_end = true;
    }
    if (cal) return;
    if (v->hover) v->cur = at, v->kact = false;
    if (s.clicked && !v->drag_end && v->hit_data) {     /* a click selects the step. On the selected step it removes the selection */
        if (sg_b.sel && sg_b.t0 == (double)v->hit.t0 && sg_b.t1 == (double)v->hit.t1) sg_b.sel = false;
        else if (at <= v->now) sg_big_select((double)v->hit.t0, (double)v->hit.t1);
    }
    if (s.double_clicked) {
        tl_axis_zoom_at(&v->ax, sg_clamp((m.x - s.rect.x - v->x0) / v->xw, 0, 1), 2.5, app_reduced_motion() ? 0 : 0.2f);
        v->custom = true;
    }
    if (s.right_clicked) sg_menu_open(SM_PERIOD, m.x, m.y, v, NULL, (int64_t)fmin(at, v->now));
}

static void waiting(SgView *v, const char *what) {
    char msg[160], sz[32];
    bool can = v->in.manual && !v->in.scanning && !v->in.queued;
    fmt_size(sz, sizeof sz, v->in.bytes);
    if (v->in.failed) snprintf(msg, sizeof msg, "Couldn't read this folder.");
    else if (can) snprintf(msg, sizeof msg, "Conqueror doesn't calculate this folder automatically.");
    else if (v->in.scanning && v->in.files) {
        char num[32];
        sg_count(num, sizeof num, v->in.files);
        snprintf(msg, sizeof msg, v->in.files == 1 ? "%s %s file, %s" : "%s %s files, %s", what, num, sz);
    }
    else snprintf(msg, sizeof msg, "%s", what);
    bare_column(.width = BARE_GROW, .height = BARE_GROW, .align = BARE_CENTER, .justify = BARE_CENTER, .gap = 10) {
        t_(msg, 13, L.muted, false);
        if (can && ui_button(BARE_ID("sb_calc"), IC_REFRESH, "Calculate", true, true).clicked) store_calculate(v->kind, v->path);
        else if (v->in.scanning && ui_button(BARE_ID("sb_stop"), 0, "Stop", true, false).clicked) store_stop();
    }
}

static void graph(SgView *v, float h) {
    const StoreData *d = v->in.data;
    bare_stack(.id = BARE_ID("sb_graph"), .width = BARE_GROW, .height = h, .focusable = true, .cursor = BARE_CURSOR_DEFAULT,
               .a11y = { .role = BARE_ROLE_SLIDER, .label = "Storage graph" }) {
        BareState s = bare_this();
        if (s.rect.w != v->rect.w || s.rect.h != v->rect.h) bare_wake();
        v->rect = s.rect;
        v->x0 = 92, v->xw = fmaxf(s.rect.w - 92 - 24, 40);
        v->top = 24, v->base = s.rect.h - 24;
        tl_axis_bounds(&v->ax, v->tmin, v->tmax, v->xw);
        if (tl_axis_step(&v->ax, bare_time(), bare_dt(), app_reduced_motion(), v->tmin, v->tmax)) bare_wake();
        if (s.rect.w < 60) continue;
        if (!d || !d->n) { waiting(v, "Calculating the size\xE2\x80\xA6"); continue; }
        graph_input(v, s);
        sg_begin(&v->cv, s.rect.w, s.rect.h, v->base);
        bool parts = sg_b.form == SF_PARTS || sg_b.form == SF_TYPES;
        if (parts && !d->scan && !(v->kind == STORE_PC && sg_b.form == SF_PARTS)) { waiting(v, "Reading the dates of the files\xE2\x80\xA6"); continue; }
        switch (sg_b.form) {
        case SF_PARTS: case SF_TYPES: form_stack(v); break;
        case SF_CHANGES: form_changes(v); break;
        case SF_CALENDAR: form_calendar(v); break;
        default: form_total(v); break;
        }
        if (sg_b.form != SF_CALENDAR) {
            sg_line(&v->cv, v->x0, v->base + 0.5f, v->x0 + v->xw, v->base + 0.5f, 1, app.high_contrast ? L.text : L.muted, 0.4f, 0, 0);
            if ((v->hover || v->kact) && v->cur <= v->now) {
                float x = sg_x(v, v->cur);
                sg_line(&v->cv, x, v->top - 4, x, v->base, 1, L.text, 0.35f, 0, 0);
                if (sg_b.form == SF_TOTAL && v->cur >= v->first) {
                    float y = sg_y(v, st_value(d->pts, d->n, v->cur));
                    sg_dot(&v->cv, x, y, 5, L.text, 1);
                    sg_dot(&v->cv, x, y, 3, sg_color(v), 1);
                }
            }
            sg_labels(v, v->base + 5);
        }
        sg_end(&v->cv, BARE_ID("sb_canvas"), 0, 0, 1);
        if (sg_b.form == SF_TOTAL)
            for (int i = 0; i < G.jump_n; i++) {
                double mid = ((double)G.jumps[i].t0 + (double)G.jumps[i].t1) * 0.5;
                float x = sg_x(v, mid), y = sg_y(v, st_value(d->pts, d->n, (double)G.jumps[i].t1)) - 17;
                if (x < v->x0 + 8 || x > v->x0 + v->xw - 8) continue;
                number_mark(v, x, fmaxf(y, v->top - 8), i, (double)G.jumps[i].t0, (double)G.jumps[i].t1);
            }
        if (v->hover || v->kact) sg_hit(v);
    }
}

static void legend(const SgView *v) {
    bool parts = sg_b.form == SF_PARTS || sg_b.form == SF_TYPES;
    if (!parts || !G.stack_k) return;
    bare_row(.width = BARE_GROW, .height = 24, .pad = { 0, 24, 0, 92 }, .gap = 14, .align = BARE_CENTER, .clip = true) {
        for (int i = 0; i <= G.stack_k; i++) {
            bool rest = i == G.stack_k;
            if (rest && v->kind == STORE_PC && sg_b.form == SF_PARTS && G.stack_k < STACK) break;
            bare_row(.gap = 6, .align = BARE_CENTER) {
                bare_box(.width = 10, .height = 10, .radius = 2, .color = stack_color(rest ? STACK : i));
                char nm[40];
                snprintf(nm, sizeof nm, "%.36s", rest ? G.stack_rest : G.stack_name[i]);
                t_(nm, 11.5f, L.text, false);
            }
        }
    }
}

/* ---- the bands ---------------------------------------------------------------------------------------------- */

static bool segment(const char *id, int i, const char *label, bool on) {
    bool c = false;
    bare_row(.id = BARE_IDI(id, (uint32_t)i), .height = 26, .pad = { 0, 12, 0, 12 }, .radius = 13, .align = BARE_CENTER,
             .color = on ? L.accent : BARE_CLEAR, .hover = { .color = on ? L.accent : L.hover }, .animate = L.fast,
             .cursor = BARE_CURSOR_HAND, .focusable = true, .a11y = { .role = BARE_ROLE_RADIO, .label = label, .checked = on }) {
        c = bare_this().clicked;
        bare_text(label, .font = app.font, .size = 12, .weight = BARE_SEMIBOLD, .color = on ? L.on_accent : L.text, .nowrap = true);
    }
    return c;
}

static const char *part_word(const SgView *v) { return v->kind == STORE_PC ? "Drives" : "Folders"; }

static void top_band(SgView *v) {
    char name[300], full[ADDR_MAX];
    sg_name(v->kind, v->path, name, sizeof name);
    u8_for_view(full, sizeof full, v->path);
    bare_row(.width = BARE_GROW, .height = 54, .pad = { 0, 12, 0, 16 }, .gap = 10, .align = BARE_CENTER) {
        if (G.back_n && ui_icon_button(BARE_ID("sb_back"), IC_BACK, true, "Back to the last graph").clicked) sg_big_back();
        ui_icon(v->kind == STORE_PC ? IC_PC : v->kind == STORE_DRIVE ? IC_DRIVE : IC_FOLDER, 17, L.accent);
        t_(name, 17, L.text, true);
        bare_row(.width = BARE_GROW, .clip = true) { if (v->kind == STORE_FOLDER) t_(full, 12, L.muted, false); }
        bare_row(.gap = 2, .pad = { 2, 2, 2, 2 }, .radius = 15, .color = L.field, .border = 1, .border_color = L.hairline,
                 .a11y = { .role = BARE_ROLE_GROUP, .label = "Form of the graph" }) {
            for (int i = 0; i < SF_COUNT; i++)
                if (segment("sb_form", i, i == SF_PARTS ? part_word(v) : form_name[i], sg_b.form == i)) sg_big_form(i);
        }
        BareRect r = { 0 };
        BareState more = ui_icon_button(BARE_ID("sb_more"), IC_MORE, true, "More");
        r = more.rect;
        if (more.clicked) sg_menu_open(SM_MORE, r.x + r.w - 236, r.y + r.h + 4, v, NULL, 0);
        if (ui_icon_button(BARE_ID("sb_close"), IC_RESTORE, true, "Close the large view").clicked) sg_big_close(false);
    }
}

static void range_band(SgView *v) {
    static const char *const word[SR_COUNT] = { "Day", "Week", "Month", "3 months", "6 months", "Year", "All" };
    bare_row(.width = BARE_GROW, .height = 32, .pad = { 0, 20, 0, 16 }, .gap = 4, .align = BARE_CENTER) {
        if (sg_b.form != SF_CALENDAR)
            for (int i = 0; i < SR_COUNT; i++)
                if (segment("sb_range", i, word[i], !v->custom && v->range == i)) sg_set_range(v, i, 0.25f);
        bare_box(.width = BARE_GROW);
        if (v->in.scanning) {
            char num[32], msg[100];
            sg_count(num, sizeof num, v->in.files);
            snprintf(msg, sizeof msg, v->in.files == 1 ? "Reading the dates\xE2\x80\xA6 %s file" : "Reading the dates\xE2\x80\xA6 %s files", num);
            t_(msg, 11.5f, L.muted, false);
        } else if (v->in.failed && v->in.data && v->in.data->n) t_("Couldn't read this folder. The graph shows the last values.", 11.5f, L.muted, false);
        else if (sg_b.form == SF_TOTAL && v->in.data && v->in.data->recorded_from) {
            char s[40], line[100];
            sg_step_text(s, sizeof s, v->in.data->recorded_from, ST_DAY);
            snprintf(line, sizeof line, "Dashed: estimate from file dates. Recorded since %s", s);
            t_(line, 11.5f, L.muted, false);
        }
    }
}

static void figure(const char *label, const char *value, const char *more) {
    bare_column(.width = BARE_GROW, .height = 58, .pad = { 8, 10, 8, 12 }, .gap = 3, .radius = L.liquid ? 12.0f : 6.0f, .color = L.card, .border = 1,
                .border_color = L.card_border, .clip = true) {
        t_(label, 11, L.muted, false);
        bare_row(.gap = 7, .align = BARE_CENTER) {
            t_(value, 15, L.text, true);
            if (more && more[0]) t_(more, 11, L.muted, false);
        }
    }
}

static void figures(SgView *v) {
    const StoreData *d = v->in.data;
    if (!d || !d->n) return;
    char a[40], b[60], c[60];
    const StStats *s = &G.stats;
    bare_row(.width = BARE_GROW, .pad = { 4, 20, 8, 20 }, .gap = 8) {
        fmt_size(a, sizeof a, d->used);
        if (d->total) {
            char fr[32];
            fmt_size(fr, sizeof fr, d->total - d->used);
            snprintf(b, sizeof b, "%s free", fr);
        } else if (d->scan) {
            char num[32];
            sg_count(num, sizeof num, d->scan->files);
            snprintf(b, sizeof b, "%s %s", num, d->scan->files == 1 ? "file" : "files");
        } else b[0] = 0;
        figure("Used now", a, b);
        sg_delta(a, sizeof a, s->end - s->start);
        if (s->start > 1e6 && fabs(s->end - s->start) < s->start * 10) snprintf(b, sizeof b, "%+.0f%%", (s->end - s->start) / s->start * 100);
        else b[0] = 0;
        figure("Change", a, b);
        fmt_size(a, sizeof a, s->added);
        char came[32];
        sg_count(came, sizeof came, s->files);
        snprintf(b, sizeof b, "%s %s", came, s->files == 1 ? "file" : "files");
        figure("New files", d->scan ? a : "\xE2\x80\x93", d->scan ? b : "");
        fmt_size(a, sizeof a, s->removed);
        bool rec = d->recorded_from && G.p1 > (double)d->recorded_from;
        figure("Removed", !rec ? "\xE2\x80\x93" : s->removed ? a : "0", rec ? "" : "not recorded yet");
        if (s->best.t1) {
            sg_delta(a, sizeof a, s->best.end - s->best.start);
            sg_step_text(b, sizeof b, s->best.t0, ST_DAY);
            figure("Largest day", a, b);
        } else figure("Largest day", "\xE2\x80\x93", "");
        if (!G.forecast) figure("Forecast", "\xE2\x80\x93", "needs 3 days");
        else {
            sg_delta(a, sizeof a, G.per_day * 30);
            if (d->total && G.full_at > v->now) {
                gl_span_words(c, sizeof c, G.full_at - v->now);
                snprintf(b, sizeof b, "Full in about %s", c);
                snprintf(c, sizeof c, "%s a month", a);
                figure(b, c, "");
            } else {
                snprintf(c, sizeof c, "%s", a);
                figure("Usual month", c, d->total ? "not filling up" : "");
            }
        }
    }
}

/* ---- the lists ---------------------------------------------------------------------------------------------- */

static void list_band(SgView *v) {
    static const char *const step_name[ST_STEPS] = { "Hours", "Days", "Weeks", "Months" };
    bare_row(.width = BARE_GROW, .height = 38, .pad = { 0, 20, 0, 20 }, .gap = 6, .align = BARE_CENTER) {
        for (int i = 0; i < SL_COUNT; i++)
            if (segment("sb_tab", i, i == SL_PARTS ? part_word(v) : list_name[i], sg_b.list == i)) sg_big_list(i, -1, -1);
        bare_box(.width = 8);
        if (sg_b.sel) {
            char a[64], line[110];
            StStep st = sg_b.t1 - sg_b.t0 < DAY * 0.9 ? ST_HOUR : ST_DAY;
            sg_step_text(a, sizeof a, (int64_t)sg_b.t0, st);
            if (sg_b.t1 - sg_b.t0 > DAY * 1.5) {
                char b[64];
                sg_step_text(b, sizeof b, (int64_t)sg_b.t1 - 1, st);
                snprintf(line, sizeof line, "%s \xE2\x80\x93 %s", a, b);
            } else snprintf(line, sizeof line, "%s", a);
            if (sg_chip(BARE_ID("sb_sel"), IC_CLOSE, line, false, true, NULL)) sg_b.sel = false;
        }
        const StoreData *d = v->in.data;
        if (sg_b.list == SL_FILES && (sg_b.type >= 0 || sg_b.part >= 0) && d && d->scan) {
            char nm[80];
            if (sg_b.type >= 0) snprintf(nm, sizeof nm, "%s", sg_type_name[sg_b.type]);
            else if (sg_b.part < d->scan->part_n) part_name(d->scan, sg_b.part, nm, sizeof nm);
            else nm[0] = 0;
            if (sg_chip(BARE_ID("sb_only"), IC_CLOSE, nm, false, true, NULL)) sg_b.type = sg_b.part = -1;
        }
        bare_box(.width = BARE_GROW);
        if (sg_b.list == SL_LOG)
            for (int i = 0; i < ST_STEPS; i++)
                if (segment("sb_step", i, step_name[i], (int)G.step == i)) sg_b.step = sg_b.step == i ? -1 : i;
        if ((sg_b.list == SL_PARTS || sg_b.list == SL_TYPES)) {
            if (segment("sb_by", 0, "By growth", !G.by_size)) G.by_size = false;
            if (segment("sb_by", 1, "By size", G.by_size)) G.by_size = true;
        }
        BareBox fb = { .padding = 6, .radius = 13, .color = L.field, .border = 1, .border_color = L.hairline };
        if (G.filter_focus) {
            G.filter_focus = false;
            bare_focus(BARE_ID("sb_filter"));
            bare_edit(BARE_ID("sb_filter"), BARE_EDIT_SELECT_ALL);
        }
        bare_input(G.filter, sizeof G.filter, .id = BARE_ID("sb_filter"), .style = &fb, .width = 170, .size = 12, .caret = L.accent, .color = L.text,
                   .placeholder = "Find a name (Ctrl+F)", .label = "Find a name");
    }
}

static void bar(float share, BareColor c, float w) {
    bare_stack(.width = w, .height = 5, .radius = 2.5f, .color = L.track) {
        if (share > 0) bare_box(.width = fmaxf(w * sg_clamp(share, 0, 1), 3), .height = 5, .radius = 2.5f, .color = c);
    }
}

static void cell(float w, const char *s, BareColor c, bool right) {
    bare_row(.width = w, .clip = true, .justify = right ? BARE_END : BARE_START, .align = BARE_CENTER) { t_(s, 12, c, false); }
}

static void file_row(const StoreData *d, uint32_t key, int item, float pad, uint64_t top) {
    static wchar_t path[ADDR_MAX];
    const StItem *it = &d->scan->items[item];
    char name[500], dir[900] = "", sz[32], when[64];
    u8_for_view(name, sizeof name, d->scan->names + it->name);
    if (sg_item(d->scan, item, path, ADDR_MAX)) {
        wchar_t up[ADDR_MAX];
        size_t root = wcslen(d->scan->root);
        if (path_parent(path, up, ADDR_MAX) && wcslen(up) > root) u8_for_view(dir, sizeof dir, up + root + (up[root] == PLAT_SEP));
    }
    fmt_size(sz, sizeof sz, it->size);
    sg_step_text(when, sizeof when, it->at, ST_HOUR);
    bare_row(.id = BARE_IDI("sb_file", key), .width = BARE_GROW, .height = SUB_H, .pad = { 0, 12, 0, pad }, .gap = 12, .align = BARE_CENTER,
             .radius = 6, .hover = { .color = L.hover }, .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = name }) {
        BareState s = bare_this();
        if ((s.double_clicked || s.right_clicked) && sg_item(d->scan, item, path, ADDR_MAX)) {
            BareVec2 m = bare_mouse();
            const wchar_t *one[1] = { path };
            if (s.right_clicked) sg_menu_open(SM_FILE, m.x, m.y, &sg_big, path, 0);
            else ui_cmd_on(UC_OPEN, active_tab(), one, 1);
        }
        bare_box(.width = 8, .height = 8, .radius = 2, .color = it->type >= 1 && it->type <= 8 && it->type != 7 ? sg_hue(it->type == 8 ? 6 : it->type - 1) : sg_hue(-1));
        bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER, .clip = true) {
            t_(name, 12.5f, L.text, false);
            t_(dir, 11.5f, L.muted, false);
        }
        cell(120, when, L.muted, true);
        if (top) bar((float)((double)it->size / (double)top), sg_grow(), 90);
        cell(76, sz, L.text, true);
    }
}

static void step_row(SgView *v, int i, double top) {
    const StoreData *d = v->in.data;
    const StBucket *b = &G.steps[i];
    char when[64], ch[40], files[60] = "", who[340] = "", part[300] = "";
    double delta = b->end - b->start;
    sg_step_text(when, sizeof when, b->t0, G.step);
    sg_delta(ch, sizeof ch, delta);
    char count[32];
    sg_count(count, sizeof count, b->files);
    if (b->files) snprintf(files, sizeof files, "%s %s", count, b->files == 1 ? "file" : "files");
    if (d->scan && b->part >= 0) {
        part_name(d->scan, b->part, part, sizeof part);
        if (b->part == 0) snprintf(part, sizeof part, "This folder");
    }
    if (d->scan && b->item >= 0) u8_for_view(who, sizeof who, d->scan->names + d->scan->items[b->item].name);
    uint64_t gone = b->removed;
    bool open = is_open(b->t0);
    bare_row(.id = BARE_IDI("sb_row", (uint32_t)(b->t0 / 3600)), .width = BARE_GROW, .height = ROW_H, .pad = { 0, 12, 0, 8 }, .gap = 12, .align = BARE_CENTER,
             .radius = 6, .hover = { .color = L.hover }, .cursor = BARE_CURSOR_HAND, .focusable = true,
             .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = when, .value = ch }) {
        BareState s = bare_this();
        if (s.clicked) toggle_open(b->t0);
        if (s.right_clicked) { BareVec2 m = bare_mouse(); sg_menu_open(SM_PERIOD, m.x, m.y, v, NULL, b->t0); }
        if (s.hovered && b->t1 > b->t0) v->cur = ((double)b->t0 + (double)b->t1) * 0.5;
        ui_icon(open ? IC_CHEVRON_D : IC_CHEVRON_R, 10, L.muted);
        cell(150, when, L.text, false);
        bare_row(.width = 92, .justify = BARE_END) { t_(ch, 12.5f, L.text, true); }
        bar((float)(fabs(delta) / top), delta >= 0 ? sg_grow() : sg_shrink(), 110);
        cell(84, files, L.muted, true);
        bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER, .clip = true) {
            if (part[0]) t_(part, 12, L.text, false);
            if (who[0]) t_(who, 12, L.muted, false);
            if (gone) {
                char g[32], line[60];
                fmt_size(g, sizeof g, gone);
                snprintf(line, sizeof line, "%s removed", g);
                t_(line, 12, L.muted, false);
            }
        }
        char at[32];
        fmt_size(at, sizeof at, (uint64_t)fmax(b->end, 0));
        cell(76, at, L.muted, true);
    }
}

static void log_list(SgView *v, float scroll, float h) {
    const StoreData *d = v->in.data;
    double top = 1;
    for (int i = 0; i < G.step_n; i++) top = fmax(top, fabs(G.steps[i].end - G.steps[i].start));
    int a = 0, hi = G.row_n;            /* the first row in the view */
    while (a < hi) { int m = (a + hi) / 2; if (G.rows[m].y + ROW_H < scroll) a = m + 1; else hi = m; }
    if (a < G.row_n) bare_box(.height = fmaxf(G.rows[a].y, 0.01f));
    int i = a;
    for (; i < G.row_n && G.rows[i].y < scroll + h + ROW_H; i++) {
        const Row *r = &G.rows[i];
        if (r->kind == RK_STEP) step_row(v, r->i, top);
        else if (r->kind == RK_FILE) file_row(d, (uint32_t)i, r->i, 40, 0);
        else if (r->kind == RK_NOTE) {
            char when[64];
            sg_step_text(when, sizeof when, d->notes[r->i].at, ST_DAY);
            bare_row(.id = BARE_IDI("sb_note", (uint32_t)i), .width = BARE_GROW, .height = SUB_H, .pad = { 0, 12, 0, 8 }, .gap = 12, .align = BARE_CENTER,
                     .radius = 6, .hover = { .color = L.hover }, .cursor = BARE_CURSOR_HAND) {
                if (bare_this().clicked) sg_note(d->notes[r->i].at);
                ui_icon(IC_TAG, 11, L.warn);
                cell(150, when, L.muted, false);
                bare_row(.width = BARE_GROW, .clip = true) { t_(d->notes[r->i].text, 12.5f, L.text, false); }
            }
        } else if (r->kind == RK_PART) {
            const StChange *c = &d->changes[r->i];
            char ch[40], line[400];
            sg_delta(ch, sizeof ch, (double)c->delta);
            snprintf(line, sizeof line, "%s", c->name[0] ? c->name : "Files in this folder");
            bare_row(.width = BARE_GROW, .height = SUB_H, .pad = { 0, 12, 0, 40 }, .gap = 12, .align = BARE_CENTER) {
                ui_icon(IC_FOLDER, 12, L.muted);
                bare_row(.width = BARE_GROW, .clip = true) { t_(line, 12.5f, L.text, false); }
                cell(90, ch, L.text, true);
            }
        } else {
            bare_row(.id = BARE_IDI("sb_all", (uint32_t)i), .width = BARE_GROW, .height = SUB_H, .pad = { 0, 12, 0, 40 }, .align = BARE_CENTER, .radius = 6,
                     .hover = { .color = L.hover }, .cursor = BARE_CURSOR_HAND, .focusable = true, .a11y = { .role = BARE_ROLE_BUTTON, .label = "Show all files" }) {
                if (bare_this().clicked) {
                    sg_big_select((double)G.steps[r->i].t0, (double)G.steps[r->i].t1);
                    sg_big_list(SL_FILES, -1, -1);
                }
                t_("Show all files of this period", 12, L.accent, false);
            }
        }
    }
    float end = i < G.row_n ? G.rows[i].y : G.rows_h;
    if (G.rows_h - end > 0) bare_box(.height = G.rows_h - end);
}

static void group_list(SgView *v, float scroll, float h) {
    static wchar_t path[ADDR_MAX];
    const StoreData *d = v->in.data;
    bool types = sg_b.list == SL_TYPES, pc = v->kind == STORE_PC && !types;
    uint64_t top = 1;
    for (int i = 0; i < G.group_n; i++) { uint64_t x = G.by_size ? G.groups[i].bytes : G.groups[i].added; if (x > top) top = x; }
    int a = (int)(scroll / ROW_H), z = (int)((scroll + h) / ROW_H) + 2;
    if (z > G.group_n) z = G.group_n;
    if (a > z) a = z;
    if (a > 0) bare_box(.height = a * ROW_H);
    for (int i = a; i < z; i++) {
        const StGroup *g = &G.groups[i];
        char name[300], add[48], sz[32], files[48], share[24];
        if (types) snprintf(name, sizeof name, "%s", sg_type_name[g->id]);
        else part_name(d->scan, g->id, name, sizeof name);
        fmt_size(sz, sizeof sz, g->bytes);
        sg_delta(add, sizeof add, (double)g->added);
        char count[32];
        sg_count(count, sizeof count, g->added_files);
        snprintf(files, sizeof files, "%s new", count);
        snprintf(share, sizeof share, "%.0f%%", d->used ? (double)g->bytes / (double)d->used * 100 : 0);
        BareColor c = L.accent;
        if (types) c = g->id == 7 || !g->id || g->id > 8 ? sg_hue(-1) : sg_hue(g->id == 8 ? 6 : g->id - 1);
        bare_row(.id = BARE_IDI("sb_group", (uint32_t)g->id), .width = BARE_GROW, .height = ROW_H, .pad = { 0, 12, 0, 8 }, .gap = 12, .align = BARE_CENTER,
                 .radius = 6, .hover = { .color = L.hover }, .cursor = BARE_CURSOR_HAND, .focusable = true,
                 .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = name, .value = add }) {
            BareState s = bare_this();
            bool dir = !types && part_path(d, g->id, path, ADDR_MAX);
            StoreKind k;
            if (s.right_clicked && dir) { BareVec2 m = bare_mouse(); sg_menu_open(SM_FOLDER, m.x, m.y, v, path, g->id); }
            else if (s.clicked) {
                if (dir && ui_storage_place_of(path, &k)) sg_big_go(k, path);
                else sg_big_list(SL_FILES, types ? g->id : -1, types ? -1 : g->id);
            }
            if (types) bare_box(.width = 10, .height = 10, .radius = 2, .color = c);
            else ui_icon(pc ? IC_DRIVE : g->id ? IC_FOLDER : IC_DOC, 13, L.muted);
            bare_row(.width = BARE_GROW, .clip = true) { t_(name, 12.5f, L.text, false); }
            cell(80, files, L.muted, true);
            cell(90, g->added ? add : "\xE2\x80\x93", L.text, true);
            bar((float)((double)(G.by_size ? g->bytes : g->added) / (double)top), c, 130);
            cell(76, sz, G.by_size ? L.text : L.muted, true);
            cell(40, share, L.muted, true);
            ui_icon(dir ? IC_CHEVRON_R : 0x20, 10, L.muted);
        }
        if (i + 1 >= z && G.group_n > z) bare_box(.height = (G.group_n - z) * ROW_H);
        if (G.key == 0) break;          /* a click went to another place: the groups are not valid now */
    }
}

static void files_list(SgView *v, float scroll, float h) {
    const StoreData *d = v->in.data;
    uint64_t top = G.file_n ? d->scan->items[G.files[0]].size : 1;
    int a = (int)(scroll / SUB_H), z = (int)((scroll + h) / SUB_H) + 2;
    if (z > G.file_n) z = G.file_n;
    if (a > z) a = z;
    if (a > 0) bare_box(.height = a * SUB_H);
    for (int i = a; i < z; i++) file_row(d, (uint32_t)i, G.files[i], 8, top ? top : 1);
    if (G.file_n > z) bare_box(.height = (G.file_n - z) * SUB_H);
}

static void list(SgView *v) {
    const StoreData *d = v->in.data;
    bare_column(.id = BARE_ID("sb_list"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .pad = { 0, 12, 8, 12 },
                .a11y = { .role = BARE_ROLE_LIST, .label = list_name[sg_b.list] }) {
        BareState s = bare_this();
        float h = s.rect.h > 0 ? s.rect.h : 400;
        if (!d || !d->n) continue;
        /* A click in this frame brought new data or another list: the rows are of the old one. A group of Folders is not a
         * type of Types. */
        if (d != G.data || G.list != sg_b.list) { bare_wake(); continue; }
        bool need = sg_b.list != SL_LOG;
        if (need && !d->scan) { waiting(v, "Reading the dates of the files\xE2\x80\xA6"); continue; }
        int n = sg_b.list == SL_LOG ? G.row_n : sg_b.list == SL_FILES ? G.file_n : G.group_n;
        if (!n) {
            bare_column(.width = BARE_GROW, .pad = { 26, 0, 0, 0 }, .align = BARE_CENTER, .gap = 6) {
                t_(G.filter[0] ? "Nothing matches the name." : v->in.scanning && !d->scan ? "Reading the dates of the files\xE2\x80\xA6" :
                   "Nothing changed in this period.", 13, L.muted, false);
            }
            continue;
        }
        if (sg_b.list == SL_LOG) log_list(v, s.scroll.y, h);
        else if (sg_b.list == SL_FILES) files_list(v, s.scroll.y, h);
        else group_list(v, s.scroll.y, h);
    }
}

/* ---- the note and the limit --------------------------------------------------------------------------------- */

static void dialog_done(SgView *v) {
    if (sg_b.dialog == SD_NOTE) {
        store_note(v->kind, v->path, sg_b.note_at, sg_b.field);
        sg_b.dialog = SD_NONE;
        return;
    }
    uint64_t bytes = 0;
    if (sg_b.field[0] && !st_parse_size(sg_b.field, fmt_size_is_binary(), &bytes)) {
        snprintf(sg_b.err, sizeof sg_b.err, "Type a size, for example 500 GB.");
        return;
    }
    store_set_limit(v->kind, v->path, bytes);
    sg_b.dialog = SD_NONE;
}

static void dialog(SgView *v, BareRect panel) {
    if (!sg_b.dialog) return;
    bool note = sg_b.dialog == SD_NOTE;
    if (bare_box(.id = BARE_ID("sb_dim"), .position = BARE_ABSOLUTE, .x = panel.x, .y = panel.y, .width = panel.w, .height = panel.h,
                 .radius = L.liquid ? 14.0f : 8.0f, .color = BARE_RGBA(0, 0, 0, 90)).clicked) { sg_b.dialog = SD_NONE; return; }
    float w = 400;
    bare_column(.id = BARE_ID("sb_dialog"), .position = BARE_ABSOLUTE, .x = panel.x + (panel.w - w) * 0.5f, .y = panel.y + panel.h * 0.28f, .width = w,
                .padding = 18, .gap = 12, .radius = L.liquid ? 16.0f : 8.0f, .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },
                .color = L.liquid ? BARE_CLEAR : L.bar, .border = 1, .border_color = L.edge, .shadow = L.float_shadow,
                .a11y = { .role = BARE_ROLE_DIALOG, .label = note ? "Note" : "Limit" }) {
        char head[120], when[64];
        if (note) {
            sg_step_text(when, sizeof when, sg_b.note_at, ST_DAY);
            snprintf(head, sizeof head, "Note for %s", when);
        } else snprintf(head, sizeof head, "Tell me when it passes a size");
        t_(head, 15, L.text, true);
        BareBox fb = { .padding = 9, .radius = L.liquid ? 12.0f : 4.0f, .color = L.field, .border = 1, .border_color = L.hairline };
        if (sg_b.field_focus) {             /* before the field: Bare removes the focus of a field that it did not see yet */
            sg_b.field_focus = false;
            bare_focus(BARE_ID("sb_field"));
            bare_edit(BARE_ID("sb_field"), BARE_EDIT_SELECT_ALL);
        }
        BareState f = bare_input(sg_b.field, sizeof sg_b.field, .id = BARE_ID("sb_field"), .style = &fb, .width = BARE_GROW, .size = 13, .caret = L.accent,
                                 .color = L.text, .placeholder = note ? "For example: moved the videos here" : "For example: 500 GB",
                                 .label = note ? "The text of the note" : "The limit");
        if (f.changed) sg_b.err[0] = 0;
        if (sg_b.err[0]) t_(sg_b.err, 12, L.danger, false);
        else if (!note) t_("Leave it empty for no limit.", 12, L.muted, false);
        else t_("Leave it empty to remove the note.", 12, L.muted, false);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            bool no = ui_button(BARE_ID("sb_no"), 0, "Cancel", true, false).clicked;
            bool ok = ui_button(BARE_ID("sb_ok"), 0, "Save", true, true).clicked;
            if (no) sg_b.dialog = SD_NONE;
            else if (ok || f.submitted) dialog_done(v);
        }
    }
}

/* ---- export and summary ------------------------------------------------------------------------------------- */

bool sg_export(SgView *v, const wchar_t *to) {
    static wchar_t dir[ADDR_MAX], file[ADDR_MAX];
    const StoreData *d = v->in.data;
    if (!d || !d->n) return false;
    StoreData *hold = v->in.data;       /* a reference: the picker can let frames run */
    plat_atomic_inc(&hold->refs);
    TlView a = tl_axis_target(&v->ax);
    bool sel = v == &sg_big && sg_b.sel;
    double p0 = fmax(sel ? sg_b.t0 : a.t0, v->first), p1 = sel ? sg_b.t1 : fmin(a.t1, v->now + 1);
    char name[300], date[24], leaf[380];
    sg_name(v->kind, v->path, name, sizeof name);
    bool ok = to ? wcslen(to) < ADDR_MAX : shell_pick_folder(v->kind == STORE_FOLDER ? v->path : NULL, dir, ADDR_MAX);
    if (ok && to) wcscpy(dir, to);
    if (ok) {
        for (char *c = name; *c; c++) if (strchr("\\/:*?\"<>|", *c)) *c = '_';
        size_t cut = strlen(name);      /* a file name has 255 characters at most */
        if (cut > 150) { for (cut = 150; cut && ((uint8_t)name[cut] & 0xC0) == 0x80; cut--) {} name[cut] = 0; }
        st_date(date, sizeof date, (int64_t)v->now, false, sg_utc_off());
        size_t len = 0;
        char *csv = st_csv(hold->pts, hold->n, hold->scan, p0, p1, st_step_for(p1 - p0), sg_utc_off(), &len);
        PlatFile *f = NULL;
        for (int i = 1; csv && !f && i < 100; i++) {        /* never over a file that exists */
            wchar_t w[400];
            if (i == 1) snprintf(leaf, sizeof leaf, "Storage of %s %s.csv", name, date);
            else snprintf(leaf, sizeof leaf, "Storage of %s %s (%d).csv", name, date, i);
            w_from_u8(w, countof(w), leaf, -1);
            if (!path_join(file, ADDR_MAX, dir, w)) break;
            f = plat_file_open(file, PLAT_OPEN_WRITE | PLAT_CREATE_NEW);
        }
        ok = f && plat_file_write_all(f, csv, (uint32_t)len);
        if (f) plat_file_close(f);
        free(csv);
        if (ok) app_toast("Saved %s", leaf);
        else app_toast("Couldn't save the table. Check the permissions and free space.");
    }
    store_data_free(hold);
    return ok;
}

void sg_copy(SgView *v) {
    const StoreData *d = v->in.data;
    if (!d || !d->n) return;
    char name[300], used[32], total[32], delta[40], add[32], from[64], to[64], out[1600];
    sg_name(v->kind, v->path, name, sizeof name);
    fmt_size(used, sizeof used, d->used);
    fmt_size(total, sizeof total, d->total);
    sg_delta(delta, sizeof delta, G.stats.end - G.stats.start);
    fmt_size(add, sizeof add, G.stats.added);
    sg_step_text(from, sizeof from, (int64_t)fmax(G.p0, v->first), ST_DAY);
    sg_step_text(to, sizeof to, (int64_t)fmin(G.p1, v->now), ST_DAY);
    int n = snprintf(out, sizeof out, "%s: %s used%s%s\n%s to %s: %s", name, used, d->total ? " of " : "", d->total ? total : "", from, to, delta);
    if (d->scan) n += snprintf(out + n, sizeof out - (size_t)n, G.stats.files == 1 ? ", %u new file (%s)" : ", %u new files (%s)",
                               G.stats.files, add);
    if (d->total && G.forecast && G.full_at > v->now) {
        char w[40];
        gl_span_words(w, sizeof w, G.full_at - v->now);
        n += snprintf(out + n, sizeof out - (size_t)n, "\nFull in about %s", w);
    }
    if (d->scan) {
        int f[5], c = st_files(d->scan, G.p0, G.p1, -1, -1, f, 5);
        for (int i = 0; i < c && n < (int)sizeof out - 300; i++) {
            char nm[200], sz[32];
            u8_for_view(nm, sizeof nm, d->scan->names + d->scan->items[f[i]].name);
            fmt_size(sz, sizeof sz, d->scan->items[f[i]].size);
            n += snprintf(out + n, sizeof out - (size_t)n, "\n  %s  %s", sz, nm);
        }
    }
    bare_set_clipboard(out);
    app_toast("Summary copied");
}

/* ---- the view ----------------------------------------------------------------------------------------------- */

static void keys(SgView *v) {
    BareId f = bare_focused();
    bool field = f == BARE_ID("sb_filter") || f == BARE_ID("sb_field");
    if (bare_key_pressed(BARE_KEY_ESCAPE)) {
        if (sg_b.dialog) sg_b.dialog = SD_NONE;
        else if (field && G.filter[0]) G.filter[0] = 0;
        else if (field) bare_focus(0);
        else if (sg_b.sel) sg_b.sel = false;
        else if (!sg_big_back()) sg_big_close(false);
        return;
    }
    if (sg_b.dialog) return;
    if (bare_key_down(BARE_KEY_CTRL) && bare_key_pressed(BARE_KEY_F)) { G.filter_focus = true; bare_wake(); return; }
    if (field) return;
    if (bare_key_pressed(BARE_KEY_BACKSPACE)) { sg_big_back(); return; }
    if (bare_key_pressed(BARE_KEY_F5)) { store_calculate(v->kind, v->path); return; }
    for (int i = 0; i < SF_COUNT; i++) if (bare_key_pressed((BareKey)(BARE_KEY_1 + i)) && !bare_key_down(BARE_KEY_CTRL)) sg_big_form(i);
    TlView a = tl_axis_target(&v->ax);
    double span = a.t1 - a.t0, d = 0;
    if (bare_key_pressed(BARE_KEY_LEFT)) d = -span * 0.25;
    if (bare_key_pressed(BARE_KEY_RIGHT)) d = span * 0.25;
    if (d != 0) { tl_axis_set(&v->ax, (TlView){ a.t0 + d, a.t1 + d }, app_reduced_motion() ? 0 : 0.18f); v->custom = true; }
    bool in = bare_key_pressed(BARE_KEY_EQUALS), out = bare_key_pressed(BARE_KEY_MINUS);
    if (in || out) { tl_axis_zoom_at(&v->ax, 0.5f, in ? 1.6 : 1 / 1.6, app_reduced_motion() ? 0 : 0.18f); v->custom = true; }
    if (bare_key_pressed(BARE_KEY_HOME)) sg_set_range(v, SR_ALL, 0.25f);
    if (bare_key_pressed(BARE_KEY_END)) { tl_axis_set(&v->ax, (TlView){ v->now - span, v->now }, app_reduced_motion() ? 0 : 0.2f); v->custom = true; }
}

static void content(SgView *v, float h) {
    top_band(v);
    range_band(v);
    float gh = sg_clamp(h * 0.40f, 200, 420);
    graph(v, gh);
    legend(v);
    figures(v);
    bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
    list_band(v);
    list(v);
}

void sg_big_draw(void) {
    SgView *v = &sg_big;
    float target = sg_b.on ? 1.0f : 0.0f, dt = fminf(bare_dt(), 0.05f);
    if (app_reduced_motion()) sg_b.p = target;
    else if (sg_b.p < target) sg_b.p = fminf(1, sg_b.p + dt / 0.26f);
    else if (sg_b.p > target) sg_b.p = fmaxf(0, sg_b.p - dt / 0.26f);
    if (sg_b.p != target) bare_wake();
    if (sg_b.p <= 0) return;
    float p = sg_b.p, e = 1 - (1 - p) * (1 - p) * (1 - p), W = (float)app.win.x, H = (float)app.win.y;
    float pw = fminf(W - 32, fmaxf(980, W * 0.84f)), ph = fminf(H - 32, fmaxf(620, H * 0.86f));
    BareRect to = { (W - pw) * 0.5f, (H - ph) * 0.5f, pw, ph };
    BareRect from = sg_b.from.w > 8 ? sg_b.from : (BareRect){ to.x + to.w * 0.1f, to.y + to.h * 0.1f, to.w * 0.8f, to.h * 0.8f };
    BareRect r = { from.x + (to.x - from.x) * e, from.y + (to.y - from.y) * e, from.w + (to.w - from.w) * e, from.h + (to.h - from.h) * e };
    bool full = sg_b.on && p >= 1;
    if (bare_box(.id = BARE_ID("sb_scrim"), .position = BARE_ABSOLUTE, .x = 0, .y = 0, .width = W, .height = H,
                 .color = BARE_RGBA(0, 0, 0, (uint8_t)(115 * e))).clicked && full) sg_big_close(false);
    if (sg_b.on) {
        store_show(1, v->kind, v->path, true);
        sg_pull(v);
        numbers(v);
    }
    bare_column(.id = BARE_ID("sb_panel"), .position = BARE_ABSOLUTE, .x = r.x, .y = r.y, .width = r.w, .height = r.h, .radius = L.liquid ? 14.0f : 8.0f,
                .clip = true, .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_CLEAR : L.panel, .border = 1,
                .border_color = L.edge, .shadow = L.float_shadow, .opacity = sg_b.from.w > 8 ? 1.0f : fmaxf(e, 0.01f),
                .a11y = { .role = BARE_ROLE_DIALOG, .label = "Storage graph" }) {
        if (sg_b.on) {
            float fade = sg_clamp((e - 0.35f) / 0.65f, 0, 1);
            StoreData *hold = v->in.data;       /* a click can bring another place: the rows of this frame still use this one */
            if (hold) plat_atomic_inc(&hold->refs);
            bare_column(.width = to.w, .height = to.h, .offset = { to.x - r.x, to.y - r.y }, .opacity = fade > 0.001f ? fade : BARE_ZERO) { content(v, to.h); }
            store_data_free(hold);
        }
    }
    if (!full) return;
    bool over = (v->hover || v->kact) && !v->drag && !sg_b.dialog && !ui_storage_menu_shown();
    if (over && sg_b.form == SF_CALENDAR && v->cur > 0) {
        TlAxis keep = v->ax;            /* a day is the step of the calendar */
        v->ax.view = (TlView){ v->cur - 20 * DAY, v->cur + 20 * DAY };
        v->ax.tw.kind = 0;
        sg_hit(v);
        v->ax = keep;
    }
    if (over && v->cur <= v->now && v->hit_data) {
        float y = v->rect.y + v->base - 6;
        sg_card(v, y + 150 > H ? v->rect.y - 10 : y);
    }
    dialog(v, to);
    if (!ui_storage_menu_shown()) keys(v);
}

void sg_big_quit(void) {
    sg_free_view(&sg_big);
    while (G.back_n) free(G.back[--G.back_n].path);
    free(G.steps);
    free(G.rows);
    free(G.groups);
    free(G.stack);
    G.steps = NULL, G.rows = NULL, G.groups = NULL, G.stack = NULL;
}
