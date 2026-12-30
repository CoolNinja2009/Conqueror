/* ui_vedit_timeline.c: the timeline of the video editor (see ui_vedit.h).
 *
 * From top to bottom: the ruler with the markers, one row for each layer of titles and pictures, the clips (frames, then
 * the waveform, then the ticks of the keyframes) and the music. The width of a clip is its length in the output.
 *
 * The mouse: a press on the ruler moves the playhead. A click on a clip selects it and moves the playhead there. Ctrl
 * and Shift select more. A drag of a clip moves all selected clips, and a line shows the new place. A drag of an edge
 * trims the clip. Titles, pictures and the music move and change their length in the same way. Each drag is one undo
 * step, and Esc takes it back. */
#include "plat/plat_text.h"
#include "ui_vedit.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PAD 8.0f            /* the space before the first clip and after the last one */
#define EDGE_PX 6.0f        /* a press this near to an edge moves the edge */
#define DRAG_PX 5.0f        /* a clip moves after this distance */
#define RULER_H 20.0f
#define OVER_H 22.0f
#define CLIP_H 52.0f
#define WAVE_H 26.0f
#define MUSIC_H 30.0f
#define GAP 3.0f
#define LAYERS 4

enum { DRAG_NONE, DRAG_SCRUB, DRAG_EDGE, DRAG_PRESS, DRAG_CLIPS, DRAG_OVER, DRAG_OVER_START, DRAG_OVER_END, DRAG_MUSIC, DRAG_DEAD };

static struct {
    int       what;
    int       item;             /* the clip or the title */
    VeditEdge edge;
    double    x, from;          /* where the press was: x goes with the scroll of the timeline, from stays */
    int64_t   at_us, orig_us, orig_end;
    int       to;               /* DRAG_CLIPS: the clips go before this clip */
    bool      grouped;
    float     clips_y, music_y, height;
    int       layer[VEDIT_MAX_OVERS], layers;
} D;

bool ve_dragging(void) { return D.what > DRAG_SCRUB && D.what != DRAG_DEAD; }

static double px_of(int64_t us) { return PAD + (double)us / 1e6 * V.pps - V.scroll; }

static int64_t time_at(double x) {
    double t = (x - PAD + V.scroll) / V.pps * 1e6, len = (double)vedit_length(V.list);
    return (int64_t)(t < 0 ? 0 : t > len ? len : t);
}

static void drag_end(void) {
    if (D.grouped) vedit_group_end(V.list);
    D.grouped = false;
    V.scrubbing = false;
}

void ve_drag_cancel(void) {
    if (!V.list || D.what == DRAG_NONE || D.what == DRAG_DEAD) return;
    uint32_t before = V.list->changes;
    bool grouped = D.grouped, pushed = V.list->group_pushed != 0;
    drag_end();
    if (grouped && pushed && before) vedit_undo(V.list);
    D.what = DRAG_DEAD;   /* until the button is up */
    ve_after_change();
}

/* Titles and pictures that show at the same time get different rows. */
static void place_layers(void) {
    VeditList *l = V.list;
    int64_t end[LAYERS] = { 0 };
    D.layers = 0;
    bool done[VEDIT_MAX_OVERS] = { false };
    for (int k = 0; k < l->novers; k++) {
        int i = -1;
        for (int j = 0; j < l->novers; j++) if (!done[j] && (i < 0 || l->overs[j].start_us < l->overs[i].start_us)) i = j;
        done[i] = true;
        int row = 0;
        while (row < LAYERS - 1 && end[row] > l->overs[i].start_us) row++;
        D.layer[i] = row;
        if (l->overs[i].end_us > end[row]) end[row] = l->overs[i].end_us;
        if (row + 1 > D.layers) D.layers = row + 1;
    }
}

/* ---- what is under the mouse --------------------------------------------------------------------------------------- */

/* The clip at x, or -1. A transition belongs to the clip that comes. */
static int clip_at(double x) {
    VeditList *l = V.list;
    for (int i = l->nclips - 1; i >= 0; i--) {
        double x0 = px_of(vedit_clip_start(l, i));
        if (x >= x0) return x < x0 + (double)vedit_clip_len(&l->clips[i]) / 1e6 * V.pps ? i : -1;
    }
    return -1;
}

/* The clip edge at x: the clip and which edge, or -1. */
static int edge_at(double x, VeditEdge *which) {
    VeditList *l = V.list;
    for (int i = 0; i < l->nclips; i++) {
        double x0 = px_of(vedit_clip_start(l, i)), x1 = x0 + (double)vedit_clip_len(&l->clips[i]) / 1e6 * V.pps;
        if (x1 - x0 < 3 * EDGE_PX) continue;   /* a clip too narrow for a drag gives no edge */
        if (x >= x0 && x - x0 <= EDGE_PX) { *which = VEDIT_EDGE_START; return i; }
        if (x <= x1 && x1 - x <= EDGE_PX) { *which = VEDIT_EDGE_END; return i; }
    }
    return -1;
}

/* What a press at a place starts. */
static int hit(double x, double y, int *item, VeditEdge *edge) {
    VeditList *l = V.list;
    *item = -1;
    if (y < RULER_H) return DRAG_SCRUB;
    for (int i = l->novers - 1; i >= 0; i--) {
        double y0 = RULER_H + D.layer[i] * (OVER_H + GAP), x0 = px_of(l->overs[i].start_us), x1 = px_of(l->overs[i].end_us);
        if (y < y0 || y >= y0 + OVER_H || x < x0 - 2 || x > x1 + 2) continue;
        *item = i;
        if (x1 - x0 >= 3 * EDGE_PX && x - x0 <= EDGE_PX) return DRAG_OVER_START;
        if (x1 - x0 < 3 * EDGE_PX ? x > (x0 + x1) / 2 : x1 - x <= EDGE_PX) return DRAG_OVER_END;
        return DRAG_OVER;
    }
    if (y >= D.clips_y && y < D.clips_y + CLIP_H + WAVE_H) {
        int i = edge_at(x, edge);
        if (i >= 0) { *item = i; return DRAG_EDGE; }
        i = clip_at(x);
        if (i >= 0) { *item = i; return DRAG_PRESS; }
    }
    if (l->music.on && y >= D.music_y && y < D.music_y + MUSIC_H && x >= px_of(l->music.at_us)) return DRAG_MUSIC;
    return DRAG_SCRUB;
}

/* A time near a joint, a marker or the playhead goes to it. The playhead itself does not hold the drag that moves it. */
static int64_t snap(int64_t t) {
    VeditList *l = V.list;
    if (bare_key_down(BARE_KEY_ALT)) return t;
    int64_t near = (int64_t)(6 / V.pps * 1e6), best = t, d = near;
    for (int i = D.what == DRAG_SCRUB ? -1 : -2; i < l->nclips + l->nmarkers; i++) {
        int64_t at = i == -2 ? V.playhead : i == -1 ? vedit_length(l) : i < l->nclips ? vedit_clip_start(l, i) : l->markers[i - l->nclips];
        if (llabs(at - t) < d) { d = llabs(at - t); best = at; }
    }
    return best;
}

/* The place where the clips go when the mouse is at x. */
static int place_at(double x) {
    VeditList *l = V.list;
    for (int i = 0; i < l->nclips; i++)
        if (x < px_of(vedit_clip_start(l, i) + vedit_clip_len(&l->clips[i]) / 2)) return i;
    return l->nclips;
}

/* ---- the mouse ---------------------------------------------------------------------------------------------------- */

static void press(double x, double y) {
    VeditList *l = V.list;
    ve_stop_playing();
    ve_panel_done();
    D.what = hit(x, y, &D.item, &D.edge);
    D.x = D.from = x;
    D.at_us = time_at(x);
    D.to = -1;
    D.grouped = false;
    bool ctrl = bare_key_down(BARE_KEY_CTRL), shift = bare_key_down(BARE_KEY_SHIFT);
    switch (D.what) {
    case DRAG_SCRUB: V.scrubbing = true; break;
    case DRAG_EDGE:
        if (!l->clips[D.item].marked || V.pick != PICK_CLIP) ve_pick_clip(D.item);
        V.sel = D.item;
        /* the source time at the edge (in a clip that plays backwards, the start is the end of the source part) */
        D.orig_us = (D.edge == VEDIT_EDGE_START) != (l->clips[D.item].fx.reverse != 0) ? l->clips[D.item].in_us : l->clips[D.item].out_us;
        vedit_group_begin(l);
        D.grouped = true;
        break;
    case DRAG_PRESS:
        V.pick = PICK_CLIP;
        if (ctrl) {
            l->clips[D.item].marked = !l->clips[D.item].marked;
            V.sel = l->clips[D.item].marked ? D.item : -1;
            ve_after_change();
            D.what = DRAG_DEAD;
        } else if (shift && ve_clip(V.sel)) {
            int from = V.sel;
            vedit_mark(l, from < D.item ? from : D.item, from < D.item ? D.item : from, true);
            D.what = DRAG_DEAD;
        } else if (!l->clips[D.item].marked) ve_pick_clip(D.item);
        else V.sel = D.item;
        break;
    case DRAG_OVER: case DRAG_OVER_START: case DRAG_OVER_END:
        V.pick = PICK_OVER;
        V.over = D.item;
        D.orig_us = l->overs[D.item].start_us;
        D.orig_end = l->overs[D.item].end_us;
        vedit_group_begin(l);
        D.grouped = true;
        break;
    case DRAG_MUSIC:
        V.pick = PICK_MUSIC;
        D.orig_us = l->music.at_us;
        vedit_group_begin(l);
        D.grouped = true;
        break;
    default: break;
    }
}

static void drag(double x) {
    VeditList *l = V.list;
    int64_t t = time_at(x), by = (int64_t)((x - D.x) / V.pps * 1e6), len = vedit_length(l);
    switch (D.what) {
    case DRAG_SCRUB: V.playhead = snap(t); break;
    case DRAG_EDGE: {
        /* a click on the edge moves nothing; an edge that moved can go back to its place */
        if (D.item >= l->nclips || (fabs(x - D.x) < 2 && !l->group_pushed)) break;
        double k = vedit_clip_speed(&l->clips[D.item]) * (l->clips[D.item].fx.reverse ? -1 : 1);
        vedit_trim_edge(l, D.item, D.edge, D.orig_us + (int64_t)((double)by * k));
        ve_after_change();
        break;
    }
    case DRAG_PRESS:
        if (fabs(x - D.x) <= DRAG_PX) break;
        if (l->nclips < 2) { D.what = DRAG_DEAD; break; }
        D.what = DRAG_CLIPS;   /* fall through */
    case DRAG_CLIPS: D.to = place_at(x); break;
    case DRAG_OVER: case DRAG_OVER_START: case DRAG_OVER_END: {
        if (D.item >= l->novers || fabs(x - D.x) < 2) break;
        VeditOver o = l->overs[D.item];
        int64_t size = D.orig_end - D.orig_us, least = 100000;
        if (D.what == DRAG_OVER) {
            int64_t a = snap(D.orig_us + by), b = snap(D.orig_end + by);
            o.start_us = a != D.orig_us + by ? a : b - size;
            if (o.start_us > len - least) o.start_us = len - least;
            if (o.start_us < 0) o.start_us = 0;
            o.end_us = o.start_us + size;
        } else if (D.what == DRAG_OVER_START) {
            o.start_us = snap(D.orig_us + by);
            if (o.start_us > o.end_us - least) o.start_us = o.end_us - least;
            if (o.start_us < 0) o.start_us = 0;
        } else {
            o.end_us = snap(D.orig_end + by);
            if (o.end_us < o.start_us + least) o.end_us = o.start_us + least;
        }
        if (o.start_us != l->overs[D.item].start_us || o.end_us != l->overs[D.item].end_us) vedit_set_over(l, D.item, &o);
        break;
    }
    case DRAG_MUSIC: {
        if (fabs(x - D.x) < 2) break;
        VeditMusic m = l->music;
        m.at_us = snap(D.orig_us + by);
        if (m.at_us > len - 100000) m.at_us = len - 100000;
        if (m.at_us < 0) m.at_us = 0;
        if (m.at_us != l->music.at_us) vedit_set_music(l, &m);
        break;
    }
    default: break;
    }
}

static void release(double x) {
    VeditList *l = V.list;
    int was = D.what;
    D.what = DRAG_NONE;
    drag_end();
    if (was == DRAG_CLIPS && D.to >= 0) {
        if (vedit_move_marked(l, D.to)) {
            V.sel = -1;
            ve_after_change();
            V.playhead = V.sel >= 0 ? vedit_clip_start(l, V.sel) : V.playhead;
        }
    } else if (was == DRAG_PRESS) {   /* a click: one clip, and the playhead goes there */
        if (D.item < l->nclips) ve_pick_clip(D.item);
        V.playhead = time_at(x);
    }
    ve_after_change();
}

/* Scrolls the timeline. What the mouse drags goes with it. */
static void scroll_by(double by) {
    double was = V.scroll, most = (double)vedit_length(V.list) / 1e6 * V.pps + 2 * PAD - V.track.w;
    V.scroll += by;
    if (V.scroll > most) V.scroll = most;
    if (V.scroll < 0) V.scroll = 0;
    D.x -= V.scroll - was;
}

static void input(BareState st) {
    BareVec2 m = bare_mouse();
    double x = m.x - st.rect.x, y = m.y - st.rect.y;
    if (x >= 0 && x < st.rect.w && y >= 0 && y < st.rect.h) {
        BareVec2 wh = bare_wheel();
        if (bare_key_down(BARE_KEY_CTRL) && wh.y != 0) ve_zoom(pow(1.25, -wh.y / 100.0), x);
        else if (wh.x != 0 || wh.y != 0) scroll_by(wh.x != 0 ? wh.x : wh.y);
    }
    if (st.pressed) {
        if (D.what == DRAG_NONE) press(x, y);
        else if (D.what != DRAG_DEAD && !V.fit && (x < 12 || x > st.rect.w - 12) &&
                 (D.what == DRAG_SCRUB || fabs(x - D.from) > DRAG_PX)) {   /* at the side: the timeline moves on */
            scroll_by(x < 12 ? -10 : 10);
            bare_wake_in(1.0f / 60);
        }
        if (D.what != DRAG_DEAD) drag(x);
    } else if (D.what != DRAG_NONE) {
        release(x);
    }
    float v;
    if (bare_a11y_value(ve_timeline_id(), &v)) ve_move_playhead((int64_t)(v * 1e6));
}

/* ---- drawing ------------------------------------------------------------------------------------------------------ */

static BareColor clip_color(void) { return L.dark ? BARE_RGB(52, 58, 72) : BARE_RGB(196, 206, 224); }

static void ruler(float w) {
    static const double steps[] = { 0.1, 0.2, 0.5, 1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 900, 1800, 3600 };
    double step = 3600;
    for (size_t i = 0; i < sizeof steps / sizeof *steps; i++) if (steps[i] * V.pps >= 70) { step = steps[i]; break; }
    while (step * V.pps < 70) step *= 2;   /* a file can give a false length of many years */
    double len = (double)vedit_length(V.list) / 1e6;
    for (double n = floor((V.scroll - PAD) / V.pps / step); n * step <= len + 0.001; n++) {
        if (n < 0) continue;
        double x = PAD + n * step * V.pps - V.scroll;
        if (x > w) break;
        char text[32];
        vedit_fmt_time(text, sizeof text, (int64_t)(n * step * 1e6 + 0.5));
        if (step >= 1) { char *dot = strrchr(text, '.'); if (dot) *dot = 0; }
        bare_box(.position = BARE_ABSOLUTE, .x = (float)x, .y = 12, .width = 1, .height = 6, .color = L.muted, .passthrough = true);
        bare_text(text, .font = app.font, .size = 10, .color = L.muted, .nowrap = true, .position = BARE_ABSOLUTE, .x = (float)x + 4, .y = 3);
    }
}

/* The waveform between two places on the timeline. source_at: the time in the file at the left side, per_px: for one pixel. */
static void wave(const uint8_t *pk, int n, double from, double per_px, float w, float h, float y, double volume, BareColor color) {
    if (!pk || n <= 0) return;
    const float bar = 3;
    for (float x = 0; x < w; x += bar) {
        double a = from + x * per_px, b = from + (x + bar) * per_px;
        if (a > b) { double s = a; a = b; b = s; }
        int i = (int)(a / 1e6 * VEDIT_PEAKS_PER_S), e = (int)(b / 1e6 * VEDIT_PEAKS_PER_S), top = 0;
        if (e <= i) e = i + 1;
        if (e - i > 400) e = i + 400;
        for (; i < e; i++) if (i >= 0 && i < n && pk[i] > top) top = pk[i];
        double v = sqrt(top / 255.0) * h * (volume < 1.5 ? volume : 1.5);   /* the root shows quiet speech too */
        if (v > h) v = h;
        if (v < 1) v = 1;
        bare_box(.position = BARE_ABSOLUTE, .x = x, .y = y + (h - (float)v) / 2, .width = bar - 1, .height = (float)v, .color = color,
                 .radius = 1, .passthrough = true);
    }
}

/* A time step for the frames of the timeline that does not change with each small zoom: 1, 2, 4, 8, ... twelfths of a second. */
static int64_t frame_grid(double us) {
    int64_t g = 83333;
    while ((double)g * 1.5 < us) g *= 2;
    return g;
}

static void clip_box(int i, float view) {
    VeditList *l = V.list;
    const VeditClip *c = &l->clips[i];
    const VeditSource *s = &l->sources[c->source];
    double x0 = px_of(vedit_clip_start(l, i)), w = (double)vedit_clip_len(c) / 1e6 * V.pps;
    if (x0 + w < 0 || x0 > view) return;
    bool sel = c->marked != 0, moves = sel && D.what == DRAG_CLIPS;
    char start[32], len[32], label[480];
    vedit_fmt_time(start, sizeof start, vedit_clip_start(l, i));
    vedit_fmt_time(len, sizeof len, vedit_clip_len(c));
    snprintf(label, sizeof label, "Clip %d of %d, %s, starts at %s, %s", i + 1, l->nclips, V.names[c->source], start, len);
    float bw = (float)(w > 2 ? w : 2), h = CLIP_H + WAVE_H;
    double speed = vedit_clip_speed(c), per_px = 1e6 / V.pps * speed * (c->fx.reverse ? -1 : 1);
    double first = c->fx.reverse ? (double)c->out_us : (double)c->in_us;   /* the source time at the left side */
    double left = x0 < 0 ? -x0 : 0, right = x0 + w > view ? view - x0 : w;
    bare_stack(.id = BARE_IDI("vedit_clip", i), .position = BARE_ABSOLUTE, .x = (float)x0, .y = D.clips_y, .width = bw - 1,
               .height = h, .radius = 5, .clip = true, .color = clip_color(), .opacity = moves ? 0.45f : 1, .passthrough = true,
               .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = label, .selected = sel, .index = i + 1, .count = l->nclips }) {
        if (s->width > 0 && s->height > 0 && !ve_src_off(c->source)) {
            bool turned = s->rotation % 180 != 0;
            double aspect = turned ? (double)s->height / s->width : (double)s->width / s->height, tw = CLIP_H * aspect;
            if (tw < 20) tw = 20;
            int64_t grid = frame_grid(tw / V.pps * 1e6 * speed);
            for (int j = (int)(left / tw); j * tw < right; j++) {
                double mid = first + (j * tw + tw / 2) * per_px;
                if (mid >= (double)c->out_us) mid = (double)c->out_us - 1;
                if (mid < (double)c->in_us) mid = (double)c->in_us;
                int64_t at = s->start_us + ((int64_t)mid - s->start_us) / grid * grid + grid / 2;
                BareImage img = vm_frame(s, at);
                if (img) bare_box(.position = BARE_ABSOLUTE, .x = (float)(j * tw), .y = 0, .width = (float)tw + 1, .height = CLIP_H,
                                  .image = img, .image_fit = BARE_FIT_COVER, .passthrough = true);
            }
            int n = 0;
            const uint8_t *pk = s->has_audio ? vm_peaks(s->path, s->duration_us, &n) : NULL;
            if (pk) {
                double volume = c->fx.mute || c->fx.reverse ? (c->fx.mute ? 0.05 : 1) : pow(10, (c->fx.gain_db + c->fx.loud_db) / 40);
                bare_stack(.position = BARE_ABSOLUTE, .x = (float)left, .y = CLIP_H, .width = (float)(right - left), .height = WAVE_H,
                           .passthrough = true) {
                    wave(pk, n, first + left * per_px - (double)s->start_us, per_px, (float)(right - left), WAVE_H - 4, 2, volume,
                         c->fx.mute ? L.faint : L.accent);
                }
            }
        }
        if (w > 46) {   /* the name, and what is different from the file */
            char mark[96] = "", text[380];
            size_t at = 0;
            if (speed != 1) { char v[24]; ve_fmt_num(v, sizeof v, speed); at = (size_t)snprintf(mark, sizeof mark, "  %s\xC3\x97", v); }
            if (c->fx.reverse) at += (size_t)snprintf(mark + at, sizeof mark - at, "  Reversed");
            if (c->fx.mute) snprintf(mark + at, sizeof mark - at, "  Muted");
            snprintf(text, sizeof text, "%s%s", V.names[c->source], mark);
            bare_row(.position = BARE_ABSOLUTE, .x = (float)left + 4, .y = 3, .max_width = (float)(right - left) - 8, .pad = { 1, 5, 1, 5 },
                     .radius = 4, .color = BARE_RGBA(0, 0, 0, 130), .passthrough = true) {
                bare_text(text, .font = app.font, .size = 10.5f, .color = BARE_RGB(240, 240, 244), .nowrap = true, .ellipsis = true);
            }
        }
        bare_box(.position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW, .radius = 5,
                 .border = sel && V.pick == PICK_CLIP ? 2.0f : 1.0f, .border_color = sel ? L.accent : L.hairline, .passthrough = true);
    }
    int64_t tr = vedit_trans_len(l, i);
    if (tr > 0) {   /* the part where both clips show */
        float tw = (float)((double)tr / 1e6 * V.pps);
        bool black = c->trans == VEDIT_TRANS_BLACK;
        char tl[64];
        snprintf(tl, sizeof tl, "%s", black ? "Fade through black" : "Cross-fade");
        bare_stack(.position = BARE_ABSOLUTE, .x = (float)x0, .y = D.clips_y, .width = tw > 3 ? tw : 3, .height = h, .radius = 5, .clip = true,
                   .color = black ? BARE_RGBA(0, 0, 0, 150) : BARE_RGBA(255, 255, 255, 90), .border = 1, .border_color = L.accent,
                   .align = BARE_CENTER, .justify = BARE_CENTER, .passthrough = true, .a11y = { .role = BARE_ROLE_TEXT, .label = tl }) {
            if (tw > 18) ui_icon(IC_LINK, 12, black ? BARE_RGB(255, 255, 255) : BARE_RGB(20, 20, 24));
        }
    }
}

/* The index of the first key with a PTS at or after t. */
static int key_index(VeditKeys *k, int64_t t) {
    int lo = 0, hi = vedit_keys_count(k);
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        VeditKey key;
        if (!vedit_keys_get(k, mid, &key)) break;
        if (key.pts_us < t) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

static void key_ticks(int i, float view) {
    VeditList *l = V.list;
    const VeditClip *c = &l->clips[i];
    VeditKeys *k = l->sources[c->source].keys;
    double x0 = px_of(vedit_clip_start(l, i)), w = (double)vedit_clip_len(c) / 1e6 * V.pps;
    if (!k || !l->on_keys || x0 + w < 0 || x0 > view) return;
    int a = key_index(k, c->in_us), b = key_index(k, c->out_us);
    if (b <= a || w / (b - a) < 6) return;   /* ticks 6 pixels apart or more */
    for (int j = a; j < b; j++) {
        VeditKey key;
        if (!vedit_keys_get(k, j, &key)) break;
        double off = (double)(c->fx.reverse ? c->out_us - key.pts_us : key.pts_us - c->in_us) / 1e6 * V.pps / vedit_clip_speed(c);
        double x = x0 + off;
        if (x < 0 || x > view) continue;
        bare_box(.position = BARE_ABSOLUTE, .x = (float)x, .y = D.clips_y + CLIP_H + WAVE_H + 1, .width = 1, .height = 5,
                 .color = L.muted, .passthrough = true);
    }
}

static void over_box(int i, float view) {
    VeditList *l = V.list;
    const VeditOver *o = &l->overs[i];
    double x0 = px_of(o->start_us), x1 = px_of(o->end_us);
    if (x1 < 0 || x0 > view) return;
    bool sel = V.pick == PICK_OVER && V.over == i, title = o->kind == VEDIT_OVER_TITLE;
    char text[256], label[320];
    if (title) snprintf(text, sizeof text, "%s", o->text);
    else u8_from_w(text, sizeof text, path_leaf(l->assets[o->asset].path), -1);
    for (char *p = text; *p; p++) if (*p == '\n') *p = ' ';
    snprintf(label, sizeof label, "%s %s", title ? "Title" : "Picture", text);
    bare_row(.id = BARE_IDI("vedit_over", i), .position = BARE_ABSOLUTE, .x = (float)x0, .y = RULER_H + D.layer[i] * (OVER_H + GAP),
             .width = (float)(x1 - x0 > 4 ? x1 - x0 : 4), .height = OVER_H, .radius = 5, .clip = true, .pad = { 0, 6, 0, 6 }, .gap = 5,
             .align = BARE_CENTER, .color = title ? (L.dark ? BARE_RGB(86, 66, 122) : BARE_RGB(219, 206, 242))
                                                  : (L.dark ? BARE_RGB(46, 98, 84) : BARE_RGB(200, 232, 220)),
             .border = sel ? 2.0f : 1.0f, .border_color = sel ? L.accent : L.hairline, .passthrough = true,
             .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = label, .selected = sel }) {
        if (x1 - x0 > 30) ui_icon(title ? 0xE8D2 : IC_PICTURES, 11, L.text);
        bare_text(text, .font = app.font, .size = 11, .color = L.text, .nowrap = true, .ellipsis = true);
    }
}

static void music_box(float view) {
    VeditList *l = V.list;
    const VeditMusic *m = &l->music;
    const VeditAsset *a = &l->assets[m->asset];
    int64_t len = vedit_length(l), file = a->duration_us - m->in_us, end = m->loop ? len : m->at_us + file;
    if (end > len) end = len;
    double x0 = px_of(m->at_us), x1 = px_of(end);
    if (x1 < 0 || x0 > view || file <= 0) return;
    bool sel = V.pick == PICK_MUSIC;
    char name[256], label[300];
    u8_from_w(name, sizeof name, path_leaf(a->path), -1);
    snprintf(label, sizeof label, "Music %s", name);
    int n = 0;
    const uint8_t *pk = vm_peaks(a->path, a->duration_us, &n);
    double left = x0 < 0 ? -x0 : 0, right = x1 > view ? view - x0 : x1 - x0;
    bare_stack(.id = BARE_ID("vedit_music"), .position = BARE_ABSOLUTE, .x = (float)x0, .y = D.music_y, .width = (float)(x1 - x0 > 4 ? x1 - x0 : 4),
               .height = MUSIC_H, .radius = 5, .clip = true, .color = L.dark ? BARE_RGB(38, 74, 60) : BARE_RGB(196, 230, 212),
               .passthrough = true, .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = label, .selected = sel }) {
        for (double at = 0; at < x1 - x0; at += (double)file / 1e6 * V.pps) {   /* once for each start of the song */
            double w = (double)file / 1e6 * V.pps, from = at > left ? at : left, to = at + w < right ? at + w : right;
            if (to > from)
                bare_stack(.position = BARE_ABSOLUTE, .x = (float)from, .y = 0, .width = (float)(to - from), .height = MUSIC_H, .passthrough = true) {
                    wave(pk, n, (double)m->in_us + (from - at) / V.pps * 1e6, 1e6 / V.pps, (float)(to - from), MUSIC_H - 6, 3,
                         pow(10, m->gain_db / 40), L.dark ? BARE_RGB(120, 200, 160) : BARE_RGB(40, 130, 90));
                }
            if (w < 4 || !m->loop) break;
        }
        bare_row(.position = BARE_ABSOLUTE, .x = (float)left + 4, .y = 3, .max_width = (float)(right - left) - 8, .pad = { 1, 5, 1, 5 },
                 .radius = 4, .gap = 5, .align = BARE_CENTER, .color = BARE_RGBA(0, 0, 0, 130), .passthrough = true) {
            ui_icon(IC_MUSIC, 10, BARE_RGB(240, 240, 244));
            bare_text(name, .font = app.font, .size = 10.5f, .color = BARE_RGB(240, 240, 244), .nowrap = true, .ellipsis = true);
        }
        bare_box(.position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW, .radius = 5, .border = sel ? 2.0f : 1.0f,
                 .border_color = sel ? L.accent : L.hairline, .passthrough = true);
    }
}

static void markers(float view) {
    VeditList *l = V.list;
    for (int i = 0; i < l->nmarkers; i++) {
        double x = px_of(l->markers[i]);
        if (x < -6 || x > view + 6) continue;
        char label[64], at[32];
        vedit_fmt_time(at, sizeof at, l->markers[i]);
        snprintf(label, sizeof label, "Marker at %s", at);
        bare_box(.position = BARE_ABSOLUTE, .x = (float)x, .y = 0, .width = 1, .height = D.height, .color = BARE_RGBA(240, 160, 40, 150),
                 .passthrough = true);
        bare_box(.id = BARE_IDI("vedit_mark", i), .position = BARE_ABSOLUTE, .x = (float)x - 4, .y = 0, .width = 9, .height = 11, .radius = 2,
                 .color = BARE_RGB(240, 160, 40), .passthrough = true, .a11y = { .role = BARE_ROLE_TEXT, .label = label });
    }
}

/* The scroll and the zoom of this frame. */
static void fit_view(float w) {
    double len_s = (double)vedit_length(V.list) / 1e6;
    if (w > 0) {
        double fit = len_s > 0 ? (w - 2 * PAD) / len_s : 50;
        if (V.fit || V.pps <= 0 || V.pps < fit) {
            if (D.what != DRAG_EDGE || V.pps <= 0 || V.pps > fit) V.pps = fit;   /* the zoom stays while an edge moves */
            V.fit = true;
        }
        double content = len_s * V.pps + 2 * PAD;
        if (V.reveal) {
            double px = px_of(V.playhead);
            if (px < PAD) V.scroll += px - PAD;
            else if (px > w - PAD) V.scroll += V.playing ? px - w * 0.2 : px - (w - PAD);   /* the play goes on at the left side */
        }
        if (V.scroll > content - w) V.scroll = content - w;
        if (V.scroll < 0) V.scroll = 0;
    }
    if (V.pps <= 0) V.pps = 50;
    V.reveal = false;
}

void ve_timeline(void) {
    VeditList *l = V.list;
    char pos[32], total[32], value[96];
    vedit_fmt_time(pos, sizeof pos, V.playhead);
    vedit_fmt_time(total, sizeof total, vedit_length(l));
    snprintf(value, sizeof value, "%s of %s", pos, total);
    float w = V.track.w;
    fit_view(w);
    if (D.what == DRAG_NONE) place_layers();   /* the rows stay while something moves */
    for (int i = 0; i < l->novers; i++) if (D.layer[i] >= D.layers) place_layers();
    D.clips_y = RULER_H + (float)D.layers * (OVER_H + GAP);
    D.music_y = D.clips_y + CLIP_H + WAVE_H + 8;
    D.height = D.music_y + (l->music.on ? MUSIC_H + GAP : 0);
    BareVec2 m = bare_mouse();
    double mx = m.x - V.track.x, my = m.y - V.track.y;
    BareCursor cursor = BARE_CURSOR_DEFAULT;
    if (ve_dragging() || (mx >= 0 && mx < V.track.w && my >= 0 && my < V.track.h)) {
        int item;
        VeditEdge edge;
        int what = ve_dragging() ? D.what : hit(mx, my, &item, &edge);
        if (what == DRAG_EDGE || what == DRAG_OVER_START || what == DRAG_OVER_END) cursor = BARE_CURSOR_RESIZE_EW;
        else if (what == DRAG_CLIPS || (ve_dragging() && (what == DRAG_OVER || what == DRAG_MUSIC))) cursor = BARE_CURSOR_MOVE;
    }
    bare_column(.width = BARE_GROW, .pad = { 2, 8, 8, 8 }) {
        bare_stack(.id = ve_timeline_id(), .width = BARE_GROW, .height = D.height, .clip = true, .radius = L.liquid ? 10.0f : 3.0f,
                   .color = L.dark ? BARE_RGB(24, 26, 32) : BARE_RGB(232, 235, 241), .border = 1,
                   .border_color = L.hairline, .focusable = true, .focus = { .border_color = L.accent }, .cursor = cursor,
                   .a11y = { .role = BARE_ROLE_SLIDER, .label = "Timeline", .value = value, .now = (float)((double)V.playhead / 1e6),
                             .min = 0, .max = (float)((double)vedit_length(l) / 1e6),
                             .help = "Left and Right move the playhead. S splits the clip." }) {
            V.track = bare_this().rect;
            input(bare_this());
            ruler(w);
            for (int i = 0; i < l->novers; i++) over_box(i, w);
            for (int i = 0; i < l->nclips; i++) clip_box(i, w);
            for (int i = 0; i < l->nclips; i++) key_ticks(i, w);
            if (l->music.on) music_box(w);
            markers(w);
            if (D.what == DRAG_CLIPS && D.to >= 0) {   /* where the clips go */
                double x = D.to < l->nclips ? px_of(vedit_clip_start(l, D.to)) : px_of(vedit_length(l));
                bare_box(.position = BARE_ABSOLUTE, .x = (float)x - 2, .y = D.clips_y - 3, .width = 4, .height = CLIP_H + WAVE_H + 6,
                         .radius = 2, .color = L.accent, .passthrough = true);
                int n = vedit_marked(l);
                char text[48];
                snprintf(text, sizeof text, n == 1 ? "%d clip" : "%d clips", n);
                bare_row(.position = BARE_ABSOLUTE, .x = (float)mx + 12, .y = D.clips_y + 14, .pad = { 3, 8, 3, 8 }, .radius = 6,
                         .color = L.accent, .passthrough = true) {
                    bare_text(text, .font = app.font, .size = 11.5f, .color = L.on_accent, .nowrap = true);
                }
            }
            float px = (float)px_of(V.playhead);
            bare_box(.position = BARE_ABSOLUTE, .x = px - 1, .y = 0, .width = 2, .height = D.height, .color = L.accent, .passthrough = true);
            bare_box(.position = BARE_ABSOLUTE, .x = px - 5, .y = 0, .width = 10, .height = 8, .radius = 3, .color = L.accent,
                     .passthrough = true);
        }
    }
}
