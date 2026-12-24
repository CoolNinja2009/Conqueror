/* ui_xfer_detail.c: the detailed view of a copy or a move (ui_xfer_detail.h): the time left, a graph of the speed, the figures and
 * the files that go now. The model of the speed is xferstat.c. The figures come from the fast engine (fastcopy.c) or from the
 * helper of instant files (instant.c). A job of the shell engine has only a fraction, so the view then shows the times and the items. */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "ui_xfer_detail.h"
#include "util.h"

static struct {
    bool open;                        /* the user opened it. It stays open for the next job */
    uint64_t id;                      /* the card that has it: 0, or an instant job that still runs */
    char result[200];                 /* the title after the end */
    XferView v;                       /* the transfer of ui_transfer.c, or the result of an instant copy */
} D;

/* ---- the job ----------------------------------------------------------------------------------------------------- */

/* The time of a figure, in seconds. Not the time of the frame: a slow frame would put its bytes in too short a time. */
static double clock_now(void) { return (double)plat_ticks_ms() / 1000; }

XferView *ui_xfer_detail_view(void) { return &D.v; }

void ui_xfer_detail_begin(int count) {
    SgCanvas cv = D.v.cv;
    memset(&D.v, 0, sizeof D.v);
    D.v.cv = cv;
    D.v.count = count;
    D.result[0] = 0;
    xferstat_begin(&D.v.stat, clock_now());
}

void ui_xfer_view_begin(XferView *v, double since, double fraction, uint64_t bytes) {
    xferstat_begin_at(&v->stat, clock_now() - since, fraction, bytes);
}

void ui_xfer_view_feed(XferView *v, double fraction, double age) {
    double now = bare_time();
    v->p.fraction = fraction;
    xferstat_feed(&v->stat, clock_now() - age, fraction, v->known ? v->f.bytes : 0);
    int busy = 0;
    for (int i = 0; i < FASTCOPY_LANES; i++) {
        const FastFile *f = &v->f.now[i];
        busy += f->busy;
        for (int r = 0; f->busy && r < FASTCOPY_LANES; r++)
            if (v->shown[r].busy && f->size == v->shown[r].size && !wcscmp(f->name, v->shown[r].name)) v->shown[r].done = f->done;
    }
    if (now - v->shown_at >= 0.25) {
        fastcopy_rows(v->shown, v->f.now);
        v->shown_at = now;
        if (busy > v->most) v->most = busy;
        int last = 0;                                              /* a file in a lower row keeps the rows above it */
        for (int r = 0; r < FASTCOPY_LANES; r++) if (v->shown[r].busy) last = r + 1;
        if (last > v->most) v->most = last;
        if (v->most >= v->rows || now - v->rows_at > 3) { v->rows = v->most; v->rows_at = now; v->most = 0; }
    }
}

void ui_xfer_detail_feed(OpsJob *job) {
    if (D.v.ended) return;
    ops_progress(job, &D.v.p);
    D.v.known = ops_figures(job, &D.v.f);
    ui_xfer_view_feed(&D.v, D.v.p.fraction, 0);
    if (D.v.known && D.v.f.items < D.v.count && D.v.f.files == D.v.f.files_total) xferstat_bytes_end(&D.v.stat);   /* the shell has the rest */
}

void ui_xfer_detail_end(const char *title) {
    D.v.ended = true;
    snprintf(D.result, sizeof D.result, "%s", ui_xfer_detail_open(0) ? title : "");
}

const char *ui_xfer_detail_result(void) { return D.v.ended && ui_xfer_detail_open(0) && D.result[0] ? D.result : NULL; }
void ui_xfer_detail_close(void) { D.open = false; D.result[0] = 0; }

static bool running(void) { return D.v.count && !D.v.ended; }

void ui_xfer_detail_follow(uint64_t id) { if (D.open && !D.id && !running()) D.id = id; }

void ui_xfer_detail_gone(uint64_t id, XferView *v, const char *title) {
    if (D.id != id) return;
    D.id = 0;
    D.result[0] = 0;
    if (!D.open || !title || running()) return;
    XferView old = D.v;
    D.v = *v;
    *v = old;                                                      /* with its canvas, which the caller frees */
    ui_xfer_detail_end(title);
}

bool ui_xfer_detail_open(uint64_t id) { return D.open && D.id == id; }
void ui_xfer_detail_toggle(uint64_t id) {
    D.open = !ui_xfer_detail_open(id);
    D.id = id;
    D.result[0] = 0;
}

float ui_xfer_detail_width(bool open) {
    float room = bare_window_size().x - 36;
    return fminf(open ? 560.0f : 380.0f, fmaxf(room, 320));
}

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

static void graph(XferView *v, float width, float height) {
    static float speed[XFER_POINTS];
    int n = xferstat_graph(&v->stat, speed);
    double all = v->stat.last - v->stat.begun, average = xferstat_average(&v->stat);
    float most = 0;
    for (int i = 0; i < n; i++) most = fmaxf(most, speed[i]);
    float want = most * 1.2f;
    if (v->top <= 0 || app_reduced_motion()) v->top = want;
    else v->top += (want - v->top) * fminf(1, bare_dt() * 6);
    char value[64], label[96];
    speed_text(value, sizeof value, v->ended ? average : xferstat_speed(&v->stat));
    snprintf(label, sizeof label, "Speed since the start, now %s", value);
    bare_stack(.id = BARE_ID("xd_graph"), .width = width, .height = height, .radius = L.liquid ? 12.0f : 4.0f, .color = L.card, .border = 1,
               .border_color = app.high_contrast ? L.text : L.card_border, .clip = true, .a11y = { .role = BARE_ROLE_IMAGE, .label = label }) {
        BareState s = bare_this();
        float x0 = 1, w = width - 2, top = 20, base = height - 18, tall = base - top;
        if (n > 0 && all > 0 && v->top > 0) {
            BareColor c = app.high_contrast ? L.text : L.accent, axis = app.high_contrast ? L.text : L.muted;
            sg_begin(&v->cv, width, height, base);
            float px = x0, py = base - tall * fminf(speed[0] / v->top, 1), path = 0;
            for (int i = 0; i < n; i++) {
                double at = i + 1 < n ? (i + 0.5) * v->stat.step : all;      /* the middle of the point. The last one ends at the right */
                float x = x0 + w * (float)(at / all), y = base - tall * fminf(speed[i] / v->top, 1);
                if (x > px) sg_area(&v->cv, px, py, x, y, base, base, c, 0.05f, 0.38f);
                sg_line(&v->cv, px, py, x, y, 1.75f, c, 1, path, 0);
                path += hypotf(x - px, y - py);
                px = x, py = y;
            }
            sg_line(&v->cv, x0, base + 0.5f, x0 + w, base + 0.5f, 1, axis, 0.35f, 0, 0);
            float ay = base - tall * fminf((float)average / v->top, 1);
            sg_line(&v->cv, x0, ay, x0 + w, ay, 1, axis, 0.7f, 0, 6);
            float mx = bare_mouse().x - s.rect.x;
            bool hover = s.hovered && mx >= x0 && mx <= x0 + w;
            int k = 0;
            if (hover) {
                k = (int)((mx - x0) / w * all / v->stat.step);
                k = k < 0 ? 0 : k >= n ? n - 1 : k;
                float y = base - tall * fminf(speed[k] / v->top, 1);
                sg_line(&v->cv, mx, top - 4, mx, base, 1, L.text, 0.35f, 0, 0);
                sg_dot(&v->cv, mx, y, 4, L.text, 1);
                sg_dot(&v->cv, mx, y, 2.5f, c, 1);
            }
            sg_end(&v->cv, BARE_ID("xd_canvas"), 0, 0, 1);
            char t[96], u[64], clock[24];
            if (hover) {
                speed_text(u, sizeof u, speed[k]);
                xferstat_clock(clock, sizeof clock, k * v->stat.step);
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
    if (fabsf(want - v->top) > want * 0.01f) bare_wake_in(0.016f);
}

/* ---- the files that go now --------------------------------------------------------------------------------------- */

static void files_now(const XferView *v, float width) {
    char name[400], view[420], size[80], a[32], b[32];
    bare_column(.id = BARE_ID("xd_files"), .width = width, .gap = 5, .a11y = { .role = BARE_ROLE_LIST, .label = "Copying now" }) {
        small("Copying now", L.muted);
        for (int i = 0; i < v->rows; i++) {
            const FastFile *f = &v->shown[i];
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

void ui_xfer_detail_body(XferView *v, float width, float room, bool cancelling) {
    char text[200], a[64], b[64], pct[16];
    double left = xferstat_left(&v->stat), all = v->stat.last - v->stat.begun;
    bool speed = v->known && (v->f.bytes_total || v->f.files_total);
    /* the shell engine does the items that the fast engine left, after it */
    bool rest = !v->ended && speed && v->f.items < v->count && v->f.files == v->f.files_total;

    snprintf(pct, sizeof pct, "%d%%", (int)(v->p.fraction * 100 + 0.5));
    if (!v->ended)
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

    if (speed && room >= 560) graph(v, width, 104);

    float third = (width - 24) / 3;
    bare_column(.width = width, .gap = 9) {
        if (speed) bare_row(.width = width, .gap = 12) {
            speed_text(a, sizeof a, rest ? 0 : v->ended ? xferstat_average(&v->stat) : xferstat_speed(&v->stat));
            figure(0, third, v->ended ? "Average speed" : "Speed now", a);
            speed_text(a, sizeof a, xferstat_peak(&v->stat));
            figure(1, third, "Highest speed", a);
            fmt_size(a, sizeof a, v->f.bytes);
            fmt_size(b, sizeof b, v->f.bytes_total);
            snprintf(text, sizeof text, "%s of %s", a, b);
            figure(2, third, "Copied", text);
        }
        bare_row(.width = width, .gap = 12) {
            if (speed) {
                grouped(a, sizeof a, v->f.files);
                grouped(b, sizeof b, v->f.files_total);
                snprintf(text, sizeof text, "%s of %s", a, b);
                figure(3, third, "Files", text);
            }
            grouped(a, sizeof a, (uint32_t)v->p.items_done);
            grouped(b, sizeof b, (uint32_t)v->count);
            if (v->at_once) snprintf(text, sizeof text, "%s", b);
            else snprintf(text, sizeof text, "%s of %s", a, b);
            figure(4, third, "Selected items", text);
            xferstat_clock(text, sizeof text, all + v->before);
            figure(5, third, v->ended ? "Time taken" : "Time so far", text);
        }
    }

    if (!speed && !v->ended && all > 1) small(W_OS " does this, so the speed isn't known.", L.muted);
    if (rest) small(W_OS " copies the other items, so their speed isn't known.", L.muted);
    if (v->ended && speed && v->p.items_done > v->f.items) small(W_OS " copied the other items, so their speed isn't known.", L.muted);
    if (v->f.failed) {
        char name[400], view[420];
        u8_from_w(name, sizeof name, v->f.failed_name, -1);
        name_for_view(name, view, sizeof view);
        if (v->f.failed == 1) snprintf(text, sizeof text, "Couldn't copy %.120s", view);
        else snprintf(text, sizeof text, "Couldn't copy %.120s and %u more", view, v->f.failed - 1);
        bare_row(.id = BARE_ID("xd_failed"), .width = width, .gap = 8, .align = BARE_CENTER) { ui_icon(IC_WARN, 13, L.warn); small(text, L.text); }
    }
    if (speed && !v->ended && !rest && v->rows && room >= 680) files_now(v, width);
}

/* ---- the parts of a card ----------------------------------------------------------------------------------------- */

static int percent(double part) { return (int)(part * 100 + 0.5); }

void ui_xfer_detail_head(uint64_t id, const char *title, const char *sub, bool warn, double part, float inner) {
    char pct[16];
    bool open = ui_xfer_detail_open(id);
    float thick = open ? 8.0f : 4.0f;
    snprintf(pct, sizeof pct, "%d%%", percent(part));
    bare_column(.id = BARE_IDI("xfer_head", id ^ id >> 32), .width = BARE_GROW, .gap = 9, .focusable = true, .cursor = BARE_CURSOR_HAND, .radius = 4,
                .a11y = { .role = BARE_ROLE_BUTTON, .label = open ? "Hide the details" : "Show the details" },
                .focus = { .border_color = L.accent }, .border = 1, .border_color = BARE_CLEAR) {
        BareState head = bare_this();
        if (head.clicked) bare_focus(0);                            /* the frame is only for the keyboard */
        if (head.clicked || (head.focused && bare_key_pressed(BARE_KEY_ENTER))) ui_xfer_detail_toggle(id);
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            bare_row(.width = BARE_GROW, .clip = true)
                bare_text(title, .font = app.font, .size = L.font, .weight = BARE_SEMIBOLD, .color = L.text, .nowrap = true, .ellipsis = true,
                          .shadow = L.text_shadow);
            ui_icon(open ? IC_CHEVRON_D : IC_CHEVRON_U, 10, head.hovered ? L.text : L.muted);
        }
        bare_text(sub, .font = app.font, .size = 12.5f, .color = warn ? L.danger : L.muted, .nowrap = !warn, .ellipsis = !warn, .shadow = L.text_shadow);
        bare_row(.width = BARE_GROW, .height = thick, .radius = thick / 2, .color = L.hairline,
                 .a11y = { .role = BARE_ROLE_PROGRESS, .label = title, .value = pct, .now = (float)(part * 100), .max = 100 }) {
            bare_box(.width = inner * (float)part, .height = thick, .radius = thick / 2, .color = L.accent, .animate = L.fast);
        }
    }
}

void ui_xfer_detail_line(const XferView *v, double part) {
    char left[64], line[96];
    xferstat_left_text(left, sizeof left, v->ended ? -1 : xferstat_left(&v->stat));
    snprintf(line, sizeof line, left[0] ? "%d%% \xC2\xB7 %s" : "%d%%", percent(part), left);
    bare_text(line, .font = app.font, .size = 12.5f, .color = L.muted, .nowrap = true, .shadow = L.text_shadow);
}
