/* ui_edges.c: panel edges that the user drags, as in other Windows apps.
 *
 * Each panel tells this file where it is (ui_edge_panel) while it draws. After the panels, ui_edges_overlay puts an
 * invisible grip of 8 pixels on each edge, above the panels, so the grip also takes the pixels at the side of the
 * edge. The pointer over a grip shows the resize cursor, and after a short time an accent line shows the edge.
 * A drag changes the width between a minimum and a maximum. A double-click puts back the default width. When a
 * drag stops, the width goes to the settings (0: the default, which can change with the look). The default width of the
 * sidebar is one of four sizes, which the user or a profile chooses (side.size). */
#include "ui_side.h"
#include "db.h"

typedef struct EdgeDef {
    const char *key;      /* the settings key */
    float def, min, max;  /* pixels (UI_EDGE_SPLIT: a share of the row) */
    float frac;           /* the most of the window's width that the panel can take */
    float side;           /* +1: the edge is at the panel's right; -1: at its left */
} EdgeDef;

static const EdgeDef defs[UI_EDGE_COUNT] = {
    [UI_EDGE_SIDEBAR]    = { "edges.sidebar",    224, 170, 420, 0.35f, +1 },
    [UI_EDGE_PREVIEW]    = { "edges.preview",    300, 240, 720, 0.45f, -1 },
    [UI_EDGE_CODER_FIND] = { "edges.coder_find", 320, 240, 640, 0.45f, +1 },
    [UI_EDGE_VEDIT]      = { "edges.vedit",      280, 240, 520, 0.40f, -1 },
    [UI_EDGE_SPLIT]      = { "edges.split",      0.5f, 0.2f, 0.8f, 1, +1 },
};

static struct {
    bool loaded;
    float saved[UI_EDGE_COUNT];    /* from the settings: 0 = the default */
    float now[UI_EDGE_COUNT];      /* while a drag goes on; else the same as saved */
    BareRect rect[UI_EDGE_COUNT];  /* the panel this frame (UI_EDGE_SPLIT: the row of the two panes) */
    float gap[UI_EDGE_COUNT];
    bool seen[UI_EDGE_COUNT];
    double hover_since[UI_EDGE_COUNT];
    int drag;                      /* the edge that is dragged, or -1 */
    float drag_x, drag_w;
} E = { .drag = -1 };

static float default_w(UiEdge e) {
    if (e == UI_EDGE_SIDEBAR) {
        int64_t size = db_get_int("side.size", SIDE_MEDIUM);
        return side_width(size > 0 && size < SIDE_SIZES ? (SideSize)size : SIDE_MEDIUM, L.liquid ? 236.0f : 224.0f);
    }
    return defs[e].def;
}

static void load(void) {
    if (E.loaded) return;
    E.loaded = true;
    for (int e = 0; e < UI_EDGE_COUNT; e++) {
        double v = db_get_float(defs[e].key, 0);
        E.saved[e] = E.now[e] = v > 0 ? (float)v : 0;
    }
}

static float clamp_w(UiEdge e, float w) {
    const EdgeDef *d = &defs[e];
    float hi = d->max;
    if (e != UI_EDGE_SPLIT && app.win.x > 0 && app.win.x * d->frac < hi) hi = app.win.x * d->frac;
    if (hi < d->min) hi = d->min;
    return w < d->min ? d->min : w > hi ? hi : w;
}

float ui_edge_w(UiEdge e) {
    load();
    float w = E.now[e] > 0 ? E.now[e] : default_w(e);
    return clamp_w(e, w);
}

static void save(UiEdge e);

/* A width from a workspace (ui_workspace.c): kept as a drag would keep it. 0 or less changes nothing. */
void ui_edge_set(UiEdge e, float w) {
    load();
    if (e < 0 || e >= UI_EDGE_COUNT || !(w > 0) || E.drag == (int)e) return;
    float def = default_w(e);
    bool same = e == UI_EDGE_SIDEBAR && w > def - 0.5f && w < def + 0.5f;     /* the size stays, and no width of the user comes */
    E.now[e] = same ? 0 : clamp_w(e, w);
    save(e);
}

int ui_side_size(void) {
    load();
    if (E.now[UI_EDGE_SIDEBAR] > 0) return SIDE_SIZES;
    int64_t size = db_get_int("side.size", SIDE_MEDIUM);
    return size > 0 && size < SIDE_SIZES ? (int)size : SIDE_MEDIUM;
}

/* A size replaces the width that the user dragged. That width is kept, so SIDE_SIZES brings it back (Undo of a profile). */
void ui_side_size_set(int size) {
    load();
    float *now = &E.now[UI_EDGE_SIDEBAR];
    if (size >= SIDE_SIZES) *now = (float)db_get_float("side.dragged", 0);
    else {
        if (*now > 0) db_set_float("side.dragged", *now);
        *now = 0;
        db_set_int("side.size", size > 0 ? size : SIDE_MEDIUM);
    }
    save(UI_EDGE_SIDEBAR);
}

BareAnim ui_edge_anim(UiEdge e, BareAnim normal) { return E.drag == (int)e ? BARE_INSTANT : normal; }

void ui_edge_panel(UiEdge e, BareRect panel, float gap) {
    if (panel.w <= 0 || panel.h <= 0) return;
    E.rect[e] = panel;
    E.gap[e] = gap;
    E.seen[e] = true;
}

static void save(UiEdge e) {
    if (E.now[e] == E.saved[e]) return;
    E.saved[e] = E.now[e];
    db_set_float(defs[e].key, E.now[e]);
}

/* A theme can put the navigation pane on the right: then its edge is at its left. */
static float side_of(UiEdge e) { return e == UI_EDGE_SIDEBAR && L.part[TP_SIDEBAR] == 1 ? -1 : defs[e].side; }

/* The x of the edge, in window pixels. */
static float edge_x(UiEdge e) {
    BareRect r = E.rect[e];
    float g = E.gap[e] / 2;
    if (e == UI_EDGE_SPLIT) return r.x + (r.w - E.gap[e]) * ui_edge_w(e) + g;
    return side_of(e) > 0 ? r.x + r.w + g : r.x - g;
}

static void grip(UiEdge e) {
    BareRect r = E.rect[e];
    float x = edge_x(e);
    BareVec2 m = bare_mouse();
    bool dragging = E.drag == (int)e;
    double now = bare_time();
    bool show = dragging || (E.hover_since[e] > 0 && now - E.hover_since[e] > 0.3);
    bare_stack(.id = BARE_IDI("edge", (uint32_t)e), .position = BARE_ABSOLUTE, .x = x - 4, .y = r.y, .width = 8,
               .height = r.h, .align = BARE_CENTER, .cursor = BARE_CURSOR_RESIZE_EW) {
        BareState s = bare_this();
        bare_box(.width = 2, .height = BARE_GROW, .radius = 1, .color = L.accent, .opacity = show ? 1.0f : BARE_ZERO,
                 .passthrough = true, .animate = L.fast);
        if (s.hovered || dragging) {
            if (E.hover_since[e] <= 0) E.hover_since[e] = now;
            if (!show) bare_wake_in(0.32f);   /* the line shows after a short hover */
        } else {
            E.hover_since[e] = 0;
        }
        if (s.double_clicked) {   /* back to the default width */
            E.drag = -1;
            E.now[e] = 0;
            save(e);
        } else if (s.pressed) {
            float span = e == UI_EDGE_SPLIT ? r.w - E.gap[e] : 1;
            if (!dragging) {
                E.drag = (int)e;
                E.drag_x = m.x;
                E.drag_w = ui_edge_w(e) * span;
            }
            float w = E.drag_w + (m.x - E.drag_x) * side_of(e);
            if (e == UI_EDGE_SPLIT) w = span > 0 ? w / span : 0.5f;
            w = clamp_w(e, w);
            if (w != ui_edge_w(e)) E.now[e] = w;
        } else if (dragging) {
            E.drag = -1;
            save(e);
        }
    }
}

void ui_edges_overlay(void) {
    for (int e = 0; e < UI_EDGE_COUNT; e++) {
        if (E.seen[e]) grip((UiEdge)e);
        else if (E.drag == e) E.drag = -1;   /* the panel closed during the drag */
        E.seen[e] = false;
    }
}
