/* panes.c: the tree of splits of the file area (panes.h). */
#include "panes.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OUTER 18.0f     /* the strip at the side of all panes together */
#define EDGE 0.25f      /* the part of a pane that is its edge ... */
#define EDGE_MAX 160.0f /* ... and the most of it */

static bool across(PaneSide s) { return s == PANE_LEFT || s == PANE_RIGHT; }

static void wake(PaneLayout *l) {   /* a layout of zeros: its pane is node 0 */
    if (!l->used) l->used = 1;
}

static int node_new(PaneLayout *l) {
    for (int i = 0; i < PANES_NODES; i++)
        if (!(l->used & (1u << i))) {
            l->used |= 1u << i;
            memset(&l->node[i], 0, sizeof l->node[i]);
            return i;
        }
    return -1;
}

static void list(const PaneLayout *l, int n, int *out, int *count) {
    const PaneNode *p = &l->node[n];
    if (p->kind == PANE_LEAF) { if (*count < PANES_MAX) out[(*count)++] = p->pane; return; }
    list(l, p->a, out, count);
    list(l, p->b, out, count);
}

int panes_list(const PaneLayout *l, int out[PANES_MAX]) {
    int n = 0;
    list(l, l->root, out, &n);
    return n;
}

int panes_count(const PaneLayout *l) {
    int p[PANES_MAX];
    return panes_list(l, p);
}

bool panes_has(const PaneLayout *l, int pane) {
    int p[PANES_MAX], n = panes_list(l, p);
    for (int i = 0; i < n; i++) if (p[i] == pane) return true;
    return false;
}

int panes_next(const PaneLayout *l, int pane, int step) {
    int p[PANES_MAX], n = panes_list(l, p), at = 0;
    for (int i = 0; i < n; i++) if (p[i] == pane) at = i;
    return p[((at + step) % n + n) % n];
}

static int leaf_of(const PaneLayout *l, int n, int pane) {
    const PaneNode *p = &l->node[n];
    if (p->kind == PANE_LEAF) return p->pane == pane ? n : -1;
    int a = leaf_of(l, p->a, pane);
    return a >= 0 ? a : leaf_of(l, p->b, pane);
}

static int parent_of(const PaneLayout *l, int n, int child) {
    const PaneNode *p = &l->node[n];
    if (p->kind == PANE_LEAF) return -1;
    if (p->a == child || p->b == child) return n;
    int a = parent_of(l, p->a, child);
    return a >= 0 ? a : parent_of(l, p->b, child);
}

int panes_split(PaneLayout *l, int pane, PaneSide side, bool outer) {
    wake(l);
    if (side > PANE_BOTTOM || panes_count(l) >= PANES_MAX) return -1;
    int at = outer ? l->root : leaf_of(l, l->root, pane);
    if (at < 0) return -1;
    int fresh = 0;
    while (panes_has(l, fresh)) fresh++;
    /* The split takes the place of the node, so the nodes above it need no change. */
    int old = node_new(l), leaf = node_new(l);
    if (old < 0 || leaf < 0) return -1;
    l->node[old] = l->node[at];
    l->node[leaf] = (PaneNode){ .kind = PANE_LEAF, .pane = fresh };
    bool first = side == PANE_LEFT || side == PANE_TOP;
    l->node[at] = (PaneNode){ .kind = across(side) ? PANE_BESIDE : PANE_BELOW, .a = first ? leaf : old, .b = first ? old : leaf,
                              .share = 0.5f };
    return fresh;
}

int panes_close(PaneLayout *l, int pane) {
    wake(l);
    int at = leaf_of(l, l->root, pane);
    if (at < 0) return -1;
    int up = parent_of(l, l->root, at);
    if (up < 0) return -1;
    int stay = l->node[up].a == at ? l->node[up].b : l->node[up].a;
    bool was_first = l->node[up].a == at;
    l->node[up] = l->node[stay];
    l->used &= ~(1u << at | 1u << stay);
    int p[PANES_MAX], n = 0;
    list(l, up, p, &n);
    return was_first ? p[0] : p[n - 1];
}

void panes_rename(PaneLayout *l, int from, int to) {
    int at = leaf_of(l, l->root, from);
    if (at >= 0 && to >= 0 && to < PANES_MAX && !panes_has(l, to)) l->node[at].pane = to;
}

/* ---- sizes ---- */

static float least(const PaneLayout *l, int n, bool w, float gap) {
    const PaneNode *p = &l->node[n];
    if (p->kind == PANE_LEAF) return w ? PANES_MIN_W : PANES_MIN_H;
    float a = least(l, p->a, w, gap), b = least(l, p->b, w, gap);
    return (p->kind == PANE_BESIDE) == w ? a + gap + b : a > b ? a : b;
}

float panes_share(const PaneLayout *l, int node, PaneRect whole, float gap, float share) {
    const PaneNode *p = &l->node[node];
    bool w = p->kind == PANE_BESIDE;
    float span = (w ? whole.w : whole.h) - gap;
    float a = least(l, p->a, w, gap), b = least(l, p->b, w, gap);
    if (!(share > 0.02f)) share = 0.02f;
    if (share > 0.98f) share = 0.98f;
    if (span <= 0) return share;
    if (a + b >= span) return a / (a + b);      /* no space for both: each side gives up the same part */
    if (share * span < a) return a / span;
    if (share * span > span - b) return 1 - b / span;
    return share;
}

static void parts(const PaneLayout *l, int n, PaneRect r, float gap, PaneRect *a, PaneRect *b, PaneRect *between) {
    const PaneNode *p = &l->node[n];
    float s = panes_share(l, n, r, gap, p->share);
    *a = *b = *between = r;
    if (p->kind == PANE_BESIDE) {
        float span = r.w - gap > 0 ? r.w - gap : 0;
        a->w = span * s;
        between->x = r.x + a->w;
        between->w = gap;
        b->x = between->x + gap;
        b->w = span - a->w;
    } else {
        float span = r.h - gap > 0 ? r.h - gap : 0;
        a->h = span * s;
        between->y = r.y + a->h;
        between->h = gap;
        b->y = between->y + gap;
        b->h = span - a->h;
    }
}

static void rects(const PaneLayout *l, int n, PaneRect r, float gap, PaneRect *out) {
    const PaneNode *p = &l->node[n];
    if (p->kind == PANE_LEAF) { out[p->pane] = r; return; }
    PaneRect a, b, g;
    parts(l, n, r, gap, &a, &b, &g);
    rects(l, p->a, a, gap, out);
    rects(l, p->b, b, gap, out);
}

void panes_rects(const PaneLayout *l, PaneRect area, float gap, PaneRect out[PANES_MAX]) {
    memset(out, 0, sizeof *out * PANES_MAX);
    rects(l, l->root, area, gap, out);
}

static void edges(const PaneLayout *l, int n, PaneRect r, float gap, PaneEdge *out, int *count) {
    const PaneNode *p = &l->node[n];
    if (p->kind == PANE_LEAF) return;
    PaneRect a, b, g;
    parts(l, n, r, gap, &a, &b, &g);
    out[(*count)++] = (PaneEdge){ n, p->kind == PANE_BELOW, g, r };
    edges(l, p->a, a, gap, out, count);
    edges(l, p->b, b, gap, out, count);
}

int panes_edges(const PaneLayout *l, PaneRect area, float gap, PaneEdge out[PANES_MAX - 1]) {
    int n = 0;
    edges(l, l->root, area, gap, out, &n);
    return n;
}

void panes_set_share(PaneLayout *l, int node, float share) {
    if (node >= 0 && node < PANES_NODES && l->node[node].kind != PANE_LEAF) l->node[node].share = share;
}

/* ---- the drop of a tab ---- */

static bool in(PaneRect r, float x, float y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }

static PaneRect half(PaneRect r, PaneSide s, float gap) {
    float w = (r.w - gap) / 2, h = (r.h - gap) / 2;
    if (s == PANE_LEFT || s == PANE_RIGHT) { if (s == PANE_RIGHT) r.x += w + gap; r.w = w; }
    else if (s == PANE_TOP || s == PANE_BOTTOM) { if (s == PANE_BOTTOM) r.y += h + gap; r.h = h; }
    return r;
}

/* The nearest side of r, when the pointer is not more than `reach` pixels (and not more than EDGE of the side) from it. */
static PaneSide side_at(PaneRect r, float x, float y, float reach, float part) {
    float d[4] = { x - r.x, r.x + r.w - x, y - r.y, r.y + r.h - y };
    PaneSide best = PANE_MIDDLE;
    float score = 1;
    for (int i = 0; i < 4; i++) {
        float limit = (i < 2 ? r.w : r.h) * part;
        if (limit > reach) limit = reach;
        if (limit > 0 && d[i] / limit < score) { score = d[i] / limit; best = (PaneSide)i; }
    }
    return best;
}

PaneDrop panes_drop(const PaneLayout *l, PaneRect area, float gap, float x, float y, int from, bool alone) {
    PaneDrop d = { PANE_NOWHERE, -1, false, { 0 } };
    if (!in(area, x, y)) return d;
    PaneRect r[PANES_MAX];
    panes_rects(l, area, gap, r);
    int p[PANES_MAX], n = panes_list(l, p);
    /* One pane with one tab makes a copy, so its pane stays. In the other cases the pane of the only tab closes. */
    bool room = n < PANES_MAX || alone;
    if (n > 1 && room) {
        PaneSide s = side_at(area, x, y, OUTER, EDGE);
        if (s != PANE_MIDDLE) {
            float need = across(s) ? least(l, l->root, true, gap) : least(l, l->root, false, gap);
            if (need <= ((across(s) ? area.w : area.h) - gap) / 2) return (PaneDrop){ s, -1, true, half(area, s, gap) };
        }
    }
    for (int i = 0; i < n; i++) {
        PaneRect q = r[p[i]];
        if (!in(q, x, y)) continue;
        d.pane = p[i];
        d.side = side_at(q, x, y, EDGE_MAX, EDGE);
        /* With four panes, the only tab of a pane can't go to an edge of that pane: that is a fifth pane. */
        bool can = n < PANES_MAX || (alone && p[i] != from);
        if (d.side != PANE_MIDDLE && (!can || (across(d.side) ? (q.w - gap) / 2 < PANES_MIN_W : (q.h - gap) / 2 < PANES_MIN_H)))
            d.side = PANE_MIDDLE;
        d.r = half(q, d.side, gap);
        return d;
    }
    return d;   /* in the gap between two panes */
}

/* ---- as text ---- */

static void write_node(const PaneLayout *l, int n, char *out, int cap, int *at) {
    const PaneNode *p = &l->node[n];
    if (*at >= cap) return;
    if (p->kind == PANE_LEAF) { *at += snprintf(out + *at, (size_t)(cap - *at), "%d", p->pane); return; }
    int share = (int)(p->share * 1000 + 0.5f);      /* no decimal point, which a locale can change */
    *at += snprintf(out + *at, (size_t)(cap - *at), "%c%d(", p->kind == PANE_BESIDE ? 'r' : 'd', share);
    write_node(l, p->a, out, cap, at);
    if (*at < cap) *at += snprintf(out + *at, (size_t)(cap - *at), ",");
    write_node(l, p->b, out, cap, at);
    if (*at < cap) *at += snprintf(out + *at, (size_t)(cap - *at), ")");
}

void panes_write(const PaneLayout *l, char *out, int cap) {
    int at = 0;
    if (cap > 0) out[0] = 0;
    write_node(l, l->root, out, cap, &at);
}

static int read_node(PaneLayout *l, const char **s, unsigned *seen) {
    int n = node_new(l);
    if (n < 0) return -1;
    if (**s >= '0' && **s < '0' + PANES_MAX) {
        int pane = *(*s)++ - '0';
        if (*seen & (1u << pane)) return -1;
        *seen |= 1u << pane;
        l->node[n].pane = pane;
        return n;
    }
    if (**s != 'r' && **s != 'd') return -1;
    PaneKind kind = *(*s)++ == 'r' ? PANE_BESIDE : PANE_BELOW;
    int share = 0, digits = 0;
    while (**s >= '0' && **s <= '9' && digits++ < 4) share = share * 10 + (*(*s)++ - '0');
    if (!digits || share <= 0 || share >= 1000 || *(*s)++ != '(') return -1;
    int a = read_node(l, s, seen);
    if (a < 0 || *(*s)++ != ',') return -1;
    int b = read_node(l, s, seen);
    if (b < 0 || *(*s)++ != ')') return -1;
    l->node[n] = (PaneNode){ .kind = kind, .a = a, .b = b, .share = (float)share / 1000 };
    return n;
}

bool panes_read(PaneLayout *l, const char *text) {
    PaneLayout r = { 0 };
    unsigned seen = 0;
    const char *s = text ? text : "";
    int root = read_node(&r, &s, &seen);
    if (root < 0 || *s) { memset(l, 0, sizeof *l); return false; }
    r.root = root;
    *l = r;
    return true;
}
