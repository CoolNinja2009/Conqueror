/* ui_xfer_detail.c: the detailed view of a copy or a move (ui_xfer_detail.h): the time left, a graph of the speed, the figures and
 * the files that go now. The model of the speed is xferstat.c, and the figures come from the fast engine (fastcopy.c). A job of
 * the shell engine has only a fraction, so the view then shows the times and the items. */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "ui_xfer_detail.h"
#include "ui_storage_draw.h"
#include "util.h"
#include "xferstat.h"

static struct {
    bool open;                        /* the user opened it. It stays open for the next job */
    char result[200];                 /* the title after the end */
    bool ended;
    int count;
    XferStat stat;
    OpsProgress p;
    FastFigures f;
    bool known;                       /* f has figures */
    FastFile shown[FASTCOPY_LANES];   /* the files on the screen. Small files change too fast to read, so not each one shows */
    double shown_at;
    int rows;                         /* the most files at one time, so that the panel does not jump */
    float top;                        /* the top of the graph, in bytes in a second */
    SgCanvas cv;
} D;

/* ---- the job ----------------------------------------------------------------------------------------------------- */

void ui_xfer_detail_begin(int count) {
    bool open = D.open;
    SgCanvas cv = D.cv;
    memset(&D, 0, sizeof D);
    D.open = open;
    D.cv = cv;
    D.count = count;
    xferstat_begin(&D.stat, bare_time());
}

void ui_xfer_detail_feed(OpsJob *job) {
    if (D.ended) return;
    ops_progress(job, &D.p);
    D.known = ops_figures(job, &D.f);
    double now = bare_time();
    xferstat_feed(&D.stat, now, D.p.fraction, D.known ? D.f.bytes : 0);
    if (D.known && D.f.items < D.count && D.f.files == D.f.files_total) xferstat_bytes_end(&D.stat);   /* the shell has the rest */
    int busy = 0;
    bool next = now - D.shown_at >= 0.25;
    for (int i = 0; i < FASTCOPY_LANES; i++) {
        const FastFile *f = &D.f.now[i];
        busy += f->busy;
        if (next || (f->busy && f->size == D.shown[i].size && !wcscmp(f->name, D.shown[i].name))) D.shown[i] = *f;
    }
    if (next) D.shown_at = now;
    if (busy > D.rows) D.rows = busy;
}

void ui_xfer_detail_end(const char *title) {
    D.ended = true;
    snprintf(D.result, sizeof D.result, "%s", D.open ? title : "");
}

const char *ui_xfer_detail_result(void) { return D.ended && D.open && D.result[0] ? D.result : NULL; }
void ui_xfer_detail_close(void) { D.open = false; D.result[0] = 0; }
bool ui_xfer_detail_open(void) { return D.open; }
void ui_xfer_detail_toggle(void) { D.open = !D.open; }
double ui_xfer_detail_fraction(void) { return D.p.fraction; }

float ui_xfer_detail_width(void) {
    float room = bare_window_size().x - 36;
    return D.open ? fminf(560, fmaxf(room, 320)) : fminf(380, fmaxf(room, 320));
}

void ui_xfer_detail_left(char *out, int cap) { xferstat_left_text(out, cap, D.ended ? -1 : xferstat_left(&D.stat)); }

/* ---- text -------------------------------------------------------------------------------------------------------- */

static void small(const char *s, BareColor c) {
    bare_text(s, .font = app.font, .size = 11.5f, .color = c, .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
}

static void grouped(char *out, size_t cap, uint32_t n) {
    if (n >= 1000000) snprintf(out, cap, "%u,%03u,%03u", n / 1000000, n / 1000 % 1000, n % 1000);
    else if (n >= 1000) snprintf(out, cap, "%u,%03u", n / 1000, n % 1000);
    else snprintf(out, cap, "%u", n);
}

static void speed_text(char *out, size_t cap, double bytes) {
    char s[32];
    if (bytes < 1) { snprintf(out, cap, "\xE2\x80\x93"); return; }
    fmt_size(s, sizeof s, (uint64_t)bytes);
    snprintf(out, cap, "%s/s", s);
}

static void figure(int id, float width, const char *label, const char *value) {
    char both[160];
    snprintf(both, sizeof both, "%s: %s", label, value);
    bare_column(.id = BARE_IDI("xd_figure", id), .width = width, .gap = 1, .a11y = { .role = BARE_ROLE_GROUP, .label = both }) {
        small(label, L.muted);
        bare_text(value, .font = app.font, .size = L.font + 0.5f, .weight = BARE_SEMIBOLD, .color = L.text, .nowrap = true, .ellipsis = true,
                  .shadow = L.text_shadow);
    }
}

static void bar(float width, float height, double part, BareColor c) {
    bare_row(.width = width, .height = height, .radius = height / 2, .color = L.hairline) {
        bare_box(.width = fmaxf(width * (float)fmin(fmax(part, 0), 1), part > 0 ? height : 0), .height = height, .radius = height / 2, .color = c,
                 .animate = L.fast);
    }
}

/* ---- the graph --------------------------------------------------------------------------------------------------- */

static void graph(float width, float height) {
    static float v[XFER_POINTS];
    int n = xferstat_graph(&D.stat, v);
    double all = D.stat.last - D.stat.begun, average = xferstat_average(&D.stat);
    float most = 0;
    for (int i = 0; i < n; i++) most = fmaxf(most, v[i]);
    float want = most * 1.2f;
    if (D.top <= 0 || app_reduced_motion()) D.top = want;
    else D.top += (want - D.top) * fminf(1, bare_dt() * 6);
    char value[64], label[96];
    speed_text(value, sizeof value, D.ended ? average : xferstat_speed(&D.stat));
    snprintf(label, sizeof label, "Speed since the start, now %s", value);
    bare_stack(.id = BARE_ID("xd_graph"), .width = width, .height = height, .radius = L.liquid ? 12.0f : 4.0f, .color = L.card, .border = 1,
               .border_color = app.high_contrast ? L.text : L.card_border, .clip = true, .a11y = { .role = BARE_ROLE_IMAGE, .label = label }) {
        BareState s = bare_this();
        float x0 = 1, w = width - 2, top = 20, base = height - 18, tall = base - top;
        if (n > 0 && all > 0 && D.top > 0) {
            BareColor c = app.high_contrast ? L.text : L.accent, axis = app.high_contrast ? L.text : L.muted;
            sg_begin(&D.cv, width, height, base);
            float px = x0, py = base - tall * fminf(v[0] / D.top, 1), path = 0;
            for (int i = 0; i < n; i++) {
                double at = i + 1 < n ? (i + 0.5) * D.stat.step : all;      /* the middle of the point. The last one ends at the right */
                float x = x0 + w * (float)(at / all), y = base - tall * fminf(v[i] / D.top, 1);
                if (x > px) sg_area(&D.cv, px, py, x, y, base, base, c, 0.05f, 0.38f);
                sg_line(&D.cv, px, py, x, y, 1.75f, c, 1, path, 0);
                path += hypotf(x - px, y - py);
                px = x, py = y;
            }
            sg_line(&D.cv, x0, base + 0.5f, x0 + w, base + 0.5f, 1, axis, 0.35f, 0, 0);
            float ay = base - tall * fminf((float)average / D.top, 1);
            sg_line(&D.cv, x0, ay, x0 + w, ay, 1, axis, 0.7f, 0, 6);
            float mx = bare_mouse().x - s.rect.x;
            bool hover = s.hovered && mx >= x0 && mx <= x0 + w;
            int k = 0;
            if (hover) {
                k = (int)((mx - x0) / w * all / D.stat.step);
                k = k < 0 ? 0 : k >= n ? n - 1 : k;
                float y = base - tall * fminf(v[k] / D.top, 1);
                sg_line(&D.cv, mx, top - 4, mx, base, 1, L.text, 0.35f, 0, 0);
                sg_dot(&D.cv, mx, y, 4, L.text, 1);
                sg_dot(&D.cv, mx, y, 2.5f, c, 1);
            }
            sg_end(&D.cv, BARE_ID("xd_canvas"), 0, 0, 1);
            char t[96], u[64], clock[24];
            if (hover) {
                speed_text(u, sizeof u, v[k]);
                xferstat_clock(clock, sizeof clock, k * D.stat.step);
                snprintf(t, sizeof t, "%s at %s", u, clock);
            } else snprintf(t, sizeof t, "Speed");
            bare_row(.position = BARE_ABSOLUTE, .x = 10, .y = 4, .width = width - 20, .justify = BARE_SPACE_BETWEEN, .passthrough = true) {
                small(t, hover ? L.text : L.muted);
                speed_text(u, sizeof u, average);
                snprintf(t, sizeof t, "Average %s", u);
                small(t, L.muted);
            }
            xferstat_clock(clock, sizeof clock, all);
            bare_row(.position = BARE_ABSOLUTE, .x = 10, .y = base + 2, .width = width - 20, .justify = BARE_SPACE_BETWEEN, .passthrough = true) {
                small("0:00", L.muted);
                small(clock, L.muted);
            }
        }
    }
    if (fabsf(want - D.top) > want * 0.01f) bare_wake_in(0.016f);
}

/* ---- the files that go now --------------------------------------------------------------------------------------- */

static void files_now(float width) {
    char name[400], view[420], size[80], a[32], b[32];
    bare_column(.id = BARE_ID("xd_files"), .width = width, .gap = 5, .a11y = { .role = BARE_ROLE_LIST, .label = "Copying now" }) {
        small("Copying now", L.muted);
        for (int i = 0; i < D.rows; i++) {
            const FastFile *f = &D.shown[i];
            u8_from_w(name, sizeof name, f->busy ? f->name : L"", -1);
            fmt_size(b, sizeof b, f->size);
            fmt_size(a, sizeof a, f->done);
            if (f->busy && f->size >= 1000000 && f->done < f->size) snprintf(size, sizeof size, "%s of %s", a, b);
            else snprintf(size, sizeof size, "%s", f->busy ? b : "");
            bare_row(.id = BARE_IDI("xd_file", i), .width = width, .height = 18, .gap = 10, .align = BARE_CENTER) {
                bare_row(.width = width - 270, .clip = true)
                    bare_text(name_for_view(name, view, sizeof view), .font = app.font, .size = 12.5f, .color = L.text, .nowrap = true, .ellipsis = true,
                              .shadow = L.text_shadow);
                bare_row(.width = 140, .justify = BARE_END) small(size, L.muted);
                if (f->busy) bar(110, 4, f->size ? (double)f->done / (double)f->size : 1, L.accent);
                else bare_box(.width = 110, .height = 4);
            }
        }
    }
}

/* ---- the view ---------------------------------------------------------------------------------------------------- */

void ui_xfer_detail_body(float width, bool cancelling) {
    char text[200], a[64], b[64], pct[16];
    double left = xferstat_left(&D.stat), all = D.stat.last - D.stat.begun;
    bool speed = D.known && (D.f.bytes_total || D.f.files_total);
    /* the shell engine does the items that the fast engine left, after it */
    bool rest = !D.ended && speed && D.f.items < D.count && D.f.files == D.f.files_total;
    float room = bare_window_size().y;

    snprintf(pct, sizeof pct, "%d%%", (int)(D.p.fraction * 100 + 0.5));
    if (!D.ended)
        bare_row(.width = width, .gap = 14, .align = BARE_CENTER) {
            bare_text(pct, .font = app.display, .size = 30, .color = L.text, .nowrap = true, .shadow = L.text_shadow);
            bare_column(.width = BARE_GROW, .gap = 1) {
                xferstat_left_text(text, sizeof text, left);
                if (cancelling) snprintf(text, sizeof text, "Stopping");
                else if (left < 0) snprintf(text, sizeof text, all < 3 ? "Working out the time left" : "The time left isn't known yet");
                bare_text(text, .font = app.font, .size = L.font + 1, .weight = BARE_SEMIBOLD, .color = L.text, .nowrap = true, .ellipsis = true,
                          .shadow = L.text_shadow);
                text[0] = 0;
                if (left >= 60 && !cancelling) {
                    PlatDate end;
                    if (plat_time_to_local(plat_time_now() + (uint64_t)(left * 1e7), &end) && plat_format_time(a, sizeof a, &end, false))
                        snprintf(text, sizeof text, "Done at about %s", a);
                }
                if (text[0]) small(text, L.muted);
            }
        }

    if (speed && room >= 560) graph(width, 104);

    float third = (width - 24) / 3;
    bare_column(.width = width, .gap = 9) {
        if (speed) bare_row(.width = width, .gap = 12) {
            speed_text(a, sizeof a, rest ? 0 : D.ended ? xferstat_average(&D.stat) : xferstat_speed(&D.stat));
            figure(0, third, D.ended ? "Average speed" : "Speed now", a);
            speed_text(a, sizeof a, xferstat_peak(&D.stat));
            figure(1, third, "Highest speed", a);
            fmt_size(a, sizeof a, D.f.bytes);
            fmt_size(b, sizeof b, D.f.bytes_total);
            snprintf(text, sizeof text, "%s of %s", a, b);
            figure(2, third, "Copied", text);
        }
        bare_row(.width = width, .gap = 12) {
            if (speed) {
                grouped(a, sizeof a, D.f.files);
                grouped(b, sizeof b, D.f.files_total);
                snprintf(text, sizeof text, "%s of %s", a, b);
                figure(3, third, "Files", text);
            }
            grouped(a, sizeof a, (uint32_t)D.p.items_done);
            grouped(b, sizeof b, (uint32_t)D.count);
            snprintf(text, sizeof text, "%s of %s", a, b);
            figure(4, third, "Selected items", text);
            xferstat_clock(text, sizeof text, all);
            figure(5, third, D.ended ? "Time taken" : "Time so far", text);
        }
    }

    if (!speed && !D.ended && all > 1) small(W_OS " does this, so the speed isn't known.", L.muted);
    if (rest) small(W_OS " copies the other items, so their speed isn't known.", L.muted);
    if (D.ended && speed && D.p.items_done > D.f.items) small(W_OS " copied the other items, so their speed isn't known.", L.muted);
    if (D.f.failed) {
        char name[400], view[420];
        u8_from_w(name, sizeof name, D.f.failed_name, -1);
        name_for_view(name, view, sizeof view);
        if (D.f.failed == 1) snprintf(text, sizeof text, "Couldn't copy %.120s", view);
        else snprintf(text, sizeof text, "Couldn't copy %.120s and %u more", view, D.f.failed - 1);
        bare_row(.id = BARE_ID("xd_failed"), .width = width, .gap = 8, .align = BARE_CENTER) { ui_icon(IC_WARN, 13, L.warn); small(text, L.text); }
    }
    if (speed && !D.ended && !rest && D.rows && room >= 680) files_now(width);
}
