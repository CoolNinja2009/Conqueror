/* ui_tabdock.c: tabs that the user drags, in the tab bar and between windows.
 *
 * In the bar: a tab that the user drags more than a few pixels changes its place when the pointer goes past the
 * middle of the tab beside it. The other tabs slide (their layout animation).
 *
 * Out of the bar: below or above the bar, the dragged tab shows as a card at the pointer. A release in the window
 * opens the tab in a new window at the pointer (app_move_tab_to_window_at). When the window has only this tab, the
 * window itself moves there. When the pointer leaves the window, the drag goes on in the system's drag loop
 * (plat_dnd_drag_tab), with a "Conqueror.Tab" token and a card with the tab's title as the drag image:
 *   - over the tab bar of another Conqueror window, that window shows where the tab goes, and a release docks the
 *     tab there: that window loads the tab from the saved session under the token (session_take_tab) and tells
 *     this window, which then removes its tab (app_await_tab_move). A window that loses its last tab closes.
 *   - a release over anything else opens the tab in a new window at the pointer, as above.
 *   - Esc stops the drag, and nothing changes.
 * The drag can also come back to its own window: a release on the own tab bar puts the tab at that place. */
#include "app.h"
#include "db.h"
#include "plat/plat.h"
#include "plat/plat_dnd.h"
#include "plat/plat_window.h"
#include <stdio.h>
#include <string.h>

#define DRAG_START 6.0f     /* pixels that the pointer moves before a press becomes a drag */
#define BAND 26.0f          /* pixels above and below the tab bar that still count as the bar */

static BareRect R[MAX_TABS];   /* the folder tabs, last frame */
static int rn;

/* the drag of a tab of this window */
static struct {
    uint32_t uid;           /* the tab (0: none) */
    BareVec2 press;
    bool dragging, out, to_ole;
    int move_to;            /* a place in the bar for the tab, done after the bar is drawn (-1: none) */
} S = { .move_to = -1 };

static char outgoing[40];   /* the token of this window's tab in the system's drag loop */
static bool self_drop;      /* that tab came back to this window's bar ... */
static float self_x;        /* ... at this x */

/* a tab of another window over this window's bar, and one that arrived */
static struct { bool over; float x; } H;
static struct { bool waiting; char token[40]; float x; } A;

static int index_of(uint32_t uid) {
    for (int i = 0; i < app.tab_count; i++)
        if (app.tabs[i]->uid == uid) return i;
    return -1;
}

static BareRect bar_rect(void) {
    if (rn <= 0) return (BareRect){ 0, 0, app.win.x, 44 };
    BareRect r = R[0];
    float x1 = R[rn - 1].x + R[rn - 1].w;
    r.w = x1 - r.x;
    return r;
}

/* The place in the bar for a tab dropped at x: the number of tabs whose middle is to the left of x. */
static int place_at(float x, int skip) {
    int n = 0;
    for (int i = 0; i < rn && i < app.tab_count; i++)
        if (i != skip && x > R[i].x + R[i].w / 2) n++;
    return n;
}

static void move_tab(int from, int to) {
    if (from < 0 || from >= app.tab_count || to < 0 || to >= app.tab_count || from == to) return;
    Tab *t = app.tabs[from];
    if (from < to) memmove(app.tabs + from, app.tabs + from + 1, sizeof(Tab *) * (size_t)(to - from));
    else memmove(app.tabs + to + 1, app.tabs + to, sizeof(Tab *) * (size_t)(from - to));
    app.tabs[to] = t;
    app.active = to;
}

static void reset(void) {
    S.uid = 0;
    S.dragging = S.out = S.to_ole = false;
    S.move_to = -1;
}

void ui_tabdock_tab(int i, BareState s) {
    if (i < 0 || i >= MAX_TABS || i >= app.tab_count) return;
    R[i] = s.rect;
    if (i == 0) rn = 0;
    if (i + 1 > rn) rn = i + 1;
    Tab *t = app.tabs[i];
    if (!S.uid) {
        if (s.pressed && !ui_dnd_active()) {
            S.uid = t->uid;
            S.press = bare_mouse();
            ui_dnd_log("tab %d pressed at %.0f %.0f", i, S.press.x, S.press.y);
        }
        return;
    }
    if (S.uid != t->uid) return;
    BareVec2 m = bare_mouse();
    if (!s.pressed) {   /* the release */
        if (S.dragging && S.out && !S.to_ole && m.x >= 0 && m.y >= 0 && m.x < app.win.x && m.y < app.win.y) {
            int sx, sy;
            plat_window_cursor(&sx, &sy);
            if (app.tab_count > 1 || ui_coder_tab_wanted() || ui_vedit_tab_wanted() || ui_download_tab_wanted()) app_move_tab_to_window_at(i, true, sx, sy);
            else plat_window_place(sx, sy, S.press.x, S.press.y);   /* the only tab: the window goes there */
        }
        if (!S.to_ole) reset();
        return;
    }
    float dx = m.x - S.press.x, dy = m.y - S.press.y;
    if (!S.dragging && dx * dx + dy * dy > DRAG_START * DRAG_START) {
        S.dragging = true;
        if (app.active != i || app.pane || ui_coder_shown() || ui_vedit_shown() || ui_download_shown()) {
            ui_coder_show(false);
            ui_vedit_show(false);
            ui_download_show(false);
            app.active = i;
            app.pane = 0;
            app_end_edit();
        }
    }
    if (!S.dragging || S.to_ole) return;
    BareRect b = bar_rect();
    bool in_bar = m.y >= b.y - BAND && m.y <= b.y + b.h + BAND;
    S.out = !in_bar;
    if (in_bar) {
        /* R holds the rects of the last frame: all tabs, also those after i */
        if (i + 1 < app.tab_count && i + 1 < MAX_TABS && R[i + 1].w > 0 && m.x > R[i + 1].x + R[i + 1].w / 2)
            S.move_to = i + 1;
        else if (i > 0 && m.x < R[i - 1].x + R[i - 1].w / 2) S.move_to = i - 1;
    } else if (m.x < 0 || m.y < 0 || m.x >= app.win.x || m.y >= app.win.y) {
        S.to_ole = true;    /* left the window: the system's drag loop, after this frame */
        ui_dnd_log("tab %d left the window at %.0f %.0f", i, m.x, m.y);
    }
    bare_wake_in(0.05f);
}

float ui_tabdock_mark(void) {
    if (!H.over) return -1;
    int at = place_at(H.x, -1);
    if (rn <= 0) return 8;
    if (at <= 0) return R[0].x - 3;
    if (at > rn) at = rn;
    return R[at - 1].x + R[at - 1].w + 1;
}

/* A tab that another window gave this one: it goes in at its place, and that window hears that it arrived. */
static void take_arrived(void) {
    if (!A.waiting) return;
    A.waiting = false;
    /* A full window keeps the saved tab: with no answer, the other window keeps its tab. */
    if (app.tab_count >= MAX_TABS) { app_toast("You have %d tabs open. Close one first.", MAX_TABS); return; }
    int at = place_at(A.x, -1);
    Tab *t = session_take_tab(A.token);
    wchar_t wtoken[40], name[80];
    w_from_u8(wtoken, 40, A.token, -1);
    ui_dnd_log("tab arrived: %s", t ? "taken" : "not found");
    if (t) {
        ui_coder_show(false);
        ui_vedit_show(false);
        ui_download_show(false);
        app_adopt_tab(t, at);
        swprintf(name, 80, L"Local\\Conqueror.MoveTab.%ls", wtoken);
        PlatEvent *done = plat_event_open_named(name);
        if (done) { plat_event_set(done); plat_event_free(done); }
        plat_window_front();
    } else {
        app_toast("The tab couldn't move to this window.");
    }
}

void ui_tabdock_overlay(void) {
    take_arrived();
    if (S.move_to >= 0) {
        move_tab(index_of(S.uid), S.move_to);
        S.move_to = -1;
    }
    if (S.uid && index_of(S.uid) < 0) reset();   /* the tab closed during the drag */
    /* where a tab from another window goes in */
    float mx = ui_tabdock_mark();
    if (mx >= 0) {
        BareRect b = bar_rect();
        bare_box(.id = BARE_ID("tabdock_mark"), .position = BARE_ABSOLUTE, .x = mx - 1.5f, .y = b.y + 3, .width = 3,
                 .height = b.h - 6, .radius = 1.5f, .color = L.accent, .passthrough = true);
    }
    /* the dragged tab, out of the bar */
    if (!S.dragging || !S.out || S.to_ole) return;
    int i = index_of(S.uid);
    if (i < 0) return;
    Tab *t = app.tabs[i];
    bool alone = app.tab_count == 1 && !ui_coder_tab_wanted() && !ui_vedit_tab_wanted() && !ui_download_tab_wanted();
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
            ui_icon(IC_OPEN, 13, L.accent);
            bare_text(alone ? "Move the window here" : "Open in a new window", .font = app.font, .size = L.font - 1,
                      .color = L.text, .weight = BARE_SEMIBOLD, .nowrap = true, .ellipsis = true,
                      .shadow = L.text_shadow);
        }
    }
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
    self_drop = false;
    bool cancelled = false;
    uint32_t effect = plat_dnd_drag_tab(data, &cancelled);
    outgoing[0] = 0;
    ui_dnd_log("tab drag done: effect %u, cancelled %d, own bar %d", effect, cancelled, self_drop);
    plat_dnd_end_button();   /* the system's loop took the release */
    if (self_drop) {          /* back on this window's own bar */
        session_drop_staged_tab(token);
        plat_event_free(done);
        int to = place_at(self_x, i);
        move_tab(i, to < app.tab_count ? to : app.tab_count - 1);
    } else if (effect == PLAT_DROP_MOVE) {   /* another window took it */
        app_await_tab_move(done, token, i);
    } else {
        session_drop_staged_tab(token);
        plat_event_free(done);
        if (!cancelled) {    /* released over nothing that takes a tab */
            int sx, sy;
            plat_window_cursor(&sx, &sy);
            if (app.tab_count > 1 || ui_coder_tab_wanted() || ui_vedit_tab_wanted() || ui_download_tab_wanted()) app_move_tab_to_window_at(i, true, sx, sy);
            else plat_window_place(sx, sy, press.x, press.y);   /* the only tab: the window goes there */
        }
    }
    bare_wake();
}

/* ---- the drop target's side (ui_dnd.c) ------------------------------------------------------------------------- */

uint32_t ui_tabdock_over(BareVec2 at) {
    BareRect b = bar_rect();
    bool on = at.y >= 0 && at.y <= b.y + b.h + BAND;
    if (app.tab_count >= MAX_TABS && !outgoing[0]) on = false;   /* no room for a tab of another window */
    if (on != H.over || (on && H.x != at.x)) bare_wake();
    H.over = on;
    H.x = at.x;
    return on ? PLAT_DROP_MOVE : PLAT_DROP_NONE;
}

void ui_tabdock_leave(void) {
    H.over = false;
    bare_wake();
}

uint32_t ui_tabdock_drop(const char *token, BareVec2 at) {
    uint32_t e = ui_tabdock_over(at);
    H.over = false;
    bare_wake();
    if (e == PLAT_DROP_NONE) return e;
    if (outgoing[0] && !strcmp(token, outgoing)) {   /* this window's own tab */
        self_drop = true;
        self_x = at.x;
        return PLAT_DROP_MOVE;
    }
    ui_dnd_log("tab dropped here at %.0f %.0f", at.x, at.y);
    if (A.waiting) return PLAT_DROP_NONE;
    A.waiting = true;
    snprintf(A.token, sizeof A.token, "%s", token);
    A.x = at.x;
    return PLAT_DROP_MOVE;
}
