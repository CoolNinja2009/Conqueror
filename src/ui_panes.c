/* ui_panes.c: the panes of the file area (docs/plans/m34-panes.md). The layout itself is in panes.c.
 *
 * The state: app.tabs holds the tabs of all panes, and Tab.pane tells the pane. app_panes_settle puts all of it in order after
 * a change: a pane without tabs closes, each pane has a tab on the screen, and app.active is that of the pane with the focus.
 *
 * The drawing: each pane has its tab bar and its content. A command can close a tab or a pane while the frame draws it, so the
 * frame draws a copy of the layout. The memory of a closed tab stays until the next frame (tab_free_later in main.c).
 *
 * The edges: a grip of 8 pixels between two panes, as ui_edges.c has for the other panels. A double-click gives both sides the
 * same size. The shares go to the session with the tabs. */
#include "app.h"
#include <stdio.h>
#include <string.h>

/* ---- the state -------------------------------------------------------------------------------------------------------- */

bool app_is_split(void) { return panes_count(&app.panes) > 1; }

int app_pane_tabs(int pane, int out[MAX_TABS]) {
    int n = 0;
    for (int i = 0; i < app.tab_count; i++)
        if (app.tabs[i]->pane == pane) out[n++] = i;
    return n;
}

static int first_of(int pane) {
    for (int i = 0; i < app.tab_count; i++)
        if (app.tabs[i]->pane == pane) return i;
    return -1;
}

static int index_of(uint32_t uid) {
    for (int i = 0; i < app.tab_count; i++)
        if (app.tabs[i]->uid == uid) return i;
    return -1;
}

Tab *app_pane_tab(int pane) {
    if (pane < 0 || pane >= PANES_MAX) return NULL;
    int i = index_of(app.pane_open[pane]);
    return i >= 0 && app.tabs[i]->pane == pane ? app.tabs[i] : NULL;
}

bool app_tab_shown(const Tab *t) { return t && t->pane >= 0 && t->pane < PANES_MAX && app.pane_open[t->pane] == t->uid; }

/* The pane that had the focus last, of all but this one. */
static int other_pane(int pane) {
    int list[PANES_MAX], n = panes_list(&app.panes, list), best = -1;
    for (int k = 0; k < n; k++)
        if (list[k] != pane && app.pane_used[list[k]] && (best < 0 || app.pane_used[list[k]] > app.pane_used[best])) best = list[k];
    return best >= 0 ? best : n > 1 ? panes_next(&app.panes, pane, 1) : -1;
}

Tab *app_other_pane(void) { return app_pane_tab(other_pane(app.pane)); }

static void set_focus(int pane) {
    static uint32_t count;
    app.pane = pane;
    app.pane_used[pane] = ++count;
}

static void close_empty(int pane) {
    int back = app.pane == pane ? other_pane(pane) : app.pane;
    int near = panes_close(&app.panes, pane);
    if (near < 0) return;
    app.pane_open[pane] = app.pane_used[pane] = 0;
    if (app.pane == pane) set_focus(back >= 0 ? back : near);
}

void app_panes_settle(void) {
    if (!app.tab_count) { app.panes = (PaneLayout){ 0 }; app.pane = app.active = 0; return; }
    int list[PANES_MAX], n = panes_list(&app.panes, list);
    if (!panes_has(&app.panes, app.pane)) app.pane = list[0];
    for (int i = 0; i < app.tab_count; i++)
        if (!panes_has(&app.panes, app.tabs[i]->pane)) app.tabs[i]->pane = list[0];
    for (int k = 0; k < n; k++)
        if (first_of(list[k]) < 0) close_empty(list[k]);
    n = panes_list(&app.panes, list);
    if (n == 1 && list[0] != 0) {           /* one pane always has the number 0 */
        for (int i = 0; i < app.tab_count; i++) app.tabs[i]->pane = 0;
        app.pane_open[0] = app.pane_open[list[0]];
        app.pane_used[0] = app.pane_used[list[0]];
        app.pane_open[list[0]] = app.pane_used[list[0]] = 0;
        panes_rename(&app.panes, list[0], 0);
        app.pane = list[0] = 0;
    }
    for (int k = 0; k < n; k++)
        if (!app_pane_tab(list[k])) app.pane_open[list[k]] = app.tabs[first_of(list[k])]->uid;
    app.active = index_of(app.pane_open[app.pane]);
    app_wake();
}

void ui_focus_pane(int pane) {
    if (app.pane == pane || !app_pane_tab(pane)) return;
    app_end_edit();
    set_focus(pane);
    app.active = index_of(app.pane_open[pane]);
    app_wake();
}

void app_activate(int i) {
    if (i < 0 || i >= app.tab_count) return;
    Tab *t = app.tabs[i];
    if (i != app.active || t->pane != app.pane) app_end_edit();
    app.pane_open[t->pane] = t->uid;
    set_focus(t->pane);
    app.active = i;
    app_wake();
}

/* ---- tabs that go to another pane ---- */

static bool no_space(void) {
    if (app.tab_count < MAX_TABS) return false;
    app_toast("You have %d tabs open. Close one first.", MAX_TABS);
    return true;
}

static Tab *copy_of(Tab *t) {
    TabState s;
    tab_capture(t, &s);
    Tab *n = tab_restore(&s);
    tabstate_free(&s);
    return n ? n : tab_new(t->kind, t->path);
}

/* Takes tab i out of the list and puts t in before the tab `at` (-1: at the end). i: -1 for a new tab. Returns its place. */
static int place_tab(Tab *t, int i, int at) {
    if (i >= 0) {
        memmove(app.tabs + i, app.tabs + i + 1, sizeof(Tab *) * (size_t)(app.tab_count - i - 1));
        app.tab_count--;
        if (at > i) at--;
    }
    if (at < 0 || at > app.tab_count) at = app.tab_count;
    memmove(app.tabs + at + 1, app.tabs + at, sizeof(Tab *) * (size_t)(app.tab_count - at));
    app.tabs[at] = t;
    app.tab_count++;
    return at;
}

/* The pane that loses tab i shows the tab beside it. */
static void leave(int i) {
    Tab *t = app.tabs[i];
    if (app.pane_open[t->pane] != t->uid) return;
    int list[MAX_TABS], n = app_pane_tabs(t->pane, list), k = 0;
    while (k < n - 1 && list[k] != i) k++;
    app.pane_open[t->pane] = k + 1 < n ? app.tabs[list[k + 1]]->uid : k > 0 ? app.tabs[list[k - 1]]->uid : 0;
}

static void arrive(Tab *t, int pane) {
    t->pane = pane;
    app.pane_open[pane] = t->uid;
    app_end_edit();
    app_panes_settle();                     /* the pane that it left can close, and the number of its pane can change */
    app_activate(index_of(t->uid));
    app_show_files();
}

void app_tab_to_pane(int i, int pane, int at, bool copy) {
    if (i < 0 || i >= app.tab_count || !panes_has(&app.panes, pane) || (copy && no_space())) return;
    Tab *t = copy ? copy_of(app.tabs[i]) : app.tabs[i];
    if (!t) return;
    if (!copy && t->pane != pane) leave(i);
    if (at < 0) {                           /* after the last tab of that pane */
        int list[MAX_TABS], n = app_pane_tabs(pane, list);
        at = n ? list[n - 1] + 1 : app.tab_count;
    }
    place_tab(t, copy ? -1 : i, at);
    arrive(t, pane);
}

static bool alone(int i) {
    int list[MAX_TABS];
    return app_pane_tabs(app.tabs[i]->pane, list) == 1;
}

/* The only tab of a pane can't leave for an edge of that same pane: its pane would close. So it makes a copy. */
bool app_dock_copies(int i, const PaneDrop *to) {
    return to->side < PANE_MIDDLE && alone(i) && (!app_is_split() || (!to->outer && to->pane == app.tabs[i]->pane));
}

void app_dock_tab(int i, const PaneDrop *to, bool copy) {
    if (i < 0 || i >= app.tab_count || to->side == PANE_NOWHERE) return;
    if (to->side == PANE_MIDDLE) { app_tab_to_pane(i, to->pane, -1, copy); return; }
    if (app_dock_copies(i, to)) copy = true;
    if (copy && no_space()) return;
    PaneLayout l = app.panes;
    int from = app.tabs[i]->pane;
    bool closes = !copy && alone(i);
    if (closes) panes_close(&l, from);
    int pane = panes_split(&l, to->pane, to->side, to->outer);
    if (pane < 0) { app_toast("You have %d panes open. Close one first.", PANES_MAX); return; }
    Tab *t = copy ? copy_of(app.tabs[i]) : app.tabs[i];
    if (!t) return;
    if (!copy) leave(i);
    else place_tab(t, -1, i + 1);
    if (closes) app.pane_open[from] = app.pane_used[from] = 0;
    app.panes = l;
    arrive(t, pane);
}

/* ---- the commands ---- */

static struct {
    PaneRect area;          /* the file area of the last frame that showed it */
    bool seen, had;         /* this frame showed it, the last one did */
    PaneLayout l;           /* what this frame draws */
    Tab *tab[PANES_MAX];
    int home;               /* the pane with the Home page of Liquid, which exists once; the others show the places */
    PaneEdge edge[PANES_MAX - 1];
    int edges;
    int drag;               /* the split that the user drags, or -1 */
    float drag_at;          /* the pointer from the start of the edge */
    double hover_since[PANES_NODES];
} V = { .drag = -1 };

static float gap(void) { return L.liquid ? 8.0f : 1.0f; }

bool app_pane_split(PaneSide side) {
    if (side >= PANE_MIDDLE || !app.tab_count || no_space()) return false;
    if (panes_count(&app.panes) >= PANES_MAX) { app_toast("You have %d panes open. Close one first.", PANES_MAX); return false; }
    if (app_is_split() && V.area.w > 0) {
        PaneRect r[PANES_MAX];
        panes_rects(&app.panes, V.area, gap(), r);
        bool across = side == PANE_LEFT || side == PANE_RIGHT;
        if (across ? (r[app.pane].w - gap()) / 2 < PANES_MIN_W : (r[app.pane].h - gap()) / 2 < PANES_MIN_H) {
            app_toast("This pane is too small to split.");
            return false;
        }
    }
    PaneDrop to = { .side = side, .pane = app.pane };
    int count = app.tab_count;
    active_tab();                           /* it wakes: the copy needs its view */
    app_dock_tab(app.active, &to, true);
    if (app.tab_count == count) return false;
    bare_announce("A new pane is open and has the focus.", false);
    return true;
}

static bool same_place(const Tab *a, const Tab *b) {
    return a->kind == b->kind && !strcmp(a->filter, b->filter) && !strcmp(a->search_q, b->search_q) &&
           (a->kind != LOC_DIR || (a->path && b->path && !plat_path_cmp(a->path, b->path)));
}

/* All tabs go into the pane with the focus. A tab that shows the same place as one there closes: a new pane starts as a copy. */
static void join_all(void) {
    int keep = app.pane;
    uint32_t open = app.tabs[app.active]->uid;
    for (int i = app.tab_count - 1; i >= 0; i--) {
        Tab *t = app.tabs[i];
        if (t->pane == keep) continue;
        bool twice = false;
        for (int k = 0; k < app.tab_count && !twice; k++) twice = app.tabs[k]->pane == keep && same_place(t, app.tabs[k]);
        if (!twice) continue;
        app_close_tab(i);                   /* the pane of the focus can get another number when one pane stays */
        keep = app.pane;
    }
    app.panes = (PaneLayout){ 0 };
    app.pane = 0;
    memset(app.pane_used, 0, sizeof app.pane_used);
    memset(app.pane_open, 0, sizeof app.pane_open);
    app.pane_open[0] = open;
    for (int i = 0; i < app.tab_count; i++) app.tabs[i]->pane = 0;
    app_panes_settle();
}

void app_split(bool on) {
    if (on == app_is_split()) return;
    app_end_edit();
    if (on) app_pane_split(PANE_RIGHT);
    else { join_all(); app_toast("All tabs are in one pane."); }
}

void app_pane_close(int pane) {
    if (!app_is_split()) { app_toast("Only one pane is open."); return; }
    if (!panes_has(&app.panes, pane)) return;
    uint32_t uid[MAX_TABS];
    int list[MAX_TABS], n = app_pane_tabs(pane, list);
    for (int k = 0; k < n; k++) uid[k] = app.tabs[list[k]]->uid;
    for (int k = 0; k < n; k++) app_close_tab(index_of(uid[k]));
    app_toast(n == 1 ? "Closed the pane. Ctrl+Shift+T opens its tab again." : "Closed the pane. Ctrl+Shift+T opens its tabs again.");
}

void app_pane_to_other(void) {
    int pane = other_pane(app.pane);
    if (pane >= 0) { app_tab_to_pane(app.active, pane, -1, false); return; }
    PaneDrop to = { .side = PANE_RIGHT, .pane = app.pane };
    app_dock_tab(app.active, &to, false);
}

/* ---- the drawing ------------------------------------------------------------------------------------------------------ */

void ui_panes_area(BareRect r) {
    if (r.w <= 0 || r.h <= 0) return;
    V.area = (PaneRect){ r.x, r.y, r.w, r.h };
    V.seen = true;
}

bool ui_panes_drop(BareVec2 at, int from, bool only, PaneDrop *out) {
    if (!V.had) return false;
    *out = panes_drop(&app.panes, V.area, gap(), at.x, at.y, from, only);
    return out->side != PANE_NOWHERE;
}

static void draw_pane(int p, float grow, int place, int count, bool went) {
    Tab *t = V.tab[p];
    ui_pane = (uint32_t)p;
    char label[NAME_MAX_U8 + 32];
    snprintf(label, sizeof label, "Pane %d of %d, %s", place, count, t ? t->title : "");
    bare_column(.id = BARE_IDI("pane", (uint32_t)p), .width = BARE_GROW, .height = BARE_GROW, .grow = grow, .clip = true,
                .radius = L.liquid ? L.r_card : 0, .a11y = { .role = BARE_ROLE_PANE, .label = label }) {
        BareState st = bare_this();
        /* A press anywhere in a pane gives it the focus, the rows and buttons inside included, so the column's own pressed
         * state isn't enough: a button going down while the mouse is over the pane counts too. */
        if (st.pressed || (went && st.hovered)) ui_focus_pane(p);
        if (t) {
            ui_pane_tabs(p, st.rect.w);
            ui_pane_content(t, p == V.home);
        }
    }
    ui_pane = 0;
}

static void draw_node(int n, float grow, int *place, int count, bool went) {
    const PaneNode *p = &V.l.node[n];
    if (p->kind == PANE_LEAF) { draw_pane(p->pane, grow, ++*place, count, went); return; }
    float share = p->share;
    for (int k = 0; k < V.edges; k++)
        if (V.edge[k].node == n) share = panes_share(&V.l, n, V.edge[k].whole, gap(), share);
    bool beside = p->kind == PANE_BESIDE;
    /* Liquid has a free gap between the panes. In the other looks a line of 1 pixel takes the gap. */
#define PARTS { \
        draw_node(p->a, share, place, count, went); \
        if (!L.liquid) bare_box(.width = beside ? 1 : BARE_GROW, .height = beside ? BARE_GROW : 1, .color = L.hairline); \
        draw_node(p->b, 1 - share, place, count, went); \
    }
    float between = L.liquid ? gap() : 0;
    if (beside) bare_row(.id = BARE_IDI("pane_split", (uint32_t)n), .width = BARE_GROW, .height = BARE_GROW, .grow = grow, .gap = between) PARTS
    else bare_column(.id = BARE_IDI("pane_split", (uint32_t)n), .width = BARE_GROW, .height = BARE_GROW, .grow = grow, .gap = between) PARTS
#undef PARTS
}

void ui_panes_draw(void) {
    V.l = app.panes;
    int list[PANES_MAX], n = panes_list(&V.l, list), place = 0;
    V.home = -1;
    for (int k = 0; k < n; k++) {
        Tab *t = V.tab[list[k]] = app_pane_tab(list[k]);
        if (t && t->asleep) tab_wake(t);
        if (t && V.home < 0 && t->kind == LOC_HOME && !tab_lists(t)) V.home = list[k];
    }
    bool went = ui_mouse_went_down();
    bare_row(.id = BARE_ID("panes"), .width = BARE_GROW, .height = BARE_GROW) {
        ui_panes_area(bare_this().rect);
        V.edges = V.area.w > 0 ? panes_edges(&V.l, V.area, gap(), V.edge) : 0;
        draw_node(V.l.root, 1, &place, n, went);
    }
}

/* ---- the edges between the panes ---- */

static void grip(const PaneEdge *e) {
    BareVec2 m = bare_mouse();
    bool dragging = V.drag == e->node;
    double now = bare_time(), *since = &V.hover_since[e->node];
    bool show = dragging || (*since > 0 && now - *since > 0.3);
    float x = e->below ? e->r.x : e->r.x + e->r.w / 2 - 4, y = e->below ? e->r.y + e->r.h / 2 - 4 : e->r.y;
    float span = (e->below ? e->whole.h : e->whole.w) - gap(), now_at = (e->below ? e->r.y - e->whole.y : e->r.x - e->whole.x) / (span > 1 ? span : 1);
    float said;
    bare_stack(.id = BARE_IDI("pane_edge", (uint32_t)e->node), .position = BARE_ABSOLUTE, .x = x, .y = y,
               .width = e->below ? e->r.w : 8, .height = e->below ? 8 : e->r.h, .align = BARE_CENTER,
               .cursor = e->below ? BARE_CURSOR_RESIZE_NS : BARE_CURSOR_RESIZE_EW,
               .a11y = { .role = BARE_ROLE_SLIDER, .label = e->below ? "Height of the pane above" : "Width of the pane on the left",
                         .now = (float)(int)(now_at * 100 + 0.5f), .min = 0, .max = 100 }) {
        BareState s = bare_this();
        bare_box(.width = e->below ? BARE_GROW : 2, .height = e->below ? 2 : BARE_GROW, .radius = 1, .color = L.accent,
                 .opacity = show ? 1.0f : BARE_ZERO, .passthrough = true, .animate = L.fast);
        if (s.hovered || dragging) {
            if (*since <= 0) *since = now;
            if (!show) bare_wake_in(0.32f);   /* the line shows after a short hover */
        } else *since = 0;
        if (bare_a11y_value(0, &said))
            panes_set_share(&app.panes, e->node, panes_share(&app.panes, e->node, e->whole, gap(), said / 100));
        if (s.double_clicked) {
            V.drag = -1;
            panes_set_share(&app.panes, e->node, 0.5f);
            app_wake();
        } else if (s.pressed) {
            float at = e->below ? m.y : m.x, from = e->below ? e->r.y : e->r.x;
            if (!dragging) { V.drag = e->node; V.drag_at = at - from; }
            float share = (at - V.drag_at - (e->below ? e->whole.y : e->whole.x)) / (span > 1 ? span : 1);
            panes_set_share(&app.panes, e->node, panes_share(&app.panes, e->node, e->whole, gap(), share));
        } else if (dragging) V.drag = -1;
    }
}

void ui_panes_overlay(void) {
    if (V.seen && app_is_split()) {
        PaneEdge e[PANES_MAX - 1];
        int n = panes_edges(&app.panes, V.area, gap(), e);
        for (int k = 0; k < n; k++) grip(&e[k]);
    } else V.drag = -1;
    V.had = V.seen;
    V.seen = false;
}

/* ---- the map in the title bar ---- */

/* A small picture of the panes. A click on one goes to that pane, also when a tool or an editor hides them. */
void ui_panes_map(void) {
    enum { W = 38, H = 24 };
    PaneRect r[PANES_MAX];
    int list[PANES_MAX], n = panes_list(&app.panes, list), go = -1;
    panes_rects(&app.panes, (PaneRect){ 0, 0, W, H }, 2, r);
    bare_stack(.id = BARE_ID("panes_map"), .width = W, .height = H, .a11y = { .role = BARE_ROLE_GROUP, .label = "Panes" }) {
        for (int k = 0; k < n; k++) {
            int p = list[k];
            Tab *t = app_pane_tab(p);
            bool on = p == app.pane;
            char label[NAME_MAX_U8 + 32];
            snprintf(label, sizeof label, "Pane %d, %s (Alt+%d)", k + 1, t ? t->title : "", k + 1);
            bare_stack(.id = BARE_IDI("panes_map_cell", (uint32_t)p), .position = BARE_ABSOLUTE, .x = r[p].x, .y = r[p].y,
                       .width = r[p].w, .height = r[p].h, .radius = L.liquid ? 4.0f : 2.0f, .hover = { .color = on ? L.accent : L.muted },
                       .color = on ? L.accent : BARE_RGBA(L.muted.r, L.muted.g, L.muted.b, 90),
                       .a11y = { .role = BARE_ROLE_BUTTON, .label = label, .selected = on }, .cursor = BARE_CURSOR_ARROW,
                       .animate = L.fast) {
                BareState cell = bare_this();
                if (cell.clicked) go = p;
                ui_arc_tip(BARE_IDI("panes_map_cell", (uint32_t)p), cell, label);
            }
        }
    }
    if (go < 0) return;
    ui_focus_pane(go);
    app_show_files();
}
