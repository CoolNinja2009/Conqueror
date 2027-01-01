/* ui_tabdock.c: tabs that the user drags, in a tab bar, to another pane and between windows.
 *
 * In its bar: a tab that the user drags more than a few pixels changes its place when the pointer goes past the
 * middle of the tab beside it. The other tabs slide (their layout animation).
 *
 * Out of the bar, the dragged tab shows as a card at the pointer, and the card says what a release does (find_target):
 *   - at an edge of the file area or of a pane, the tab becomes a pane there. A tinted area shows the place.
 *   - over the tab bar or the middle of another pane, the tab goes into that pane.
 *   - over anything else, the tab opens in a new window at the pointer (app_move_tab_to_window_at). When the window has
 *     only this tab, the window itself moves there.
 * Ctrl makes a copy for the first two. Esc stops the drag.
 *
 * When the pointer leaves the window, the drag goes on in the system's drag loop (plat_dnd_drag_tab), with a
 * "Conqueror.Tab" token and a card with the tab's title as the drag image:
 *   - over a tab bar or an edge of another Conqueror window, that window shows where the tab goes, and a release docks the
 *     tab there: that window loads the tab from the saved session under the token (session_take_tab) and tells
 *     this window, which then removes its tab (app_await_tab_move). A window that loses its last tab closes.
 *   - a release over anything else opens the tab in a new window at the pointer, as above.
 *   - Esc stops the drag, and nothing changes.
 * The drag can also come back to its own window: then a release does what it does without the system's loop. */
#include "app.h"
#include "db.h"
#include "plat/plat.h"
#include "plat/plat_dnd.h"
#include "plat/plat_window.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DRAG_START 6.0f     /* pixels that the pointer moves before a press becomes a drag */
#define BAND 26.0f          /* pixels above and below the tab bar of the title bar that still count as the bar */
#define PANE_BAND 4.0f      /* the same for the bar of a pane, where other panes are near */

/* The tab bars and the tabs in them: [0] as this frame draws them, [1] the last frame. */
static struct {
    struct { uint32_t uid; BareRect r; } tab[MAX_TABS];
    int n;
    BareRect bar[PANES_MAX];
    bool has[PANES_MAX];
} B[2];

typedef enum TargetKind { TO_NOTHING = 0, TO_BAR, TO_PANE, TO_WINDOW } TargetKind;
typedef struct Target {
    TargetKind kind;
    int pane, at;           /* TO_BAR: the pane, and the number of its tabs before the place */
    PaneDrop drop;          /* TO_PANE */
} Target;

/* the drag of a tab of this window */
static struct {
    uint32_t uid;           /* the tab (0: none) */
    BareVec2 press;
    bool dragging, out, to_ole;
    bool from_pane;         /* the press was in the tab bar of a pane, not in the title bar */
    bool panes;             /* the panes stay on the screen, also when the tab has a tool. It changes only between two frames */
    bool stopped;           /* Esc: nothing more until the button is up */
    bool released;          /* the release does its work after the frame is drawn */
    Target to;              /* out: where it goes */
    int move_to;            /* a place in the bar for the tab, done after the bar is drawn (-1: none) */
} S = { .move_to = -1 };

static char outgoing[40];   /* the token of this window's tab in the system's drag loop */
static uint32_t outgoing_uid;
static bool self_drop;      /* that tab came back to this window ... */
static Target self_to;      /* ... and goes here */
static bool self_copy;      /* ... as a copy, with Ctrl */

/* a tab of the system's drag loop over this window, and one that arrived */
static struct { bool over, ctrl; Target to; } H;
static struct { bool waiting; char token[40]; Target to; } A;

static int index_of(uint32_t uid) {
    for (int i = 0; i < app.tab_count; i++)
        if (app.tabs[i]->uid == uid) return i;
    return -1;
}

static BareRect rect_of(uint32_t uid) {
    for (int k = 0; k < B[1].n; k++)
        if (B[1].tab[k].uid == uid) return B[1].tab[k].r;
    return (BareRect){ 0 };
}

static bool more_tabs(void) {   /* the window stays when this tab goes */
    return app.tab_count > 1 || ui_coder_tab_wanted() || ui_vedit_tab_wanted() || ui_download_tab_wanted();
}

static bool only_tab(int i) {
    int list[MAX_TABS];
    return i >= 0 && app_pane_tabs(app.tabs[i]->pane, list) == 1;
}

/* The place in the bar for a tab dropped at x: the number of tabs whose middle is to the left of x. */
static int place_at(int pane, float x) {
    int list[MAX_TABS], n = app_pane_tabs(pane, list), at = 0;
    for (int k = 0; k < n; k++) {
        BareRect r = rect_of(app.tabs[list[k]]->uid);
        if (r.w > 0 && x > r.x + r.w / 2) at = k + 1;
    }
    return at;
}

static bool on_bar(int pane, BareVec2 m) {
    if (!B[1].has[pane]) return false;
    BareRect b = B[1].bar[pane];
    if (app_is_split() && !ui_full_view_shown())
        return m.x >= b.x && m.x < b.x + b.w && m.y >= b.y - PANE_BAND && m.y < b.y + b.h + PANE_BAND;
    return m.y >= b.y - BAND && m.y <= b.y + b.h + BAND;    /* the title bar: also beside the tabs */
}

static bool in_window(BareVec2 m) { return m.x >= 0 && m.y >= 0 && m.x < app.win.x && m.y < app.win.y; }

/* i: the tab of this window, or -1 for a tab of another one. */
static Target find_target(BareVec2 m, int i, bool ctrl) {
    Target to = { .kind = TO_WINDOW };
    int from = i >= 0 ? app.tabs[i]->pane : -1;
    for (int p = 0; p < PANES_MAX; p++)
        if (on_bar(p, m)) return (Target){ .kind = TO_BAR, .pane = p, .at = place_at(p, m.x) };
    bool copy = i >= 0 && ctrl;
    if (ui_panes_drop(m, from, only_tab(i) && !copy, &to.drop) &&
        (to.drop.side != PANE_MIDDLE || (i >= 0 && to.drop.pane != from))) to.kind = TO_PANE;
    return to;
}

/* The index in app.tabs of the tab that comes after the place, or -1 for the end of that bar. */
static int index_at(const Target *to) {
    int list[MAX_TABS], n = app_pane_tabs(to->pane, list);
    return to->at < n ? list[to->at] : -1;
}

static void land(int i, const Target *to, bool copy) {
    if (to->kind == TO_BAR) app_tab_to_pane(i, to->pane, index_at(to), copy);
    else if (to->kind == TO_PANE) app_dock_tab(i, &to->drop, copy);
}

static void new_window(int i, BareVec2 press) {
    int sx, sy;
    plat_window_cursor(&sx, &sy);
    if (more_tabs()) app_move_tab_to_window_at(i, true, sx, sy);
    else plat_window_place(sx, sy, press.x, press.y);   /* the only tab: the window goes there */
}

static void reset(void) {
    S.uid = 0;
    S.dragging = S.out = S.to_ole = S.stopped = S.released = S.from_pane = false;
    S.to.kind = TO_NOTHING;
    S.move_to = -1;
}

/* For hidden tests (docs/notes/testing.md): with CONQUEROR_HOLD_TAB=1 a drag goes on after the release, until Enter. So a script
 * can take a picture of it, and can hold Ctrl for the drop. */
static bool hold_on(void) {
    static int on = -1;
    if (on < 0) { const char *v = getenv("CONQUEROR_HOLD_TAB"); on = v && v[0] == '1'; }
    return on != 0;
}

static bool held(void) { return hold_on() && !bare_key_pressed(BARE_KEY_ENTER); }

bool ui_tabdock_keys(void) {
    if (S.dragging && hold_on() && bare_key_pressed(BARE_KEY_ENTER)) return true;
    if (!S.dragging || S.to_ole || S.stopped || !bare_key_pressed(BARE_KEY_ESCAPE)) return false;
    S.stopped = true;
    S.dragging = S.out = false;
    S.move_to = -1;
    return true;
}

bool ui_tabdock_shows_panes(void) { return S.panes; }

void ui_tabdock_bar(int pane, BareRect r) {
    if (pane < 0 || pane >= PANES_MAX || r.w <= 0) return;
    B[0].bar[pane] = r;
    B[0].has[pane] = true;
}

void ui_tabdock_tab(int i, BareState s) {
    if (i < 0 || i >= app.tab_count) return;
    Tab *t = app.tabs[i];
    if (B[0].n < MAX_TABS) { B[0].tab[B[0].n].uid = t->uid; B[0].tab[B[0].n++].r = s.rect; }
    if (!S.uid) {
        if (s.pressed && !ui_dnd_active()) {
            S.uid = t->uid;
            S.press = bare_mouse();
            S.from_pane = app_is_split() && !ui_full_view_shown();
            ui_dnd_log("tab %d pressed at %.0f %.0f", i, S.press.x, S.press.y);
        }
        return;
    }
    if (S.uid != t->uid || S.to_ole) return;
    BareVec2 m = bare_mouse();
    if (!s.pressed && !(S.dragging && S.out && held())) {   /* the release */
        if (S.dragging && S.out && in_window(m)) S.to = find_target(m, i, bare_key_down(BARE_KEY_CTRL)), S.released = true;
        else reset();
        return;
    }
    if (S.stopped) return;
    float dx = m.x - S.press.x, dy = m.y - S.press.y;
    if (!S.dragging && dx * dx + dy * dy > DRAG_START * DRAG_START) {
        S.dragging = true;
        app_show_files();
        app_activate(i);
    }
    if (!S.dragging) return;
    S.out = false;
    if (on_bar(t->pane, m)) {
        int list[MAX_TABS], n = app_pane_tabs(t->pane, list), k = 0;
        while (k < n - 1 && list[k] != i) k++;
        BareRect next = k + 1 < n ? rect_of(app.tabs[list[k + 1]]->uid) : (BareRect){ 0 };
        BareRect before = k > 0 ? rect_of(app.tabs[list[k - 1]]->uid) : (BareRect){ 0 };
        if (next.w > 0 && m.x > next.x + next.w / 2) S.move_to = list[k + 1];
        else if (before.w > 0 && m.x < before.x + before.w / 2) S.move_to = list[k - 1];
    } else if (in_window(m)) {
        S.out = true;
        S.to = find_target(m, i, bare_key_down(BARE_KEY_CTRL));
    } else {
        S.to_ole = true;    /* left the window: the system's drag loop, after this frame */
        ui_dnd_log("tab %d left the window at %.0f %.0f", i, m.x, m.y);
    }
    bare_wake_in(0.05f);
}

static void move_tab(int from, int to) {
    if (from < 0 || from >= app.tab_count || to < 0 || to >= app.tab_count || from == to) return;
    Tab *t = app.tabs[from];
    if (from < to) memmove(app.tabs + from, app.tabs + from + 1, sizeof(Tab *) * (size_t)(to - from));
    else memmove(app.tabs + to + 1, app.tabs + to, sizeof(Tab *) * (size_t)(from - to));
    app.tabs[to] = t;
    app_panes_settle();
}

/* A tab that another window gave this one: it goes in at its place, and that window hears that it arrived. */
static void take_arrived(void) {
    if (!A.waiting) return;
    A.waiting = false;
    /* A full window keeps the saved tab: with no answer, the other window keeps its tab. */
    if (app.tab_count >= MAX_TABS) { app_toast("You have %d tabs open. Close one first.", MAX_TABS); return; }
    Tab *t = session_take_tab(A.token);
    wchar_t wtoken[40], name[80];
    w_from_u8(wtoken, 40, A.token, -1);
    ui_dnd_log("tab arrived: %s", t ? "taken" : "not found");
    if (t) {
        app_show_files();
        uint32_t uid = t->uid;
        app_adopt_tab(t, A.to.kind == TO_BAR ? A.to.pane : app.pane, A.to.kind == TO_BAR ? index_at(&A.to) : -1);
        if (A.to.kind == TO_PANE) app_dock_tab(index_of(uid), &A.to.drop, false);
        swprintf(name, 80, L"Local\\Conqueror.MoveTab.%ls", wtoken);
        PlatEvent *done = plat_event_open_named(name);
        if (done) { plat_event_set(done); plat_event_free(done); }
        plat_window_front();
    } else {
        app_toast("The tab couldn't move to this window.");
    }
}

/* Where the tab goes in: a line between two tabs, or the area of the pane. */
static void show_target(const Target *to) {
    if (to->kind == TO_BAR) {
        int list[MAX_TABS], n = app_pane_tabs(to->pane, list);
        BareRect b = B[1].bar[to->pane];
        float x = b.x + 8;
        if (to->at > 0 && to->at <= n) { BareRect r = rect_of(app.tabs[list[to->at - 1]]->uid); x = r.x + r.w + 1; }
        else if (n) x = rect_of(app.tabs[list[0]]->uid).x - 3;
        bare_box(.id = BARE_ID("tabdock_mark"), .position = BARE_ABSOLUTE, .x = x - 1.5f, .y = b.y + 3, .width = 3,
                 .height = b.h - 6, .radius = 1.5f, .color = L.accent, .passthrough = true);
    } else if (to->kind == TO_PANE) {
        PaneRect r = to->drop.r;
        bare_box(.id = BARE_ID("tabdock_place"), .position = BARE_ABSOLUTE, .x = r.x + 2, .y = r.y + 2, .width = r.w - 4, .height = r.h - 4,
                 .radius = L.liquid ? L.r_card : 4.0f, .color = BARE_RGBA(L.accent.r, L.accent.g, L.accent.b, L.dark ? 70 : 56),
                 .border = 2, .border_color = L.accent, .passthrough = true, .animate_layout = L.slide,
                 .a11y = { .role = BARE_ROLE_IMAGE, .label = "The tab goes here" });
    }
}

static const char *target_text(const Target *to, int i, bool copy) {
    static const char *const made[] = { "New pane on the left", "New pane on the right", "New pane at the top", "New pane at the bottom" };
    static const char *const copied[] = { "Copy to the left", "Copy to the right", "Copy to the top", "Copy to the bottom" };
    if (to->kind == TO_BAR || (to->kind == TO_PANE && to->drop.side == PANE_MIDDLE)) return copy ? "Copy to this pane" : "Move to this pane";
    if (to->kind == TO_PANE) return (copy || app_dock_copies(i, &to->drop) ? copied : made)[to->drop.side];
    return more_tabs() ? "Open in a new window" : "Move the window here";
}

static void overlay(void) {
    B[1] = B[0];
    memset(&B[0], 0, sizeof B[0]);
    take_arrived();
    if (S.move_to >= 0) {
        move_tab(index_of(S.uid), S.move_to);
        S.move_to = -1;
    }
    int i = index_of(S.uid);
    if (S.uid && i < 0) reset();   /* the tab closed during the drag */
    bool copy = bare_key_down(BARE_KEY_CTRL);
    if (S.released) {
        Target to = S.to;
        BareVec2 press = S.press;
        reset();
        ui_dnd_log("tab %d released: kind %d, side %d, pane %d, copy %d", i, to.kind, to.drop.side, to.kind == TO_BAR ? to.pane : to.drop.pane, copy);
        if (to.kind == TO_WINDOW) new_window(i, press);
        else land(i, &to, copy);
        bare_wake();
        return;
    }
    if (H.over) show_target(&H.to);
    /* the dragged tab, out of the bar */
    if (!S.dragging || !S.out || S.to_ole) return;
    show_target(&S.to);
    Tab *t = app.tabs[i];
    BareVec2 m = bare_mouse();   /* as the card of a file drag (ui_dnd_overlay) */
    float x = m.x + 14, y = m.y + 18;
    if (x > app.win.x - 280) x = app.win.x - 280;
    if (y > app.win.y - 70) y = app.win.y - 70;
    bare_column(.id = BARE_ID("tabdock_ghost"), .position = BARE_ABSOLUTE, .x = x, .y = y, .padding = 10, .gap = 4,
                .max_width = 300, .radius = L.liquid ? 14.0f : 6.0f, .passthrough = true,
                .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_CLEAR : L.bar,
                .border = 1, .border_color = L.edge, .shadow = L.float_shadow) {
        bare_row(.gap = 8, .align = BARE_CENTER) {
            ui_icon(IC_FOLDER, 14, L.muted);
            bare_text(t->title, .font = app.font, .size = L.font, .color = L.text, .nowrap = true, .ellipsis = true,
                      .shadow = L.text_shadow);
        }
        bare_row(.gap = 8, .align = BARE_CENTER) {
            ui_icon(S.to.kind == TO_WINDOW ? IC_OPEN : copy ? IC_COPY : IC_SIDEBAR, 13, L.accent);
            bare_text(target_text(&S.to, i, copy), .font = app.font, .size = L.font - 1,
                      .color = L.text, .weight = BARE_SEMIBOLD, .nowrap = true, .ellipsis = true,
                      .shadow = L.text_shadow);
        }
    }
}

void ui_tabdock_overlay(void) {
    overlay();
    S.panes = S.uid && !S.stopped && !S.to_ole && (S.from_pane || (S.dragging && S.out));
}

void ui_tabdock_after_frame(void) {
    if (!S.to_ole) return;
#ifndef _WIN32
    static int frames;            /* as in ui_dnd_after_frame */
    if (++frames < 3) { bare_wake(); return; }
    frames = 0;
#endif
    int i = index_of(S.uid);
    BareVec2 press = S.press;
    reset();
    if (i < 0) return;
    Tab *t = app.tabs[i];
    wchar_t wtoken[40], name[80], title[NAME_MAX_U8];
    char token[40];
    if (!plat_guid_text(wtoken)) { plat_dnd_end_button(); return; }
    u8_from_w(token, sizeof token, wtoken, -1);
    swprintf(name, 80, L"Local\\Conqueror.MoveTab.%ls", wtoken);
    PlatEvent *done = plat_event_new_named(name, false, false);
    bool staged = done && db_status() != DB_NOT_SAVED && session_stage_tab(t, token);
    w_from_u8(title, NAME_MAX_U8, t->title, -1);
    PlatDragData *data = staged ? plat_dnd_tab_data(token, title, L.dark) : NULL;
    if (!data) {
        if (staged) session_drop_staged_tab(token);
        plat_event_free(done);
        plat_dnd_end_button();
        app_toast("Couldn't start dragging this tab.");
        return;
    }
    snprintf(outgoing, sizeof outgoing, "%s", token);
    outgoing_uid = t->uid;
    self_drop = false;
    bool cancelled = false;
    uint32_t effect = plat_dnd_drag_tab(data, &cancelled);
    outgoing[0] = 0;
    ui_dnd_log("tab drag done: effect %u, cancelled %d, own window %d", effect, cancelled, self_drop);
    plat_dnd_end_button();   /* the system's loop took the release */
    i = index_of(outgoing_uid);     /* frames ran in the loop */
    if (i < 0) {
        session_drop_staged_tab(token);
        plat_event_free(done);
    } else if (self_drop) {         /* back in this window */
        session_drop_staged_tab(token);
        plat_event_free(done);
        land(i, &self_to, self_copy);
    } else if (effect == PLAT_DROP_MOVE) {   /* another window took it */
        app_await_tab_move(done, token, i);
    } else {
        session_drop_staged_tab(token);
        plat_event_free(done);
        if (!cancelled) new_window(i, press);    /* released over nothing that takes a tab */
    }
    bare_wake();
}

/* ---- the drop target's side (ui_dnd.c) ------------------------------------------------------------------------- */

uint32_t ui_tabdock_over(BareVec2 at, bool ctrl) {
    bool own = outgoing[0] != 0;
    Target to = find_target(at, own ? index_of(outgoing_uid) : -1, ctrl);
    bool on = to.kind != TO_WINDOW;
    if (app.tab_count >= MAX_TABS && !own) on = false;   /* no room for a tab of another window */
    if (on != H.over || (on && memcmp(&to, &H.to, sizeof to))) bare_wake();
    H.over = on;
    H.to = to;
    H.ctrl = ctrl;
    return on ? PLAT_DROP_MOVE : PLAT_DROP_NONE;
}

void ui_tabdock_leave(void) {
    H.over = false;
    bare_wake();
}

uint32_t ui_tabdock_drop(const char *token, BareVec2 at) {
    uint32_t e = ui_tabdock_over(at, H.ctrl);
    H.over = false;
    bare_wake();
    if (e == PLAT_DROP_NONE) return e;
    if (outgoing[0] && !strcmp(token, outgoing)) {   /* this window's own tab */
        self_drop = true;
        self_to = H.to;
        self_copy = H.ctrl;
        return PLAT_DROP_MOVE;
    }
    ui_dnd_log("tab dropped here at %.0f %.0f", at.x, at.y);
    if (A.waiting) return PLAT_DROP_NONE;
    A.waiting = true;
    snprintf(A.token, sizeof A.token, "%s", token);
    A.to = H.to;
    return PLAT_DROP_MOVE;
}
