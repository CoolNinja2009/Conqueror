/* ui_profiles.c: the profiles in the app (see ui_profiles.h). The table and its rules are in profiles.c. */
#include "ui_profiles.h"

#include "db.h"
#include "sizes.h"
#include "ui_commands.h"
#include "ui_continue.h"
#include "ui_net.h"
#include "ui_repos.h"
#include "ui_side.h"
#include "ui_tags.h"
#include "ui_term.h"
#include "ui_storage.h"
#include "ui_timeline.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct {
    ProfileSet chosen;
    ProfileMark marks[PS_COUNT];
    bool waiting;                   /* the panel has no answer yet, and this run can show it */
} P;

ProfileSet ui_profiles_chosen(void) { return P.chosen; }

/* ---- the real settings ---------------------------------------------------------------------------- */

static bool nexus_pane(void) { return look_part(TP_PREVIEW) == 1; }     /* Inspect has a switch of its own */

static bool column(int c) { return !(app.col_hidden & (1u << c)); }
static void column_set(int c, bool on) { if (column(c) != on) ui_files_column_toggle(c); }

bool ui_home_recent_on(void) { return db_has("home.recent") ? db_get_bool("home.recent", true) : L.liquid; }
void ui_home_recent_set(bool on) { db_set_bool("home.recent", on); }
bool ui_home_tools_on(void) { return db_get_bool("home.tools", false); }
void ui_home_tools_set(bool on) { db_set_bool("home.tools", on); }
bool ui_start_split(void) { return db_get_bool("startup.split", false); }
void ui_start_split_set(bool on) { db_set_bool("startup.split", on); }

int ui_profile_side(ProfileSetting s) {
    static const uint8_t part[] = { SIDE_RECENT, SIDE_NETWORK, SIDE_CLEAN, SIDE_DOWNLOADS, SIDE_GAMES, SIDE_CODER, SIDE_VEDIT, SIDE_TERM,
                                    SIDE_STORAGE, SIDE_DISKMAP, SIDE_DUPES, SIDE_RULES, SIDE_SEEDS, SIDE_DISKS };
    if (s == PS_LIBRARY) return SIDE_LIBRARY;
    return s >= PS_SIDE_RECENT && s <= PS_SIDE_DISKS ? part[s - PS_SIDE_RECENT] : -1;
}

static int value(ProfileSetting s) {
    int side = ui_profile_side(s);
    if (side >= 0) return side_on((SidePart)side);
    switch (s) {
    case PS_SIDE_SIZE: return ui_side_size();
    case PS_CONTINUE: return ui_continue_on();
    case PS_REPOS: return ui_repos_on();
    case PS_GAMES: return ui_games_home_on();
    case PS_TOOLS: return ui_home_tools_on();
    case PS_RECENT: return !db_has("home.recent") ? RECENT_BY_LOOK : db_get_bool("home.recent", true) ? RECENT_ON : RECENT_OFF;
    case PS_TIMELINE: return ui_timeline_on();
    case PS_GITFIRST: return ui_storage_git_default();
    case PS_STORAGE: return ui_storage_on();
    case PS_PANE:
        if (app.details) return PANE_DETAILS;
        return (nexus_pane() ? db_get_bool("preview_pane", false) : app.preview) ? PANE_PREVIEW : PANE_NONE;
    case PS_SPLIT: return ui_start_split();
    case PS_TERM_FOLLOW: return db_get_bool("terminal.follow", false);
    case PS_CONTENT: return views_content_on();
    case PS_ICONS: return app.icon_size;
    case PS_LENGTH: return app.show_length;
    case PS_RATING: return column(COL_RATING);
    case PS_DIMS: return column(COL_DIMS);
    case PS_TAKEN: return column(COL_TAKEN);
    case PS_HIDDEN: return app.show_hidden;
    case PS_EXT: return app.show_ext;
    case PS_SIZES: return sizes_auto();
    case PS_DOCS: return tabs_search_documents();
    case PS_TAGS: return ui_tags_column_on();
    case PS_INSTANT: return ui_instant_enabled();
    default: return 0;
    }
}

static void set_value(ProfileSetting s, int v) {
    bool on = v != 0;
    int side = ui_profile_side(s);
    if (side >= 0) { side_set((SidePart)side, on); return; }
    switch (s) {
    case PS_SIDE_SIZE: ui_side_size_set(v); break;
    case PS_CONTINUE: ui_continue_set_on(on); break;
    case PS_REPOS: ui_repos_set_on(on); break;
    case PS_GAMES: ui_games_home_set(on); break;
    case PS_TOOLS: ui_home_tools_set(on); break;
    case PS_RECENT:
        if (v == RECENT_BY_LOOK) db_unset("home.recent");
        else ui_home_recent_set(v == RECENT_ON);
        break;
    case PS_TIMELINE: ui_timeline_set_on(on); break;
    case PS_GITFIRST: ui_storage_git_default_set(on); break;
    case PS_STORAGE: ui_storage_set_on(on); break;
    case PS_PANE:   /* settings_save (main.c) writes the same values; a forced look saves nothing by itself */
        app.details = v == PANE_DETAILS;
        if (!nexus_pane()) app.preview = v == PANE_PREVIEW;
        else if (app.details) app.preview = false;
        db_set_bool("preview_pane", v == PANE_PREVIEW);
        db_set_bool("details_pane", app.details);
        break;
    case PS_SPLIT:
        ui_start_split_set(on);
        if (app.split != on) app_split(on);     /* and now */
        break;
    case PS_TERM_FOLLOW: ui_term_set_follow(on); break;
    case PS_CONTENT: views_content_set(on); break;
    case PS_ICONS:
        app.icon_size = v < ICONS_MEDIUM ? ICONS_MEDIUM : v > ICONS_EXTRA_LARGE ? ICONS_EXTRA_LARGE : v;
        db_set_int("icon_size", app.icon_size);
        break;
    case PS_LENGTH: app.show_length = on; db_set_bool("columns.show_length", on); break;
    case PS_RATING: column_set(COL_RATING, on); break;
    case PS_DIMS: column_set(COL_DIMS, on); break;
    case PS_TAKEN: column_set(COL_TAKEN, on); break;
    case PS_HIDDEN:
        app.show_hidden = on;
        db_set_bool("hidden_items", on);
        for (int i = 0; i < app.tab_count; i++) tab_reload(app.tabs[i], true);
        if (app.pane2) tab_reload(app.pane2, true);
        break;
    case PS_EXT: app.show_ext = on; db_set_bool("file_extensions", on); break;
    case PS_SIZES: sizes_set_auto(on); break;
    case PS_DOCS: tabs_set_search_documents(on); break;
    case PS_TAGS: ui_tags_set_column(on); break;
    case PS_INSTANT: ui_instant_set_enabled(on); break;
    default: break;
    }
}

static void values(int now[PS_COUNT]) {
    for (int s = 0; s < PS_COUNT; s++) now[s] = value((ProfileSetting)s);
}

/* ---- the apply ------------------------------------------------------------------------------------- */

#define MARKS_MAX 4096                  /* the text of all marks */

static void save(void) {
    char ids[160], text[MARKS_MAX];
    profile_set_write(P.chosen, ids, sizeof ids);
    profile_marks_write(P.marks, text, sizeof text);
    if (P.chosen) { db_set_text("profiles.chosen", ids); db_set_text("profiles.applied", text); }
    else { db_unset("profiles.chosen"); db_unset("profiles.applied"); }
}

void ui_profiles_plan(ProfileSet set, bool force, ProfilePlan *plan) {
    int now[PS_COUNT];
    values(now);
    profile_plan(set, now, P.marks, force, plan);
}

typedef struct Before { ProfileSet chosen; ProfileMark marks[PS_COUNT]; ProfilePlan plan; } Before;

static void undo(void *ctx) {
    Before *b = ctx;
    for (int s = 0; s < PS_COUNT; s++)      /* a value that the user changed after the apply stays */
        if (b->plan.step[s] == PSTEP_CHANGE && value((ProfileSetting)s) == b->plan.to[s]) set_value((ProfileSetting)s, b->plan.from[s]);
    P.chosen = b->chosen;
    memcpy(P.marks, b->marks, sizeof P.marks);
    save();
    free(b);
    app_toast("The settings from before are back.");
    app_wake();
}

/* "Programmer, Gamer and Power user" */
void ui_profile_names(ProfileSet set, char *out, size_t cap) {
    int n = 0, k = 0;
    size_t len = 0;
    out[0] = 0;
    for (int p = 0; p < PF_COUNT; p++) n += (set & PF_BIT(p)) != 0;
    for (int p = 0; p < PF_COUNT && len < cap; p++)
        if (set & PF_BIT(p)) {
            int w = snprintf(out + len, cap - len, "%s%s", !k ? "" : k == n - 1 ? " and " : ", ", ui_profile_name((ProfileId)p));
            len += w > 0 ? (size_t)w : 0;
            k++;
        }
}

void ui_profiles_apply(ProfileSet set, bool force) {
    Before *b = calloc(1, sizeof *b);
    ProfilePlan plan;
    ui_profiles_plan(set, force, &plan);
    if (b) { b->chosen = P.chosen; memcpy(b->marks, P.marks, sizeof b->marks); b->plan = plan; }
    for (int s = 0; s < PS_COUNT; s++)
        if (plan.step[s] == PSTEP_CHANGE) set_value((ProfileSetting)s, plan.to[s]);
    profile_marks_after(set, &plan, P.marks);
    P.chosen = set & PF_ALL;
    save();
    if (b) ui_undo_custom("the change of your profiles", undo, free, b);
    char who[200];
    ui_profile_names(P.chosen, who, sizeof who);
    if (!P.chosen) app_toast("No profile is on. The settings from before are back.");
    else if (plan.kept) app_toast("Conqueror is set up for %s. What you set yourself stays.", who);
    else app_toast("Conqueror is set up for %s.", who);
    app_wake();
}

/* ---- the commands ---------------------------------------------------------------------------------- */

bool ui_profiles_run(int id, const char *const *argv, int argc) {
    char text[400] = "", bad[64];
    size_t n = 0;
    ProfileSet set = 0;
    if (id == UC_PROFILE_SETUP) { ui_setup_open(); return true; }
    if (id == UC_PROFILE_NONE) {
        if (!P.chosen) { app_toast("No profile is on."); return false; }
        ui_profiles_apply(0, false);
        return true;
    }
    for (int i = 0; i < argc && n < sizeof text; i++) {
        int w = snprintf(text + n, sizeof text - n, "%s%s", n ? " " : "", argv[i]);
        n += w > 0 ? (size_t)w : 0;
    }
    if (!profile_set_parse(text, &set, bad, sizeof bad)) {
        app_toast("No profile has the name \"%s\". Use everyday, programmer, media, creator, office, gamer or power.", bad);
        return false;
    }
    if (!set) { app_toast("Name a profile, such as programmer or gamer."); return false; }
    if (id == UC_PROFILE_ADD) set |= P.chosen;
    else if (id == UC_PROFILE_REMOVE) {
        if (!(P.chosen & set)) { app_toast("That profile isn't on."); return false; }
        set = P.chosen & ~set;
    }
    ui_profiles_apply(set, false);
    return true;
}

/* ---- a new version of the table ---------------------------------------------------------------------- */

/* The profiles of an older version get the new values of the rows that changed, one time. What the user set stays. */
#define TABLE_VERSION 4                 /* 2: the storage graph, and which strip a repository shows first. 3: the sidebar. 4: Disks in it */

static void table_update(void) {
    static const struct { ProfileSetting s; int version; } changed[] = {
        { PS_TIMELINE, 2 }, { PS_STORAGE, 2 }, { PS_GITFIRST, 2 }, { PS_SIDE_RECENT, 3 }, { PS_SIDE_NETWORK, 3 }, { PS_SIDE_CLEAN, 3 },
        { PS_SIDE_DOWNLOADS, 3 }, { PS_SIDE_GAMES, 3 }, { PS_SIDE_CODER, 3 }, { PS_SIDE_VEDIT, 3 }, { PS_SIDE_TERM, 3 },
        { PS_SIDE_STORAGE, 3 }, { PS_SIDE_DISKMAP, 3 }, { PS_SIDE_DUPES, 3 }, { PS_SIDE_RULES, 3 }, { PS_SIDE_SEEDS, 3 }, { PS_SIDE_SIZE, 3 },
        { PS_SIDE_DISKS, 4 } };
    int64_t had = db_get_int("profiles.table", 1);
    if (had >= TABLE_VERSION) return;
    db_set_int("profiles.table", TABLE_VERSION);
    if (!P.chosen) return;
    int now[PS_COUNT];
    bool ask[PS_COUNT] = { false };
    ProfilePlan plan;
    for (int i = 0; i < countof(changed); i++) ask[changed[i].s] |= changed[i].version > had;
    for (int s = 0; s < PS_COUNT; s++) now[s] = ask[s] ? value((ProfileSetting)s) : P.marks[s].has ? P.marks[s].set : 0;
    profile_plan(P.chosen, now, P.marks, false, &plan);
    for (int s = 0; s < PS_COUNT; s++) {
        if (!ask[s]) plan.step[s] = PSTEP_SAME;
        else if (plan.step[s] == PSTEP_CHANGE) set_value((ProfileSetting)s, plan.to[s]);
    }
    profile_marks_after(P.chosen, &plan, P.marks);
    save();
}

/* ---- the first start ------------------------------------------------------------------------------- */

static bool env(const char *name) { const char *v = getenv(name); return v && v[0]; }

void ui_profiles_init(void) {
    char ids[160], text[MARKS_MAX];
    if (db_get_text("profiles.chosen", ids, sizeof ids)) P.chosen = profile_set_read(ids);
    profile_marks_read(db_get_text("profiles.applied", text, sizeof text) ? text : "", P.marks);
    if (db_is_new() && !P.chosen) db_set_text("profiles.setup", "ask");
    table_update();
    /* CONQUEROR_PROFILE_PANEL=none: never. =show: at each start. A capture, a recording and a script of events do not show the
     * panel by themselves (docs/notes/testing.md). */
    const char *panel = getenv("CONQUEROR_PROFILE_PANEL");
    if (panel && !strcmp(panel, "none")) return;
    if (panel && !strcmp(panel, "show")) { P.waiting = true; return; }
    if (plat_test_run() || env("BARE_CAPTURE") || env("BARE_RECORD") || env("BARE_EVENTS")) return;
    P.waiting = db_get_text("profiles.setup", text, sizeof text) && !strcmp(text, "ask");
}

bool ui_profiles_waiting(void) { return P.waiting; }

void ui_profiles_started(bool plain) {
    if (!P.waiting) return;
    if (plain) { ui_setup_open(); return; }
    P.waiting = false;                  /* the user asked for a folder: the panel comes at the next plain start */
    ui_net_ask_start();
}

void ui_profiles_answered(void) {
    db_unset("profiles.setup");
    if (!P.waiting) return;
    P.waiting = false;
    ui_net_ask_start();
}

/* ---- Home ------------------------------------------------------------------------------------------- */

void ui_home_order(HomeBlock out[HB_COUNT]) { profile_home_order(P.chosen, out); }

#define PF(x) PF_BIT(PF_##x)
static const struct Tool { int cmd; const char *label; uint32_t icon; ProfileSet who; } tools[] = {
    { UC_TERM_PANE, "Terminal", IC_CMD, PF(PROGRAMMER) },
    { UC_CODER, "Code editor", 0xE943 /* Code */, PF(PROGRAMMER) },
    { UC_LIBRARY, "Library", IC_VIDEO, PF(MEDIA) },
    { UC_IMAGE_CONVERT, "Convert pictures", IC_PICTURES, PF(CREATOR) },
    { UC_EDIT, "Video editor", IC_CUT, PF(CREATOR) },
    { UC_CONTENTS, "Search in documents", IC_SEARCH, PF(OFFICE) },
    { UC_GAMES, "Games", 0xE7FC /* Game */, PF(GAMER) },
    { UC_CLEAN, "Find space", 0xEA99 /* Broom */, PF(GAMER) },
    { UC_DOWNLOAD_UI, "Downloads", IC_DOWNLOAD, PF(MEDIA) | PF(GAMER) },
    { UC_SPLIT, "Two panes", IC_SIDEBAR, PF(POWER) },
    { UC_CONNECT, "Connect to a server", IC_NETWORK, PF(POWER) },
    { UC_RULES_SHOW, "Rules", IC_AUTOMATION, PF(POWER) },
    { UC_HASH, "Check a file hash", IC_LOCK, PF(POWER) },
};
#undef PF

static void run_tool(int cmd, Tab *t) {
    if (cmd == UC_CONTENTS) {           /* the search inside files needs a folder: Documents */
        for (int i = 0; i < app.place_count; i++)
            if (app.places[i].glyph == IC_DOCUMENTS) { tab_go(t, LOC_DIR, app.places[i].path, NULL); break; }
        ui_cmd(cmd, t);
        return;
    }
    if (cmd != UC_IMAGE_CONVERT && cmd != UC_HASH) { ui_cmd(cmd, t); return; }
    /* Home has no selection, so these tools ask for their files. */
    const wchar_t *from = NULL;
    for (int i = 0; i < app.place_count; i++)
        if (cmd == UC_IMAGE_CONVERT && app.places[i].glyph == IC_PICTURES) from = app.places[i].path;
    wchar_t **files = NULL;
    int n = shell_pick_files(from, cmd == UC_HASH ? L"Choose a file" : L"Choose the pictures to convert", &files);
    if (n > 0) ui_cmd_on(cmd, t, (const wchar_t *const *)files, cmd == UC_HASH ? 1 : n);
    for (int i = 0; i < n; i++) free(files[i]);
    free(files);
}

static void tool_button(Tab *t, const struct Tool *k, int i, int count, float w) {
    BareId id = BARE_IDI("home_tool", (uint32_t)i + 100u * ui_pane);
    bool ring = ui_nav_page_ring(id);
    bare_row(.id = id, .width = w, .height = 44, .pad = { 0, 12, 0, 12 }, .gap = 10, .align = BARE_CENTER,
             .a11y = { .role = BARE_ROLE_BUTTON, .label = k->label, .focused = ring, .index = i + 1, .count = count },
             .radius = L.liquid ? L.r_card : L.r_control, .color = L.liquid ? L.card : BARE_CLEAR, .border = ring ? 2.0f : 1.0f,
             .border_color = ring ? L.accent : L.liquid ? L.card_border : L.hairline, .hover = { .color = L.hover },
             .press = { .scale = L.liquid ? 0.985f : 0 }, .animate = L.fast) {
        BareState s = bare_this();
        if (ui_nav_page(id, s.rect).activate || s.clicked) run_tool(k->cmd, t);
        ui_icon(k->icon, 16, L.accent);
        bare_text(k->label, .font = app.font, .size = 13, .color = L.text, .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
    }
}

void ui_home_tools(Tab *t, float w) {
    if (t->kind != LOC_HOME || !ui_home_tools_on()) return;
    const struct Tool *show[countof(tools)];
    int n = 0;
    ProfileSet who = P.chosen & ~PF_BIT(PF_EVERYDAY);
    for (int i = 0; i < countof(tools); i++)
        if (ui_cmd_here(tools[i].cmd) && (!who || (tools[i].who & who))) show[n++] = &tools[i];
    int cols = (int)((w + 10) / 190);
    if (cols < 2) cols = 2;
    if (cols > 6) cols = 6;
    float bw = (w - 10 * (float)(cols - 1)) / (float)cols;
    bare_column(.id = BARE_IDI("home_tools", ui_pane), .width = BARE_GROW, .gap = L.liquid ? 10.0f : 8.0f,
                .a11y = { .role = BARE_ROLE_TOOLBAR, .label = "Tools" }) {
        ui_section(NULL, "Tools");
        bare_column(.width = BARE_GROW, .gap = 10)
            for (int r = 0; r * cols < n; r++)
                bare_row(.id = BARE_IDI("tool_line", (uint32_t)r + 100u * ui_pane), .gap = 10)
                    for (int c = 0; c < cols && r * cols + c < n; c++) tool_button(t, show[r * cols + c], r * cols + c, n, bw);
    }
}
