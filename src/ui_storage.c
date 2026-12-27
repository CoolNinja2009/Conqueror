/* ui_storage.c: the strip of the storage graph, its drop-down, the menus and the commands (see ui_storage.h).
 *
 * The strip is a row above the file list: the drop-down, the range, the graph with the maximum, the size and the button of the
 * large view. The time axis is the one of the Git timeline (TlAxis in gitlog.h). */
#include "ui_storage_int.h"
#include "db.h"
#include "sizes.h"
#include "ui_commands.h"
#include "ui_timeline.h"
#include "util.h"
#include "plat/plat_file.h"
#include "plat/plat_text.h"
#include "plat/plat_time.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define STRIP_H (L.compact ? 44.0f : 56.0f)
#define CARD_W 280.0f
#define DAY 86400.0

const char *const sg_range_name[SR_COUNT] = { "Past day", "Past week", "Past month", "Past 3 months", "Past 6 months", "Past year", "All" };
static const char *const range_code[SR_COUNT] = { "day", "week", "month", "3m", "6m", "year", "all" };
static const double range_span[SR_COUNT] = { DAY, 7 * DAY, 30 * DAY, 91 * DAY, 182 * DAY, 365 * DAY, 0 };

SgView sg_strip, sg_big;

static struct {
    bool loaded, on, git_default;
    int range;                          /* the range of new places */
    uint64_t frame, strip_frame;        /* equal: the strip is in this frame */
    uint32_t uid, nav;                  /* the page of the large view: it closes with it */
    wchar_t root[1024];                 /* the repository of `git` */
    bool git, root_known;
    double card_since;
    bool card;
    /* the menu */
    SgMenu menu;
    float mx, my;
    uint64_t menu_frame;
    SgView *mv;
    wchar_t *mpath;
    int64_t mat;
    wchar_t mroot[1024];
    wchar_t *export_to;                 /* an export that waits for the files. Empty: ask for the folder */
} S;

/* ---- small helpers ------------------------------------------------------------------------------------------ */

float sg_clamp(float v, float a, float b) { return v < a ? a : v > b ? b : v; }

int sg_utc_off(void) {
    static int off;
    static double at = -1e9;
    double now = bare_time();
    if (now - at < 60) return off;
    at = now;
    time_t t = time(NULL);
    struct tm *u = gmtime(&t), g;       /* the UI thread is the only caller */
    if (!u) return off;
    g = *u;
    g.tm_isdst = -1;
    time_t back = mktime(&g);
    if (back != (time_t)-1) off = (int)(t - back);
    return off;
}

static void load(void) {
    if (S.loaded) return;
    S.loaded = true;
    S.on = db_get_bool("storage.show", true);
    S.git_default = db_get_bool("strip.git_first", true);
    S.range = SR_YEAR;
    char v[32];
    if (db_get_text("storage.range", v, sizeof v))
        for (int i = 0; i < SR_COUNT; i++) if (!strcmp(v, range_code[i])) S.range = i;
}

bool ui_storage_on(void) { load(); return S.on; }
void ui_storage_set_on(bool on) {
    load();
    S.on = on;
    db_set_bool("storage.show", on);
    bare_wake();
}
bool ui_storage_git_default(void) { load(); return S.git_default; }
void ui_storage_git_default_set(bool git) {
    load();
    S.git_default = git;
    S.root_known = false;
    db_set_bool("strip.git_first", git);
    bare_wake();
}

static void root_key(const wchar_t *root, char *out, size_t cap) {
    wchar_t w[1024];
    char u[3100];
    size_t n = wcslen(root);
    if (n >= countof(w)) n = countof(w) - 1;
    wmemcpy(w, root, n);
    w[n] = 0;
    plat_path_fold(w, -1);
    u8_from_w(u, sizeof u, w, -1);
    snprintf(out, cap, "strip.view:%s", u);
}

bool ui_storage_git_first(const wchar_t *root) {
    load();
    if (!S.on) return true;
    if (!S.root_known || wcscmp(root, S.root)) {
        char key[3200], v[16];
        root_key(root, key, sizeof key);
        S.git = db_get_text(key, v, sizeof v) ? !strcmp(v, "git") : S.git_default;
        S.root_known = wcslen(root) < countof(S.root);
        if (S.root_known) wcscpy(S.root, root);
    }
    return S.git;
}

void ui_storage_choose_git(const wchar_t *root, bool git) {
    char key[3200];
    load();
    root_key(root, key, sizeof key);
    db_set_text(key, git ? "git" : "storage");
    S.root_known = false;
    if (git && !ui_timeline_on()) ui_timeline_set_on(true);
    if (!git && !S.on) ui_storage_set_on(true);
    bare_wake();
}

void sg_name(StoreKind kind, const wchar_t *path, char *out, int cap) {
    if (kind == STORE_PC) { snprintf(out, (size_t)cap, W_PC); return; }
    if (kind == STORE_DRIVE) {
        Drive d[DRIVES_MAX];
        int n = shell_drives(d, DRIVES_MAX);
        for (int i = 0; i < n; i++) if (!plat_path_cmp(d[i].root, path)) { snprintf(out, (size_t)cap, "%s", d[i].label); return; }
    }
    u8_for_view(out, cap, path_leaf(path));
}

const wchar_t *sg_item(const StScan *s, int i, wchar_t *out, int cap) {
    return s && i >= 0 && i < s->n && st_item_path(s, &s->items[i], out, cap) ? out : NULL;
}

void sg_count(char *out, int cap, uint64_t n) {
    char d[24];
    int len = snprintf(d, sizeof d, "%llu", (unsigned long long)n), k = 0;
    for (int i = 0; i < len && k < cap - 2; i++) {
        if (i && (len - i) % 3 == 0) out[k++] = ',';
        out[k++] = d[i];
    }
    out[k] = 0;
}

void sg_delta(char *out, int cap, double d) {
    char v[32];
    fmt_size(v, sizeof v, (uint64_t)fabs(d));
    snprintf(out, (size_t)cap, "%s%s", fabs(d) < 1 ? "" : d > 0 ? "+" : "\xE2\x88\x92", v);
}

static const char *const month_name[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
static const char *const month_long[12] = { "January", "February", "March", "April", "May", "June", "July", "August", "September",
                                            "October", "November", "December" };
static const char *const day_name[7] = { "Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun" };

static void parts_of(int64_t t, int *y, int *m, int *d, int *h, int *min) {
    char s[40];
    st_date(s, sizeof s, t, true, sg_utc_off());
    if (sscanf(s, "%d-%d-%d %d:%d", y, m, d, h, min) != 5) *y = 1970, *m = *d = 1, *h = *min = 0;
}

void sg_step_text(char *out, int cap, int64_t t0, StStep step) {
    int y, m, d, h, mi, ny, nm, nd, nh, nmi;
    parts_of(t0, &y, &m, &d, &h, &mi);
    parts_of((int64_t)time(NULL), &ny, &nm, &nd, &nh, &nmi);
    char year[8] = "";
    if (y != ny) snprintf(year, sizeof year, ", %d", y);
    int64_t days = (st_step_start(t0, ST_DAY, sg_utc_off()) + sg_utc_off()) / 86400;
    const char *wd = day_name[((days + 3) % 7 + 7) % 7];
    if (step == ST_HOUR) snprintf(out, (size_t)cap, "%s %d%s, %02d:%02d", month_name[m - 1], d, year, h, mi);
    else if (step == ST_DAY) snprintf(out, (size_t)cap, "%s, %s %d%s", wd, month_name[m - 1], d, year);
    else if (step == ST_MONTH) snprintf(out, (size_t)cap, "%s %d", month_long[m - 1], y);
    else {
        int y2, m2, d2;
        parts_of(t0 + 6 * 86400, &y2, &m2, &d2, &h, &mi);
        if (m2 == m) snprintf(out, (size_t)cap, "%s %d\xE2\x80\x93%d%s", month_name[m - 1], d, d2, year);
        else snprintf(out, (size_t)cap, "%s %d\xE2\x80\x93%s %d%s", month_name[m - 1], d, month_name[m2 - 1], d2, year);
    }
}

/* ---- the colours --------------------------------------------------------------------------------------------- */

BareColor sg_color(const SgView *v) {
    if (app.high_contrast) return L.text;
    const StoreData *d = v->in.data;
    return d && d->total ? ui_fill_color((float)((double)d->used / (double)d->total)) : L.accent;
}

/* The colours of the chart palette (docs/plans/m25-storage-graph.md), checked for colour blindness in this order. */
BareColor sg_hue(int i) {
    static const uint32_t light[8] = { 0x257de0, 0xf47230, 0x00b894, 0xf2a600, 0xee7fac, 0x008a17, 0x6a4ce2, 0xec4647 };
    static const uint32_t dark[8] = { 0x338ced, 0xe76624, 0x00a888, 0xd28e05, 0xe24d8b, 0x0aac23, 0x9887ef, 0xeb6263 };
    if (i < 0 || i > 7) return L.dark ? BARE_RGB(120, 128, 140) : BARE_RGB(150, 156, 166);
    uint32_t c = L.dark ? dark[i] : light[i];
    return BARE_RGB((c >> 16) & 255, (c >> 8) & 255, c & 255);
}
BareColor sg_grow(void) { return app.high_contrast ? L.text : sg_hue(0); }
BareColor sg_shrink(void) { return app.high_contrast ? L.muted : sg_hue(1); }

/* ---- a view -------------------------------------------------------------------------------------------------- */

void sg_free_view(SgView *v) {
    store_data_free(v->in.data);
    free(v->path);
    sg_free(&v->cv);
    memset(v, 0, sizeof *v);
}

void sg_place(SgView *v, StoreKind kind, const wchar_t *path) {
    if (!path) path = L"";
    if (v->kind == kind && v->path && !wcscmp(v->path, path)) return;
    store_data_free(v->in.data);
    free(v->path);
    SgCanvas cv = v->cv;
    BareRect r = v->rect;
    memset(v, 0, sizeof *v);
    v->cv = cv;
    v->rect = r;
    v->kind = kind;
    v->path = w_dup(path);
    v->in.loading = true;
    v->rev = ~0ull;
    load();
    v->range = S.range;                 /* the drop-down shows it before the first data */
}

/* The number of a part belongs to one scan: a new scan can have other numbers. */
static void keep_part(const StScan *was, const StScan *is) {
    int part = sg_b.part;
    if (part <= 0 || was == is) return;
    sg_b.part = -1;
    if (!was || !is || part >= was->part_n) return;
    for (int i = 1; i < is->part_n; i++)
        if (!wcscmp(is->names + is->parts[i].name, was->names + was->parts[part].name)) { sg_b.part = i; return; }
}

static void set_range(SgView *v, int range, float secs);

void sg_pull(SgView *v) {
    v->now = (double)time(NULL);
    uint64_t rev = store_revision();
    if (rev != v->rev) {
        v->rev = rev;
        StoreInfo in;
        store_get(v->kind, v->path, &in);
        if (v == &sg_big) keep_part(v->in.data ? v->in.data->scan : NULL, in.data ? in.data->scan : NULL);
        store_data_free(v->in.data);
        v->in = in;
        v->hit_data = NULL;
    }
    const StoreData *d = v->in.data;
    v->first = d && d->n ? (double)d->pts[0].at : v->now;
    v->tmin = fmin(v->first, v->now - DAY);
    v->tmax = v->now;
    double per_day, full;               /* the large view goes on into the future */
    if (v == &sg_big && sg_b.future && sg_b.form == SF_TOTAL && d && d->n && v->now - v->first > 3 * DAY &&
        st_forecast(d->pts, d->n, v->now, d->total, &per_day, &full))
        v->tmax = full > v->now ? fmin(full + 20 * DAY, v->now + 730 * DAY) : v->now + 180 * DAY;
    if (d && d->n && !v->set) {
        /* The first data of a place can come before its scan: then the estimate moves the start, and the range is set again. */
        v->set = d->n > 2 || (d->scan && !v->in.scanning);
        if (!v->custom) set_range(v, v->range, 0);      /* in each frame until the scan ends: it must not ask for a frame */
    }
}

static void set_range(SgView *v, int range, float secs) {
    v->range = range;
    v->custom = false;
    double span = range_span[range] > 0 ? range_span[range] : v->now - v->tmin, lead = 0;
    if (v->tmax > v->now) lead = fmin(span * 0.22, v->tmax - v->now);
    double from = fmax(v->now - span, v->tmin);
    TlView to = { from, v->now + lead };
    tl_axis_bounds(&v->ax, v->tmin, v->tmax, fmaxf(v->xw, 40));
    tl_axis_set(&v->ax, to, app_reduced_motion() ? 0 : secs);
}

void sg_set_range(SgView *v, int range, float secs) {
    set_range(v, range, secs);
    bare_wake();
}

static void user_range(SgView *v, int range) {
    sg_set_range(v, range, 0.25f);
    if (S.range != range) {
        S.range = range;
        db_set_text("storage.range", range_code[range]);
    }
}

void sg_range_text(const SgView *v, char *out, int cap) {
    if (!v->custom) { snprintf(out, (size_t)cap, "%s", sg_range_name[v->range]); return; }
    TlView t = tl_axis_target(&v->ax);
    gl_span_words(out, cap, t.t1 - t.t0);
}

double sg_time(const SgView *v, float x) {
    TlView a = v->ax.view;
    return a.t0 + (a.t1 - a.t0) * (x - v->x0) / fmaxf(v->xw, 1);
}
float sg_x(const SgView *v, double t) {
    TlView a = v->ax.view;
    double span = a.t1 - a.t0;
    return v->x0 + (span > 0 ? (float)((t - a.t0) / span * v->xw) : 0);
}
float sg_y(const SgView *v, double bytes) {
    double span = v->yhi - v->ylo;
    return v->base - (span > 0 ? (float)((bytes - v->ylo) / span) : 0) * (v->base - v->top);
}

void sg_scale(SgView *v, double lo, double hi) {
    if (hi <= lo) hi = lo + 1;
    v->ymin = lo, v->ymax = hi;
    if (v->yhi <= v->ylo || app_reduced_motion()) { v->ylo = lo, v->yhi = hi; return; }
    double k = 1 - exp(-(double)fminf(bare_dt(), 0.05f) * 16), span = hi - lo;
    v->ylo += (lo - v->ylo) * k;
    v->yhi += (hi - v->yhi) * k;
    if (fabs(v->ylo - lo) + fabs(v->yhi - hi) < span * 0.002) v->ylo = lo, v->yhi = hi;
    else bare_wake();
}

/* The part of the points in the view: the first point that can be on the screen. */
static int first_in(const StPoint *p, int n, double t) {
    int lo = 0, hi = n;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if ((double)p[mid].at < t) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

void sg_total(SgView *v, float width, bool future) {
    const StoreData *d = v->in.data;
    if (!d || !d->n) return;
    BareColor c = sg_color(v);
    TlView a = v->ax.view;
    double from = fmax(a.t0, v->first), to = fmin(a.t1, v->now);
    float dash = width > 1.8f ? 7.0f : 5.0f, path = 0;
    if (from < to || d->n == 1) {
        /* An area under the line. The estimate has less colour than the recorded part. */
        float low = app.high_contrast ? 0.1f : L.dark ? 0.10f : 0.08f, high = app.high_contrast ? 0.2f : L.dark ? 0.42f : 0.34f;
        float px = sg_x(v, from), py = sg_y(v, st_value(d->pts, d->n, from));
        int i = first_in(d->pts, d->n, from);
        bool est = i < d->n && (d->pts[i].src == ST_ESTIMATE || (i && d->pts[i - 1].src == ST_ESTIMATE));
        for (;; i++) {
            bool last = i >= d->n || (double)d->pts[i].at >= to;
            float x, y;
            if (last) x = sg_x(v, to), y = sg_y(v, st_value(d->pts, d->n, to));
            else x = sg_x(v, (double)d->pts[i].at), y = sg_y(v, (double)d->pts[i].used);
            bool e = i < d->n ? d->pts[i].src == ST_ESTIMATE || (i && d->pts[i - 1].src == ST_ESTIMATE) : false;
            /* Points on the same pixel are one point. */
            if (!last && e == est && x - px < 0.5f && fabsf(y - py) < 0.5f) continue;
            if (x > px) sg_area(&v->cv, px, py, x, y, v->base, v->base, c, est ? low * 0.8f : low, est ? high * 0.55f : high);
            sg_line(&v->cv, px, py, x, y, width, c, 1, path, e ? dash : 0);
            path += sqrtf((x - px) * (x - px) + (y - py) * (y - py));
            px = x, py = y;
            est = e;
            if (last) break;
        }
        if ((v->now - a.t1) * v->xw < 3 * (a.t1 - a.t0)) {   /* now. The clock can be some pixels ahead of the view */
            if (!app.high_contrast) sg_dot(&v->cv, px, py, width + 3.5f, c, 0.22f);
            sg_dot(&v->cv, px, py, width + 0.6f, c, 1);
        }
    }
    double day, full;
    if (future && a.t1 > v->now && st_forecast(d->pts, d->n, v->now, d->total, &day, &full)) {
        double end = a.t1, value = (double)d->used + day * (end - v->now) / DAY;
        if (full > v->now && full < end) end = full, value = (double)d->total;
        if (value < 0) value = 0;
        sg_line(&v->cv, sg_x(v, v->now), sg_y(v, (double)d->used), sg_x(v, end), sg_y(v, value), width, L.muted, 0.9f, 0, 9);
        if (end == full) sg_ring(&v->cv, sg_x(v, end), sg_y(v, value), 5, 2, L.danger, 1);
    }
}

void sg_wheel(SgView *v, BareState s) {
    if (!s.hovered) return;
    BareVec2 w = bare_wheel();
    bool shift = bare_key_down(BARE_KEY_SHIFT);
    if (w.y != 0 && !shift) {
        float frac = sg_clamp((bare_mouse().x - s.rect.x - v->x0) / fmaxf(v->xw, 1), 0, 1);
        tl_axis_zoom_at(&v->ax, frac, pow(1.2, sg_clamp(-w.y / 100.0f, -3, 3)), app_reduced_motion() ? 0 : 0.15f);
        v->custom = true;
    } else if (w.x != 0 || w.y != 0) {
        tl_axis_pan_px(&v->ax, -(w.x != 0 ? w.x : w.y) * 0.6f, v->xw);
        v->custom = true;
    }
}

void sg_hit(SgView *v) {
    const StoreData *d = v->in.data;
    if (!d || !d->n) return;
    TlView a = tl_axis_target(&v->ax);
    StStep step = st_step_for(a.t1 - a.t0);
    int64_t t0 = st_step_start((int64_t)v->cur, step, sg_utc_off());
    if (v->hit_data == d && v->hit.t0 == t0 && v->hit_step == step) return;
    v->hit_data = d;
    v->hit_step = step;
    if (!st_buckets(d->pts, d->n, d->scan, (double)t0, (double)t0 + 1, step, sg_utc_off(), &v->hit, 1)) v->hit_data = NULL;
}

void sg_labels(SgView *v, float y) {
    TlTick ticks[64];
    TlView a = v->ax.view;
    double span = a.t1 - a.t0;
    if (span <= 0) return;
    int n = tl_ticks(a, (float)(v->xw / span), 78, sg_utc_off(), ticks, countof(ticks));
    float last = -1e9f, half = v->rect.w * 0.5f;
    for (int i = 0; i < n; i++) {
        float x = sg_x(v, ticks[i].t);
        if (x < v->x0 + 20 || x > v->x0 + v->xw - 20 || x - last < 78) continue;
        last = x;
        bare_text(ticks[i].text, .font = app.font, .size = 10.5f, .color = L.muted, .nowrap = true, .position = BARE_ABSOLUTE,
                  .anchor = BARE_TOP, .x = x - half, .y = y);
    }
}

static void line_(const char *s, float size, BareColor c, bool bold) {
    bare_text(s, .font = bold ? app.font_semibold : app.font, .size = size, .color = c, .nowrap = true, .ellipsis = true);
}

void sg_card(SgView *v, float y) {
    const StoreData *d = v->in.data;
    if (!d || !v->hit_data) return;
    char when[64], used[40], full[96], delta[40], change[96];
    sg_step_text(when, sizeof when, v->hit.t0, v->hit_step);
    double at = fmin(v->cur, v->now), value = st_value(d->pts, d->n, at);
    float cx = v->rect.x + sg_x(v, at);
    float x = sg_clamp(cx - CARD_W * 0.5f, 8, app.win.x - 8 - CARD_W);
    bool before = v->cur < v->first;
    int i = first_in(d->pts, d->n, at);
    bool est = i < d->n && (d->pts[i].src == ST_ESTIMATE || (i && d->pts[i - 1].src == ST_ESTIMATE));
    bare_column(.id = v == &sg_strip ? BARE_ID("sg_card") : BARE_ID("sg_card_big"), .position = BARE_ABSOLUTE, .x = x, .y = y,
                .width = CARD_W, .padding = 12, .gap = 6, .radius = L.liquid ? 14.0f : 8.0f,
                .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_CLEAR : L.bar, .border = 1,
                .border_color = L.edge, .shadow = L.float_shadow, .passthrough = true) {
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            line_(when, 12, L.muted, false);
            bare_box(.width = BARE_GROW);
            if (!before) line_(est ? "Estimate" : "Recorded", 11, L.muted, false);
        }
        if (before) { line_("No files from this time are here now.", 12.5f, L.text, false); }
        else {
            fmt_size(used, sizeof used, (uint64_t)value);
            if (d->total) {
                char t[32];
                fmt_size(t, sizeof t, d->total);
                snprintf(full, sizeof full, "%s of %s  \xC2\xB7  %.0f%%", used, t, value / (double)d->total * 100);
            } else snprintf(full, sizeof full, "%s", used);
            line_(full, 14, L.text, true);
            double ch = v->hit.end - v->hit.start;
            if (fabs(ch) >= 1 || v->hit.files) {
                sg_delta(delta, sizeof delta, ch);
                if (v->hit.files) {
                    char num[32];
                    sg_count(num, sizeof num, v->hit.files);
                    snprintf(change, sizeof change, "%s  \xC2\xB7  %s new %s", delta, num, v->hit.files == 1 ? "file" : "files");
                }
                else snprintf(change, sizeof change, "%s", delta);
                bare_row(.gap = 8, .align = BARE_CENTER) {
                    bare_box(.width = 7, .height = 7, .radius = 2, .color = ch >= 0 ? sg_grow() : sg_shrink());
                    line_(change, 12.5f, L.text, false);
                }
            } else line_("No change", 12.5f, L.muted, false);
            if (d->scan && v->hit.item >= 0) {
                char name[300], sz[32], both[360];
                u8_for_view(name, sizeof name, d->scan->names + d->scan->items[v->hit.item].name);
                fmt_size(sz, sizeof sz, d->scan->items[v->hit.item].size);
                snprintf(both, sizeof both, "%s", name);
                bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
                    bare_row(.width = BARE_GROW, .clip = true) { line_(both, 12, L.muted, false); }
                    line_(sz, 12, L.muted, false);
                }
            }
        }
        if (v == &sg_strip && v->hover) line_("Click for the details", 11, L.faint, false);
    }
}

/* ---- the strip ---------------------------------------------------------------------------------------------- */

bool sg_chip(BareId id, uint32_t icon, const char *label, bool arrow, bool on, BareRect *rect) {
    bool clicked = false;
    BareColor fill = on ? L.accent_soft : L.dark ? BARE_RGBA(255, 255, 255, 16) : BARE_RGBA(0, 0, 0, 10);
    BareColor hot = L.dark ? BARE_RGBA(255, 255, 255, 28) : BARE_RGBA(0, 0, 0, 18);
    bare_row(.id = id, .height = 26, .pad = { 0, arrow ? 9.0f : 11.0f, 0, 11 }, .gap = 6, .align = BARE_CENTER, .radius = 13,
             .color = fill, .border = 1, .border_color = on ? L.accent : L.hairline, .hover = { .color = on ? fill : hot },
             .press = { .scale = 0.97f }, .animate = L.fast, .animate_layout = BARE_INSTANT,   /* a chip that slides goes over the one before it */
             .cursor = BARE_CURSOR_HAND, .focusable = true, .a11y = { .role = BARE_ROLE_BUTTON, .label = label, .checked = on }) {
        clicked = bare_this().clicked;
        if (rect) *rect = bare_this().rect;
        if (icon) ui_icon(icon, 12, on ? L.accent : L.muted);
        bare_text(label, .font = app.font, .size = 12, .color = L.text, .nowrap = true);
        if (arrow) ui_icon(IC_CHEVRON_D, 10, L.muted);
    }
    return clicked;
}

void sg_menu_open(SgMenu m, float x, float y, SgView *v, const wchar_t *path, int64_t at) {
    S.menu = m;
    S.mx = x, S.my = y;
    S.menu_frame = S.frame;
    S.mv = v;
    free(S.mpath);
    S.mpath = path ? w_dup(path) : NULL;
    S.mat = at;
    bare_wake();
}

void ui_storage_chooser(bool git, const wchar_t *root) {
    if (!ui_storage_on() || !root) return;
    BareRect r = { 0 };
    if (sg_chip(BARE_ID("sg_choose"), git ? IC_HISTORY : IC_DRIVE, git ? "Git" : "Storage", true, false, &r)) {
        if (wcslen(root) < countof(S.mroot)) wcscpy(S.mroot, root);
        sg_menu_open(SM_CHOOSE, r.x, r.y + r.h + 4, NULL, NULL, git);
    }
    bare_box(.width = 4);
}

bool ui_storage_place_of(const wchar_t *path, StoreKind *kind) {
    if (!path || !path[0] || wcsstr(path, L"://")) return false;
    *kind = shell_is_drive(path) ? STORE_DRIVE : STORE_FOLDER;
    return true;
}

static StoreKind tab_place(const Tab *t, wchar_t *out, int cap) {
    out[0] = 0;
    if (!t || tab_searching(t)) return STORE_NONE;
    if (t->kind == LOC_THISPC) return STORE_PC;
    if (t->kind != LOC_DIR || t->arc || t->remote || !t->path) return STORE_NONE;
    bool zoomed = t == active_tab() && ui_tools_map_shown() && ui_tools_map_zoomed_dir(out, cap);
    if (!zoomed) {
        if (wcslen(t->path) >= (size_t)cap) return STORE_NONE;
        wcscpy(out, t->path);
    }
    StoreKind k;
    return ui_storage_place_of(out, &k) ? k : STORE_NONE;
}

static void strip_input(SgView *v, BareState s) {
    BareVec2 m = bare_mouse();
    double now = bare_time();
    v->hover = s.hovered && !v->drag;
    v->drag_end = false;
    sg_wheel(v, s);
    if (s.pressed && !v->down) {
        v->down = true;
        v->drag = false;
        v->down_x = v->last_x = m.x;
        v->last_t = v->still_t = now;
        v->ax.vel = 0;
    } else if (v->down && s.pressed) {
        if (!v->drag && fabsf(m.x - v->down_x) > 3) v->drag = v->ax.dragging = true;
        if (v->drag) {
            float dx = m.x - v->last_x;
            if (dx != 0) {
                tl_axis_drag(&v->ax, dx, (float)((now - v->last_t) * 1000), v->xw);
                v->still_t = now;
                v->custom = true;
            }
            v->last_x = m.x;
            v->last_t = now;
        }
    } else if (v->down) {
        v->down = false;
        if (v->drag) {
            v->drag = v->ax.dragging = false;
            v->drag_end = true;
            if (now - v->still_t > 0.09 || app_reduced_motion()) v->ax.vel = 0;
        }
    }
    if (v->hover) v->cur = sg_time(v, m.x - s.rect.x);
    if (s.clicked && !v->drag_end && v->in.data) {
        double at = sg_time(v, m.x - s.rect.x);
        ui_storage_open(v->kind, v->path);
        if (v->in.data->scan && v->hit_data && at >= v->first && fabs(v->hit.end - v->hit.start) > 0)
            sg_big_select((double)v->hit.t0, (double)v->hit.t1);
    }
    if (s.right_clicked) sg_menu_open(SM_PLOT, m.x, m.y, v, NULL, 0);
}

static void progress_text(const SgView *v, char *out, int cap) {
    char sz[32], num[32];
    sg_count(num, sizeof num, v->in.files);
    fmt_size(sz, sizeof sz, v->in.bytes);
    if (v->in.scanning && v->in.files)
        snprintf(out, (size_t)cap, v->in.files == 1 ? "Calculating\xE2\x80\xA6 %s file, %s" : "Calculating\xE2\x80\xA6 %s files, %s",
                 num, sz);
    else snprintf(out, (size_t)cap, "Calculating\xE2\x80\xA6");
}

static void strip_plot(SgView *v) {
    const StoreData *d = v->in.data;
    char value[120] = "";
    if (d && v->kact) {
        char w[64], u[32];
        sg_step_text(w, sizeof w, (int64_t)v->cur, st_step_for(v->ax.view.t1 - v->ax.view.t0));
        fmt_size(u, sizeof u, (uint64_t)st_value(d->pts, d->n, v->cur));
        snprintf(value, sizeof value, "%s, %s", w, u);
    }
    bare_stack(.id = BARE_ID("sg_axis"), .width = BARE_GROW, .height = BARE_GROW, .focusable = true,
               .cursor = v->drag ? BARE_CURSOR_DEFAULT : BARE_CURSOR_HAND,
               .a11y = { .role = BARE_ROLE_SLIDER, .label = "Storage graph", .value = value }) {
        BareState s = bare_this();
        if (s.rect.w != v->rect.w || s.rect.h != v->rect.h || s.rect.x != v->rect.x) bare_wake();
        v->rect = s.rect;
        float gut = d && d->total ? 32.0f : 8.0f;
        v->x0 = gut;
        v->xw = fmaxf(s.rect.w - gut - 12, 40);
        v->top = L.compact ? 6.0f : 8.0f;
        v->base = s.rect.h - (L.compact ? 13.0f : 15.0f);
        tl_axis_bounds(&v->ax, v->tmin, v->tmax, v->xw);
        strip_input(v, s);
        v->ax.on = v->hover;
        if (tl_axis_step(&v->ax, bare_time(), bare_dt(), app_reduced_motion(), v->tmin, v->tmax)) bare_wake();
        if (s.rect.w < 40) continue;
        if (!d || !d->n) {
            char msg[120];
            bool can = v->in.manual && !v->in.scanning && !v->in.queued && !v->in.failed;
            if (v->in.failed) snprintf(msg, sizeof msg, "Couldn't read this folder.");
            else if (can) snprintf(msg, sizeof msg, "This folder isn't calculated automatically.");
            else progress_text(v, msg, sizeof msg);
            bare_row(.position = BARE_ABSOLUTE, .anchor = BARE_MIDDLE, .gap = 10, .align = BARE_CENTER) {
                bare_text(msg, .font = app.font, .size = 12, .color = L.muted, .nowrap = true);
                if (can && sg_chip(BARE_ID("sg_calc"), 0, "Calculate", false, false, NULL)) store_calculate(v->kind, v->path);
            }
            continue;
        }
        double peak = 0;
        TlView a = tl_axis_target(&v->ax);
        if (d->total) peak = (double)d->total;
        else {
            peak = fmax(st_value(d->pts, d->n, a.t0), st_value(d->pts, d->n, a.t1));
            for (int i = first_in(d->pts, d->n, a.t0); i < d->n && (double)d->pts[i].at <= a.t1; i++) peak = fmax(peak, (double)d->pts[i].used);
            peak = peak > 0 ? peak * 1.12 : 1;
        }
        sg_scale(v, 0, peak);
        sg_begin(&v->cv, s.rect.w, s.rect.h, v->base);
        BareColor axis = app.high_contrast ? L.text : L.muted;
        sg_line(&v->cv, v->x0, v->base + 0.5f, v->x0 + v->xw, v->base + 0.5f, 1, axis, 0.35f, 0, 0);
        if (d->total) {
            float y = sg_y(v, (double)d->total);
            sg_line(&v->cv, v->x0, y, v->x0 + v->xw, y, 1, axis, 0.55f, 0, 4);
        }
        if (d->limit && (double)d->limit < peak) {
            float y = sg_y(v, (double)d->limit);
            sg_line(&v->cv, v->x0, y, v->x0 + v->xw, y, 1, L.danger, 0.8f, 0, 4);
        }
        sg_total(v, 1.75f, false);
        bool mark = (v->hover || v->kact) && v->cur >= v->first;
        if (mark) {
            double at = fmin(v->cur, v->now);
            float x = sg_x(v, at), y = sg_y(v, st_value(d->pts, d->n, at));
            sg_line(&v->cv, x, v->top - 4, x, v->base, 1, L.text, 0.35f, 0, 0);
            sg_dot(&v->cv, x, y, 4, L.text, 1);
            sg_dot(&v->cv, x, y, 2.5f, sg_color(v), 1);
        }
        sg_end(&v->cv, BARE_ID("sg_canvas"), 0, 0, 1);
        if (d->total)
            bare_text("Max", .font = app.font, .size = 10, .color = L.muted, .nowrap = true, .position = BARE_ABSOLUTE, .x = 4,
                      .y = v->top - 6);
        sg_labels(v, v->base + 2);
        if (v->hover || v->kact) sg_hit(v);
    }
}

static void strip_figures(const SgView *v) {
    const StoreData *d = v->in.data;
    if (!d || !d->n) return;
    char used[32], a[80], b[80];
    fmt_size(used, sizeof used, d->used);
    if (d->total) {
        char t[32];
        fmt_size(t, sizeof t, d->total);
        snprintf(a, sizeof a, "%s of %s", used, t);
    } else snprintf(a, sizeof a, "%s", used);
    bool busy = v->in.scanning && (v->in.slow || d->n <= 2);   /* a short scan changes no text: the graph would move twice */
    if (busy) snprintf(b, sizeof b, d->n > 2 ? "Updating\xE2\x80\xA6" : "Reading the dates\xE2\x80\xA6");
    else {
        TlView w = tl_axis_target(&v->ax);
        double from = fmax(w.t0, v->first);
        char dl[40];
        sg_delta(dl, sizeof dl, st_value(d->pts, d->n, fmin(w.t1, v->now)) - st_value(d->pts, d->n, from));
        static const char *const word[SR_COUNT] = { "past day", "past week", "past month", "past 3 months", "past 6 months", "past year", "in total" };
        if (!dl[0] || !strcmp(dl, "0 KB")) snprintf(b, sizeof b, "No change");
        else snprintf(b, sizeof b, "%s %s", dl, v->custom ? "in view" : word[v->range]);
    }
    bare_column(.pad = { 0, 4, 0, 8 }, .gap = 1, .align = BARE_END, .justify = BARE_CENTER) {
        bare_text(a, .font = app.font_semibold, .size = 12.5f, .color = L.text, .nowrap = true, .shadow = L.text_shadow);
        if (!L.compact || busy) bare_text(b, .font = app.font, .size = 11, .color = L.muted, .nowrap = true, .shadow = L.text_shadow);
    }
}

static void strip_body(Tab *t, SgView *v) {
    BareRect me = bare_this().rect;
    if (sg_b.on || sg_b.p > 0) { if (sg_big.kind == v->kind) sg_b.from = me; }
    wchar_t root[1024];
    if (ui_timeline_root(t, root, countof(root))) ui_storage_chooser(false, root);
    else if (me.w > 620 || me.w <= 0) {   /* 0: the first frame, before the layout */
        bare_row(.pad = { 0, 6, 0, 8 }, .gap = 6, .align = BARE_CENTER) {
            ui_icon(IC_DRIVE, 12, L.muted);
            bare_text("Storage", .font = app.font, .size = 12, .color = L.text, .nowrap = true, .shadow = L.text_shadow);
        }
    }
    if (me.w > 760 || me.w <= 0) {
        char lab[48];
        BareRect r = { 0 };
        sg_range_text(v, lab, sizeof lab);
        if (sg_chip(BARE_ID("sg_range"), 0, lab, true, false, &r)) sg_menu_open(SM_RANGE, r.x, r.y + r.h + 4, v, NULL, 0);
        bare_box(.width = 6);
    }
    strip_plot(v);
    if (me.w > 460 || me.w <= 0) strip_figures(v);
    if (ui_icon_button(BARE_ID("sg_expand"), IC_MAX, v->in.data != NULL, "Open the large view").clicked) ui_storage_open(v->kind, v->path);
}

void ui_storage_strip(Tab *t) {
    static wchar_t path[ADDR_MAX];
    if (!ui_storage_on()) return;
    StoreKind kind = tab_place(t, path, ADDR_MAX);
    if (kind == STORE_NONE) return;
    SgView *v = &sg_strip;
    sg_place(v, kind, path);
    store_show(0, kind, path, false);
    S.strip_frame = S.frame;
    sg_pull(v);
    if (!L.liquid) {
        bare_row(.id = BARE_ID("sg_strip"), .width = BARE_GROW, .height = STRIP_H, .pad = { 0, 8, 0, 8 }, .gap = 2,
                 .align = BARE_CENTER, .color = L.bar) { strip_body(t, v); }
        bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
    } else {
        bare_row(.width = BARE_GROW, .pad = { 6, 10, 2, 10 }) {
            bare_row(.id = BARE_ID("sg_strip"), .width = BARE_GROW, .height = STRIP_H, .pad = { 0, 10, 0, 10 }, .gap = 2,
                     .align = BARE_CENTER, .radius = STRIP_H * 0.5f, .glass = L.glass_bar, .color = BARE_CLEAR, .border = 1,
                     .border_color = L.sheet ? BARE_CLEAR : L.edge) { strip_body(t, v); }
        }
    }
}

/* ---- the menus ---------------------------------------------------------------------------------------------- */

static bool m_row(BareId id, const char *label, bool checked, bool enabled) {
    bool c = false;
    bare_row(.id = id, .width = BARE_GROW, .height = 30, .pad = { 0, 14, 0, 10 }, .gap = 8, .align = BARE_CENTER,
             .radius = L.liquid ? 10.0f : 4.0f, .hover = { .color = enabled ? L.hover : BARE_CLEAR }, .animate = L.fast,
             .opacity = enabled ? 1.0f : 0.45f,
             .a11y = { .role = BARE_ROLE_MENU_ITEM, .label = label, .checked = checked, .disabled = !enabled }) {
        c = enabled && bare_this().clicked;
        bare_stack(.width = 16, .height = 16, .align = BARE_CENTER, .passthrough = true) { if (checked) ui_icon(IC_CHECK, 12, L.accent); }
        bare_text(label, .font = app.font, .size = L.font, .color = L.text, .nowrap = true);
    }
    return c;
}
static void m_sep(void) {
    bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline, .passthrough = true);
}

enum { MP_NONE = -1, MP_RANGE = 0, MP_GIT = 20, MP_STORAGE, MP_GIT_ALWAYS, MP_OPEN, MP_HIDE, MP_CALC, MP_STOP, MP_TRACK, MP_LIMIT,
       MP_NOTE, MP_EXPORT, MP_COPY, MP_CLEAN, MP_TREE, MP_FUTURE, MP_FIT, MP_FILE_OPEN, MP_REVEAL, MP_PATH, MP_GRAPH, MP_GO, MP_SELECT,
       MP_FILES };

static int menu_rows(SgView *v) {
    int pick = MP_NONE;
    const StoreData *d = v ? v->in.data : NULL;
    switch (S.menu) {
    case SM_CHOOSE:
        if (m_row(BARE_ID("sm_git"), "Git timeline", S.mat != 0, true)) pick = MP_GIT;
        if (m_row(BARE_ID("sm_sto"), "Storage graph", S.mat == 0, true)) pick = MP_STORAGE;
        m_sep();
        if (m_row(BARE_ID("sm_first"), "Start with the Git timeline", S.git_default, true)) pick = MP_GIT_ALWAYS;
        break;
    case SM_RANGE: case SM_PLOT:
        for (int r = 0; r < SR_COUNT; r++)
            if (m_row(BARE_IDI("sm_range", (uint32_t)r), sg_range_name[r], v && !v->custom && v->range == r, true)) pick = MP_RANGE + r;
        if (S.menu == SM_PLOT) {
            m_sep();
            if (m_row(BARE_ID("sm_open"), "Open the large view", false, true)) pick = MP_OPEN;
            if (m_row(BARE_ID("sm_calc"), "Calculate again", false, v && !v->in.scanning)) pick = MP_CALC;
            if (m_row(BARE_ID("sm_hide"), "Hide the storage graph", false, true)) pick = MP_HIDE;
        }
        break;
    case SM_MORE:
        if (m_row(BARE_ID("sm_track"), "Keep a daily record", d && d->tracked, v && v->kind != STORE_PC)) pick = MP_TRACK;
        if (m_row(BARE_ID("sm_limit"), "Set a limit\xE2\x80\xA6", d && d->limit, true)) pick = MP_LIMIT;
        if (m_row(BARE_ID("sm_note"), "Add a note\xE2\x80\xA6", false, true)) pick = MP_NOTE;
        m_sep();
        if (m_row(BARE_ID("sm_future"), "Show the forecast", sg_b.future, true)) pick = MP_FUTURE;
        if (m_row(BARE_ID("sm_fit"), "Fit the scale to the graph", sg_b.fit, true)) pick = MP_FIT;
        m_sep();
        if (v && v->in.scanning) { if (m_row(BARE_ID("sm_stop"), "Stop the calculation", false, true)) pick = MP_STOP; }
        else if (m_row(BARE_ID("sm_calc"), "Calculate again", false, true)) pick = MP_CALC;
        if (m_row(BARE_ID("sm_clean"), "Find space to clean", false, true)) pick = MP_CLEAN;
        if (m_row(BARE_ID("sm_tree"), "Show in Tree", false, v && v->kind != STORE_PC)) pick = MP_TREE;
        m_sep();
        if (m_row(BARE_ID("sm_copy"), "Copy a summary", false, d != NULL)) pick = MP_COPY;
        if (m_row(BARE_ID("sm_export"), "Export a table (CSV)\xE2\x80\xA6", false, d != NULL)) pick = MP_EXPORT;
        break;
    case SM_FILE:
        if (m_row(BARE_ID("sm_fopen"), "Open", false, true)) pick = MP_FILE_OPEN;
        if (m_row(BARE_ID("sm_reveal"), "Show in folder", false, true)) pick = MP_REVEAL;
        if (m_row(BARE_ID("sm_path"), "Copy as path", false, true)) pick = MP_PATH;
        break;
    case SM_FOLDER:
        if (m_row(BARE_ID("sm_graph"), "Open its storage graph", false, true)) pick = MP_GRAPH;
        if (m_row(BARE_ID("sm_go"), "Go to this folder", false, true)) pick = MP_GO;
        if (m_row(BARE_ID("sm_files"), "Show its files", false, true)) pick = MP_FILES;
        m_sep();
        if (m_row(BARE_ID("sm_clean"), "Find space to clean here", false, true)) pick = MP_CLEAN;
        if (m_row(BARE_ID("sm_tree"), "Show in Tree", false, true)) pick = MP_TREE;
        if (m_row(BARE_ID("sm_path"), "Copy as path", false, true)) pick = MP_PATH;
        break;
    case SM_PERIOD:
        if (m_row(BARE_ID("sm_select"), "Select this period", false, true)) pick = MP_SELECT;
        if (m_row(BARE_ID("sm_note"), "Add a note\xE2\x80\xA6", false, true)) pick = MP_NOTE;
        break;
    default: break;
    }
    return pick;
}

static bool go_to(const wchar_t *folder, const char *focus) {
    Tab *t = active_tab();
    if (!t) return false;
    sg_big_close(true);
    tab_go(t, LOC_DIR, folder, focus);
    return true;
}

static void menu_do(int pick) {
    SgView *v = S.mv;
    wchar_t *path = S.mpath;
    Tab *t = active_tab();
    const wchar_t *one[1] = { path ? path : v ? v->path : NULL };
    if (pick >= MP_RANGE && pick < MP_RANGE + SR_COUNT) { if (v) user_range(v, pick); return; }
    switch (pick) {
    case MP_GIT: ui_storage_choose_git(S.mroot, true); break;
    case MP_STORAGE: ui_storage_choose_git(S.mroot, false); break;
    case MP_GIT_ALWAYS: ui_storage_git_default_set(!S.git_default); break;
    case MP_OPEN: if (v) ui_storage_open(v->kind, v->path); break;
    case MP_HIDE: ui_storage_set_on(false); app_toast("The storage graph is hidden. You can show it again in the View menu."); break;
    case MP_CALC: if (v) store_calculate(v->kind, v->path); break;
    case MP_STOP: store_stop(); break;
    case MP_TRACK: if (v && v->in.data) store_set_tracked(v->kind, v->path, !v->in.data->tracked); break;
    case MP_LIMIT: sg_limit(); break;
    case MP_NOTE: sg_note(S.mat ? S.mat : sg_b.sel ? (int64_t)((sg_b.t0 + sg_b.t1) / 2) : (int64_t)time(NULL)); break;
    case MP_FUTURE: sg_b.future = !sg_b.future; sg_big_keep(); if (v) { sg_pull(v); if (!v->custom) v->set = false; } break;
    case MP_FIT: sg_b.fit = !sg_b.fit; sg_big_keep(); break;
    case MP_COPY: if (v) sg_copy(v); break;
    case MP_EXPORT: free(S.export_to); S.export_to = w_dup(L""); break;
    case MP_CLEAN: if (one[0]) { wchar_t *p = w_dup(one[0]); const wchar_t *q[1] = { p }; sg_big_close(true); if (p && p[0]) ui_cmd_on(UC_CLEAN, t, q, 1); else ui_cmd(UC_CLEAN, t); free(p); } break;
    case MP_TREE: if (one[0]) { wchar_t *p = w_dup(one[0]); const wchar_t *q[1] = { p }; sg_big_close(true); if (p) ui_cmd_on(UC_DISKMAP, t, q, 1); free(p); } break;
    case MP_FILE_OPEN: if (path) ui_cmd_on(UC_OPEN, t, one, 1); break;
    case MP_REVEAL: {
        wchar_t up[ADDR_MAX];
        char name[NAME_MAX_U8];
        if (path && path_parent(path, up, ADDR_MAX)) {
            u8_from_w(name, sizeof name, path_leaf(path), -1);
            go_to(up, name);
        }
        break;
    }
    case MP_PATH: if (path) { shell_copy_paths(one, 1); app_toast("Path copied"); } break;
    case MP_GRAPH: { StoreKind k; if (path && ui_storage_place_of(path, &k)) sg_big_go(k, path); break; }
    case MP_GO: if (path) go_to(path, NULL); break;
    case MP_FILES: sg_big_list(SL_FILES, -1, (int)S.mat); break;
    case MP_SELECT: { StStep s = v ? v->hit_step : ST_DAY; int64_t a = st_step_start(S.mat, s, sg_utc_off()); sg_big_select((double)a, (double)st_step_next(a, s, sg_utc_off())); break; }
    default: break;
    }
}

static void menu(void) {
    if (!S.menu) return;
    if (bare_key_pressed(BARE_KEY_ESCAPE)) { S.menu = SM_NONE; return; }
    if (S.frame != S.menu_frame && bare_box(.id = BARE_ID("sg_menu_catcher"), .position = BARE_ABSOLUTE, .width = BARE_GROW,
                                            .height = BARE_GROW).clicked) { S.menu = SM_NONE; return; }
    static const float height[] = { 0, 111, 222, 321, 369, 102, 201, 72 };
    float w = 236, h = height[S.menu], x = sg_clamp(S.mx, 8, app.win.x - 8 - w), y = sg_clamp(S.my, 8, app.win.y - 8 - h);
    int pick = MP_NONE;
    bare_column(.id = BARE_ID("sg_menu"), .position = BARE_ABSOLUTE, .x = x, .y = y, .width = w, .padding = 6,
                .radius = L.liquid ? 18.0f : 8.0f, .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },
                .color = L.liquid ? BARE_CLEAR : L.bar, .border = 1, .border_color = L.edge, .shadow = L.float_shadow,
                .a11y = { .role = BARE_ROLE_MENU, .label = "Storage graph" }) { pick = menu_rows(S.mv); }
    if (pick == MP_NONE) return;
    S.menu = SM_NONE;
    menu_do(pick);
    bare_wake();
}

/* ---- the frame ---------------------------------------------------------------------------------------------- */

bool ui_storage_menu_shown(void) { return S.menu != SM_NONE; }
bool ui_storage_menu_open(void) { return S.menu != SM_NONE || sg_b.on; }

static void alerts(void) {
    static wchar_t path[ADDR_MAX];
    StoreKind k;
    uint64_t used, limit;
    if (!store_alert(path, ADDR_MAX, &k, &used, &limit)) return;
    char name[300], l[32];
    sg_name(k, path, name, sizeof name);
    fmt_size(l, sizeof l, limit);
    app_toast("%s uses more than your limit of %s.", name, l);
}

void ui_storage_overlay(void) {
    bool strip = S.strip_frame == S.frame;
    alerts();
    Tab *t = active_tab();
    if ((sg_b.on || sg_b.p > 0) && t && (t->uid != S.uid || t->nav != S.nav)) sg_big_close(true);
    if (!strip) {
        if (sg_strip.kind != STORE_NONE) { store_show(0, STORE_NONE, NULL, false); sg_place(&sg_strip, STORE_NONE, NULL); }
        S.card = false;
        if (S.menu && S.mv == &sg_strip) S.menu = SM_NONE;
    }
    if (sg_b.on || sg_b.p > 0) { sg_big_draw(); S.card = false; }
    else if (strip) {
        SgView *v = &sg_strip;
        bool want = (v->hover || v->kact) && !v->drag && !S.menu && v->in.data && v->in.data->n;
        if (!want) S.card = false, S.card_since = 0;
        else if (!S.card) {
            if (!S.card_since) S.card_since = bare_time();
            if (v->kact || bare_time() - S.card_since > 0.06) S.card = true;
            else bare_wake_in(0.07f);
        }
        if (S.card) sg_card(v, v->rect.y + v->rect.h + (L.liquid ? 10.0f : 6.0f));
    }
    menu();
    if (!sg_b.on && sg_b.p <= 0 && sg_big.kind != STORE_NONE) sg_place(&sg_big, STORE_NONE, NULL);    /* its files take memory */
    if (S.export_to && !sg_b.on) { free(S.export_to); S.export_to = NULL; }
    if (S.export_to && sg_big.in.data && (sg_big.in.data->scan || sg_big.in.failed)) {
        wchar_t *to = S.export_to;
        S.export_to = NULL;
        sg_export(&sg_big, to[0] ? to : NULL);
        free(to);
    }
    S.frame++;
}

bool ui_storage_keys(void) {
    SgView *v = &sg_strip;
    if (sg_b.on) return false;
    if (bare_focused() != BARE_ID("sg_axis") || !v->in.data) { v->kact = false; return false; }
    if (bare_key_pressed(BARE_KEY_ESCAPE)) { v->kact = false; bare_focus(0); return true; }
    if (bare_key_pressed(BARE_KEY_ENTER)) { ui_storage_open(v->kind, v->path); return true; }
    bool left = bare_key_pressed(BARE_KEY_LEFT), right = bare_key_pressed(BARE_KEY_RIGHT);
    if (!left && !right) return false;
    TlView a = tl_axis_target(&v->ax);
    StStep step = st_step_for(a.t1 - a.t0);
    if (!v->kact) v->cur = v->now;
    else {
        int64_t s = st_step_start((int64_t)v->cur, step, sg_utc_off());
        v->cur = left ? (double)st_step_start(s - 1, step, sg_utc_off()) : fmin((double)st_step_next(s, step, sg_utc_off()), v->now);
        v->cur = fmax(v->cur, v->first);
    }
    v->kact = true;
    if (v->cur < a.t0 || v->cur > a.t1) {
        double span = a.t1 - a.t0, d = v->cur < a.t0 ? v->cur - a.t0 - span * 0.1 : v->cur - a.t1 + span * 0.1;
        tl_axis_set(&v->ax, (TlView){ a.t0 + d, a.t1 + d }, app_reduced_motion() ? 0 : 0.15f);
        v->custom = true;
    }
    bare_wake();
    return true;
}

void ui_storage_open(StoreKind kind, const wchar_t *path) {
    Tab *t = active_tab();
    if (!t || kind == STORE_NONE) return;
    S.uid = t->uid;
    S.nav = t->nav;
    S.menu = SM_NONE;
    if (!sg_b.on) {
        bool same = S.strip_frame + 1 >= S.frame && sg_strip.kind == kind && sg_strip.path && !wcscmp(sg_strip.path, path ? path : L"");
        sg_big_go(kind, path);
        sg_b.from = (BareRect){ 0 };
        if (same && sg_strip.in.data) {     /* the same part of the time */
            sg_big.range = sg_strip.range;
            sg_big.custom = sg_strip.custom;
            sg_big.ax.view = tl_axis_target(&sg_strip.ax);
            sg_big.set = sg_strip.set && sg_strip.custom;     /* else its range is set again, with room for the forecast */
            sg_b.from = sg_strip.rect;
        }
    } else sg_big_go(kind, path);
    bare_wake();
}

bool ui_storage_run(int id, Tab *t, const char *const *argv, int argc, const wchar_t *folder) {
    static wchar_t path[ADDR_MAX];
    StoreKind kind = tab_place(t, path, ADDR_MAX);
    const char *w = argc > 0 && argv[0] ? argv[0] : "";
    if (folder && id != UC_STORAGE_EXPORT) {
        if (!ui_storage_place_of(folder, &kind) || wcslen(folder) >= ADDR_MAX) { app_toast("The storage graph needs a folder on a disk."); return false; }
        wcscpy(path, folder);
    }
    if (id == UC_STORAGE && strcmp(w, "open")) {
        wchar_t root[1024];
        bool repo = ui_timeline_root(t, root, countof(root));
        bool git = repo && S.on && ui_timeline_on() && ui_storage_git_first(root);
        bool on = !strcmp(w, "show") ? true : !strcmp(w, "hide") ? false : git || !ui_storage_on();
        if (on && repo) ui_storage_choose_git(root, false);
        ui_storage_set_on(on);
        return true;
    }
    if (id == UC_STORAGE_CLEAR) { store_clear(); app_toast("Storage history cleared."); return true; }
    bool own = folder && id != UC_STORAGE_EXPORT;       /* for the export, the folder is the place of the table */
    if (sg_b.on && !own && wcslen(sg_big.path) < ADDR_MAX) { kind = sg_big.kind; wcscpy(path, sg_big.path); }
    if (kind == STORE_NONE) { app_toast("Open a folder, a drive or " W_PC " first."); return false; }
    switch (id) {
    case UC_STORAGE: case UC_STORAGE_OF: ui_storage_open(kind, path); return true;
    case UC_STORAGE_EXPORT:             /* the large view reads the files. The table needs their names */
        if (!sg_b.on) ui_storage_open(kind, path);
        free(S.export_to);
        S.export_to = w_dup(folder ? folder : L"");
        return true;
    case UC_STORAGE_CALC: store_calculate(kind, path); return true;
    case UC_STORAGE_TRACK: {
        if (kind == STORE_PC) { app_toast("Conqueror already keeps a record of each drive."); return false; }
        StoreInfo in;
        store_get(kind, path, &in);
        bool on = !(in.data && in.data->tracked);
        store_data_free(in.data);
        store_set_tracked(kind, path, on);
        app_toast(on ? "Conqueror keeps a daily record of this folder." : "The daily record of this folder is off.");
        return true;
    }
    case UC_STORAGE_LIMIT: {
        uint64_t bytes = 0;
        char size[80] = "";
        for (int i = 0; i < argc && argv[i]; i++)       /* "500 MB" is two words */
            snprintf(size + strlen(size), sizeof size - strlen(size), "%s%s", i ? " " : "", argv[i]);
        if (!strcmp(w, "0") || !strcmp(w, "none")) bytes = 0;
        else if (!st_parse_size(size, fmt_size_is_binary(), &bytes)) { app_toast("Type a size, for example 500 GB."); return false; }
        store_set_limit(kind, path, bytes);
        char s[32];
        fmt_size(s, sizeof s, bytes);
        if (bytes) app_toast("Conqueror tells you when it passes %s.", s);
        else app_toast("The limit is removed.");
        return true;
    }
    default: return false;
    }
}

void ui_storage_quit(void) {
    sg_big_quit();
    sg_free_view(&sg_strip);
    free(S.mpath);
    free(S.export_to);
    S.mpath = S.export_to = NULL;
}
