/* ui_seeds_sheet.c: the sheets of the seeds: "Shrink to seed" with the sources that a worker finds, the question before the user deletes a
 * source, and "Plant" for a seed packet. See ui_seeds.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "db.h"
#include "picker.h"
#include "seedfind.h"
#include "seedpack.h"
#include "seedsrc.h"
#include "ui_seeds.h"
#include "util.h"
#include "words.h"
#include "plat/plat_paths.h"

#define ELL "\xE2\x80\xA6"
#define DOT "  \xC2\xB7  "
#define PLACES 32

/* The look for sources. The worker owns want until done is set. */
static struct {
    PlatThread *thread;
    PlatAtomic done, cancel;
    bool deep;                             /* also all drives */
    wchar_t **path;                        /* what the user selected */
    int npath;
    wchar_t *place[PLACES];
    int nplace;
    SeedWant *want;
    int n;
    SeedFind find;
    bool listed;                           /* the list of the files could be read */
} F;

/* What the user did in the sheet, by path, for the next look for sources: a typed link (url), or a check box that is not at its default. */
typedef struct Kept { wchar_t *path; char *url; bool on; } Kept;
static struct { Kept *item; int n, cap; } K;

typedef enum Sheet { SH_NONE, SH_SHRINK, SH_ASK, SH_PLANT } Sheet;
static struct {
    Sheet kind;
    /* shrink */
    bool *on;
    int sel, chosen, usable, small, waste;
    uint64_t gain;
    bool link_open, focus;
    char link[2048], error[160];
    /* ask */
    UiSeedsWhat what;
    int seeds, lost;
    uint64_t bytes;
    char first[NAME_MAX_U8], place[NAME_MAX_U8];
    wchar_t **used;
    int nused;
    void (*go)(void *ctx), (*drop)(void *ctx);
    void *ctx;
    /* plant */
    SeedPack pack;
    wchar_t packet[ADDR_MAX];
    char dest[ADDR_MAX * 3], hosts[300];
} S;

bool sd_sheet_open(void) { return S.kind != SH_NONE; }

/* ---- drawing helpers -------------------------------------------------------------------------------------------------------------------- */

#define SHEET(idv, lbl, w)                                                                                                                 \
    bare_stack(.id = BARE_ID(idv "_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,                              \
               .a11y = { .role = BARE_ROLE_DIALOG, .label = (lbl) }, .align = BARE_CENTER, .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110))   \
        bare_column(.id = BARE_ID(idv), .width = app.win.x < (w) + 24 ? app.win.x - 24 : (w), .padding = 22, .gap = 12,                       \
                    .radius = L.liquid ? 26.0f : 8.0f, .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },                                  \
                    .color = L.liquid ? BARE_CLEAR : L.bar, .border = 1, .border_color = L.edge, .shadow = L.float_shadow, .animate = L.ui)

static void para(const char *s, BareColor c) { bare_text(s, .font = app.font, .size = L.font, .color = c, .shadow = L.text_shadow); }
static void title_row(uint32_t glyph, const char *s, BareColor c) {
    bare_row(.gap = 10, .align = BARE_CENTER) { ui_icon(glyph, 18, c); sd_text(s, 17, L.text, true); }
}
static bool esc_pressed(void) {
    static bool was_down;
    const bool down = bare_key_down(BARE_KEY_ESCAPE), esc = down && !was_down;
    was_down = down;
    return esc;
}

/* ---- the folders of the user ---------------------------------------------------------------------------------------------------------------- */

static void places_read(void) {
    static char t[65536];
    for (int i = 0; i < F.nplace; i++) free(F.place[i]);
    F.nplace = 0;
    if (!db_get_text("seeds.places", t, sizeof t)) return;
    for (char *c = t; *c && F.nplace < PLACES; ) {
        const size_t k = strcspn(c, "\n");
        wchar_t w[ADDR_MAX];
        const bool more = c[k] != 0;
        c[k] = 0;
        if (k && w_from_u8(w, ADDR_MAX, c, -1) > 0 && (F.place[F.nplace] = w_dup(w)) != NULL) F.nplace++;
        c += k + more;
    }
}
static void place_add(const wchar_t *dir) {
    static char t[65536];
    char p[ADDR_MAX * 3];
    for (int i = 0; i < F.nplace; i++) if (seeds_same_path(F.place[i], dir)) return;
    if (!db_get_text("seeds.places", t, sizeof t)) t[0] = 0;
    u8_from_w(p, sizeof p, dir, -1);
    const size_t n = strlen(t);
    if (F.nplace >= PLACES || n + strlen(p) + 2 > sizeof t) return;
    snprintf(t + n, sizeof t - n, "%s\n", p);
    db_set_text("seeds.places", t);
}
int ui_seeds_places(void) {
    if (!F.thread) places_read();
    return F.nplace;
}
void ui_seeds_clear_places(void) { db_set_text("seeds.places", ""); if (!F.thread) places_read(); }

/* ---- the look for sources ----------------------------------------------------------------------------------------------------------------------- */

static unsigned look(void *arg) {
    (void)arg;
    F.listed = true;
    for (int i = 0; i < F.npath && F.listed; i++) F.listed = seedfind_list(&F.want, &F.n, F.path[i], &F.cancel);
    F.find.want = F.want;
    F.find.n = F.n;
    if (F.listed) seedfind_near(&F.find);
    if (F.listed && F.deep && !plat_atomic_get(&F.cancel)) seedfind_deep(&F.find);
    plat_atomic_set(&F.done, 1);
    app_wake();
    return 0;
}

static bool usable(const SeedWant *w) { return !w->no && !w->small && w->nsrc > 0 && w->needed_by < 0; }

/* A link that a browser saved is only a proposal: the user selects it. */
static bool on_by_default(const SeedWant *w) {
    for (int k = 0; usable(w) && k < w->nsrc; k++) if (w->src[k].kind != SEED_LINK) return true;
    return false;
}

static void keep(const wchar_t *path, const char *url, bool on) {
    if (K.n == K.cap) {
        Kept *g = realloc(K.item, (size_t)(K.cap ? K.cap * 2 : 8) * sizeof *g);
        if (!g) return;
        K.item = g;
        K.cap = K.cap ? K.cap * 2 : 8;
    }
    Kept c = { w_dup(path), url ? malloc(strlen(url) + 1) : NULL, on };
    if (c.url) strcpy(c.url, url);
    if (c.path && (!url || c.url)) K.item[K.n++] = c;
    else { free(c.path); free(c.url); }
}

/* Removes the kept check boxes, and with all the links too. */
static void keep_drop(bool all) {
    int n = 0;
    for (int i = 0; i < K.n; i++) {
        if (!all && K.item[i].url) K.item[n++] = K.item[i];
        else { free(K.item[i].path); free(K.item[i].url); }
    }
    K.n = n;
}

static void look_clear(bool all) {
    if (F.thread) {
        plat_atomic_set(&F.cancel, 1);
        plat_thread_join(F.thread, PLAT_FOREVER);
        plat_thread_free(F.thread);
        F.thread = NULL;
    }
    seedwants_free(F.want, F.n);
    F.want = NULL;
    F.n = 0;
    free(S.on);
    S.on = NULL;
    if (!all) return;
    keep_drop(true);
    for (int i = 0; i < F.npath; i++) free(F.path[i]);
    free(F.path);
    F.path = NULL;
    F.npath = 0;
}

static bool look_start(bool deep) {
    if (S.on) {
        keep_drop(false);
        for (int i = 0; i < F.n; i++) if (usable(&F.want[i]) && S.on[i] != on_by_default(&F.want[i])) keep(F.want[i].path, NULL, S.on[i]);
    }
    look_clear(false);
    places_read();
    static wchar_t skip[ADDR_MAX];
    F.deep = deep;
    if (!seeds_dir(skip, ADDR_MAX, sd_state_dir(), NULL)) skip[0] = 0;
    F.find = (SeedFind){ .places = (const wchar_t *const *)F.place, .nplaces = F.nplace, .skip = skip[0] ? skip : NULL, .cancel = &F.cancel };
    plat_atomic_set(&F.done, 0);
    plat_atomic_set(&F.cancel, 0);
    S.sel = -1;
    S.link_open = false;
    F.thread = plat_thread_start(look, NULL);
    return F.thread != NULL;
}

static void sums(void) {
    S.gain = 0;
    S.chosen = S.usable = 0;
    for (int i = 0; i < F.n; i++) {
        S.usable += usable(&F.want[i]);
        if (S.on && S.on[i] && usable(&F.want[i])) { S.chosen++; S.gain += F.want[i].size; }
    }
}

/* Files with a source first, the large ones first. The small ones go to the end and get one line. */
static int by_use(const void *a, const void *b) {
    const SeedWant *x = a, *y = b;
    if (x->small != y->small) return x->small - y->small;
    if (usable(x) != usable(y)) return usable(y) - usable(x);
    if (x->size != y->size) return x->size < y->size ? 1 : -1;
    return plat_path_cmp(x->path, y->path);
}

static void look_done(void) {
    plat_thread_join(F.thread, PLAT_FOREVER);
    plat_thread_free(F.thread);
    F.thread = NULL;
    /* needed_by is an index: the order can change only after it became a flag */
    if (F.n > 1) qsort(F.want, (size_t)F.n, sizeof *F.want, by_use);
    S.on = calloc((size_t)(F.n ? F.n : 1), sizeof *S.on);
    S.small = 0;
    for (int i = 0; i < F.n; i++) {
        SeedWant *w = &F.want[i];
        S.small += w->small;
        for (int c = 0; c < K.n; c++) if (K.item[c].url && seeds_same_path(K.item[c].path, w->path)) seedfind_link(w, K.item[c].url);
        if (!S.on) continue;
        S.on[i] = on_by_default(w);
        for (int c = 0; c < K.n; c++) if (!K.item[c].url && seeds_same_path(K.item[c].path, w->path)) S.on[i] = K.item[c].on && usable(w);
    }
    if (F.n == 1) S.sel = 0;
    sums();
}

bool ui_seeds_shrink(const wchar_t *const *paths, int n) {
    if (!ui_seeds_available()) { app_toast("A part of Conqueror is missing, so seeds aren't available. Install Conqueror again."); return false; }
    if (n < 1) { app_toast("Select the items first"); return false; }
    if (S.kind) return false;
    look_clear(true);
    F.path = calloc((size_t)n, sizeof *F.path);
    for (int i = 0; F.path && i < n; i++) if ((F.path[F.npath] = w_dup(paths[i])) != NULL) F.npath++;
    S.error[0] = 0;
    if (!F.npath || !look_start(false)) { app_toast("Couldn't look for sources. Try again."); return false; }
    S.kind = SH_SHRINK;
    app_end_edit();
    return true;
}

static void shrink_close(void) { look_clear(true); S.kind = SH_NONE; }

static void shrink_go(void) {
    SeedJob *j = S.chosen ? calloc((size_t)S.chosen, sizeof *j) : NULL;
    int n = 0, first = -1;
    if (!j) return;
    for (int i = 0; i < F.n; i++) {
        if (!S.on[i] || !usable(&F.want[i])) continue;
        if (first < 0) first = i;
        j[n++] = (SeedJob){ .kind = JOB_SHRINK, .path = F.want[i].path, .src = F.want[i].src, .nsrc = F.want[i].nsrc };
    }
    char title[NAME_MAX_U8];
    if (n == 1) u8_for_view(title, sizeof title, path_leaf(F.want[first].path));
    else snprintf(title, sizeof title, "%d files", n);
    sd_follow(seedview_add(j, n), JOB_SHRINK, title, true, NULL, NULL, NULL);
    free(j);
    shrink_close();
}

static void why_not(const SeedWant *w, char *out, int cap) {
    if (w->small) snprintf(out, (size_t)cap, "Smaller than 1 MB");
    else if (w->no) snprintf(out, (size_t)cap, "%s", sd_no_text(w->no));
    else if (w->needed_by >= 0) snprintf(out, (size_t)cap, "Stays as the source of another file here");
    else snprintf(out, (size_t)cap, "No source found");
}

static void want_row(int i, float row_h) {
    SeedWant *w = &F.want[i];
    char name[NAME_MAX_U8], from[ADDR_MAX * 2] = "", size[32], label[ADDR_MAX * 3];
    const bool can = usable(w), on = can && S.on[i];
    u8_for_view(name, sizeof name, path_leaf(w->path));
    fmt_size(size, sizeof size, w->size);
    if (can) {
        for (int k = 0; k < w->nsrc && k < 3; k++) {
            char one[ADDR_MAX];
            sd_place_text(&w->src[k], one, sizeof one);
            if (k && w->src[k].kind != SEED_LINK && one[0] < 'a') one[0] += 'a' - 'A';   /* "Copy in Backup, in Films.zip" */
            const size_t n = strlen(from);
            snprintf(from + n, sizeof from - n, "%s%s", k ? ", " : "", one);
        }
    } else why_not(w, from, sizeof from);
    snprintf(label, sizeof label, "%s, %s, %s", name, size, from);
    bare_row(.id = BARE_IDI("sd_want", (uint32_t)i), .width = BARE_GROW, .height = row_h, .pad = { 0, 12, 0, 10 }, .gap = 10, .align = BARE_CENTER,
             .radius = L.liquid ? 10.0f : 4.0f, .color = S.sel == i && F.n > 1 ? L.sel : BARE_CLEAR, .hover = { .color = S.sel == i ? L.sel_hover : L.hover },
             .focusable = can, .a11y = { .role = BARE_ROLE_CHECKBOX, .label = label, .checked = on, .index = i + 1, .count = F.n }) {
        if (bare_this().clicked) {
            S.sel = i;
            if (can) { S.on[i] = !S.on[i]; sums(); }
        }
        bare_stack(.width = 18, .height = 18, .radius = 4, .align = BARE_CENTER, .color = on ? L.accent : L.field, .border = 1,
                   .border_color = on ? L.accent : L.field_border, .opacity = can ? 1.0f : 0.35f) {
            if (on) ui_icon(IC_CHECK, 11, L.on_accent);
        }
        bare_column(.width = BARE_GROW, .gap = 1, .clip = true) {
            sd_text(name, L.font, can ? L.text : L.muted, true);
            sd_text(from, 12, L.muted, false);
        }
        if (can) {
            const SeedHealth h = w->nsrc > 1 ? SEED_SAFE : SEED_ONE;
            bare_row(.width = 92, .gap = 6, .align = BARE_CENTER) {
                bare_box(.width = 7, .height = 7, .radius = 3.5f, .color = sd_health_color(h));
                sd_text(sd_health_text(h), 12, L.muted, false);
            }
        }
        bare_row(.width = 74, .justify = BARE_END) { sd_text(size, L.font, can ? L.text : L.muted, false); }
    }
}

static void link_add(void) {
    char *u = S.link;
    while (*u == ' ') u++;
    for (size_t n = strlen(u); n && (u[n - 1] == ' ' || u[n - 1] == '\n' || u[n - 1] == '\r'); ) u[--n] = 0;
    SeedWant *w = S.sel >= 0 && S.sel < F.n ? &F.want[S.sel] : NULL;
    if (!w || w->no || w->small || w->needed_by >= 0) return;
    if (!seedfind_link(w, u)) { snprintf(S.error, sizeof S.error, "Enter an address that starts with https:// and gives the file itself."); return; }
    keep(w->path, u, true);
    S.on[S.sel] = true;
    S.link_open = false;
    S.link[0] = S.error[0] = 0;
    sums();
}

static void shrink_sheet(void) {
    char line[260], size[32];
    const bool busy = F.thread != NULL;
    if (esc_pressed()) {
        if (S.link_open) { S.link_open = false; S.error[0] = 0; }
        else { shrink_close(); return; }
    }
    int act = 0;
    SHEET("sd_shrink", "Shrink to seed", 660) {
        title_row(IC_SEED, "Shrink to seed", L.accent);
        para("A seed keeps its name and size but takes no space. When you open it, its content comes back from the source, so keep the source. "
             "A backup of a seed has no content.", L.muted);
        const float list_h = app.win.y > 720 ? 320.0f : app.win.y > 560 ? 220.0f : 130.0f, row_h = 46;
        if (busy) {
            bare_column(.width = BARE_GROW, .height = list_h, .gap = 10, .align = BARE_CENTER, .justify = BARE_CENTER) {
                ui_icon(IC_SEARCH, 28, L.faint);
                sd_text(F.deep ? "Looking for sources on all drives" ELL : "Looking for sources" ELL, L.font, L.text, true);
                const int looked = (int)plat_atomic_get(&F.find.looked);
                snprintf(line, sizeof line, looked == 1 ? "%d file checked" : "%d files checked", looked);
                sd_text(looked ? line : " ", 12.5f, L.muted, false);
            }
            bare_wake_in(0.15f);
        } else {
            const int rows = F.n - (S.small < F.n ? S.small : 0);        /* only small files: they show with their reason */
            fmt_size(size, sizeof size, S.gain);
            if (!F.n) snprintf(line, sizeof line, "There are no files here.");
            else if (!S.usable) snprintf(line, sizeof line, F.n == 1 ? "This file has no source yet." : "None of these files has a source yet.");
            else if (F.n == 1) snprintf(line, sizeof line, "This file has a source.");
            else snprintf(line, sizeof line, S.usable == 1 ? "%d of %d files has a source." : "%d of %d files have a source.", S.usable, F.n);
            sd_text(line, L.font, L.text, true);
            bare_column(.id = BARE_ID("sd_wants"), .width = BARE_GROW, .height = (float)rows * row_h + 8 < list_h ? (float)rows * row_h + 8 : list_h, .scroll = BARE_SCROLL_Y,
                        .pad = { 4, 4, 4, 4 }, .radius = L.liquid ? 14.0f : 4.0f, .color = L.field, .a11y = { .role = BARE_ROLE_LIST, .label = "Files" }) {
                bare_visible(i, rows, row_h) { want_row(i, row_h); }
            }
            if (S.small && S.small < F.n) {
                snprintf(line, sizeof line, S.small == 1 ? "%d file is smaller than 1 MB and stays as it is." : "%d files are smaller than 1 MB and stay as they are.", S.small);
                sd_text(line, 12.5f, L.muted, false);
            }
            bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
                if (!F.deep && ui_button(BARE_ID("sd_deep"), IC_SEARCH, "Look on all drives", F.n > S.small, false).clicked) act = 1;
                if (ui_button(BARE_ID("sd_place"), IC_FOLDER, "Look in folder" ELL, F.n > S.small, false).clicked) act = 2;
                const bool can = S.sel >= 0 && S.sel < F.n && !F.want[S.sel].no && !F.want[S.sel].small && F.want[S.sel].needed_by < 0;
                if (ui_button(BARE_ID("sd_link"), IC_LINK, "Add link" ELL, can, false).clicked) { S.link_open = !S.link_open; S.focus = true; S.error[0] = 0; }
            }
            if (S.link_open) {
                BareBox box = { .padding = 8, .radius = L.liquid ? 12.0f : 4.0f, .color = L.field, .border = 1, .border_color = L.field_border };
                if (S.focus) { S.focus = false; bare_focus(BARE_ID("sd_url")); }
                bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
                    const BareState f = bare_input(S.link, sizeof S.link, .id = BARE_ID("sd_url"), .style = &box, .width = BARE_GROW, .caret = L.accent,
                                                   .placeholder = "https://", .label = "Address of the file");
                    if (f.changed) S.error[0] = 0;
                    if (ui_button(BARE_ID("sd_url_ok"), 0, "Add", S.link[0] != 0, false).clicked || f.submitted) link_add();
                }
            }
            if (S.error[0]) para(S.error, L.danger);
        }
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            if (!busy && S.chosen) { snprintf(line, sizeof line, "Frees %s", size); sd_text(line, L.font, L.text, true); }
            bare_box(.width = BARE_GROW);
            if (busy && F.deep && ui_button(BARE_ID("sd_stop"), 0, "Stop looking", true, false).clicked) act = 4;
            if (ui_button(BARE_ID("sd_cancel"), 0, "Cancel", true, false).clicked) act = 5;
            if (ui_button(BARE_ID("sd_go"), 0, "Shrink", !busy && S.chosen > 0, true).clicked) act = 3;
        }
    }
    wchar_t w[ADDR_MAX];
    switch (act) {
    case 1: if (!look_start(true)) shrink_close(); break;
    case 2: if (picker_one(NULL, true, L"Choose a folder with copies or archives", NULL, 0, w, ADDR_MAX)) { place_add(w); if (!look_start(F.deep)) shrink_close(); } break;
    case 3: shrink_go(); break;
    case 4: plat_atomic_set(&F.cancel, 1); break;                        /* what it found stays */
    case 5: shrink_close(); break;
    default: break;
    }
}

/* ---- the question before a source goes ------------------------------------------------------------------------------------------------------------- */

static void ask_clear(void) {
    for (int i = 0; i < S.nused; i++) free(S.used[i]);
    free(S.used);
    S.used = NULL;
    S.nused = 0;
    S.go = S.drop = NULL;
    S.ctx = NULL;
    S.kind = SH_NONE;
}

bool ui_seeds_asks(const wchar_t *const *paths, int n, UiSeedsWhat what, void (*go)(void *ctx), void (*drop)(void *ctx), void *ctx) {
    SeedUse u;
    const SeedView *v = sd_view();
    bool *used = n > 0 ? calloc((size_t)n, sizeof *used) : NULL;
    if (!used || !seedview_uses(v, paths, n, &u, used) || !u.lost) { free(used); return false; }   /* another source stays */
    if (S.kind) {                                                          /* no place for the question: nothing goes */
        free(used);
        app_toast("Seeds need some of these items. Close the open sheet, then try again.");
        if (drop) drop(ctx);
        return true;
    }
    S.used = calloc((size_t)n, sizeof *S.used);
    for (int i = 0; S.used && i < n; i++) if (used[i] && (S.used[S.nused] = w_dup(paths[i])) != NULL) S.nused++;
    free(used);
    S.what = what;
    S.seeds = u.seeds;
    S.lost = u.lost;
    S.bytes = u.bytes;
    u8_for_view(S.first, sizeof S.first, path_leaf(u.first->path));
    u8_for_view(S.place, sizeof S.place, path_leaf(u.place));
    S.go = go;
    S.drop = drop;
    S.ctx = ctx;
    S.kind = SH_ASK;
    return true;
}

static void ask_go(bool back) {
    SeedJob *j = calloc((size_t)(S.nused ? S.nused : 1), sizeof *j);
    for (int i = 0; j && i < S.nused; i++) j[i] = (SeedJob){ .kind = back ? JOB_FREE : JOB_LET_GO, .path = S.used[i] };
    if (j) sd_follow(seedview_add(j, S.nused), back ? JOB_FREE : JOB_LET_GO, S.lost == 1 ? S.first : "the seeds", false, S.go, S.drop, S.ctx);
    else if (S.drop) S.drop(S.ctx);
    free(j);
    ask_clear();
}

static void ask_sheet(void) {
    char title[NAME_MAX_U8 + 80], line[NAME_MAX_U8 * 2 + 300], size[32];
    const bool esc = esc_pressed(), replace = S.what == UI_SEEDS_REPLACE;
    int act = esc ? 1 : 0;
    fmt_size(size, sizeof size, S.bytes);
    snprintf(title, sizeof title, S.lost == 1 ? "A seed needs \"%s\"" : "Seeds need \"%s\"", S.place);
    if (S.lost == 1) snprintf(line, sizeof line, "\"%s\" (%s) has no other source.", S.first, size);
    else snprintf(line, sizeof line, "%d seeds (%s) have no other source, for example \"%s\".", S.lost, size, S.first);
    SHEET("sd_ask", title, 500) {
        title_row(IC_SEED, title, L.warn);
        para(line, L.text);
        para(replace ? "If you replace it, the content of these seeds is lost. This can't be undone. Bring the seeds back first to keep them."
             : S.what == UI_SEEDS_DELETE_PERMANENT ? "If you delete it permanently, the content of these seeds is lost. This can't be undone. Bring the seeds back first to keep them."
             : "If you delete it, these seeds can't come back until you restore it from the " W_BIN ". Bring them back first to be safe.", L.muted);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            if (ui_button(BARE_ID("sd_ask_no"), 0, "Cancel", true, false).clicked) act = 1;
            if (ui_button(BARE_ID("sd_ask_any"), 0, replace ? "Replace anyway" : "Delete anyway", true, false).clicked) act = 2;
            if (ui_button(BARE_ID("sd_ask_back"), IC_UNDO, replace ? "Bring back, then replace" : "Bring back, then delete", true, true).clicked) act = 3;
        }
    }
    if (act == 1) { if (S.drop) S.drop(S.ctx); ask_clear(); }
    else if (act) ask_go(act == 3);
}

/* ---- a seed packet ------------------------------------------------------------------------------------------------------------------------------------ */

static void plant_close(void) { seedpack_free(&S.pack); memset(&S.pack, 0, sizeof S.pack); S.kind = SH_NONE; }

bool ui_seeds_plant(const wchar_t *packet) {
    static const PlatFileType types[] = { { L"Seed packets", L"*" SEEDPACK_EXT } };
    wchar_t dir[ADDR_MAX], to[ADDR_MAX], stem[ADDR_MAX];
    if (!ui_seeds_available()) { app_toast("A part of Conqueror is missing, so seeds aren't available. Install Conqueror again."); return false; }
    if (S.kind) return false;
    if (!packet) { if (!picker_one(NULL, false, L"Choose a seed packet", types, 1, S.packet, ADDR_MAX)) return true; }
    else if (wcslen(packet) < ADDR_MAX) wcscpy(S.packet, packet);
    else return false;
    if (!seedpack_read(S.packet, &S.pack)) { app_toast("Couldn't open the packet. It's damaged or isn't a seed packet."); return false; }
    /* a new folder next to the packet, with its name */
    wcscpy(stem, path_leaf(S.packet));
    const size_t n = wcslen(stem), k = wcslen(SEEDPACK_EXT);
    if (n > k) stem[n - k] = 0;
    if (!path_parent(S.packet, dir, ADDR_MAX) || !path_join(to, ADDR_MAX, dir, stem)) to[0] = 0;
    u8_from_w(S.dest, sizeof S.dest, to, -1);
    S.hosts[0] = 0;
    for (int i = 0; i < S.pack.n; i++) {                                 /* the servers that the files come from */
        char h[200];
        if (!S.pack.item[i].nsrc) continue;
        sd_place_text(&S.pack.item[i].src[0], h, sizeof h);
        const size_t have = strlen(S.hosts);
        if (strstr(S.hosts, h)) continue;
        if (have + strlen(h) + 12 > sizeof S.hosts) { snprintf(S.hosts + have, sizeof S.hosts - have, ", more"); break; }
        snprintf(S.hosts + have, sizeof S.hosts - have, "%s%s", have ? ", " : "", h);
    }
    S.error[0] = 0;
    S.kind = SH_PLANT;
    app_end_edit();
    return true;
}

static void plant_go(void) {
    wchar_t typed[ADDR_MAX], to[ADDR_MAX];
    char title[NAME_MAX_U8];
    w_from_u8(typed, ADDR_MAX, S.dest, -1);
    if (!plat_is_abs(typed) || !path_normalize(to, ADDR_MAX, typed)) { snprintf(S.error, sizeof S.error, "Enter a full folder path or choose Browse."); return; }
    u8_for_view(title, sizeof title, path_leaf(S.packet));
    sd_follow(seedview_add(&(SeedJob){ .kind = JOB_PLANT, .path = S.packet, .to = to }, 1), JOB_PLANT, title, false, NULL, NULL, NULL);
    plant_close();
}

static void plant_sheet(void) {
    char line[500], size[32];
    if (esc_pressed()) { plant_close(); return; }
    int act = 0;
    fmt_size(size, sizeof size, S.pack.bytes);
    SHEET("sd_plant_sheet", "Plant a seed packet", 580) {
        title_row(IC_SEED, "Plant a seed packet", L.accent);
        snprintf(line, sizeof line, S.pack.n == 1 ? "%d file (%s) from %s" : "%d files (%s) from %s", S.pack.n, size, S.hosts);
        para(line, L.text);
        para("The files take no space until you open them. Then their content comes from the internet, and Conqueror checks it against the packet. "
             "Only plant a packet from someone you trust.", L.muted);
        const float h = (float)S.pack.n * 26 + 8;
        bare_column(.id = BARE_ID("sd_pack_list"), .width = BARE_GROW, .height = h < 190 ? h : 190, .scroll = BARE_SCROLL_Y, .pad = { 4, 10, 4, 10 },
                    .radius = L.liquid ? 14.0f : 4.0f, .color = L.field, .a11y = { .role = BARE_ROLE_LIST, .label = "Files" }) {
            bare_visible(i, S.pack.n, 26) {
                char name[ADDR_MAX], one[32];
                u8_for_view(name, sizeof name, S.pack.item[i].name);
                fmt_size(one, sizeof one, S.pack.item[i].id.size);
                bare_row(.id = BARE_IDI("sd_pack_row", (uint32_t)i), .width = BARE_GROW, .height = 26, .gap = 10, .align = BARE_CENTER,
                         .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = name, .value = one }) {
                    bare_row(.width = BARE_GROW, .clip = true) { sd_text(name, L.font, L.text, false); }
                    sd_text(one, 12.5f, L.muted, false);
                }
            }
        }
        sd_text("Folder", 12, L.muted, false);
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            BareBox box = { .padding = 8, .radius = L.liquid ? 12.0f : 4.0f, .color = L.field, .border = 1, .border_color = L.field_border };
            const BareState f = bare_input(S.dest, sizeof S.dest, .id = BARE_ID("sd_dest"), .style = &box, .width = BARE_GROW, .caret = L.accent,
                                           .placeholder = "Folder for the files", .label = "Folder for the files");
            if (f.changed) S.error[0] = 0;
            if (f.submitted) act = 2;
            if (ui_button(BARE_ID("sd_browse"), IC_FOLDER, "Browse" ELL, true, false).clicked) act = 1;
        }
        if (S.error[0]) para(S.error, L.danger);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            if (ui_button(BARE_ID("sd_plant_no"), 0, "Cancel", true, false).clicked) act = 3;
            if (ui_button(BARE_ID("sd_plant_ok"), 0, "Plant", S.dest[0] != 0, true).clicked) act = 2;
        }
    }
    wchar_t w[ADDR_MAX];
    if (act == 1 && picker_one(NULL, true, L"Choose a folder", NULL, 0, w, ADDR_MAX)) u8_from_w(S.dest, sizeof S.dest, w, -1);
    else if (act == 2) plant_go();
    else if (act == 3) plant_close();
}

/* ---- for ui_seeds.c --------------------------------------------------------------------------------------------------------------------------------------- */

void sd_sheet(void) {
    switch (S.kind) {
    case SH_SHRINK: shrink_sheet(); break;
    case SH_ASK: ask_sheet(); break;
    case SH_PLANT: plant_sheet(); break;
    default: break;
    }
}

void sd_sheet_frame(void) { if (F.thread && plat_atomic_get(&F.done)) look_done(); }

void sd_sheet_quit(void) {
    look_clear(true);
    for (int i = 0; i < F.nplace; i++) free(F.place[i]);
    F.nplace = 0;
    if (S.kind == SH_ASK) { if (S.drop) S.drop(S.ctx); ask_clear(); }
    if (S.kind == SH_PLANT) plant_close();
    S.kind = SH_NONE;
}
