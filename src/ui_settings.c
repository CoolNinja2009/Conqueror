/* ui_settings.c: the Settings panel (More > Settings..., Ctrl+comma, the sidebar's gear, or Ctrl+K). Every saved
 * preference is here, in sections down the left: Appearance, Profiles (drawn by ui_setup.c), Layout, Files, Search, Playback, Privacy and
 * Startup. Each change takes effect at once and is saved by its own owner (settings_save in main.c for the App
 * fields, history.c, watch.c, tabs.c, player.c, search_roots.c and db for the rest), so there is no Apply. The
 * View menu keeps its quick toggles for panes and hidden items; both change the same setting. The field above the sections finds a
 * setting by its words (setfind.c) and opens its page at the row. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app.h"
#include "plat/plat_window.h"
#include "picker.h"
#include "icons.h"
#include "sizes.h"
#include "db.h"
#include "nameindex.h"
#include "docsearch.h"
#include "covers.h"
#include "player.h"
#include "watch.h"
#include "ui_commands.h"
#include "ui_continue.h"
#include "ui_library.h"
#include "ui_tags.h"
#include "ui_side.h"
#include "ui_plugins.h"
#include "ui_workspace.h"
#include "ui_storage.h"
#include "ui_timeline.h"
#include "ui_persona.h"
#include "ui_repos.h"
#include "ui_seeds.h"
#include "ui_profiles.h"
#include "ui_fm.h"
#include "explorerkeep.h"
#include "portable.h"
#include "ui_theme.h"
#include "ui_settings.h"
#include "ui_about.h"
#include "setfind.h"
#include "toolfind.h"

typedef enum Section { S_APPEARANCE, S_PROFILES, S_LAYOUT, S_SIDEBAR, S_FILES, S_SEARCH, S_PLAYBACK, S_PRIVACY, S_STARTUP, S_CLEAN, S_ABOUT, S_COUNT } Section;

static const struct { const char *name; uint32_t icon; } sections[S_COUNT] = {
    { "Appearance", IC_COLOR }, { "Profiles", IC_PERSON }, { "Layout", IC_TILES }, { "Sidebar", IC_SIDEBAR },
    { "Files", IC_FOLDER }, { "Search", IC_SEARCH },
    { "Playback", IC_PLAY }, { "Privacy", IC_LOCK }, { "Startup", IC_REFRESH }, { "Clean", 0xEA99 /* Broom */ }, { "About", IC_INFO },
};

static bool open_;
static Section at;

/* The search. One pass draws all pages in a box that nobody sees, and each row adds itself (ui_settings_note). So the list always
 * has what the pages have, and a new setting needs no work. */
typedef struct FoundRow { Section page; int same; char *title, *help, *group; } FoundRow;   /* same: rows before it with its title, on its page */
static struct {
    char text[96];
    bool ready, collect, focus;
    const char *group;
    FoundRow *row;
    int n, cap, hit[60], hits, hot;
} F;
/* The row that the user chose: its page scrolls to it and shows it for a moment. */
static struct { bool on; Section page; char title[160]; int same, seen; bool told; double until; BareId focus; } G;   /* focus: its control gets the keys in the next frame, because this frame has declared it already */
static BareState body;

void ui_settings_open(void) {
    if (!open_) { F.text[0] = 0; F.ready = false; F.focus = true; G.on = false; }
    open_ = true;
    app.menu = MENU_NONE;
    app_end_edit();
}

void ui_settings_open_profiles(void) {
    ui_settings_open();
    at = S_PROFILES;
}

void ui_settings_open_sidebar(void) {
    ui_settings_open();
    at = S_SIDEBAR;
}

void ui_settings_open_about(void) {
    ui_settings_open();
    at = S_ABOUT;
}

void ui_settings_find(const char *text) {
    ui_settings_open();
    snprintf(F.text, sizeof F.text, "%s", text);
    F.hot = 0;
}

void ui_settings_close(void) { open_ = false; }

bool ui_settings_open_now(void) { return open_; }

/* ---- controls ---------------------------------------------------------------------------------------------- */

/* A page calls it in the box of each setting. True one time, when the row is the one that the search opened: give it the focus. */
bool ui_settings_note(const char *title, const char *help) {
    if (F.collect) {
        if (F.n == F.cap) {
            int cap = F.cap ? F.cap * 2 : 128;
            FoundRow *r = realloc(F.row, (size_t)cap * sizeof *r);
            if (!r) return false;
            F.row = r;
            F.cap = cap;
        }
        int same = 0;
        for (int i = 0; i < F.n; i++) same += F.row[i].page == at && !strcmp(F.row[i].title, title);
        FoundRow r = { at, same, _strdup(title), _strdup(help ? help : ""), _strdup(F.group ? F.group : "") };
        if (r.title && r.help && r.group) F.row[F.n++] = r;
        else { free(r.title); free(r.help); free(r.group); }
        return false;
    }
    if (!G.on || G.page != at || strcmp(G.title, title) || G.seen++ != G.same) return false;
    BareRect r = bare_this().rect;                                 /* of the last frame, so nothing in the first one */
    if (r.h <= 0 || body.rect.h <= 0) { bare_wake_in(0.01f); return false; }
    bool first = !G.told;
    if (first) {
        float y = r.y - body.rect.y + body.scroll.y - body.rect.h * 0.3f;
        bare_scroll_to(BARE_IDI("set_body", (uint32_t)at), -1, y > 0 ? y : 0, true);
        G.told = true;
        G.until = bare_time() + 2.5;
        bare_wake_in(0.01f);                                       /* for the focus */
    }
    double left = G.until - bare_time();
    if (left <= 0) G.on = false;
    else bare_wake_in((float)left + 0.01f);
    bare_box(.position = BARE_ABSOLUTE, .x = -8, .y = -6, .width = r.w + 16, .height = r.h + 12, .radius = L.r_control, .color = L.accent_soft,
             .border = 1, .border_color = L.accent, .passthrough = true);
    return first;
}

static void heading(const char *text) {
    F.group = text;
    bare_text(text, .font = app.display ? app.display : app.font, .size = 20, .weight = BARE_SEMIBOLD,
              .color = L.text, .shadow = L.text_shadow);
}

static void group_label(const char *text) {
    F.group = text;
    bare_row(.width = BARE_GROW, .pad = { 10, 0, 0, 0 }) {
        bare_text(text, .font = app.font, .size = 11.5f, .weight = BARE_SEMIBOLD, .color = L.faint, .nowrap = true,
                  .shadow = L.text_shadow);
    }
}

#define CARD() UI_SETTINGS_CARD()

static bool row_text(const char *title, const char *help) {
    bool found = false;
    bare_column(.width = BARE_GROW, .gap = 3, .passthrough = true) {
        found = ui_settings_note(title, help);
        bare_text(title, .font = app.font, .size = L.font, .color = L.text, .shadow = L.text_shadow);
        if (help && help[0]) bare_text(help, .font = app.font, .size = 12, .color = L.muted, .shadow = L.text_shadow);
    }
    return found;
}

/* An on/off setting: its name and what it does on the left, a switch on the right; the whole row toggles it. */
static bool toggle(BareId id, const char *title, const char *help, bool on, bool enabled) {
    bool clicked = false;
    bare_row(.id = id, .width = BARE_GROW, .pad = { 10, 12, 10, 12 }, .gap = 16, .align = BARE_CENTER,
             .radius = L.liquid ? 10.0f : 4.0f, .hover = { .color = enabled ? L.hover : BARE_CLEAR },
             .a11y = { .role = BARE_ROLE_CHECKBOX, .label = title, .help = help, .checked = on, .disabled = !enabled },
             .focusable = enabled, .opacity = enabled ? 1.0f : 0.5f, .animate = L.fast) {
        BareState s = bare_this();
        clicked = enabled && (s.clicked || (s.focused && (bare_key_pressed(BARE_KEY_SPACE) || bare_key_pressed(BARE_KEY_ENTER))));
        if (row_text(title, help) && enabled) G.focus = id;
        bare_stack(.width = 40, .height = 22, .radius = 11, .color = on ? L.accent : L.track, .border = on ? 0.0f : 1.0f,
                   .border_color = L.field_border, .passthrough = true, .animate = L.fast) {
            bare_box(.position = BARE_ABSOLUTE, .x = on ? 21.0f : 3.0f, .y = 3, .width = 16, .height = 16, .radius = 8,
                     .color = on ? L.on_accent : L.muted, .passthrough = true, .animate = L.fast);
        }
    }
    return clicked && enabled;
}

/* One of a few choices, as a row of chips; returns the one clicked, or -1. */
static int choice(const char *id, const char *title, const char *help, const char *const *names, int n, int current) {
    int picked = -1;
    bare_column(.width = BARE_GROW, .pad = { 10, 12, 12, 12 }, .gap = 10,
                .a11y = { .role = BARE_ROLE_GROUP, .label = title }) {
        if (row_text(title, help)) G.focus = BARE_IDI(id, (uint32_t)(current > 0 && current < n ? current : 0));
        bare_row(.gap = 6) {
            for (int i = 0; i < n; i++) {
                bool on = i == current;
                bare_row(.id = BARE_IDI(id, (uint32_t)i), .pad = { 6, 14, 6, 14 }, .gap = 6, .align = BARE_CENTER,
                         .radius = L.liquid ? 999.0f : 4.0f, .color = on ? L.accent_soft : BARE_CLEAR, .border = 1,
                         .border_color = on ? L.accent : L.field_border, .hover = { .color = on ? L.accent_soft : L.hover },
                         .a11y = { .role = BARE_ROLE_RADIO, .label = names[i], .checked = on, .index = i + 1, .count = n },
                         .focusable = true, .animate = L.fast) {
                    BareState s = bare_this();
                    if (s.clicked || (s.focused && (bare_key_pressed(BARE_KEY_SPACE) || bare_key_pressed(BARE_KEY_ENTER))))
                        picked = i;
                    if (on) ui_icon(IC_CHECK, 11, L.accent);
                    bare_text(names[i], .font = app.font, .size = 12.5f, .color = L.text, .nowrap = true);
                }
            }
        }
    }
    return picked;
}

static void divider(void) {
    bare_row(.width = BARE_GROW, .pad = { 0, 12, 0, 12 }) { bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline); }
}

/* A row with a button on the right. */
static bool action(BareId id, const char *title, const char *help, const char *button) {
    bool clicked = false;
    bare_row(.width = BARE_GROW, .pad = { 10, 12, 10, 12 }, .gap = 16, .align = BARE_CENTER) {
        if (row_text(title, help) && button) G.focus = id;
        if (button) clicked = ui_button(id, 0, button, true, false).clicked;
    }
    return clicked;
}

/* The same for the pages with their own file (ui_settings.h). */
void ui_settings_heading(const char *text) { heading(text); }
void ui_settings_divider(void) { divider(); }
bool ui_settings_toggle(BareId id, const char *title, const char *help, bool on, bool enabled) { return toggle(id, title, help, on, enabled); }
bool ui_settings_action(BareId id, const char *title, const char *help, const char *button) { return action(id, title, help, button); }

static void reload_all(void) {
    for (int i = 0; i < app.tab_count; i++) tab_reload(app.tabs[i], true);
    if (app.pane2) tab_reload(app.pane2, true);
}

static bool player_offer_on(void) {
    char v[8];
    return !(db_get_text("player.offer", v, sizeof v) && !strcmp(v, "off"));
}

/* ---- sections ---------------------------------------------------------------------------------------------- */

static void appearance(void) {
    heading("Appearance");
    ui_theme_page();
    CARD() {
        static const char *const themes[] = { "Follow " W_OS, "Dark", "Light" };
        int cur = app.follow_system_theme ? 0 : app.dark ? 1 : 2;
        int th = choice("set_theme", "Dark or light", look_theme() && look_theme()->mode != THEME_MODE_ANY ? "The theme in use has one mode only."
                        : !look_theme() && app.appear == APPEAR_NEXUS ? "Nexus is always dark." : NULL, themes, 3, cur);
        if (th == 0) { app.follow_system_theme = true; app.dark = shell_dark_mode(); look_update(); }
        else if (th > 0) { app.follow_system_theme = false; app.dark = th == 1; look_update(); }
        divider();
        static const char *const motions[] = { "Follow " W_OS, "Full", "Reduced" };
        int mo = choice("set_motion", "Motion",
                        app.motion == MOTION_SYSTEM
                            ? W_MOTION_FROM
                            : app.motion == MOTION_REDUCED
                                  ? "Reduced: panels, menus and indicators change at once, without movement."
                                  : "Full: panels, menus and indicators move, whatever " W_OS_OWN " setting is.",
                        motions, 3, app.motion);
        if (mo >= 0) { app.motion = mo; app.reduced_motion = app_reduced_motion(); look_update(); }
        if (plat_window_two_gpus()) {
            static const char *const cards[] = { "Power saving", "High performance" };
            static int card = -1;       /* a file has the choice: not a read in each frame */
            if (card < 0) card = app_fast_gpu();
            divider();
            int gpu = choice("set_gpu", "Graphics card",
                             "High performance draws on the faster card. Power saving draws on the integrated card, but Liquid can be less smooth. Changes the next time you start Conqueror.",
                             cards, 2, card);
            if (gpu >= 0) card = app_fast_gpu_set(gpu == 1) ? gpu : app_fast_gpu();
        }
        divider();
        static const char *const icons[] = { "Graphite", "Amber", "Teal" };
        int ic = choice("set_app_icon", "App icon",
                        "Shows in the taskbar, Alt+Tab and the sidebar, but shortcuts keep the graphite icon.",
                        icons, APP_ICON_COUNT, app.app_icon);
        if (ic >= 0) ui_cmd(UC_ICON_GRAPHITE + ic, active_tab());
        divider();
        static const char *const folder_styles[] = { "Colorful", "Classic", W_OS };
        int fs = choice("set_folder_icons", "Folder icons",
                        icons_style() == ICON_STYLE_CLASSIC
                            ? "Classic: blue folders, with the emblem pressed into the front."
                            : icons_style() == ICON_STYLE_WINDOWS
                            ? W_OS ": folders and drives have the icons that come with " W_OS "."
                            : "Colorful: each known folder has its own color, and small icons are tiles with a large emblem.",
                        folder_styles, icons_windows_count() > 0 ? 3 : 2, icons_style());
        if (fs >= 0) icons_set_style(fs);
    }
    group_label("Liquid glass");
    CARD() {
        bool liquid = L.liquid && L.part[TP_BACKDROP] == 0;
        static const char *const glass[] = { "Frosted", "Clear", "Opaque" };
        int g = choice("set_glass", "Glass",
                       !liquid ? "Only used by the Liquid style."
                       : app.opaque_glass ? "Opaque: solid surfaces, so the desktop doesn't show through and "
                                            "Conqueror doesn't read it."
                                          : NULL,
                       glass, 3, app.opaque_glass ? 2 : app.clear_glass);
        if (g >= 0) { app.clear_glass = g == 1; app.opaque_glass = g == 2; look_update(); }
        divider();
        static const char *const modes[] = { "Screenshots work", "Live" };
        int lv = choice("set_live_glass", "Background updates",
                        !liquid || app.opaque_glass
                            ? "Only the Liquid style with Frosted or Clear glass uses this."
                            : app.live_glass
                            ? "Live: what's behind shows through the moment it changes, but Conqueror is left out of "
                              "screenshots and screen sharing."
                            : "Screenshots work: Conqueror shows in screenshots and screen sharing, and what's behind "
                              "catches up every 2 seconds, or at once when a window moves.",
                        modes, 2, app.live_glass);
        if (lv >= 0 && liquid && !app.opaque_glass) app.live_glass = lv == 1;
    }
}

static void layout(void) {
    heading("Layout");
    CARD() {
        if (toggle(BARE_ID("set_prev"), "Preview pane", "A preview of the selected file on the right (Alt+P).", app.preview, true))
            { app.preview = !app.preview; if (app.preview) app.details = false; }
        divider();
        if (toggle(BARE_ID("set_length"), "Video Length column", "How long each video is, in Details.", app.show_length, true))
            app.show_length = !app.show_length;
        divider();
        if (toggle(BARE_ID("set_tags_col"), "Tags column", "The tags of each item, in Details, when items have tags.",
                   ui_tags_column_on(), true))
            ui_tags_set_column(!ui_tags_column_on());
        divider();
        if (toggle(BARE_ID("set_timeline"), "Show the Git timeline in repositories",
                   "A strip of the commits above the file list (Ctrl+Shift+G).", ui_timeline_on(), true))
            ui_timeline_set_on(!ui_timeline_on());
        divider();
        if (toggle(BARE_ID("set_storage"), "Show the storage graph",
                   "The used space over time, above the file list of folders, drives and " W_PC " (Ctrl+Shift+U).", ui_storage_on(), true))
            ui_storage_set_on(!ui_storage_on());
        divider();
        if (toggle(BARE_ID("set_git_first"), "Start with the Git timeline in repositories",
                   "The drop-down at the start of the strip changes it for one repository.", ui_storage_git_default(),
                   ui_storage_on() && ui_timeline_on()))
            ui_storage_git_default_set(!ui_storage_git_default());
        divider();
        if (toggle(BARE_ID("set_storage_past"), "Estimate the past from file dates",
                   "The storage graph also shows the time before Conqueror kept a record.", store_past_on(), ui_storage_on()))
            store_past_set(!store_past_on());
        divider();
        if (toggle(BARE_ID("set_persona"), "Show what you are in the status line",
                   "A title such as Programmer or Binge watcher, from the names of your files. Nothing leaves this computer.",
                   ui_persona_on(), true))
            ui_persona_set_on(!ui_persona_on());
        divider();
        if (toggle(BARE_ID("set_persona_rude"), "Allow rude titles",
                   "Titles such as Gooner, Pirate and Script kiddie can be the result.", ui_persona_rude(), ui_persona_on()))
            ui_persona_set_rude(!ui_persona_rude());
        divider();
        if (toggle(BARE_ID("set_type_filter"), "Typing filters the folder",
                   "A letter typed in the list filters the folder instead of selecting the first item with that name.",
                   ui_tags_typing_filters(), true))
            ui_tags_set_typing_filters(!ui_tags_typing_filters());
    }
    group_label("Home");
    CARD() {   /* the blocks of Home. The profiles give their order (ui_profiles.c) */
        if (toggle(BARE_ID("set_home_tools"), "Tools", "Buttons for the tools of your profiles.", ui_home_tools_on(), true))
            ui_home_tools_set(!ui_home_tools_on());
        divider();
        if (toggle(BARE_ID("set_home_recent"), "Recent", "The files you opened last, in any app.", ui_home_recent_on(), true))
            ui_home_recent_set(!ui_home_recent_on());
        divider();
        if (toggle(BARE_ID("set_home_continue"), "Continue watching", "The videos you didn't finish. Private playback hides them.",
                   ui_continue_on(), true))
            ui_continue_set_on(!ui_continue_on());
        divider();
        if (toggle(BARE_ID("set_home_repos"), "Repositories", "The Git repositories that you used last.", ui_repos_on(), true))
            ui_repos_set_on(!ui_repos_on());
        divider();
        if (toggle(BARE_ID("set_home_games"), "Games", "The games you played last, or your largest games.", ui_games_home_on(), true))
            ui_games_home_set(!ui_games_home_on());
    }
}

/* What the sidebar shows. A group or a tool that the user hid comes back here. */
static void sidebar(void) {
    heading("Sidebar");
    CARD() {
        if (toggle(BARE_ID("set_side"), "Show the sidebar", "Your places and tools beside the file list.", app.sidebar, true))
            app.sidebar = !app.sidebar;
        divider();
        static const char *const names[] = { "Narrow", "Medium", "Wide", "Extra wide" };
        static const int sizes[] = { SIDE_NARROW, SIDE_MEDIUM, SIDE_WIDE, SIDE_EXTRA_WIDE };
        int now = ui_side_size(), cur = -1;
        for (int i = 0; i < countof(sizes); i++) if (sizes[i] == now) cur = i;
        int pick = choice("set_side_size", "Width", cur < 0 ? "You set the width by dragging the edge." : "You can also drag the edge of the sidebar.",
                          names, countof(names), cur);
        if (pick >= 0) ui_side_size_set(sizes[pick]);
        divider();
        if (action(BARE_ID("set_side_all"), "Bring everything back", "Shows every group and tool again.", "Show all")) side_show_all();
    }
    group_label("Groups");
    bare_text("Right-click a group in the sidebar to move it or hide it.", .font = app.font, .size = 12, .color = L.muted, .shadow = L.text_shadow);
    CARD() {
        for (int p = 0; p < SIDE_TOOL_FIRST; p++) {
            const SidePartInfo *i = side_part((SidePart)p);
            if (!ui_side_can((SidePart)p)) continue;
            if (p) divider();
            if (toggle(BARE_IDI("set_side_part", (uint32_t)p), i->name, i->help, side_on((SidePart)p), true)) side_set((SidePart)p, !side_on((SidePart)p));
        }
        for (int i = 0; ui_plugins_side_label(i); i++) {
            const char *name = ui_plugins_side_label(i);
            divider();
            if (toggle(BARE_IDI("set_side_plugin", (uint32_t)i), name, "A group from a plugin.", side_label_on(name), true))
                side_label_set(name, !side_label_on(name));
        }
    }
    group_label("Tools");
    CARD() {
        bool first = true;
        for (int p = SIDE_TOOL_FIRST; p < SIDE_PARTS; p++) {
            const SidePartInfo *i = side_part((SidePart)p);
            if (!ui_side_can((SidePart)p)) continue;
            if (!first) divider();
            first = false;
            if (toggle(BARE_IDI("set_side_part", (uint32_t)p), i->name, i->help, side_on((SidePart)p), side_on(SIDE_TOOLS)))
                side_set((SidePart)p, !side_on((SidePart)p));
        }
    }
}

static void files(void) {
    heading("Files");
    CARD() {
        if (toggle(BARE_ID("set_hidden"), "Show hidden items", "Files and folders marked hidden.", app.show_hidden, true)) {
            app.show_hidden = !app.show_hidden;
            reload_all();
        }
        divider();
        if (toggle(BARE_ID("set_ext"), "Show file name extensions", "The end of a file name that tells its type, such as .txt.",
                   app.show_ext, true)) {
            app.show_ext = !app.show_ext;
            db_set_bool("file_extensions", app.show_ext);
        }
        divider();
        if (toggle(BARE_ID("set_sizes"), "Calculate folder sizes automatically",
                   "Measures folders as you browse, but never scans network, removable or cloud folders automatically.", sizes_auto(), true))
            sizes_set_auto(!sizes_auto());
        divider();
        if (toggle(BARE_ID("set_content"), "Views that match the content",
                   "Shows a folder of pictures or videos as thumbnails and a folder of songs with covers, unless you saved a view for it.",
                   views_content_on(), true))
            views_content_set(!views_content_on());
        divider();
        bool instant = ui_instant_enabled();
        if (toggle(BARE_ID("set_instant"), "Use large copies right away",
                   "Shows every file at once and copies the rest in the background, even after you close Conqueror.", instant, true))
            ui_instant_set_enabled(!instant);
        divider();
        if (toggle(BARE_ID("set_disks"), "Messages about disks", "Tells you when a disk connects or goes, when a drive is almost full, and when a disk gets worse.",
                   ui_disks_messages(), true))
            ui_disks_set_messages(!ui_disks_messages());
        divider();
        if (ui_seeds_available()) {   /* seeds (ui_seeds.c) */
            static const char *const again[] = { "Never", "After 1 day", "After 7 days", "After 30 days" };
            static const int days[] = { 0, 1, 7, 30 };
            int now = 0;
            for (int i = 0; i < 4; i++) if (days[i] == ui_seeds_again_days()) now = i;
            const int pick = choice("set_seeds_again", "Shrink seeds again", "Frees the space of a file that came back when no app uses it for this time.", again, 4, now);
            if (pick >= 0) ui_seeds_set_again_days(days[pick]);
            divider();
#ifdef _WIN32
            if (toggle(BARE_ID("set_seeds_guard"), "Protect the sources of seeds",
                       "Stops other apps from changing or deleting a file while a seed needs it.", ui_seeds_guard(), true))
                ui_seeds_set_guard(!ui_seeds_guard());
            divider();
#endif
            const int places = ui_seeds_places();
            if (places) {
                char help[120];
                snprintf(help, sizeof help, places == 1 ? "Conqueror also looks in %d folder that you chose." : "Conqueror also looks in %d folders that you chose.", places);
                if (action(BARE_ID("set_seeds_places"), "Folders with sources of seeds", help, "Clear")) ui_seeds_clear_places();
                divider();
            }
        }
        static const char *const units[] = { "1 KB = 1,000 bytes", "1 KB = 1,024 bytes" W_AS_EXPLORER };
        int u = choice("set_units", "Sizes", "Decimal reads 2 TB for a 2 TB drive" W_COUNTS,
                       units, 2, app.size_binary);
        if (u >= 0) app_size_units(u == 1);
    }
    heading("Downloads");
    CARD() ui_download_settings();
}

static void search(void) {
    heading("Search");
    CARD() {
        bool goz = tabs_use_goz();
        if (toggle(BARE_ID("set_goz"), "Use the goz whole-drive index",
                   "Folder search asks goz when it's installed, instead of walking your folders.", goz, true))
            tabs_set_goz(!goz);
        divider();
        if (nameindex_available()) {
            char help[200] = "Finds files on NTFS drives almost at once. Reading all drives takes about a minute, once.";
            NameIndexState ix = nameindex_state();
            char names[32];
            if (ix.names < 1000000) snprintf(names, sizeof names, "%lld", (long long)ix.names);
            else snprintf(names, sizeof names, "%.1f million", (double)ix.names / 1e6);
            if (ix.on && ix.reading)
                snprintf(help, sizeof help, "Reading drive %c: %s names so far. Search works as usual until this is done.", (char)ix.reading, names);
            else if (ix.on && ix.ready)
                snprintf(help, sizeof help, "%s names on %d of %d NTFS drives. Turning this off deletes the index.", names, ix.ready, ix.drives);
            bool all = search_drives_on();
            if (toggle(BARE_ID("set_drives"), "Index the names on all drives", help, all, true)) search_drives_set(!all);
            divider();
        }
        bool paused = search_index_paused();
        if (toggle(BARE_ID("set_index"), "Keep the local search index up to date",
                   "Indexes the folders in your global search, and pauses when this is off.", !paused, true))
            search_index_pause(!paused);
        divider();
        bool can = docsearch_available(), docs = tabs_search_documents(), keep = tabs_keep_document_text();
        if (toggle(BARE_ID("set_docs"), "Search inside documents",
                   can ? "Contents also finds text in PDF, Office and OpenDocument files."
                       : "This version of Conqueror can't read documents.", docs, can))
            tabs_set_search_documents(!docs);
        divider();
        if (toggle(BARE_ID("set_doc_text"), "Keep document text for faster searches",
                   "Keeps up to 256 MB of text from your documents on this PC. Turning this off deletes it.", keep, docs))
            tabs_set_keep_document_text(!keep);
    }
}

/* A look at the folders of PATH in each frame would cost too much. */
static bool has_ytdlp(void) {
    static bool has;
    static double looked = -10;
    if (bare_time() - looked > 3) {
        wchar_t exe[1024];
        has = tool_find(L"yt-dlp", L"CONQUEROR_YTDLP", exe, 1024);
        looked = bare_time();
    }
    return has;
}

static void playback(void) {
    heading("Playback");
    CARD() {
        static const char *const players[] = { "mpv", "VLC" };
        int p = !player_has_vlc() ? -1 : choice("set_player", "Play videos and music in", "Uses the other player when this one is missing.",
                       players, 2, player_preferred() == PLAYER_VLC);
        if (p >= 0) player_set_preferred(p ? PLAYER_VLC : PLAYER_MPV);
        if (player_has_vlc()) divider();
        bool offer = player_offer_on();
        if (toggle(BARE_ID("set_offer"), "Offer to install a player",
                   "When no player is found, offer " W_PLAYERS " in one click.", offer, true))
            db_set_text("player.offer", offer ? "off" : "on");
        divider();
        bool covers = covers_enabled();
        if (toggle(BARE_ID("set_covers"), "Find cover art and lyrics online",
                   "The player sends the artist and title of a song with no cover to iTunes, Deezer and MusicBrainz. For lyrics, it sends the artist, album, title and length of each song to LRCLIB.", covers, true))
            covers_set_enabled(!covers);
        divider();
        if (toggle(BARE_ID("set_youtube"), "Find covers, names and lyrics on YouTube",
                   "For a song that these databases don't have, the player sends its artist and title, or the video ID in its file name, to YouTube.",
                   covers_youtube_enabled(), covers))
            covers_set_youtube(!covers_youtube_enabled());
        if (covers_youtube_enabled() && !has_ytdlp()) {
            divider();
            if (action(BARE_ID("get_ytdlp"), "YouTube needs yt-dlp", "This free app reads the pages of YouTube. It isn't on this PC yet.", "Install yt-dlp"))
                ui_download_install_ytdlp();
        }
        if (player_sound_connected()) {
            divider();
            if (action(BARE_ID("sound_off"), "AcoustID is connected",
                       "For a song that these databases don't find by name, the player sends a fingerprint of its sound to AcoustID.", "Disconnect"))
                player_sound_disconnect();
        }
        divider();
        if (toggle(BARE_ID("set_games_online"), "Find game covers online",
                   "Games sends the names of your games to the Steam store to get covers and details.", ui_games_online_on(), true))
            ui_games_online_set(!ui_games_online_on());
    }
}

/* ---- Clean (ui_clean.c) ---- */

static void clean_page(void) {
    heading("Clean");
    CARD() {   /* ui_clean.c, docs/notes/m16-cleaner-wording.md */
        static const char *const levels[] = { "Surface", "Mid-level", "Deep", "Extreme", "All" };
        int cur = (int)db_get_int("clean.level", 0);   /* CLEAN_LEVEL_FIRST */
        if (cur < 0 || cur > 4) cur = 0;
        int pick = choice("set_clean_level", "Level",
                          "Surface shows caches, Deep adds build output, and Extreme adds virtual environments.",
                          levels, 5, cur);
        if (pick >= 0) ui_clean_level(pick);
        divider();
        bool home = db_get_bool("clean.home_button", true);
        if (toggle(BARE_ID("set_clean_home"), "Find space on full drives",
                   "Home shows a Find space button on a drive that is 85% full or more.", home, true))
            db_set_bool("clean.home_button", !home);
#ifdef _WIN32
        divider();
        static const char *const what[] = { "Nothing", "Safe items", "All that apps make again" };
        int del = choice("set_clean_delete", "Delete permanently",
                         "It gives the space back at once, but you can't undo it. Other items go to the " W_BIN ". The weekly clean always uses the " W_BIN ".",
                         what, 3, (int)db_get_int("clean.delete", 1));
        if (del >= 0) db_set_int("clean.delete", del);
#endif
        divider();
        if (action(BARE_ID("set_clean_open"), "Clean", "Find caches, build output and old files that you can move to the " W_BIN ".",
                   "Open")) {
            open_ = false;   /* the screen shows in the tab, under no sheet */
            ui_cmd(UC_CLEAN, active_tab());
        }
        divider();
        int64_t tb = db_get_int("clean.total_bytes", 0), tc = db_get_int("clean.total_cleans", 0);
        char help[200], sz[32];
        fmt_size(sz, sizeof sz, (uint64_t)(tb > 0 ? tb : 0));
        if (tc > 0) snprintf(help, sizeof help, "%lld %s, %s cleaned.", (long long)tc, tc == 1 ? "cleanup" : "cleanups", sz);
        else snprintf(help, sizeof help, "No cleanups yet.");
        if (action(BARE_ID("set_clean_hist"), "Cleanup history", help, "Clear") ) {
            db_unset("clean.history");
            db_unset("clean.total_bytes");
            db_unset("clean.total_items");
            db_unset("clean.total_cleans");
            app_toast("Cleanup history cleared.");
        }
    }
}

static void privacy(void) {
    heading("Privacy");
    CARD() {
        bool priv = watch_private();
        if (toggle(BARE_ID("set_private"), "Private playback",
                   "New videos don't remember where you stopped or that you watched them.", priv, true))
            watch_set_private(!priv);
        divider();
        if (toggle(BARE_ID("set_cmds"), "Remember commands I run",
                   "Commands typed in the address bar come back as suggestions.", history_keeps_commands(), true))
            history_keep_commands(!history_keeps_commands());
        divider();
        if (action(BARE_ID("set_clear_hist"), "Clear history",
                   "Recent locations, searches, closed tabs, commands, playback, thumbnails and document text.", "Clear\xE2\x80\xA6")) {
            open_ = false;
            ui_history_open();
        }
    }
}

/* One switch for the Open and Save dialogs, here and in other apps (docs/notes/file-dialogs.md). The rest is for a few users, so
 * a button shows it. The search of Settings finds it too, and then it is open. */
static void dialogs(void) {
    static bool more;
    static const char *const keep = "Keep the " W_OS " dialogs in an app", *const own = "Use the Conqueror picker inside Conqueror";
    heading("Open and save files");
    CARD() {
        bool on = ui_dialogs_on();
        const char *help = "In your browser, your other apps and Conqueror.";
        bool can = true;
#ifdef _WIN32
        UiFmState ds = ui_dialogs_state();
        if (portable_env()) help = "Only in Conqueror, because portable mode writes " W_NOTHING_REG ".";
        else if (!ui_dialogs_possible() && ds == UI_FM_OFF) { can = false; help = "A part of Conqueror is missing. Install Conqueror again."; }
        else if (ds == UI_FM_RESET) help = "Another app changed this setting. Turn it on again.";
#else
        help = "Only for what Conqueror itself asks for.";
#endif
        if (toggle(BARE_ID("set_dialogs"), "Use Conqueror to open and save files", help, on, can && !picker_active())) ui_dialogs_use(!on);
#ifdef _WIN32
        if (portable_env() || !can) continue;
        if (G.on && (!strcmp(G.title, keep) || !strcmp(G.title, own))) more = true;
        divider();
        if (action(BARE_ID("set_dlg_more"), "More options", "For one app that must keep the " W_OS " dialogs.", more ? "Hide" : "Show")) more = !more;
        if (!more && !F.collect) continue;
        if (ds != UI_FM_OFF) {
            const wchar_t *exe[32];
            bool failed[32];
            int n = ui_dialogs_apps(exe, failed, 32), drop = -1;
            for (int i = 0; i < n; i++) {
                char *name = u8_dup_w(path_leaf(exe[i]));
                divider();
                bare_row(.width = BARE_GROW, .pad = { 10, 12, 10, 12 }, .gap = 16, .align = BARE_CENTER) {
                    row_text(name ? name : "", failed[i] ? "Uses the " W_OS " dialogs, because the Conqueror dialog failed twice in it."
                                                         : "Uses the " W_OS " dialogs.");
                    if (ui_button_named(BARE_IDI("set_dlg_app", (uint32_t)i), 0, "Remove", name, true, false).clicked) drop = i;
                }
                free(name);
            }
            if (drop >= 0) ui_dialogs_exclude(exe[drop], false);
            divider();
            if (action(BARE_ID("set_dlg_add"), keep, "Apps that run as administrator always keep them.", "Choose")) {
                static const PlatFileType types[] = { { L"Programs", L"*.exe" } };
                wchar_t path[ADDR_MAX];
                if (picker_one(NULL, false, L"Choose the app", types, 1, path, ADDR_MAX)) ui_dialogs_exclude(path, true);
            }
        }
        divider();
        bool own_picker = picker_enabled();
        if (toggle(BARE_ID("set_picker"), own, "Only for what Conqueror itself asks for, such as cover art or a folder to pin.", own_picker, !picker_active()))
            db_set_bool("dialogs.conqueror", !own_picker);
#endif
    }
}

static void startup(void) {
    dialogs();
    heading("Startup");
    CARD() {
        if (toggle(BARE_ID("set_restore"), "Restore previous session",
                   "Reopen last time's tabs when Conqueror starts.", app.restore_session, true))
            app.restore_session = !app.restore_session;
#ifdef _WIN32
        divider();
        if (toggle(BARE_ID("set_fast"), "Keep Conqueror ready in the background",
                   portable_on() ? "Not available in portable mode." : "New windows open almost at once. Uses about 60 MB of memory.",
                   app_fast_start(), !portable_on()))
            app_fast_start_set(!app_fast_start());
#endif
        divider();
        if (toggle(BARE_ID("set_split"), "Start with two panes", "Shows two folders side by side when Conqueror starts.", ui_start_split(), true))
            ui_start_split_set(!ui_start_split());
    }
    heading("Portable mode");
    CARD() {   /* portable.c, docs/plans/m14-workspaces.md, section 4 */
        bool now = portable_on(), next = portable_next_start();
        char help[700], data[ADDR_MAX * 3];
        u8_from_w(data, sizeof data, portable_data_dir(), -1);
        if (now != next)
            snprintf(help, sizeof help, "%s", next ? "Portable mode starts the next time you open Conqueror."
                                                   : "Portable mode stops the next time you open Conqueror.");
        else if (now)
            snprintf(help, sizeof help, "Your data is in %s, and Conqueror writes %s.", data, W_NOTHING);
        else
            snprintf(help, sizeof help, "Keeps your data next to the app, for a USB drive, and writes "
                                        "%s.", W_NOTHING);
        if (toggle(BARE_ID("set_portable"), "Keep your data next to the app", help, next, true)) {
            const char *arg[1] = { next ? "off" : "on" };
            ui_cmd_run(UC_PORTABLE, active_tab(), arg, 1, NULL, 0);
        }
    }
    heading("Workspaces and plugins");
    CARD() {   /* ui_workspace.c, ui_plugins.c */
        if (action(BARE_ID("set_workspaces"), "Workspaces", "Saved sets of tabs, the split view and the panes.", "Show"))
            ui_cmd(UC_WS_SHOW, active_tab());
        divider();
        if (action(BARE_ID("set_plugins"), "Plugins", "Commands, columns, previewers and sidebar sections that plugins add.",
                   "Show"))
            ui_cmd(UC_PLUGIN_SHOW, active_tab());
    }
    heading("Default file manager");
    CARD() {   /* ui_fm.c, docs/plans/m14-default-fm.md */
        bool fm_ok = !portable_env();   /* portable mode writes nothing to the registry */
        if (!fm_ok) {
            bare_row(.width = BARE_GROW, .pad = { 10, 12, 10, 12 }) {
                row_text("Not available in portable mode",
                         "Portable mode writes " W_NOTHING_REG ", so folders from other apps can't open here.");
            }
            divider();
        }
        UiFmState st = ui_fm_state(false);
        if (toggle(BARE_ID("set_fm"), "Open folders in Conqueror",
                   st == UI_FM_RESET ? W_OS " reset this setting, so turn it on again to open folders here, not in " W_FM "."
                                     : W_FM_HELP,
                   st == UI_FM_ON, fm_ok))
            ui_cmd(st == UI_FM_ON ? UC_FM_OFF : UC_FM_ON, active_tab());
#ifdef _WIN32
        divider();
        UiFmState all = ui_fm_state(true);
        if (toggle(BARE_ID("set_fm_all"), "For every user of this PC",
                   "The same for all accounts, and " W_OS " asks for an administrator.", all == UI_FM_ON, fm_ok)) {
            const char *arg[1] = { "all" };
            ui_cmd_run(all == UI_FM_ON ? UC_FM_OFF : UC_FM_ON, active_tab(), arg, 1, NULL, 0);
        }
        divider();
        if (toggle(BARE_ID("set_fm_watch"), "Catch File Explorer windows",
                   "Moves Win+E and File Explorer folder windows here. The memory they use comes back when they close.",
                   ui_fm_option(0), fm_ok))
            ui_fm_set_option(0, !ui_fm_option(0));
        divider();
        if (toggle(BARE_ID("set_fm_tray"), "Show in the notification area",
                   "An icon that opens a new window, and stays when all windows are closed.", ui_fm_option(1), fm_ok))
            ui_fm_set_option(1, !ui_fm_option(1));
        divider();
        if (toggle(BARE_ID("set_fm_jump"), "Folder jump in Open and Save dialogs",
                   "Ctrl+G in an Open or Save dialog of another app goes to the folder you had open here last.", ui_fm_option(2), fm_ok))
            ui_fm_set_option(2, !ui_fm_option(2));
#endif
    }
#ifdef _WIN32
    if (portable_env()) return;
    heading("File Explorer");
    CARD() {   /* docs/plans/m26-explorer-relief.md */
        static const char *const modes[] = { "Off", "Ask me first", "Automatic" };
        static const char *const drives[] = { "Let Windows decide", "Show a notification", "Open it in Conqueror" };
        char uses[200], names[4][16];
        const char *limits[4];
        int mb = ui_fm_explorer_mb(), limit = 0;
        if (mb) snprintf(uses, sizeof uses, "The taskbar and the desktop use %d MB now. Automatic restarts them while the PC is locked or the display is off.", mb);
        else snprintf(uses, sizeof uses, "Automatic restarts the taskbar and the desktop while the PC is locked or the display is off.");
        int pick = choice("set_xk", "Restart it when it uses too much memory", uses, modes, 3, ui_fm_keep());
        if (pick >= 0) ui_fm_set_keep(pick);
        divider();
        if (ui_fm_keep()) {
            for (int i = 0; i < 4; i++) {
                snprintf(names[i], sizeof names[i], "%d MB", keep_limit(i));
                limits[i] = names[i];
                if (keep_limit(i) == ui_fm_keep_limit()) limit = i;
            }
            pick = choice("set_xl", "Memory limit", "Conqueror looks each 10 minutes.", limits, 4, limit);
            if (pick >= 0) ui_fm_set_keep_limit(keep_limit(pick));
            divider();
        }
        bare_row(.width = BARE_GROW, .pad = { 10, 12, 10, 12 }, .gap = 12, .align = BARE_CENTER) {
            row_text("Restart now", "The taskbar is away for a moment. A few old programs don't show their icon next to the clock again.");
            if (ui_button(BARE_ID("set_xr"), IC_REFRESH, "Restart", !ui_fm_explorer_restarts(), false).clicked) ui_cmd(UC_FM_RESTART, active_tab());
        }
        divider();
        pick = choice("set_xd", "When you connect a drive",
                      "The last two turn off AutoPlay of Windows, also for phones, cameras and discs.", drives, 3, ui_fm_drives());
        if (pick >= 0) ui_fm_set_drives(pick);
    }
#endif
}

/* ---- the search -------------------------------------------------------------------------------------------- */

static void draw_page(Section page) {
    switch (page) {
    case S_APPEARANCE: appearance(); break;
    case S_PROFILES: ui_profiles_page(); break;
    case S_LAYOUT: layout(); break;
    case S_SIDEBAR: sidebar(); break;
    case S_FILES: files(); break;
    case S_SEARCH: search(); break;
    case S_PLAYBACK: playback(); break;
    case S_PRIVACY: privacy(); break;
    case S_CLEAN: clean_page(); break;
    case S_ABOUT: ui_about_page(); break;
    default: startup(); break;
    }
}

static void collect(void) {
    for (int i = 0; i < F.n; i++) { free(F.row[i].title); free(F.row[i].help); free(F.row[i].group); }
    F.n = 0;
    F.collect = true;
    Section keep = at;
    for (int i = 0; i < S_COUNT; i++) {
        at = (Section)i;
        F.group = NULL;
        bare_column(.id = BARE_IDI("set_collect", (uint32_t)i), .position = BARE_ABSOLUTE, .width = 1, .height = 1, .clip = true, .opacity = BARE_ZERO,
                    .passthrough = true) draw_page(at);
    }
    at = keep;
    F.collect = false;
    F.ready = true;
}

static void find(void) {
    int score[countof(F.hit)];
    F.hits = 0;
    for (int i = 0; i < F.n; i++) {
        const FoundRow *r = &F.row[i];
        int v = setfind_score(F.text, r->title, r->help, r->group, sections[r->page].name), k = F.hits;
        if (!v || (k == countof(F.hit) && score[k - 1] >= v)) continue;
        if (k == countof(F.hit)) k--; else F.hits++;
        for (; k && score[k - 1] < v; k--) { score[k] = score[k - 1]; F.hit[k] = F.hit[k - 1]; }
        score[k] = v;
        F.hit[k] = i;
    }
    if (F.hot >= F.hits) F.hot = F.hits ? F.hits - 1 : 0;
}

static bool searching(void) { return F.text[strspn(F.text, " ")] != 0; }

static void show_found(const FoundRow *r) {
    at = r->page;
    G.on = true;
    G.page = r->page;
    G.same = r->same;
    G.told = false;
    snprintf(G.title, sizeof G.title, "%s", r->title);
    F.text[0] = 0;
    bare_focus(0);
    bare_wake_in(0.01f);
}

static void results(bool enter) {
    const FoundRow *go = enter && F.hits ? &F.row[F.hit[F.hot]] : NULL;
    heading("Search results");
    if (!F.hits) bare_text("Nothing matches. Try another word.", .font = app.font, .size = L.font, .color = L.muted, .shadow = L.text_shadow);
    bare_column(.width = BARE_GROW, .gap = 2, .a11y = { .role = BARE_ROLE_LIST, .label = "Search results" })
    for (int i = 0; i < F.hits; i++) {
        const FoundRow *r = &F.row[F.hit[i]];
        bool hot = i == F.hot;
        char place[200];
        if (r->group[0] && strcmp(r->group, sections[r->page].name)) snprintf(place, sizeof place, "%s \xE2\x80\xBA %s", sections[r->page].name, r->group);
        else snprintf(place, sizeof place, "%s", sections[r->page].name);
        bare_row(.id = BARE_IDI("set_found", (uint32_t)i), .width = BARE_GROW, .height = 52, .pad = { 0, 12, 0, 12 }, .gap = 12, .align = BARE_CENTER,
                 .radius = L.r_control, .color = hot ? L.accent_soft : BARE_CLEAR, .hover = { .color = hot ? L.accent_soft : L.hover },
                 .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = r->title, .value = place, .help = r->help, .selected = hot, .index = i + 1, .count = F.hits },
                 .animate = L.fast) {
            if (bare_this().clicked) go = r;
            ui_icon(sections[r->page].icon, 14, hot ? L.accent : L.muted);
            bare_column(.width = BARE_GROW, .gap = 2, .passthrough = true) {
                bare_text(r->title, .font = app.font, .size = L.font, .color = L.text, .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
                if (r->help[0]) bare_text(r->help, .font = app.font, .size = 12, .color = L.muted, .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
            }
            bare_text(place, .font = app.font, .size = 12, .color = L.muted, .nowrap = true, .shadow = L.text_shadow);
        }
    }
    if (go) show_found(go);
}

/* ---- the panel ---------------------------------------------------------------------------------------------- */

/* True when Enter was pressed in the search field. */
static bool nav(void) {
    bool enter = false;
    bare_column(.width = 190, .height = BARE_GROW, .gap = 2, .pad = { 4, 10, 4, 0 },
                .a11y = { .role = BARE_ROLE_TAB_LIST, .label = "Settings sections" }) {
        bare_row(.gap = 10, .align = BARE_CENTER, .pad = { 0, 8, 12, 8 }) {
            ui_icon(IC_SETTINGS, 18, L.accent);
            bare_text("Settings", .font = app.font, .size = 17, .weight = BARE_SEMIBOLD, .color = L.text,
                      .shadow = L.text_shadow);
        }
        bare_row(.width = BARE_GROW, .height = 34, .gap = 8, .pad = { 0, 10, 0, 10 }, .align = BARE_CENTER, .radius = L.r_control, .color = L.field,
                 .border = 1, .border_color = bare_focused() == BARE_ID("set_find") ? L.accent : L.field_border) {
            BareBox plain = { .color = { 0, 0, 0, 0 }, .border = 0 };
            BareTextStyle ts = { .font = app.font, .size = L.font, .color = L.text };
            ui_icon(IC_SEARCH, 13, L.muted);
            if (F.focus) { F.focus = false; bare_focus(BARE_ID("set_find")); }
            BareState f = bare_input(F.text, sizeof F.text, .id = BARE_ID("set_find"), .style = &plain, .text_style = &ts, .width = BARE_GROW,
                                     .caret = L.accent, .placeholder = "Find a setting", .label = "Find a setting");
            if (f.changed) F.hot = 0;
            enter = f.submitted;
        }
        bare_box(.height = 6);
        for (int i = 0; i < S_COUNT; i++) {
            bool on = at == (Section)i && !searching();
            bare_row(.id = BARE_IDI("set_sec", (uint32_t)i), .width = BARE_GROW, .height = 34, .pad = { 0, 10, 0, 10 },
                     .gap = 10, .align = BARE_CENTER, .radius = L.liquid ? 10.0f : 4.0f,
                     .color = on ? L.sel : BARE_CLEAR, .hover = { .color = on ? L.sel_hover : L.hover },
                     .a11y = { .role = BARE_ROLE_TAB, .label = sections[i].name, .selected = on, .index = i + 1,
                               .count = S_COUNT },
                     .focusable = true, .animate = L.fast) {
                BareState s = bare_this();
                if (s.clicked || (s.focused && bare_key_pressed(BARE_KEY_ENTER))) { at = (Section)i; F.text[0] = 0; G.on = false; }
                if (on) bare_box(.position = BARE_ABSOLUTE, .x = 0, .y = 9, .width = 3, .height = 16, .radius = 2,
                                 .color = L.accent, .passthrough = true);
                ui_icon(sections[i].icon, 14, on ? L.accent : L.muted);
                bare_text(sections[i].name, .font = app.font, .size = L.font, .color = L.text, .nowrap = true);
            }
        }
    }
    return enter;
}

void ui_settings_sheet(void) {
    static bool profiles_shown;
    bool profiles = open_ && at == S_PROFILES;
    if (profiles && !profiles_shown) ui_profiles_page_reset();
    profiles_shown = profiles;
    if (G.focus) { bare_focus(G.focus); G.focus = 0; }
    static bool esc_was;                                           /* a text field takes the press of Esc, but not the state of the key */
    bool esc = bare_key_down(BARE_KEY_ESCAPE), esc_hit = esc && !esc_was;
    esc_was = esc;
    if (!open_) return;
    if (esc_hit && !ui_workspace_sheet_open() && !ui_plugins_sheet_open()) {    /* Esc closes the sheet above first */
        if (!F.text[0]) { open_ = false; return; }
        F.text[0] = 0;                                             /* the first Esc ends the search */
        F.focus = true;
    }
    if (bare_key_down(BARE_KEY_CTRL) && bare_key_pressed(BARE_KEY_F)) {
        bare_focus(BARE_ID("set_find"));
        bare_edit(BARE_ID("set_find"), BARE_EDIT_SELECT_ALL);
    }
    if (searching() && F.hits && bare_focused() == BARE_ID("set_find")) {
        int step = bare_key_pressed(BARE_KEY_DOWN) ? 1 : bare_key_pressed(BARE_KEY_UP) ? F.hits - 1 : 0;
        if (step) {
            F.hot = (F.hot + step) % F.hits;
            float y = 40 + F.hot * 54.0f - body.rect.h * 0.5f;
            bare_scroll_to(BARE_ID("set_results"), -1, y > 0 ? y : 0, true);
        }
    }
    if (!searching() && bare_key_down(BARE_KEY_CTRL) && bare_key_pressed(BARE_KEY_TAB))
        at = (Section)((at + (bare_key_down(BARE_KEY_SHIFT) ? S_COUNT - 1 : 1)) % S_COUNT);
    float w = app.win.x - 80 < 860 ? app.win.x - 80 : 860, h = app.win.y - 80 < 600 ? app.win.y - 80 : 600;
    bare_stack(.id = BARE_ID("set_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
               .a11y = { .role = BARE_ROLE_DIALOG, .label = "Settings" },
               .align = BARE_CENTER, .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110)) {
        bare_row(.id = BARE_ID("set_sheet"), .width = w, .height = h, .padding = 14, .gap = 6,
                 .radius = L.liquid ? 26.0f : 8.0f, .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },
                 .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar, .border = 1, .border_color = L.edge,
                 .shadow = L.float_shadow, .animate = L.ui) {
            bool enter = nav(), search_now = searching();
            if (search_now) { if (!F.ready) collect(); find(); }
            G.seen = 0;
            bare_box(.width = 1, .height = BARE_GROW, .color = L.hairline);
            bare_column(.width = BARE_GROW, .height = BARE_GROW, .gap = 0) {
                bare_row(.width = BARE_GROW, .justify = BARE_END) {
                    if (ui_icon_button(BARE_ID("set_close"), IC_CLOSE, true, "Close (Esc)").clicked) open_ = false;
                }
                bare_column(.id = search_now ? BARE_ID("set_results") : BARE_IDI("set_body", (uint32_t)at), .width = BARE_GROW, .height = BARE_GROW,
                            .scroll = BARE_SCROLL_Y, .pad = { 0, 18, 18, 14 }, .gap = 10) {
                    body = bare_this();
                    if (search_now) results(enter); else draw_page(at);
                }
            }
        }
    }
}
