/* The layout of the panes (panes.c): splits, closes, sizes, edges, drop places and the saved text. */
#include "../src/panes.h"
#include "test.h"

#include <string.h>

static const PaneRect AREA = { 100, 50, 1000, 800 };

static void text_is(const PaneLayout *l, const char *want) {
    char t[PANES_TEXT];
    panes_write(l, t, sizeof t);
    if (strcmp(t, want)) printf("have %s, want %s\n", t, want);
    CHECK(!strcmp(t, want));
}

static bool near_(float a, float b) { return a - b < 0.51f && b - a < 0.51f; }

/* The panes do not lie over each other and fill the area without the gaps. */
static void fills(const PaneLayout *l, float gap) {
    PaneRect r[PANES_MAX];
    panes_rects(l, AREA, gap, r);
    int p[PANES_MAX], n = panes_list(l, p);
    for (int i = 0; i < n; i++) {
        PaneRect a = r[p[i]];
        CHECK(a.w > 0 && a.h > 0);
        CHECK(a.x >= AREA.x - 0.5f && a.y >= AREA.y - 0.5f && a.x + a.w <= AREA.x + AREA.w + 0.5f && a.y + a.h <= AREA.y + AREA.h + 0.5f);
        for (int k = i + 1; k < n; k++) {
            PaneRect b = r[p[k]];
            CHECK(a.x + a.w <= b.x + 0.5f || b.x + b.w <= a.x + 0.5f || a.y + a.h <= b.y + 0.5f || b.y + b.h <= a.y + 0.5f);
        }
    }
}

int main(void) {
    PaneLayout l = { 0 };
    int p[PANES_MAX];
    CHECK(panes_count(&l) == 1 && panes_list(&l, p) == 1 && p[0] == 0);
    text_is(&l, "0");
    CHECK(panes_close(&l, 0) == -1 && panes_count(&l) == 1);
    CHECK(panes_split(&l, 3, PANE_RIGHT, false) == -1);    /* no such pane */
    CHECK(panes_split(&l, 0, PANE_MIDDLE, false) == -1);

    /* each side */
    static const char *const side[] = { "r500(1,0)", "r500(0,1)", "d500(1,0)", "d500(0,1)" };
    for (int s = 0; s < 4; s++) {
        PaneLayout k = { 0 };
        CHECK(panes_split(&k, 0, (PaneSide)s, false) == 1);
        text_is(&k, side[s]);
        fills(&k, 8);
    }

    /* four panes, and no fifth */
    CHECK(panes_split(&l, 0, PANE_RIGHT, false) == 1);
    CHECK(panes_split(&l, 1, PANE_BOTTOM, false) == 2);
    CHECK(panes_split(&l, 0, PANE_BOTTOM, true) == 3);
    text_is(&l, "d500(r500(0,d500(1,2)),3)");
    fills(&l, 8);
    fills(&l, 0);
    PaneLayout before = l;
    CHECK(panes_split(&l, 0, PANE_LEFT, false) == -1 && panes_split(&l, 0, PANE_LEFT, true) == -1);
    CHECK(!memcmp(&before, &l, sizeof l));
    CHECK(panes_next(&l, 0, 1) == 1 && panes_next(&l, 3, 1) == 0 && panes_next(&l, 0, -1) == 3);

    /* the neighbour takes the space, and the numbers stay */
    CHECK(panes_close(&l, 1) == 2);
    text_is(&l, "d500(r500(0,2),3)");
    CHECK(panes_close(&l, 3) == 2);
    text_is(&l, "r500(0,2)");
    CHECK(panes_split(&l, 2, PANE_TOP, false) == 1);       /* a free number is used again */
    text_is(&l, "r500(0,d500(1,2))");
    CHECK(panes_close(&l, 0) == 1);
    CHECK(panes_close(&l, 1) == 2);
    text_is(&l, "2");
    panes_rename(&l, 2, 0);
    text_is(&l, "0");

    /* many changes never use up the nodes */
    for (int i = 0; i < 200; i++) {
        int n = panes_split(&l, panes_next(&l, 0, i), (PaneSide)(i % 4), i % 5 == 0);
        if (n < 0) { int q = panes_next(&l, 0, i); CHECK(panes_close(&l, q) >= 0); }
        fills(&l, 1);
        char t[PANES_TEXT], u[PANES_TEXT];
        PaneLayout k;
        panes_write(&l, t, sizeof t);
        CHECK(panes_read(&k, t));
        panes_write(&k, u, sizeof u);
        CHECK(!strcmp(t, u));
    }

    /* sizes: the share keeps the smallest size, and a small area is shared */
    CHECK(panes_read(&l, "r100(0,d900(1,2))"));
    PaneRect r[PANES_MAX];
    panes_rects(&l, AREA, 8, r);
    CHECK(near_(r[0].w, PANES_MIN_W) && near_(r[2].h, PANES_MIN_H) && near_(r[1].x, r[0].x + r[0].w + 8));
    panes_rects(&l, (PaneRect){ 0, 0, 208, 108 }, 8, r);
    CHECK(near_(r[0].w, 100) && near_(r[1].w, 100) && near_(r[1].h, 50) && near_(r[2].h, 50));
    panes_rects(&l, (PaneRect){ 0, 0, 0, 0 }, 8, r);
    CHECK(r[0].w >= 0 && r[1].w >= 0 && r[1].h >= 0);

    /* edges */
    PaneEdge e[PANES_MAX - 1];
    CHECK(panes_edges(&l, AREA, 8, e) == 2);
    CHECK(!e[0].below && near_(e[0].r.w, 8) && near_(e[0].r.h, AREA.h) && e[1].below && near_(e[1].r.h, 8));
    panes_set_share(&l, e[0].node, 0.5f);
    panes_set_share(&l, e[1].node, 0.5f);
    text_is(&l, "r500(0,d500(1,2))");

    /* drop places: one pane */
    PaneLayout one = { 0 };
    CHECK(panes_drop(&one, AREA, 8, 50, 50, 0, false).side == PANE_NOWHERE);
    PaneDrop d = panes_drop(&one, AREA, 8, 110, 450, 0, false);
    CHECK(d.side == PANE_LEFT && d.pane == 0 && !d.outer && near_(d.r.w, 496) && near_(d.r.h, 800));
    d = panes_drop(&one, AREA, 8, 1090, 450, 0, false);
    CHECK(d.side == PANE_RIGHT && near_(d.r.x, 604));
    CHECK(panes_drop(&one, AREA, 8, 600, 60, 0, false).side == PANE_TOP);
    d = panes_drop(&one, AREA, 8, 600, 840, 0, false);
    CHECK(d.side == PANE_BOTTOM && near_(d.r.y, 454));
    CHECK(panes_drop(&one, AREA, 8, 600, 450, 0, false).side == PANE_MIDDLE);
    CHECK(panes_drop(&one, (PaneRect){ 0, 0, 390, 800 }, 8, 5, 400, 0, false).side == PANE_MIDDLE);   /* too narrow */

    /* two panes: the outer strip and the sides of a pane */
    PaneLayout two;
    CHECK(panes_read(&two, "r500(0,1)"));
    d = panes_drop(&two, AREA, 8, 300, 845, 0, false);
    CHECK(d.side == PANE_BOTTOM && d.outer && near_(d.r.w, 1000));
    d = panes_drop(&two, AREA, 8, 300, 800, 0, false);
    CHECK(d.side == PANE_BOTTOM && !d.outer && d.pane == 0 && near_(d.r.w, 496));
    d = panes_drop(&two, AREA, 8, 850, 450, 0, false);
    CHECK(d.side == PANE_MIDDLE && d.pane == 1);
    CHECK(panes_drop(&two, AREA, 8, 600, 450, 0, false).side == PANE_NOWHERE);      /* the gap */

    /* four panes: no new pane, but the only tab of a pane can move to another pane */
    PaneLayout four;
    CHECK(panes_read(&four, "r500(d500(0,1),d500(2,3))"));
    CHECK(panes_drop(&four, AREA, 8, 130, 200, 2, false).side == PANE_MIDDLE);
    d = panes_drop(&four, AREA, 8, 130, 200, 2, true);
    CHECK(d.side == PANE_LEFT && d.pane == 0);
    CHECK(panes_drop(&four, AREA, 8, 130, 200, 0, true).side == PANE_MIDDLE);

    /* damaged texts give one pane */
    static const char *const bad[] = { "", "4", "r500(0,0)", "r500(0,1", "r500(0)", "r(0,1)", "r0(0,1)", "r1000(0,1)", "x500(0,1)", "01",
                                       "r500(0,1)x", "r500(r500(r500(r500(0,1),2),3),0)", "r99999(0,1)" };
    for (int i = 0; i < (int)(sizeof bad / sizeof *bad); i++) {
        PaneLayout k = four;
        CHECK(!panes_read(&k, bad[i]));
        CHECK(panes_count(&k) == 1 && panes_has(&k, 0));
    }
    PaneLayout none = four;
    CHECK(!panes_read(&none, NULL) && panes_count(&none) == 1);
    return TEST_EXIT();
}
