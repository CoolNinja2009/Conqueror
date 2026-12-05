/* ui_nav.c: getting around without a mouse where there is no file list: the sidebar, the Home and This PC pages,
 * and the Sort, View and More menus. (The file list has its own keys in ui_files.c.)
 *
 * Each frame the items keys can reach say where they are (ui_nav_item); at the start of the next frame the keys
 * move between last frame's items by where they sit on screen: an arrow goes to the nearest item that way, Home
 * and End to the first and last, Enter or Space activates, Shift+F10 opens its context menu. F6 moves between the
 * sidebar and the panes. The ring that marks the current item shows only while the keys are in use; the mouse
 * takes over again as soon as it's pressed. */
#include "app.h"

#include <math.h>
#include <string.h>

#define NAV_MAX 256

typedef struct Item { BareId id; BareRect r; } Item;

static struct {
    Item items[2][NAV_REGIONS][NAV_MAX];   /* [0] being filled this frame, [1] last frame's */
    int count[2][NAV_REGIONS];
    BareId current[NAV_REGIONS];
    BareId activate, menu;                 /* this frame's Enter / Shift+F10, for the item with that id */
    bool moved[NAV_REGIONS];               /* the keys moved the current item: its scroller brings it into view */
    bool keyed;                            /* the keys were used last: show the ring */
    BareVec2 keyed_at;                     /* the mouse when they were */
    bool went_down, was_down;
    bool menu_key, menu_was;
} N;

bool ui_mouse_went_down(void) { return N.went_down; }
bool ui_menu_key(void) { return N.menu_key; }

void ui_nav_frame(void) {
    bool down = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) || (GetAsyncKeyState(VK_RBUTTON) & 0x8000);
    N.went_down = down && !N.was_down;
    N.was_down = down;
    if (N.went_down) { N.keyed = false; app.nav_side = false; }
    /* The Menu key: SDL doesn't pass it on, so watch it while one of this process's windows is in front. */
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    bool menu = pid == GetCurrentProcessId() && (GetAsyncKeyState(VK_APPS) & 0x8000);
    N.menu_key = menu && !N.menu_was;
    N.menu_was = menu;
    BareVec2 m = bare_mouse();
    if (N.keyed && (fabsf(m.x - N.keyed_at.x) > 4 || fabsf(m.y - N.keyed_at.y) > 4)) N.keyed = false;
    memcpy(N.items[1], N.items[0], sizeof N.items[0]);
    memcpy(N.count[1], N.count[0], sizeof N.count[0]);
    memset(N.count[0], 0, sizeof N.count[0]);
    N.activate = N.menu = 0;
}

static int find(int region, BareId id) {
    for (int i = 0; i < N.count[1][region]; i++)
        if (N.items[1][region][i].id == id) return i;
    return -1;
}

/* The nearest item from `from` in direction (dx, dy): along that way first, then how far off to the side. */
static int nearest(int region, int from, int dx, int dy) {
    const Item *it = N.items[1][region];
    BareRect a = it[from].r;
    float ax = a.x + a.w / 2, ay = a.y + a.h / 2;
    int best = -1;
    float best_score = 1e30f;
    for (int i = 0; i < N.count[1][region]; i++) {
        if (i == from) continue;
        BareRect b = it[i].r;
        float bx = b.x + b.w / 2, by = b.y + b.h / 2;
        float along = dx ? (bx - ax) * (float)dx : (by - ay) * (float)dy;
        float side = dx ? fabsf(by - ay) : fabsf(bx - ax);
        /* an item has to be past this one's edge that way, so a row's neighbour isn't taken for the next row */
        float edge = dx ? (dx > 0 ? b.x - (a.x + a.w) : a.x - (b.x + b.w)) : (dy > 0 ? b.y - (a.y + a.h) : a.y - (b.y + b.h));
        if (along <= 0 || edge < -2) continue;
        float score = along + side * 2;
        if (score < best_score) { best_score = score; best = i; }
    }
    return best;
}

/* The item nearest the top left: where the keys start in a region they haven't been in. */
static int top_left(int region) {
    int best = -1;
    for (int i = 0; i < N.count[1][region]; i++) {
        BareRect r = N.items[1][region][i].r, b = best >= 0 ? N.items[1][region][best].r : r;
        if (best < 0 || r.y < b.y - 4 || (fabsf(r.y - b.y) <= 4 && r.x < b.x)) best = i;
    }
    return best;
}

void ui_nav_enter(int region, BareId prefer) {
    int at = prefer ? find(region, prefer) : -1;
    if (at < 0) at = top_left(region);
    N.current[region] = at >= 0 ? N.items[1][region][at].id : prefer;
    N.moved[region] = true;
    N.keyed = true;
    N.keyed_at = bare_mouse();
}

void ui_nav_reveal(int region, BareId scroller) {
    if (!N.moved[region]) return;
    N.moved[region] = false;
    int i = find(region, N.current[region]);
    if (i < 0) return;
    BareState s = bare_this();
    BareRect v = s.rect, r = N.items[1][region][i].r;
    if (v.h <= 0) return;
    const float margin = 16;
    float below = region != NAV_SIDE && L.liquid ? 96.0f : margin;   /* clear of Liquid's dock */
    float top = r.y - v.y + s.scroll.y;   /* where the item sits in the scrolled content */
    if (r.y < v.y + margin) bare_scroll_to(scroller, -1, top - margin > 0 ? top - margin : 0, false);
    else if (r.y + r.h > v.y + v.h - below) bare_scroll_to(scroller, -1, top + r.h - v.h + below, false);
}

bool ui_nav_keys(int region) {
    int n = N.count[1][region];
    if (!n) return false;
    int cur = find(region, N.current[region]);
    bool shift = bare_key_down(BARE_KEY_SHIFT);
    int dx = 0, dy = 0, to = -1;
    if (bare_key_pressed(BARE_KEY_DOWN)) dy = 1;
    else if (bare_key_pressed(BARE_KEY_UP)) dy = -1;
    else if (bare_key_pressed(BARE_KEY_RIGHT)) dx = 1;
    else if (bare_key_pressed(BARE_KEY_LEFT)) dx = -1;
    else if (bare_key_pressed(BARE_KEY_HOME)) to = 0;
    else if (bare_key_pressed(BARE_KEY_END)) to = n - 1;
    if (dx || dy) {
        if (cur < 0 || !N.keyed) to = cur < 0 ? top_left(region) : cur;   /* the first press shows where the keys are */
        else to = nearest(region, cur, dx, dy);
        if (to < 0) to = cur;
    }
    if (to >= 0) {
        N.current[region] = N.items[1][region][to].id;
        N.moved[region] = true;
        N.keyed = true;
        N.keyed_at = bare_mouse();
        return true;
    }
    if (cur >= 0 && (bare_key_pressed(BARE_KEY_ENTER) || bare_key_pressed(BARE_KEY_SPACE))) {
        N.activate = N.current[region];
        N.keyed = true;
        N.keyed_at = bare_mouse();
        return true;
    }
    if (cur >= 0 && ((shift && bare_key_pressed(BARE_KEY_F10)) || N.menu_key)) {
        N.menu = N.current[region];
        return true;
    }
    return false;
}

bool ui_nav_ring(int region, BareId id) { return N.keyed && N.current[region] == id; }

NavState ui_nav_item(int region, BareId id, BareRect r) {
    NavState s = { 0 };
    int *c = &N.count[0][region];
    if (*c < NAV_MAX && r.w > 0) N.items[0][region][(*c)++] = (Item){ id, r };
    s.ring = ui_nav_ring(region, id);
    s.activate = N.activate == id;
    s.menu = N.menu == id;
    if (s.menu) ui_ctx_place(r.x + 24, r.y + r.h - 4);   /* the menu opens at the item, not the mouse */
    if (s.activate) N.activate = 0;
    if (s.menu) N.menu = 0;
    return s;
}
