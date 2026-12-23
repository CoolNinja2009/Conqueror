/* ui_nexus.c: the parts of a card theme (Nexus and themes with the same parts) that are not a panel of their own: the icon
 * rail, the drive graph, the shape of the Inspect pane and the commits of a file over the last half year. */
#include "app.h"
#include "ui_nexus.h"
#include "ui_commands.h"
#include "ui_git.h"
#include "ui_safety.h"
#include "ui_timeline.h"
#include "cardfacts.h"
#include "git.h"
#include "nexus_art.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- the icon rail ---- */

bool ui_rail_visible(void) { return L.liquid && L.part[TP_RAIL] == 1 && ui_sidebar_visible() && app.win.y >= 420; }

void ui_rail(void) {
    if (!ui_rail_visible()) return;
    Tab *t = active_tab();
    bool folder = t && t->kind == LOC_DIR && !t->remote && !t->arc, repo = folder && ui_git_column_shown(t);
    const struct { uint32_t icon; const char *name; int cmd; bool on; } b[] = {
        { IC_HOME, "Home", UC_GO_HOME, t && t->kind == LOC_HOME }, { IC_PC, W_PC, UC_GO_PC, t && t->kind == LOC_THISPC },
        { IC_TILES, "Workspaces", UC_WS_SHOW, false }, { IC_NETWORK, "Conqueror network", UC_NET, false },
        { IC_DOWNLOAD, "Downloads", UC_DOWNLOAD_UI, ui_download_shown() }, { IC_HISTORY, "Git timeline", UC_TIMELINE, false },
        { IC_DELETE, W_BIN, UC_RECYCLE, ui_safety_recycle_shown() },
    };
    bare_column(.id = BARE_ID("rail"), .width = 44, .height = BARE_GROW, .justify = BARE_CENTER,
                .a11y = { .role = BARE_ROLE_GROUP, .label = "Shortcuts" }) {
        bare_column(.width = 44, .pad = { 8, 4, 8, 4 }, .gap = 6, .align = BARE_CENTER, .radius = L.radius, .color = L.side,
                    .border = 1, .border_color = L.hairline) {
            for (int i = 0; i < countof(b); i++) {
                if (b[i].cmd == UC_TIMELINE && !repo) continue;   /* only a repository has a timeline */
                bare_stack(.width = 36, .height = 36, .align = BARE_CENTER, .radius = L.r_control, .color = b[i].on ? L.accent_soft : BARE_CLEAR) {
                    BareState s = ui_icon_button(BARE_IDI("rail_b", (uint32_t)i), b[i].icon, true, b[i].name);
                    if (s.clicked) ui_cmd_click(b[i].cmd, t);
                    if (ui_cmd_has_view(b[i].cmd)) {
                        if (s.middle_clicked) ui_cmd_new_tab(b[i].cmd, false);
                        if (s.right_clicked) ui_ctx_view(b[i].cmd);
                    }
                    if (b[i].on) bare_box(.position = BARE_ABSOLUTE, .x = -4, .y = 9, .width = 3, .height = 18, .radius = 1.5f, .color = L.rail, .passthrough = true);
                }
            }
        }
    }
}

/* ---- graphs ---- */

typedef struct Graph { BareImage img; int w, h; float a[DRIVE_POINTS], b[DRIVE_POINTS]; BareColor ink[2]; } Graph;

/* The picture of a graph; drawn again only when its values, its size or the colours change. */
static BareImage graph(Graph *g, float width, float height, const float *a, const float *b, int n, float least) {
    int w = (int)(width * bare_pixel_scale() + 0.5f), h = (int)(height * bare_pixel_scale() + 0.5f);
    BareColor ink[2] = { L.accent, L.hue[5] };
    size_t bytes = (size_t)n * sizeof *a;
    if (g->img && g->w == w && g->h == h && !memcmp(g->a, a, bytes) && (!b || !memcmp(g->b, b, bytes)) && !memcmp(g->ink, ink, sizeof ink)) return g->img;
    uint8_t *px = malloc((size_t)w * (size_t)h * 4);
    if (!px) return g->img;
    nexus_graph_pixels(px, w, h, a, b, n, least, (uint8_t[3]){ ink[0].r, ink[0].g, ink[0].b }, (uint8_t[3]){ ink[1].r, ink[1].g, ink[1].b });
    if (g->img && g->w == w && g->h == h) bare_image_update(g->img, px);
    else {
        if (g->img) bare_image_free(g->img);
        g->img = bare_image_from_pixels(w, h, px);
    }
    free(px);
    g->w = w;
    g->h = h;
    memcpy(g->a, a, bytes);
    if (b) memcpy(g->b, b, bytes);
    memcpy(g->ink, ink, sizeof ink);
    return g->img;
}

static void speed_text(const char *what, float now, BareColor ink) {
    char size[32], text[64];
    fmt_size(size, sizeof size, (uint64_t)now);
    snprintf(text, sizeof text, "%s %s/s", what, size);
    bare_row(.gap = 5, .align = BARE_CENTER) {
        bare_box(.width = 6, .height = 6, .radius = 3, .color = ink);
        bare_text(text, .font = app.font, .size = 10.5f, .color = L.muted, .nowrap = true);
    }
}

void ui_drive_graph(const wchar_t *root, float width) {
    static Graph g;
    float r[DRIVE_POINTS], w[DRIVE_POINTS];
    if (!drive_speed(root, r, w)) return;
    bare_wake_in(1.0f);
    BareImage img = graph(&g, width, 34, r, w, DRIVE_POINTS, 1024 * 1024);   /* below 1 MB/s it stays low: a quiet drive looks quiet */
    bare_box(.width = width, .height = 34, .image = img, .a11y = { .role = BARE_ROLE_IMAGE, .label = "Read and write speed of the drive in the last 40 seconds" });
    bare_column(.width = width, .gap = 2) {
        speed_text("Read", r[DRIVE_POINTS - 1], L.accent);
        speed_text("Write", w[DRIVE_POINTS - 1], L.hue[5]);
    }
}

/* ---- the Inspect pane ---- */

#define SLOPE 16.0f

BareImage ui_inspect_shape(float width, float height) {
    static BareImage img;
    static int w, h;
    static BareColor used[2];
    int nw = (int)(width * bare_pixel_scale() + 0.5f), nh = (int)(height * bare_pixel_scale() + 0.5f);
    if (nw < 60 || nh < 60) return img;
    BareColor now[2] = { L.side, L.hairline };
    if (img && w == nw && h == nh && !memcmp(used, now, sizeof used)) return img;
    uint8_t *px = malloc((size_t)nw * (size_t)nh * 4);
    if (!px) return img;
    float k = bare_pixel_scale();
    nexus_panel_pixels(px, nw, nh, SLOPE * k, L.radius * k, k, (uint8_t[4]){ now[0].r, now[0].g, now[0].b, now[0].a },
                       (uint8_t[4]){ now[1].r, now[1].g, now[1].b, now[1].a });
    if (img && w == nw && h == nh) bare_image_update(img, px);
    else {
        if (img) bare_image_free(img);
        img = bare_image_from_pixels(nw, nh, px);
    }
    free(px);
    w = nw;
    h = nh;
    memcpy(used, now, sizeof used);
    return img;
}

#define WEEKS 26

void ui_file_activity(const wchar_t *path, float width) {
    static struct { wchar_t path[ADDR_MAX]; uint64_t ticket, seen; bool done, ok; float week[DRIVE_POINTS]; int total; } a;
    static Graph g;
    wchar_t dir[ADDR_MAX], root[ADDR_MAX];
    if (!git_available() || !path_parent(path, dir, ADDR_MAX) || !git_root_of(dir, root, ADDR_MAX) || !root[0]) return;
    if (wcscmp(a.path, path) || (a.done && a.seen != git_revision())) {
        if (a.ticket) git_query_forget(a.ticket);
        bool same = !wcscmp(a.path, path);
        wcsncpy(a.path, path, ADDR_MAX - 1);
        const wchar_t *args[] = { L"log", L"--since=26.weeks", L"--max-count=2000", L"--format=%ct", L"--", path };
        a.ticket = wcslen(path) < 1900 ? git_query(root, args, countof(args), 64 * 1024) : 0;
        a.seen = git_revision();
        a.done = same && a.done;      /* the old graph stays until the new one is there */
        if (!same) a.ok = false;
    }
    GitOutput out;
    bool failed;
    if (a.ticket && git_query_take(a.ticket, &out, &failed)) {
        a.ticket = 0;
        a.done = true;
        a.ok = !failed && !out.code;
        a.total = 0;
        memset(a.week, 0, sizeof a.week);
        double now = (double)(plat_time_now() - 116444736000000000ull) / 1e7;   /* seconds since 1970 */
        for (const char *p = a.ok ? out.data : ""; *p;) {
            char *end;
            double at = strtod(p, &end);
            if (end == p) break;
            int week = WEEKS - 1 - (int)((now - at) / (7 * 86400));
            if (week >= 0 && week < WEEKS) { a.week[week]++; a.total++; }
            for (p = end; *p == '\n' || *p == '\r';) p++;
        }
        git_output_free(&out);
    }
    if (!a.done || !a.ok || !a.total) return;
    char text[80];
    snprintf(text, sizeof text, "%d %s in 26 weeks", a.total, a.total == 1 ? "commit" : "commits");
    bare_column(.width = width, .gap = 4, .a11y = { .role = BARE_ROLE_IMAGE, .label = text }) {
        bare_box(.width = width, .height = 44, .image = graph(&g, width, 44, a.week, NULL, WEEKS, 3));
        bare_text(text, .font = app.font, .size = 11.5f, .color = L.muted, .nowrap = true);
    }
}

void ui_tag_chips(const char *tags) {
    char copy[512];
    snprintf(copy, sizeof copy, "%s", tags);
    int n = 0;
    float used = 0;
    char *next = copy;
    while (*next) {      /* rows of chips: Bare has no wrap */
        bare_row(.width = BARE_GROW, .gap = 6) {
            for (used = 0; *next;) {
                while (*next == ' ' || *next == ';') next++;
                if (!*next) break;
                size_t len = strcspn(next, ";");
                char label[100];
                snprintf(label, sizeof label, "#%.*s", (int)(len > 90 ? 90 : len), next);
                float w = (float)strlen(label) * 6.6f + 22;   /* a guess is enough to break the row */
                if (used > 0 && used + w > 250) break;
                used += w + 6;
                BareColor c = L.hue[n++ % 6];
                bare_row(.pad = { 3, 10, 3, 10 }, .radius = 12, .border = 1, .border_color = c, .color = BARE_RGBA(c.r, c.g, c.b, 34))
                    bare_text(label, .font = app.font, .size = 12, .color = L.text, .nowrap = true);
                next += len;
            }
        }
    }
}
