/* ui_home.c: Home, as a dashboard (Liquid).
 *
 * Asymmetric on purpose: a hero with the date and what deserves attention (a drive running out of room)
 * beside one storage instrument for the whole PC; the quick-access folders as a strip of compact tiles; then
 * the drives as a column of meters next to the files you opened lately. Content surfaces are flat tints with
 * a hairline; glass stays with navigation, the dock and menus. Meters grow in when Home opens (instantly with
 * reduced motion). Normal keeps Explorer's plain Home (ui_places). */
#include "app.h"
#include "db.h"
#include "icons.h"
#include "ui_commands.h"
#include "ui_repos.h"
#include "ui_profiles.h"
#include "ui_continue.h"
#include "ui_openalways.h"
#include "plat/plat_ui.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static BareColor alpha(BareColor c, int a) { c.a = (uint8_t)a; return c; }

/* ---- motion: meters grow in -------------------------------------------------------------------------------- */

static double shown_at;
static uint32_t shown_nav, shown_uid;

static float grow(float delay) {
    if (app.reduced_motion) return 1;
    double k = (bare_time() - shown_at - delay) / 0.9;
    if (k >= 1) return 1;
    bare_wake();
    if (k <= 0) return 0;
    float x = (float)k;
    return 1 - (1 - x) * (1 - x) * (1 - x);   /* ease out */
}

/* ---- pieces ------------------------------------------------------------------------------------------------ */

/* Writes the date without the weekday to `out` and returns the name of the weekday. */
static const char *eyebrow(char *out, int cap) {
    PlatDate st;
    plat_date_now(&st);
    static const char *days[7] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
    static const char *months[12] = { "January", "February", "March", "April", "May", "June", "July", "August",
                                      "September", "October", "November", "December" };
    snprintf(out, (size_t)cap, "%d %s %d", st.day, months[(st.month + 11) % 12], st.year);
    return days[st.weekday % 7];
}

static void ago(char *out, int cap, uint64_t ft) {
    uint64_t now = plat_time_now();
    double s = ft && now > ft ? (double)(now - ft) / 1e7 : 0;
    if (s < 60) snprintf(out, (size_t)cap, "just now");
    else if (s < 3600) snprintf(out, (size_t)cap, "%d min ago", (int)(s / 60));
    else if (s < 86400) snprintf(out, (size_t)cap, "%d h ago", (int)(s / 3600));
    else if (s < 2 * 86400) snprintf(out, (size_t)cap, "yesterday");
    else if (s < 30 * 86400) snprintf(out, (size_t)cap, "%d days ago", (int)(s / 86400));
    else fmt_time(out, cap, ft);
}

static float used_of(const Drive *d) {
    return d->ready && d->total ? 1.0f - (float)((double)d->free / (double)d->total) : 0;
}

static bool counted(const Drive *d) { return d->ready && d->total && d->type != PLAT_DRIVE_REMOTE && d->type != PLAT_DRIVE_CDROM; }

/* A flat content surface: a tint and a hairline, lifting a little on hover. */
#define CARD(...) .radius = L.r_card, .color = L.card, .border = 1, .border_color = L.card_border, \
                  .hover = { .color = L.card_hover, .offset = { 0, -1.5f } }, .press = { .scale = 0.985f }, \
                  .animate = L.ui, __VA_ARGS__

/* ---- the hero ---------------------------------------------------------------------------------------------- */

static void hero_text(const Drive *d, int dn) {
    char line[160] = "", date[96];
    const char *weekday = eyebrow(date, sizeof date);
    int online = 0, worst = -1, over = 0;
    for (int i = 0; i < dn; i++) {
        if (!counted(&d[i])) continue;
        online++;
        if (used_of(&d[i]) > 0.9f) over++;
        if (used_of(&d[i]) > 0.9f && (worst < 0 || used_of(&d[i]) > used_of(&d[worst]))) worst = i;
    }
    if (worst >= 0) {
        char f[32];
        fmt_size(f, sizeof f, d[worst].free);
        if (over > 1)
            snprintf(line, sizeof line, "%s is %d%% full, %s left. %d more drive%s over 90%% full.", d[worst].label,
                     (int)(used_of(&d[worst]) * 100 + 0.5f), f, over - 1, over == 2 ? " is" : "s are");
        else
            snprintf(line, sizeof line, "%s is %d%% full, %s left.", d[worst].label,
                     (int)(used_of(&d[worst]) * 100 + 0.5f), f);
    } else if (!online) {
        snprintf(line, sizeof line, "Reading your drives.");
    }
    bare_column(.width = BARE_GROW, .gap = 6, .pad = { 6, 0, 0, 2 }) {
        bare_text(date, .font = app.display, .size = 11.5f, .color = L.sheet ? L.faint : L.accent, .nowrap = true,
                  .transform = BARE_UPPERCASE, .letter_spacing = 1.8f, .shadow = L.text_shadow);
        bare_text(weekday, .font = app.display, .size = 46, .color = L.text, .nowrap = true, .letter_spacing = -0.5f,
                  .line_height = 1.05f, .shadow = L.text_shadow);
        if (line[0])   /* only when a drive needs attention, or before the drives are read */
            bare_text(line, .font = app.font, .size = 14, .color = L.muted, .max_lines = 2, .ellipsis = true,
                      .shadow = L.text_shadow);
    }
}

/* One instrument for the whole PC: the figure, and a bar split into each drive's share of the total, each
 * filled as far as that drive is used. */
static void storage_card(const Drive *d, int dn, float w) {
    uint64_t total = 0, free_b = 0;
    for (int i = 0; i < dn; i++)
        if (counted(&d[i])) { total += d[i].total; free_b += d[i].free; }
    float used = total ? 1.0f - (float)((double)free_b / (double)total) : 0;
    char pct[16], a[32], b[32], c[32], line[128];
    snprintf(pct, sizeof pct, "%d", (int)(used * grow(0.05f) * 100 + 0.5f));
    fmt_size(a, sizeof a, total - free_b);
    fmt_size(b, sizeof b, total);
    fmt_size(c, sizeof c, free_b);
    snprintf(line, sizeof line, "%s used of %s  \xC2\xB7  %s free", a, b, c);
    bare_column(.id = BARE_ID("storage_card"), .width = w, .padding = 18, .gap = 12, .radius = L.r_card,
                .a11y = { .role = BARE_ROLE_GROUP, .label = "Storage, this PC" },
                .color = L.card, .border = 1, .border_color = L.card_border) {
        bare_row(.width = BARE_GROW, .align = BARE_CENTER) {
            bare_text("Storage", .font = app.display, .size = 10.5f, .color = L.faint, .nowrap = true,
                      .transform = BARE_UPPERCASE, .letter_spacing = 1.6f, .shadow = L.text_shadow);
            bare_box(.width = BARE_GROW);
            bare_text(W_PC, .font = app.display, .size = 10.5f, .color = L.faint, .nowrap = true,
                      .transform = BARE_UPPERCASE, .letter_spacing = 1.6f, .shadow = L.text_shadow);
        }
        bare_row(.gap = 4, .align = BARE_END) {
            bare_text(pct, .font = app.display, .size = 44, .color = L.text, .nowrap = true, .line_height = 1.0f,
                      .shadow = L.text_shadow);
            bare_column(.pad = { 0, 0, 6, 0 }) {
                bare_text("% used", .font = app.display, .size = 15, .color = L.muted, .nowrap = true,
                          .shadow = L.text_shadow);
            }
        }
        bare_text(line, .font = app.font, .size = 12.5f, .color = L.muted, .nowrap = true, .ellipsis = true,
                  .shadow = L.text_shadow);
        /* the spectrum: each counted drive gets its share of the width */
        float inner = w - 36, gap = 3;
        int k = 0;
        for (int i = 0; i < dn; i++) if (counted(&d[i])) k++;
        float avail = inner - gap * (float)(k > 1 ? k - 1 : 0);
        bare_row(.width = BARE_GROW, .gap = gap) {
            for (int i = 0; i < dn; i++) {
                if (!counted(&d[i])) continue;
                float sw = total ? avail * (float)((double)d[i].total / (double)total) : 0;
                if (sw < 6) sw = 6;
                float u = used_of(&d[i]);
                bare_column(.width = sw, .gap = 5) {
                    float h = L.size_lines ? 2.0f : 10.0f;
                    bare_stack(.width = sw, .height = h, .radius = 2.5f, .color = L.track, .clip = true) {
                        bare_box(.width = sw * u * grow(0.1f + 0.05f * (float)i), .height = h, .radius = 2.5f,
                                 .color = ui_fill_color(u));
                    }
                    char letter[sizeof d[i].label] = { (char)d[i].root[0], 0 };
                    if (!d[i].root[1] || d[i].root[1] != L':') snprintf(letter, sizeof letter, "%s", d[i].label);   /* no drive letters */
                    if (sw >= 14) bare_row(.width = sw, .clip = true)
                        bare_text(letter, .font = app.display, .size = 10.5f, .color = u > 0.85f ? ui_fill_color(u) : L.faint,
                                  .ellipsis = true, .nowrap = true, .shadow = L.text_shadow);
                }
            }
        }
    }
}

/* ---- quick access ------------------------------------------------------------------------------------------ */

static void quick_tile(Tab *t, const Place *p, int i, float w) {
    BareColor hue = ui_place_hue(p->glyph);
    BareId id = BARE_IDI("quick", (uint32_t)i);
    bool ring = ui_nav_page_ring(id), hot = ui_dnd_hot(id);
    char spoken_path[PLAT_PATH_MAX * 3];
    u8_from_w(spoken_path, sizeof spoken_path, p->path, -1);
    bare_column(.id = id, .width = w, .height = 104, .pad = { 14, 14, 12, 14 }, .gap = 4,
                .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = p->name, .value = spoken_path, .index = i + 1,
                          .count = app.place_count, .focused = ring },
                .radius = L.r_card, .color = hot ? L.accent_soft : L.card, .border = ring || hot ? 2.0f : 1.0f,
                .border_color = ring || hot ? L.accent : L.card_border,
                .hover = { .color = alpha(hue, L.dark ? 26 : 34), .border_color = alpha(hue, 120), .offset = { 0, -1.5f } },
                .press = { .scale = 0.985f }, .animate = L.ui) {
        BareState s = bare_this();
        NavState ns = ui_nav_page(id, s.rect);
        /* Ctrl+click and the middle button open the folder in a new tab, as in the sidebar */
        if (s.middle_clicked) app_new_tab(LOC_DIR, p->path, false);
        else if ((s.clicked || ns.activate) && bare_key_down(BARE_KEY_CTRL)) app_new_tab(LOC_DIR, p->path, true);
        else if (s.clicked || ns.activate) tab_go(t, LOC_DIR, p->path, NULL);
        /* files can be dropped on the folder, and a drag that rests there opens it */
        ui_dnd_zone(id, s.rect, p->path);
        if (ui_dnd_rested(id, false, DND_REST_FOLDER)) {
            ui_dnd_log("a rest opens the place %ls", p->path);
            tab_go(t, LOC_DIR, p->path, NULL);
        }
        if (s.right_clicked || ns.menu) ui_ctx_path(p->path, true);
        /* the folder's own colour: a short bar on the top edge, and the tile takes it on hover */
        if (!L.sheet) bare_box(.position = BARE_ABSOLUTE, .x = 14, .y = 0, .width = s.hovered ? 40.0f : 22.0f, .height = 3,
                 .radius = 1.5f, .color = hue, .passthrough = true, .animate_layout = L.ui);
        BareImage img = icons_for_folder(p->path, 32);
        bare_stack(.width = 40, .height = 40, .radius = 11, .align = BARE_CENTER, .color = L.sheet ? BARE_CLEAR : alpha(hue, L.dark ? 30 : 40)) {
            if (img) bare_box(.width = 32, .height = 32, .image = img);
            else ui_icon(p->glyph, 20, hue);
        }
        bare_box(.height = BARE_GROW);
        bare_text(p->name, .font = app.font, .size = 13.5f, .weight = BARE_SEMIBOLD, .color = L.text, .nowrap = true,
                  .ellipsis = true, .shadow = L.text_shadow);
        char path[PLAT_PATH_MAX * 3];
        u8_from_w(path, sizeof path, p->path, -1);
        bare_text(path, .font = app.font, .size = 11, .color = L.faint, .nowrap = true, .ellipsis = true,
                  .shadow = L.text_shadow);
    }
}

/* ---- drives: a column of meters ---------------------------------------------------------------------------- */

static void drive_meter(Tab *t, const Drive *d, int i) {
    float u = used_of(d);
    BareId id = BARE_IDI("meter", (uint32_t)i);
    bool ring = ui_nav_page_ring(id);
    char spoken[128] = "Not ready";
    if (d->ready && d->total) {
        char fa[32], fb[32];
        fmt_size(fa, sizeof fa, d->free);
        fmt_size(fb, sizeof fb, d->total);
        snprintf(spoken, sizeof spoken, "%s free of %s, %d%% used", fa, fb, (int)(u * 100 + 0.5f));
    } else if (d->ready) spoken[0] = 0;
    bool go_drive = false, hot = d->ready && ui_dnd_hot(id);
    bare_column(.id = id, .width = BARE_GROW, .pad = { 10, 14, 12, 12 }, .gap = 9,
                .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = d->label, .value = spoken, .focused = ring },
                .radius = L.r_control, .color = hot ? L.accent_soft : BARE_CLEAR, .border = ring || hot ? 2.0f : 0, .border_color = L.accent,
                .hover = { .color = L.hover }, .press = { .scale = 0.99f }, .animate = L.fast) {
        BareState s = bare_this();
        NavState ns = ui_nav_page(id, s.rect);
        bool child = false;   /* a click on "Find space" is not a click on the drive */
        /* a full fixed drive offers the Clean screen (ui_clean.c) */
        bool full = d->ready && d->total && u >= 0.85f && (d->type == PLAT_DRIVE_FIXED || d->type == PLAT_DRIVE_REMOVABLE) &&
                    db_get_bool("clean.home_button", true);   /* Settings > Clean */
        if (s.clicked || s.middle_clicked || ns.activate) {
            if (d->ready) go_drive = true;
            else app_toast("%s isn't ready", d->label);
        }
        if ((s.right_clicked || ns.menu) && d->root[0]) ui_ctx_path(d->root, true);
        bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_CENTER) {
            BareImage img = icons_for_drive(d->root, (int)d->type, 34);
            if (img) bare_box(.width = 34, .height = 34, .image = img);
            else ui_icon(IC_DRIVE, 20, L.muted);
            bare_column(.width = BARE_GROW, .gap = 1) {
                bare_text(d->label, .font = app.font, .size = 13.5f, .weight = BARE_SEMIBOLD, .color = L.text,
                          .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
                char a[32], b[32], line[96];
                if (d->ready && d->total) {
                    fmt_size(a, sizeof a, d->free);
                    fmt_size(b, sizeof b, d->total);
                    snprintf(line, sizeof line, "%s free of %s", a, b);
                } else {
                    snprintf(line, sizeof line, d->ready ? "" : "Not ready");
                }
                bare_text(line, .font = app.font, .size = 11.5f, .color = L.faint, .nowrap = true,
                          .shadow = L.text_shadow);
            }
            if (d->ready && d->total) {
                char pct[8];
                snprintf(pct, sizeof pct, "%d%%", (int)(u * grow(0.15f + 0.06f * (float)i) * 100 + 0.5f));
                bare_text(pct, .font = app.display, .size = 20, .color = u > 0.85f ? ui_fill_color(u) : L.text, .nowrap = true,
                          .shadow = L.text_shadow);
            }
            if (full) {
                char tip[160];
                snprintf(tip, sizeof tip, "Find space to clean on %s", d->label);
                if (ui_button_named(BARE_IDI("meter_clean", (uint32_t)i), 0xEA99 /* Broom */, "Find space", tip, true, false).clicked) {
                    child = true;
                    const wchar_t *one[1] = { d->root };
                    ui_cmd_on(UC_CLEAN, t, one, 1);
                }
            }
        }
        if (d->ready && d->total) {
            /* the meter, with quarter ticks */
            float h = L.size_lines ? 1.0f : 4.0f;       /* a size line has no ticks */
            bare_stack(.width = BARE_GROW, .height = h, .radius = 2, .color = L.track) {
                BareRect r = bare_this().rect;
                bare_box(.width = r.w > 0 ? r.w * u * grow(0.15f + 0.06f * (float)i) : 0, .height = h, .radius = 2,
                         .color = ui_fill_color(u), .shadow = { 0, 0, 8, 0, alpha(ui_fill_color(u), L.sheet ? 0 : 90) });
                for (int q = 1; q < 4 && !L.size_lines; q++)
                    bare_box(.position = BARE_ABSOLUTE, .x = r.w * (float)q / 4 - 0.5f, .y = 0, .width = 1, .height = 4,
                             .color = alpha(L.dark ? BARE_BLACK : BARE_WHITE, 90), .passthrough = true);
            }
        }
        if (go_drive && !child) {
            if (s.middle_clicked) app_new_tab(LOC_DIR, d->root, false);
            else if (bare_key_down(BARE_KEY_CTRL)) app_new_tab(LOC_DIR, d->root, true);
            else tab_go(t, LOC_DIR, d->root, NULL);
        }
        if (d->ready) {
            ui_dnd_zone(id, s.rect, d->root);
            if (ui_dnd_rested(id, false, DND_REST_FOLDER)) {
                ui_dnd_log("a rest opens the place %ls", d->root);
                tab_go(t, LOC_DIR, d->root, NULL);
            }
        }
    }
}

/* ---- recent files ------------------------------------------------------------------------------------------ */

static void recent_row(const Recent *r, int i) {
    BareId id = BARE_IDI("recent", (uint32_t)i + 100u * ui_pane);
    bool ring = ui_nav_page_ring(id);
    bare_row(.id = id, .width = BARE_GROW, .height = 50, .pad = { 0, 12, 0, 10 }, .gap = 12,
             .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = r->name, .value = r->folder, .focused = ring },
             .align = BARE_CENTER, .radius = L.r_control, .border = ring ? 2.0f : 0, .border_color = L.accent,
             .hover = { .color = L.hover }, .press = { .scale = 0.99f }, .animate = L.fast) {
        BareState s = bare_this();
        NavState ns = ui_nav_page(id, s.rect);
        if (s.clicked || ns.activate) {
            wchar_t parent[ADDR_MAX];   /* a program starts in its own folder */
            bool in = path_parent(r->target, parent, ADDR_MAX);
            if (!ui_openalways_start(r->target) && !plat_ui_shell_open(NULL, r->target, NULL, in ? parent : NULL, true))
                app_toast("Couldn't open %s. It may have moved or been deleted.", r->name);
        }
        if (s.right_clicked || ns.menu) ui_ctx_path(r->target, false);
        BareImage img = shell_path_icon(r->lnk, false);
        bare_stack(.width = 34, .height = 34, .radius = 9, .align = BARE_CENTER, .color = L.card,
                   .border = 1, .border_color = L.card_border) {
            if (img) bare_box(.width = 20, .height = 20, .image = img);
            else ui_icon(IC_DOC, 15, L.muted);
        }
        bare_column(.width = BARE_GROW, .gap = 1) {
            bare_text(r->name, .font = app.font, .size = 13, .color = L.text, .nowrap = true, .ellipsis = true,
                      .shadow = L.text_shadow);
            bare_text(r->folder, .font = app.font, .size = 11, .color = L.faint, .nowrap = true, .ellipsis = true,
                      .shadow = L.text_shadow);
        }
        char when[48];
        ago(when, sizeof when, r->mtime);
        bare_text(when, .font = app.display, .size = 11.5f, .color = L.faint, .nowrap = true, .shadow = L.text_shadow);
    }
}

static void drives_block(Tab *t, const Drive *d, int dn, float w, const char *no) {
    bare_column(.width = w, .gap = 10) {
        ui_section(no, "Drives");
        bare_column(.width = BARE_GROW, .padding = 6, .gap = 2, .radius = L.r_card, .color = L.card, .border = 1,
                    .border_color = L.card_border, .a11y = { .role = BARE_ROLE_LIST, .label = "Drives" }) {
            int k = 0;
            for (int i = 0; i < dn; i++) {
                if (k++)
                    bare_row(.width = BARE_GROW, .pad = { 0, 12, 0, 12 }) {
                        bare_box(.width = BARE_GROW, .height = 1, .color = L.sheet ? BARE_CLEAR : L.hairline);
                    }
                drive_meter(t, &d[i], i);
            }
            if (!dn) bare_text("Reading drives", .font = app.font, .size = 13, .color = L.faint);
        }
    }
}

static void recent_block(float w, const char *no) {
    static Recent rec[8];
    int rn = shell_recent(rec, 8);
    bare_column(.width = w, .gap = 10) {
        ui_section(no, "Recent");
        bare_column(.width = BARE_GROW, .padding = 6, .gap = 2, .radius = L.r_card, .color = L.card, .border = 1,
                    .border_color = L.card_border, .a11y = { .role = BARE_ROLE_LIST, .label = "Recent" }) {
            for (int i = 0; i < rn; i++) recent_row(&rec[i], i);
            if (rn < 0)
                bare_column(.width = BARE_GROW, .padding = 16) {
                    bare_text("Reading recent files", .font = app.font, .size = 13, .color = L.faint, .shadow = L.text_shadow);
                }
            if (!rn)
                bare_column(.width = BARE_GROW, .padding = 16, .gap = 4) {
                    bare_text("Nothing opened lately", .font = app.font, .size = 13, .weight = BARE_SEMIBOLD,
                              .color = L.muted, .shadow = L.text_shadow);
                    bare_text("Files you open show up here.", .font = app.font, .size = 12, .color = L.faint,
                              .shadow = L.text_shadow);
                }
        }
    }
}

void ui_home_recent(Tab *t, float w) { if (t->kind == LOC_HOME && ui_home_recent_on()) recent_block(w, NULL); }

/* quick access: one strip of compact tiles, or two rows when narrow */
static void quick_block(Tab *t, float w, const char *no) {
    bare_column(.width = BARE_GROW, .gap = 12, .a11y = { .role = BARE_ROLE_LIST, .label = "Quick access" }) {
        ui_section(no, "Quick access");
        int cols = w >= 6 * 128 + 5 * 10 ? 6 : 3;
        float tw = (w - 10 * (float)(cols - 1)) / (float)cols;
        for (int r = 0; r * cols < app.place_count; r++) {
            bare_row(.id = BARE_IDI("qrow", (uint32_t)r), .gap = 10) {
                for (int c = 0; c < cols && r * cols + c < app.place_count; c++)
                    quick_tile(t, &app.places[r * cols + c], r * cols + c, tw);
            }
        }
    }
}

/* ---- the page ---------------------------------------------------------------------------------------------- */

void ui_home(Tab *t) {
    if (t->uid != shown_uid || t->nav != shown_nav) {
        shown_uid = t->uid;
        shown_nav = t->nav;
        shown_at = bare_time();
    }
    static Drive d[DRIVES_MAX];
    int dn = shell_drives(d, 26);
    BareId home_id = BARE_IDI("home", t->uid * 4096u + (t->nav & 4095u));
    bare_column(.id = home_id, .width = BARE_GROW, .height = BARE_GROW,
                .scroll = BARE_SCROLL_Y, .pad = { 2, 26, 26 + 76, 26 }, .gap = 26) {
        ui_nav_reveal(NAV_PAGE + (int)ui_pane, home_id);
        float w = bare_this().rect.w - 52;
        if (w < 1) w = app.win.x - 420;     /* the first frame has no width yet. A pane can be narrow. */
        bool wide = w >= 820;

        /* the hero: the date and what needs attention, beside the storage instrument */
        if (wide) {
            bare_row(.width = BARE_GROW, .gap = 28, .align = BARE_END) {
                hero_text(d, dn);
                storage_card(d, dn, w * 0.40f < 440 ? w * 0.40f : 440);
            }
        } else {
            hero_text(d, dn);
            storage_card(d, dn, w);
        }

        /* the blocks, in the order of the profiles. Drives and Recent stand side by side when they follow each other. */
        HomeBlock order[HB_COUNT];
        ui_home_order(order);
        char no[3][4];
        int k = 0;                  /* the numbers of the three sections that have one */
        for (int i = 0; i < 3; i++) snprintf(no[i], sizeof no[i], "%02d", i + 1);
        bool recent = ui_home_recent_on();
        for (int i = 0; i < HB_COUNT; i++) {
            HomeBlock b = order[i], next = i + 1 < HB_COUNT ? order[i + 1] : HB_COUNT;
            switch (b) {
            case HB_QUICK: quick_block(t, w, no[k++]); break;
            case HB_TOOLS: ui_home_tools(t, w); break;
            case HB_CONTINUE: ui_continue_home(t, w); break;   /* the videos that the user did not finish (ui_continue.c) */
            case HB_REPOS: ui_repos_home(t, w); break;
            case HB_GAMES: ui_games_home(t, w); break;         /* nothing when there are none */
            case HB_DRIVES: case HB_RECENT:
                if (b == HB_RECENT && !recent) break;
                if (wide && recent && (next == HB_DRIVES || next == HB_RECENT)) {
                    float left = w * 0.56f, right = w - left - 22;
                    bare_row(.width = BARE_GROW, .gap = 22, .align = BARE_START) {
                        drives_block(t, d, dn, left, no[k]);
                        recent_block(right, no[k + 1]);
                    }
                    k += 2;
                    i++;
                } else if (b == HB_DRIVES) drives_block(t, d, dn, w, no[k++]);
                else recent_block(w, no[k++]);
                break;
            default: break;
            }
        }
    }
}
