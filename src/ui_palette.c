/* ui_palette.c: the command palette (Ctrl+K).
 *
 * One field for everything you'd otherwise hunt for: commands (with their shortcuts, so the palette also
 * teaches them), your places and drives, the open tabs, a path typed in full, and as the last resort a
 * search of every folder and drive for the text. Matching ranks a name that starts with what you typed
 * above one where it starts a word, above one that merely contains it, above the letters in order.
 *
 * Keys: Up/Down, Enter, Esc. A click outside closes it. */
#include "app.h"
#include "icons.h"
#include "ui_commands.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum Group { G_GO = 0, G_PLACE, G_DRIVE, G_TAB, G_CMD, G_SEARCH } Group;
static const char *group_names[] = { "Go to", "Place", "Drive", "Tab", "Command", "Search" };

typedef struct Cand {
    Group group;
    uint32_t icon;
    char label[300];
    const char *keys;
    int action;                     /* commands: what to do; places, drives, tabs: an index */
    int score;
    BareImage image;
} Cand;

/* Commands come from the registry (ui_commands.c). The search folders are added one entry each: */
enum { A_ADD_SEARCH_ROOT = 10000, A_REMOVE_SEARCH_ROOT = 10001 };   /* + the index of the folder */

/* Every candidate is kept until the sort: with one letter typed, most of the 175 commands match, and a limit
   before the sort drops the best matches that come late. */
#define MAX_CANDS 1024
static struct {
    bool open;
    char text[256], seen[256];
    int hot;
    uint32_t seq;
    uint64_t frame, opened_frame;
    Cand cands[MAX_CANDS];
    int count;
    Drive drives[DRIVES_MAX];
    int drive_count;
    wchar_t go[ADDR_MAX];           /* the text, as a folder that exists */
} P;

static BareColor alpha(BareColor c, int a) { c.a = (uint8_t)a; return c; }

bool ui_palette_open(void) { return P.open; }

void ui_palette_toggle(void) {
    if (P.open) { P.open = false; return; }
    app.menu = MENU_NONE;
    app_end_edit();
    P.open = true;
    P.text[0] = 0;
    P.seen[0] = 1;   /* differs from any text: rank on the first frame */
    P.hot = 0;
    P.seq++;
    P.opened_frame = P.frame;
}

/* ---- matching ---------------------------------------------------------------------------------------------- */

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }

/* Higher is better; 0: no match. */
static int score(const char *label, const char *q) {
    if (!q[0]) return 1;
    size_t n = strlen(q), m = strlen(label);
    for (size_t i = 0; i + n <= m; i++) {
        size_t k = 0;
        while (k < n && lower(label[i + k]) == lower(q[k])) k++;
        if (k < n) continue;
        if (i == 0) return 1000 - (int)m;
        char before = label[i - 1];
        if (before == ' ' || before == ':' || before == '(' || before == PLAT_SEPC) return 700 - (int)m;
        return 500 - (int)m;
    }
    /* the letters in order */
    size_t k = 0;
    for (size_t i = 0; i < m && k < n; i++)
        if (lower(label[i]) == lower(q[k])) k++;
    return k == n ? 100 - (int)m / 4 : 0;
}

static void add(Group g, uint32_t icon, const char *label, const char *keys, int action, BareImage image) {
    if (P.count >= MAX_CANDS) return;
    int s = score(label, P.text);
    if (!s) return;
    Cand *c = &P.cands[P.count++];
    c->group = g;
    c->icon = icon;
    snprintf(c->label, sizeof c->label, "%s", label);
    c->keys = keys;
    c->action = action;
    c->score = s + (g == G_PLACE ? 40 : g == G_DRIVE ? 30 : g == G_TAB ? 20 : 0);
    c->image = image;
}

static int by_score(const void *a, const void *b) {
    const Cand *x = a, *y = b;
    if (x->group == G_SEARCH || y->group == G_SEARCH) return (x->group == G_SEARCH) - (y->group == G_SEARCH);
    if (x->group == G_GO || y->group == G_GO) return (y->group == G_GO) - (x->group == G_GO);
    return y->score - x->score;
}

static void rank(void) {
    P.count = 0;
    P.go[0] = 0;
    /* a folder typed in full */
    if (P.text[0] && (strchr(P.text, PLAT_SEPC) || strchr(P.text, ':'))) {
        wchar_t w[ADDR_MAX], typed[ADDR_MAX];
        w_from_u8(typed, ADDR_MAX, P.text, -1);
        /* full paths only: a relative one starts at the folder of the process. "C:" is the root of the drive. */
        uint32_t a = plat_has_root(typed) && path_normalize(w, ADDR_MAX, typed) ? plat_attrs(w) : PLAT_ATTR_INVALID;
        if (a != PLAT_ATTR_INVALID && (a & PLAT_ATTR_DIRECTORY)) {
            wcscpy(P.go, w);
            Cand *c = &P.cands[P.count++];
            memset(c, 0, sizeof *c);
            c->group = G_GO;
            c->icon = IC_FOLDER;
            snprintf(c->label, sizeof c->label, "%s", P.text);
            c->score = 100000;
        }
    }
    for (int i = 0; i < app.place_count; i++)
        add(G_PLACE, app.places[i].glyph, app.places[i].name, "", i, icons_for_folder(app.places[i].path, 18));
    P.drive_count = shell_drives(P.drives, 26);
    for (int i = 0; i < P.drive_count; i++)
        if (P.drives[i].ready) add(G_DRIVE, IC_DRIVE, P.drives[i].label, "", i, icons_for_drive(P.drives[i].root, (int)P.drives[i].type, 18));
    for (int i = 0; i < app.tab_count; i++)
        if (i != app.active && app.tabs[i]->title[0]) add(G_TAB, IC_TILES, app.tabs[i]->title, "", i, 0);
    for (int i = 0; i < cmd_count(); i++) {
        const CmdDef *d = cmd_at(i);
        if (d->flags & CMD_NO_PALETTE) continue;
        /* A subcommand of the video editor or the code editor acts on what that editor has open. With nothing open,
           it can only say so, and "split" put the editor's Split above "Split view". */
        bool edit = !strcmp(d->name, "edit") && d->sub && d->id != UC_EDIT_ADD && d->id != UC_EDIT_RESTORE;
        bool coder = !strcmp(d->name, "coder") && d->sub && d->id != UC_CODER_FOLDER;
        if ((edit && !ui_vedit_tab_wanted()) || (coder && !ui_coder_tab_wanted())) continue;
        add(G_CMD, d->icon, d->label, d->keys, d->id, 0);
    }
    Tab *t = active_tab();
    if (t && t->kind == LOC_DIR && !search_root_contains(t->path))
        add(G_CMD, IC_SEARCH, "Include this folder in global search", "", A_ADD_SEARCH_ROOT, 0);
    for (int i = 0; i < search_root_count(); i++) {
        char path[ADDR_MAX * 3], label[ADDR_MAX * 3 + 48];
        u8_from_w(path, sizeof path, search_root_at(i), -1);
        snprintf(label, sizeof label, "Remove global search folder: %s", path);
        add(G_CMD, IC_SEARCH, label, "", A_REMOVE_SEARCH_ROOT + i, 0);
    }
    qsort(P.cands, (size_t)P.count, sizeof *P.cands, by_score);
    if (P.count > 9) P.count = 9;
    if (P.text[0] && P.count < MAX_CANDS) {   /* always offered last: search everywhere for the text */
        Cand *c = &P.cands[P.count++];
        memset(c, 0, sizeof *c);
        c->group = G_SEARCH;
        c->icon = IC_SEARCH;
        snprintf(c->label, sizeof c->label, "Search selected folders for \"%s\"", P.text);
        c->action = UC_EVERYWHERE;
    }
}

/* ---- doing it ---------------------------------------------------------------------------------------------- */

static void command(Tab *t, int a) {
    if (a >= A_REMOVE_SEARCH_ROOT) {
        const wchar_t *root = search_root_at(a - A_REMOVE_SEARCH_ROOT);
        if (root) ui_cmd_on(UC_SEARCH_EXCLUDE, t, &root, 1);
        return;
    }
    if (a == A_ADD_SEARCH_ROOT) { ui_cmd(UC_SEARCH_INCLUDE, t); return; }
    ui_cmd(a, t);
}

/* new_tab: Ctrl+Enter or Ctrl+click. A place, or the view of a command, opens in a new tab. */
static void run(const Cand *c, bool new_tab) {
    Tab *t = active_tab();
    char text[256];
    snprintf(text, sizeof text, "%s", P.text);
    P.open = false;
    if (!t) return;
    if (new_tab && c->group == G_GO) { app_new_tab(LOC_DIR, P.go, true); return; }
    if (new_tab && c->group == G_PLACE) { app_new_tab(LOC_DIR, app.places[c->action].path, true); return; }
    if (new_tab && c->group == G_DRIVE) { app_new_tab(LOC_DIR, P.drives[c->action].root, true); return; }
    if (new_tab && c->group == G_CMD && ui_cmd_has_view(c->action)) { ui_cmd_new_tab(c->action, true); return; }
    switch (c->group) {
    case G_GO: tab_go(t, LOC_DIR, P.go, NULL); break;
    case G_PLACE: tab_go(t, LOC_DIR, app.places[c->action].path, NULL); break;
    case G_DRIVE: tab_go(t, LOC_DIR, P.drives[c->action].root, NULL); break;
    case G_TAB: if (c->action < app.tab_count) { app.active = c->action; app.pane = 0; app_show_files(); } break;
    case G_CMD: command(t, c->action); break;
    case G_SEARCH:   /* the text as it is: as one argument, words with a space would get quotes */
        ui_cmd(UC_EVERYWHERE, t);
        snprintf(t->filter, sizeof t->filter, "%s", text);
        break;
    }
}

/* ---- drawing ----------------------------------------------------------------------------------------------- */

void ui_palette(void) {
    P.frame++;
    if (!P.open) return;
    static bool esc_was;
    bool esc = bare_key_down(BARE_KEY_ESCAPE), esc_hit = esc && !esc_was;
    esc_was = esc;
    if (esc_hit) { P.open = false; return; }
    if (strcmp(P.text, P.seen) != 0) {
        strcpy(P.seen, P.text);
        rank();
        P.hot = 0;
    }
    if (P.count) {
        if (bare_key_pressed(BARE_KEY_DOWN)) P.hot = (P.hot + 1) % P.count;
        if (bare_key_pressed(BARE_KEY_UP)) P.hot = (P.hot + P.count - 1) % P.count;
    }
    bool shown = P.frame != P.opened_frame;
    float w = app.win.x - 80 < 640 ? app.win.x - 80 : 640;
    const Cand *chosen = NULL;
    bare_stack(.id = BARE_ID("pal_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
               .a11y = { .role = BARE_ROLE_DIALOG, .label = "Command palette" },
               .align = BARE_START, .justify = BARE_CENTER,
               .color = BARE_RGBA(0, 0, 0, L.dark ? 70 : 40), .animate = L.ui) {
        if (bare_this().clicked && P.frame > P.opened_frame + 1) { P.open = false; }
        bare_column(.width = BARE_GROW, .align = BARE_CENTER, .pad = { app.win.y * 0.14f, 0, 0, 0 }, .passthrough = true) {
            bare_column(.id = BARE_IDI("palette", P.seq), .width = w, .padding = 8, .gap = 2, .radius = 18,
                        .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar,
                        .border = 1, .border_color = L.edge, .shadow = L.float_shadow,
                        .opacity = shown ? 1.0f : BARE_ZERO, .scale = shown ? 1.0f : 0.96f,
                        .offset = { 0, shown ? 0.0f : -10.0f }, .animate = L.ui) {
                /* the field */
                bare_row(.width = BARE_GROW, .height = 50, .pad = { 0, 12, 0, 14 }, .gap = 12, .align = BARE_CENTER) {
                    ui_icon(IC_SEARCH, 16, L.accent);
                    BareBox plain = { .color = { 0, 0, 0, 0 }, .border = 0 };
                    BareTextStyle ts = { .font = app.font, .size = 17, .color = L.text };
                    if (P.frame <= P.opened_frame + 1) bare_focus(BARE_ID("pal_field"));
                    BareState f = bare_input(P.text, sizeof P.text, .id = BARE_ID("pal_field"), .style = &plain,
                                             .text_style = &ts, .width = BARE_GROW, .caret = L.accent,
                                             .placeholder = "Search commands, places, drives or paths",
                                             .label = "Command or place");
                    /* the field does not submit when Ctrl is down */
                    bool ctrl_enter = bare_key_down(BARE_KEY_CTRL) && bare_key_pressed(BARE_KEY_ENTER);
                    if ((f.submitted || ctrl_enter) && P.count) chosen = &P.cands[P.hot < P.count ? P.hot : 0];
                    bare_stack(.height = 22, .pad = { 0, 7, 0, 7 }, .radius = L.r_chip, .align = BARE_CENTER,
                               .border = 1, .border_color = L.hairline) {
                        bare_text("Esc", .font = app.display, .size = 11, .color = L.faint, .nowrap = true);
                    }
                }
                bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
                bare_box(.height = 4);
                bare_column(.width = BARE_GROW, .gap = 2, .a11y = { .role = BARE_ROLE_LIST, .label = "Results" })
                for (int i = 0; i < P.count; i++) {
                    const Cand *c = &P.cands[i];
                    bool hot = i == P.hot;
                    bare_row(.id = BARE_IDI("pal_row", P.seq * 64u + (uint32_t)i), .width = BARE_GROW, .height = 40,
                             .pad = { 0, 12, 0, 12 }, .gap = 12, .align = BARE_CENTER, .radius = L.r_control,
                             .color = hot ? L.accent_soft : BARE_CLEAR, .hover = { .color = hot ? L.accent_soft : L.hover },
                             .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = c->label, .value = group_names[c->group],
                                       .keys = c->keys, .selected = hot, .index = i + 1, .count = P.count },
                             .animate = L.fast) {
                        BareState s = bare_this();
                        if (s.clicked) chosen = c;
                        if (hot)
                            bare_box(.position = BARE_ABSOLUTE, .x = 0, .y = 12, .width = 3, .height = 16, .radius = 1.5f,
                                     .color = L.rail, .passthrough = true);
                        bare_stack(.width = 20, .align = BARE_CENTER) {
                            if (c->image) bare_box(.width = 18, .height = 18, .image = c->image);
                            else ui_icon(c->icon, 14, hot ? L.text : L.muted);
                        }
                        bare_text(c->label, .font = app.font, .size = 13.5f, .color = L.text, .nowrap = true,
                                  .ellipsis = true, .weight = hot ? BARE_SEMIBOLD : BARE_REGULAR, .shadow = L.text_shadow);
                        bare_box(.width = BARE_GROW);
                        if (c->keys && c->keys[0])
                            bare_text(c->keys, .font = app.display, .size = 11, .color = L.faint, .nowrap = true,
                                      .letter_spacing = 0.4f, .shadow = L.text_shadow);
                        bare_text(group_names[c->group], .font = app.display, .size = 10, .nowrap = true,
                                  .color = hot ? alpha(L.accent, 255) : L.faint, .transform = BARE_UPPERCASE,
                                  .letter_spacing = 1.4f, .shadow = L.text_shadow);
                    }
                }
                if (!P.count)
                    bare_row(.width = BARE_GROW, .height = 40, .pad = { 0, 14, 0, 14 }, .align = BARE_CENTER) {
                        bare_text("Nothing matches", .font = app.font, .size = 13, .color = L.faint);
                    }
            }
        }
    }
    if (chosen) {
        Cand c = *chosen;
        run(&c, bare_key_down(BARE_KEY_CTRL));
    }
}
