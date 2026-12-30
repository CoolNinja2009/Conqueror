/* ui_setup.c: the panel "What do you use this PC for?" of the first start, and the page Profiles of Settings.
 *
 * Both show the same three things for the profiles that are marked: the list, a small model of the window (Home and a
 * folder), and the same facts in words. The model is a drawing of the settings that an apply gives (profiles.c), so it
 * cannot show something else than the result. In Liquid the glass of the model holds liquid: its level is the part of the
 * optional parts that are on. A click marks a profile and changes nothing. Only the button applies. */
#include "ui_profiles.h"
#include "ui_settings.h"

#include "persona.h"
#include "ui_persona.h"
#include "ui_side.h"
#include "util.h"

#include <stdio.h>
#include <string.h>

static const struct { const char *name, *line; uint32_t icon; uint8_t rgb[3]; } profiles[PF_COUNT] = {
    [PF_EVERYDAY]   = { "Everyday", "Downloads, photos and documents", IC_HOME, { 150, 162, 184 } },
    [PF_PROGRAMMER] = { "Programmer", "Repositories, Git, terminal and editor", IC_CMD, { 38, 198, 170 } },
    [PF_MEDIA]      = { "Media fan", "Films, series, music and their covers", IC_VIDEO, { 255, 112, 98 } },
    [PF_CREATOR]    = { "Creator", "Large pictures, ratings and a preview", IC_PICTURES, { 186, 122, 255 } },
    [PF_OFFICE]     = { "Student or office", "Recent files, previews and text search", IC_DOCUMENTS, { 64, 156, 255 } },
    [PF_GAMER]      = { "Gamer", "Games, downloads and free space", 0xE7FC /* Game */, { 128, 208, 72 } },
    [PF_POWER]      = { "Power user", "Two panes, hidden items and servers", IC_AUTOMATION, { 255, 180, 50 } },
};

/* The words of each part that a profile can turn on. */
static const char *const parts[PS_COUNT] = {
    [PS_CONTINUE] = "Continue watching on Home", [PS_REPOS] = "Repositories on Home", [PS_GAMES] = "Games on Home",
    [PS_TOOLS] = "Tools on Home", [PS_RECENT] = "Recent files on Home", [PS_LIBRARY] = "Library in the sidebar",
    [PS_TIMELINE] = "Git timeline", [PS_GITFIRST] = "First strip in a repository",
    [PS_PANE] = "Preview pane", [PS_SPLIT] = "Two panes at the start",
    [PS_TERM_FOLLOW] = "Terminal that follows the folder", [PS_CONTENT] = "Views that match the content",
    [PS_ICONS] = "Extra large thumbnails", [PS_LENGTH] = "Length column", [PS_RATING] = "Rating column",
    [PS_DIMS] = "Dimensions column", [PS_TAKEN] = "Date taken column", [PS_HIDDEN] = "Hidden items",
    [PS_EXT] = "File name extensions", [PS_SIZES] = "Folder sizes", [PS_DOCS] = "Text search in documents",
    [PS_TAGS] = "Tags column", [PS_INSTANT] = "Large copies ready right away",
    [PS_STORAGE] = "Storage graph",
    [PS_SIDE_SIZE] = "Width of the sidebar",
};
static const char *const sizes[SIDE_SIZES + 1] = { "medium", "narrow", "wide", "extra wide", "your own" };
#define OPTIONAL_PARTS PS_EXT       /* the parts from here on are on for everyone */

static struct {
    bool open;                      /* the panel of the first start */
    ProfileSet draft;               /* the marked profiles */
    ProfileId last;                 /* the profile that was marked last: the colour of the liquid */
    bool force;                     /* Settings: also change what the user set */
    UiVessel vessel;
} S;

const char *ui_profile_name(ProfileId p) { return profiles[p].name; }

static BareColor hue(ProfileId p) {
    if (app.high_contrast) return L.text;
    const uint8_t *c = profiles[p].rgb;
    return L.dark ? BARE_RGB(c[0], c[1], c[2]) : BARE_RGB((uint8_t)(c[0] * 7 / 10), (uint8_t)(c[1] * 7 / 10), (uint8_t)(c[2] * 7 / 10));
}

static BareColor fade(BareColor c, int a) { c.a = (uint8_t)a; return c; }

/* The colour of a part: that of the profile that brings it, the first one in profile_order. A part of no profile is gray. */
static BareColor part_hue(ProfileSet set, ProfileSetting s) {
    ProfileId p = profile_first(profile_from(set, s));
    return p < PF_COUNT ? hue(p) : L.faint;
}

static bool shows(ProfileSetting s, int v) {
    return s == PS_RECENT ? v == RECENT_ON || (v == RECENT_BY_LOOK && L.liquid) : s == PS_ICONS ? v >= ICONS_EXTRA_LARGE : v > 0;
}

/* ---- the list ------------------------------------------------------------------------------------------------ */

/* The profile of the title that :whoami found, when the user made that scan before. */
static int suggested(void) {
    static const struct { const char *title; int p; } known[] = {
        { "bingewatcher", PF_MEDIA }, { "moviecollector", PF_MEDIA }, { "animefan", PF_MEDIA }, { "musiccollector", PF_MEDIA },
        { "gamer", PF_GAMER }, { "competitive", PF_GAMER }, { "modder", PF_GAMER }, { "emulator", PF_GAMER }, { "minecrafter", PF_GAMER } };
    int t = ui_persona_title();
    if (t < 0) return -1;
    for (int i = 0; i < countof(known); i++) if (!strcmp(persona_title_id(t), known[i].title)) return known[i].p;
    const char *c = persona_title_category(t);
    return !strcmp(c, "Code and technology") ? PF_PROGRAMMER : !strcmp(c, "Creative work") ? PF_CREATOR
         : !strcmp(c, "Study and work") ? PF_OFFICE : -1;
}

static void toggle_profile(ProfileId p) {
    S.draft ^= PF_BIT(p);
    if (S.draft & PF_BIT(p)) S.last = p;
    int n = 0;
    for (int s = 0; s < PS_COUNT; s++) {
        const ProfileRow *r = profile_row((ProfileSetting)s);
        n += r->wish[p] > r->base && s != PS_SIDE_SIZE;
    }
    char say[96];
    snprintf(say, sizeof say, S.draft & PF_BIT(p) ? "%s on. It adds %d parts." : "%s off", profiles[p].name, n);
    bare_announce(say, false);
}

static void profile_row_ui(const char *key, ProfileId p, bool mark, float h) {
    bool on = (S.draft & PF_BIT(p)) != 0;
    BareColor c = hue(p);
    char help[160];
    snprintf(help, sizeof help, "%s%s", profiles[p].line, mark ? ". Suggested for you." : "");
    bare_row(.id = BARE_IDI(key, (uint32_t)p), .width = BARE_GROW, .height = h, .pad = { 0, 12, 0, 10 }, .gap = 12, .align = BARE_CENTER,
             .radius = L.liquid ? 12.0f : 4.0f, .color = on ? fade(c, app.high_contrast ? 60 : L.dark ? 34 : 30) : BARE_CLEAR,
             .border = 1, .border_color = on && app.high_contrast ? L.text : BARE_CLEAR,
             .hover = { .color = on ? fade(c, 52) : L.hover }, .focusable = true, .animate = L.fast,
             .a11y = { .role = BARE_ROLE_CHECKBOX, .label = profiles[p].name, .help = help, .checked = on,
                       .index = (int)p + 1, .count = PF_COUNT }) {
        BareState s = bare_this();
        if (s.clicked || (s.focused && !bare_key_down(BARE_KEY_CTRL) &&
                          (bare_key_pressed(BARE_KEY_SPACE) || bare_key_pressed(BARE_KEY_ENTER))))
            toggle_profile(p);
        /* the mark: an empty square, or the colour of the profile with a check */
        bare_stack(.width = 20, .height = 20, .radius = L.liquid ? 6.0f : 3.0f, .align = BARE_CENTER, .color = on ? c : BARE_CLEAR,
                   .border = on ? 0.0f : 1.5f, .border_color = L.faint, .passthrough = true, .animate = L.fast)
            if (on) ui_icon(IC_CHECK, 12, L.dark || app.high_contrast ? app.high_contrast ? L.window : BARE_RGB(12, 14, 20) : BARE_WHITE);
        bare_column(.width = BARE_GROW, .gap = 2, .passthrough = true) {
            bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
                bare_text(profiles[p].name, .font = app.font, .size = 13.5f, .weight = BARE_SEMIBOLD, .color = L.text, .nowrap = true,
                          .shadow = L.text_shadow);
                if (mark) bare_text("Suggested", .font = app.font, .size = 11, .color = L.accent, .nowrap = true);
            }
            bare_text(profiles[p].line, .font = app.font, .size = 11.5f, .color = L.muted, .nowrap = true, .ellipsis = true,
                      .shadow = L.text_shadow);
        }
        if (app.win.x >= 840) ui_icon(profiles[p].icon, 15, on ? c : L.faint);
    }
}

static void list(const char *key, float h, bool marks) {
    int mark = marks ? suggested() : -1;
    /* Up and Down move the focus. Before the rows, because bare_focus works at once: a row would pass the key on. */
    int step = bare_key_pressed(BARE_KEY_DOWN) ? 1 : bare_key_pressed(BARE_KEY_UP) ? PF_COUNT - 1 : 0;
    BareId held = bare_focused();
    if (step && !held) bare_focus(BARE_IDI(key, 0));
    for (int p = 0; step && p < PF_COUNT; p++)
        if (held == BARE_IDI(key, (uint32_t)p)) { bare_focus(BARE_IDI(key, (uint32_t)((p + step) % PF_COUNT))); break; }
    bare_column(.width = BARE_GROW, .gap = 2, .padding = 3, .a11y = { .role = BARE_ROLE_GROUP, .label = "Profiles" })
        for (int p = 0; p < PF_COUNT; p++) profile_row_ui(key, (ProfileId)p, p == mark, h);
}

/* ---- the model ------------------------------------------------------------------------------------------------ */

typedef struct Model { const char *key; ProfileSet set; const int *v; uint32_t n; } Model;

static BareId mid(Model *m) { return BARE_IDI(m->key, m->n++); }

static void bar(BareId id, float x, float y, float w, float h, float r, BareColor c) {
    bare_box(.id = id, .position = BARE_ABSOLUTE, .x = x, .y = y, .width = w > 1 ? w : 1, .height = h > 1 ? h : 1, .radius = r, .color = c,
             .passthrough = true, .animate = L.ui);
}

static void word(const char *text, float x, float y, float w, float size, BareColor c) {
    bare_row(.position = BARE_ABSOLUTE, .x = x, .y = y, .width = w > 1 ? w : 1, .clip = true, .passthrough = true)
        bare_text(text, .font = app.font, .size = size, .color = c, .nowrap = true, .ellipsis = true);
}

/* A window of the model with its sidebar. Gives the place that is left. */
static BareColor paper(void) { return L.dark ? BARE_RGBA(16, 18, 26, app.high_contrast ? 255 : 170) : BARE_RGBA(255, 255, 255, 190); }

/* The sidebar with its width: Home, Recent, pins, drives, the tools and Network. A bar with a colour comes from a profile. */
static float model_side(Model *m, float w, float h) {
    static const float share[SIDE_SIZES + 1] = { 0.25f, 0.205f, 0.29f, 0.33f, 0.25f };
    static const int order[] = { -1, PS_SIDE_RECENT, -1, -1, -1, -1, PS_SIDE_CLEAN, PS_SIDE_DOWNLOADS, PS_SIDE_GAMES, PS_LIBRARY, PS_SIDE_CODER,
                                 PS_SIDE_VEDIT, PS_SIDE_TERM, PS_SIDE_STORAGE, PS_SIDE_DISKMAP, PS_SIDE_DUPES, PS_SIDE_RULES, PS_SIDE_SEEDS, PS_SIDE_DISKS,
                                 PS_SIDE_NETWORK };      /* -1: a row that is always there */
    int size = m->v[PS_SIDE_SIZE], rows = 0, row = 0;
    float sw = w * share[size >= 0 && size <= SIDE_SIZES ? size : 0];
    if (sw < 30) sw = 30;
    for (int i = 0; i < countof(order); i++) rows += order[i] < 0 || shows((ProfileSetting)order[i], m->v[order[i]]);
    float step = (h - 20) / (float)rows;
    if (step > 11) step = 11;
    for (int i = 0; i < countof(order); i++) {
        ProfileSetting s = (ProfileSetting)(order[i] < 0 ? 0 : order[i]);
        if (order[i] >= 0 && !shows(s, m->v[s])) continue;
        bool own = order[i] >= 0 && profile_from(m->set, s) != 0;
        bar(BARE_IDI(m->key, 900u + (uint32_t)i), 7, 11 + (float)row++ * step, (sw - 9) * (i == 0 ? 0.6f : 0.92f - 0.12f * (float)(i % 3)), step < 8 ? 3.5f : 4.5f, 2,
            own ? fade(part_hue(m->set, s), 210) : fade(L.muted, i == 0 ? 150 : 70));
    }
    bar(BARE_IDI(m->key, 990), sw + 2, 0, 1, h, 0, L.hairline);
    return sw + 3;
}

#define WINDOW(key, n, w_, h_, name) \
    bare_stack(.id = BARE_IDI(key, n), .width = w_, .height = h_, .radius = L.liquid ? 10.0f : 5.0f, .color = paper(), .border = 1, \
               .border_color = L.hairline, .clip = true, .passthrough = true, .a11y = { .role = BARE_ROLE_IMAGE, .label = name })

static void model_home(ProfileSet set, const int v[PS_COUNT], float w, float h) {
    static const struct { const char *name; int setting; } block[HB_COUNT] = {
        [HB_QUICK] = { "Quick access", -1 }, [HB_TOOLS] = { "Tools", PS_TOOLS }, [HB_CONTINUE] = { "Continue watching", PS_CONTINUE },
        [HB_REPOS] = { "Repositories", PS_REPOS }, [HB_GAMES] = { "Games", PS_GAMES }, [HB_DRIVES] = { "Drives", -1 },
        [HB_RECENT] = { "Recent", PS_RECENT } };
    Model m = { "pf_home", set, v, 0 };
    HomeBlock order[HB_COUNT];
    profile_home_order(set, order);
    int n = 0;
    for (int i = 0; i < HB_COUNT; i++) n += block[i].setting < 0 || shows((ProfileSetting)block[i].setting, v[block[i].setting]);
    WINDOW("pf_win", 0, w, h, "A small picture of Home") {
        float x = model_side(&m, w, h) + 7, bw = w - x - 8, step = (h - 14) / (float)n, y = 8;
        if (step > 42) step = 42;
        for (int i = 0; i < HB_COUNT; i++) {
            HomeBlock b = order[i];
            bool own = block[b].setting >= 0;
            if (own && !shows((ProfileSetting)block[b].setting, v[block[b].setting])) continue;
            BareColor c = own ? part_hue(set, (ProfileSetting)block[b].setting) : L.faint;
            bool quiet = !own || !profile_from(set, (ProfileSetting)block[b].setting);
            bar(BARE_IDI(m.key, (uint32_t)b), x, y, bw, step - 5, L.liquid ? 6.0f : 3.0f, fade(c, quiet ? 26 : L.dark ? 70 : 60));
            bar(BARE_IDI(m.key, 20u + (uint32_t)b), x, y, 3, step - 5, 1.5f, quiet ? fade(c, 90) : c);
            bare_row(.id = BARE_IDI(m.key, 40u + (uint32_t)b), .position = BARE_ABSOLUTE, .x = x + 9, .y = y, .width = bw - 12, .height = step - 5,
                     .align = BARE_CENTER, .clip = true, .passthrough = true, .animate = L.ui)
                bare_text(block[b].name, .font = app.font, .size = step < 19 ? 9.0f : 10.5f, .color = quiet ? L.muted : L.text, .nowrap = true, .ellipsis = true);
            y += step;
        }
    }
}

/* The rows or the pictures of a folder. */
static void model_items(Model *m, float x, float y, float w, float h, bool pictures) {
    const int *v = m->v;
    if (pictures) {
        bool big = shows(PS_ICONS, v[PS_ICONS]);
        BareColor c = big ? part_hue(m->set, PS_ICONS) : part_hue(m->set, PS_CONTENT);
        float want = big ? 46.0f : 26.0f;
        int cols = (int)((w + 5) / (want + 5));
        if (cols < 1) cols = 1;
        float s = (w - 5 * (float)(cols - 1)) / (float)cols, ph = s * 0.7f;
        for (int r = 0; (float)r * (ph + 5) + ph <= h + 1; r++)
            for (int k = 0; k < cols; k++)
                bar(mid(m), x + (float)k * (s + 5), y + (float)r * (ph + 5), s, ph, 3, fade(c, 80 + 30 * ((r * 2 + k) % 3)));
        return;
    }
    static const struct { ProfileSetting s; const char *name; } cols[] = {
        { PS_RATING, "Rating" }, { PS_DIMS, "Dimensions" }, { PS_TAKEN, "Date taken" }, { PS_LENGTH, "Length" } };
    int n = 0;
    for (int i = 0; i < countof(cols); i++) n += shows(cols[i].s, v[cols[i].s]);
    float name = n ? w * (n > 2 ? 0.34f : 0.5f) : w, cw = n ? (w - name) / (float)n : 0;
    bool hidden = shows(PS_HIDDEN, v[PS_HIDDEN]);
    float cx = x + name;
    for (int i = 0; i < countof(cols); i++) {
        if (!shows(cols[i].s, v[cols[i].s])) continue;
        BareColor c = part_hue(m->set, cols[i].s);
        bar(mid(m), cx + 2, y, cw - 4, h, 3, fade(c, L.dark ? 44 : 36));
        if (cw > 30) word(cols[i].name, cx + 5, y + 2, cw - 8, 8.5f, L.text);
        cx += cw;
    }
    for (int r = 0; 15 + (float)r * 10 < h - 4; r++) {
        bool ghost = hidden && r % 3 == 1;
        float yy = y + 15 + (float)r * 10;
        bar(mid(m), x, yy, 5, 5, 1.5f, ghost ? fade(part_hue(m->set, PS_HIDDEN), 200) : fade(L.muted, 110));
        bar(mid(m), x + 9, yy + 0.5f, (name - 14) * (0.9f - 0.13f * (float)(r % 4)), 4, 2, ghost ? fade(part_hue(m->set, PS_HIDDEN), 120) : fade(L.muted, 70));
    }
}

static void model_folder(ProfileSet set, const int v[PS_COUNT], float w, float h) {
    Model m = { "pf_fold", set, v, 0 };
    WINDOW("pf_win", 1, w, h, "A small picture of a folder") {
        float x = model_side(&m, w, h) + 7, r = w - 8, y = 9, b = h - 8;
        bool git = v[PS_TIMELINE] && (v[PS_GITFIRST] || !v[PS_STORAGE]);     /* the strip that a repository shows first */
        if (!git && v[PS_STORAGE]) {    /* the storage graph: a line that rises */
            BareColor c = part_hue(set, PS_STORAGE);
            for (int i = 0; i < 16; i++) {
                float s = (r - x) / 16, t = (float)i / 15, k = 2 + 8 * t * t + (i > 9 ? 2.0f : 0.0f);
                bar(mid(&m), x + s * (float)i, y + 12 - k, s, k, 0, fade(c, 90));
                bar(mid(&m), x + s * (float)i, y + 12 - k, s, 1.5f, 0, c);
            }
            y += 17;
        }
        if (git) {
            BareColor c = part_hue(set, PS_TIMELINE);
            bar(mid(&m), x, y + 5, r - x, 1.5f, 1, fade(c, 120));
            for (int i = 0; i < 7; i++) bar(mid(&m), x + (r - x - 6) * (float)(i * i) / 36.0f, y + 2, 6, 7, 2, c);
            y += 17;
        }
        if (shows(PS_PANE, v[PS_PANE])) {
            BareColor c = part_hue(set, PS_PANE);
            float pw = (r - x) * 0.32f;
            bar(mid(&m), r - pw, y, pw, b - y, 4, fade(c, L.dark ? 60 : 50));
            word("Preview", r - pw + 5, y + 4, pw - 7, 9, L.text);
            bar(mid(&m), r - pw + 6, y + 19, pw - 12, (pw - 12) * 0.7f, 3, fade(c, 170));
            r -= pw + 6;
        }
        bool pictures = shows(PS_CONTENT, v[PS_CONTENT]);
        if (shows(PS_SPLIT, v[PS_SPLIT])) {
            float half = (r - x - 9) / 2;
            bar(mid(&m), x + half + 4, y, 2, b - y, 1, part_hue(set, PS_SPLIT));
            model_items(&m, x, y, half, b - y, false);
            model_items(&m, x + half + 10, y, half, b - y, pictures);
        } else if (pictures) {          /* one folder of files, and one of pictures */
            float top = (b - y) * 0.46f;
            model_items(&m, x, y, r - x, top, false);
            model_items(&m, x, y + top + 6, r - x, b - y - top - 6, true);
        } else model_items(&m, x, y, r - x, b - y, false);
    }
}

/* Both windows. In Liquid they stand in liquid: its level is the share of the optional parts that are on. */
static void model(ProfileSet set, bool force, float w, float h) {
    int v[PS_COUNT], on = 0;
    ProfilePlan plan;               /* the values after an apply: a value that the user keeps shows too */
    ui_profiles_plan(set, force, &plan);
    for (int s = 0; s < PS_COUNT; s++) {
        v[s] = plan.step[s] == PSTEP_KEPT ? plan.from[s] : plan.to[s];
        on += s < OPTIONAL_PARTS && shows((ProfileSetting)s, v[s]);
    }
    float level = (float)on / (float)OPTIONAL_PARTS, gap = 10, pad = L.liquid ? 12.0f : 10.0f;
    float ww = (w - 2 * pad - gap) / 2, wh = h - 2 * pad - 18;
    BareGlass g = { 0 };
    if (L.glassy) {
        ProfileId of = PF_EVERYDAY;         /* the liquid has the colour of the profile that came last */
        for (int p = 0; p < PF_COUNT; p++) if (set & PF_BIT(p)) of = (ProfileId)p;
        if (set & PF_BIT(S.last)) of = S.last;
        g = L.glass_bar;
        ui_vessel(&S.vessel, &g, level, hue(of), 0.5f, false);
    }
    bare_column(.id = BARE_ID("pf_model"), .width = w, .height = h, .padding = pad, .gap = 6, .radius = L.liquid ? 18.0f : 6.0f, .glass = g,
                .color = L.glassy ? BARE_CLEAR : L.card, .border = L.glassy ? 0.0f : 1.0f, .border_color = L.hairline) {
        bare_row(.gap = gap) {
            model_home(set, v, ww, wh);
            model_folder(set, v, ww, wh);
        }
        char line[80];
        snprintf(line, sizeof line, "%d of %d optional parts are on", on, OPTIONAL_PARTS);
        bare_row(.width = BARE_GROW, .height = 14, .gap = 8, .align = BARE_CENTER) {
            bare_text(line, .font = app.font, .size = 11, .color = L.muted, .nowrap = true, .shadow = L.text_shadow);
            if (!L.glassy)              /* without liquid: a bar */
                bare_stack(.width = BARE_GROW, .height = 4, .radius = 2, .color = L.track)
                    bare_box(.id = BARE_ID("pf_level"), .width = BARE_PERCENT(level * 100), .height = 4, .radius = 2, .color = L.accent,
                             .animate = L.ui);
        }
    }
}

/* ---- the words ------------------------------------------------------------------------------------------------ */

/* Adds a name to a list in a sentence: the first letter gets small, except in a name such as Git. */
static void add_word(char *out, size_t cap, const char *w) {
    size_t n = strlen(out);
    bool name = !strncmp(w, "Git ", 4);
    if (n) snprintf(out + n, cap - n, ", %c%s", name ? w[0] : w[0] | 0x20, w + 1);
    else snprintf(out, cap, "%s", w);
}

/* The sidebar of one profile: "The sidebar is wide and has recent, network, clean." */
static void side_words(ProfileId p, char *out, size_t cap) {
    char list[300] = "";
    int size = profile_row(PS_SIDE_SIZE)->wish[p];
    for (int s = 0; s < PS_COUNT; s++) {
        int part = ui_profile_side((ProfileSetting)s);
        if (part >= 0 && profile_row((ProfileSetting)s)->wish[p] > 0) add_word(list, sizeof list, side_part((SidePart)part)->name);
    }
    if (list[0]) list[0] |= 0x20;
    if (size > SIDE_MEDIUM) snprintf(out, cap, "The sidebar is %s and has %s.", sizes[size], list);
    else snprintf(out, cap, "The sidebar has %s.", list);
}

/* What one profile brings: "Repositories on Home, tools on Home, Git timeline". */
static void brings(ProfileId p, char *out, size_t cap) {
    int git = profile_row(PS_GITFIRST)->wish[p];     /* 0: the storage graph is first, and the last words name it */
    out[0] = 0;
    for (int s = 0; s < PS_COUNT; s++)
        if (s != PS_GITFIRST && s != PS_SIDE_SIZE && ui_profile_side((ProfileSetting)s) < 0 && !(s == PS_STORAGE && git == 0) && profile_row((ProfileSetting)s)->wish[p] > 0) add_word(out, cap, parts[s]);
    if (git >= 0) add_word(out, cap, git ? "Git first in a repository" : "Storage graph first in a repository");
    size_t n = strlen(out);
    if (n + 4 < cap) { snprintf(out + n, cap - n, n ? ". " : ""); n = strlen(out); side_words(p, out + n, cap - n); }
}

static void line(BareColor c, const char *title, const char *text) {
    bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_START, .pad = { 3, 0, 3, 0 }) {
        bare_column(.pad = { 2, 0, 0, 0 }) bare_box(.width = 4, .height = 13, .radius = 2, .color = c);
        bare_column(.width = BARE_GROW, .gap = 2) {
            bare_text(title, .font = app.font, .size = 12, .weight = BARE_SEMIBOLD, .color = L.text, .nowrap = true, .shadow = L.text_shadow);
            bare_text(text, .font = app.font, .size = 12, .color = L.muted, .shadow = L.text_shadow);
        }
    }
}

/* The strip that a repository shows first: who decides it, when two profiles want another one or when it changes. */
static void first_strip(ProfileSet set, const ProfilePlan *plan) {
    ProfileSetting s = PS_GITFIRST;
    ProfileSet over = profile_over(set, s);
    bool kept = plan->step[s] == PSTEP_KEPT;
    int git = kept ? plan->from[s] : plan->to[s];
    if (!over && plan->step[s] != PSTEP_CHANGE) return;
    char text[300], losers[160];
    ui_profile_names(over, losers, sizeof losers);
    if (kept) snprintf(text, sizeof text, "You set this yourself, so your profiles don't change it.");
    else if (over) snprintf(text, sizeof text, "%s goes before %s here. The drop-down of the strip changes it for one repository.",
                            profiles[profile_first(profile_from(set, s))].name, losers);
    else snprintf(text, sizeof text, "The drop-down of the strip changes it for one repository.");
    line(kept ? L.warn : part_hue(set, s), git ? "First in a repository: Git timeline" : "First in a repository: storage graph", text);
}

static void words(ProfileSet set) {
    char text[1100];
    if (!set) {
        brings(PF_EVERYDAY, text, sizeof text);
        line(hue(PF_EVERYDAY), "Without a choice you get Everyday", text);
        return;
    }
    for (int p = 0; p < PF_COUNT; p++)
        if (set & PF_BIT(p)) { brings((ProfileId)p, text, sizeof text); line(hue((ProfileId)p), profiles[p].name, text); }
    ProfilePlan plan;
    ui_profiles_plan(set, false, &plan);
    if (profile_over(set, PS_GITFIRST)) first_strip(set, &plan);
}

/* ---- the panel of the first start ------------------------------------------------------------------------------ */

void ui_setup_open(void) {
    S.open = true;
    S.draft = ui_profiles_chosen();
    app.menu = MENU_NONE;
    app_end_edit();
    bare_announce("What do you use this PC for? Choose one or more, or skip.", false);
}

bool ui_setup_open_now(void) { return S.open; }

static void answer(ProfileSet set) {
    S.open = false;
    /* Skip on a PC that has profiles changes nothing (the panel was opened by a command). */
    if (set && set != ui_profiles_chosen()) ui_profiles_apply(set, false);
    ui_profiles_answered();
}

void ui_setup_sheet(void) {
    if (!S.open) return;
    ProfileSet skip = ui_profiles_chosen() ? ui_profiles_chosen() : PF_BIT(PF_EVERYDAY);
    if (bare_key_pressed(BARE_KEY_ESCAPE)) { answer(skip); return; }
    if (S.draft && bare_key_down(BARE_KEY_CTRL) && bare_key_pressed(BARE_KEY_ENTER)) { answer(S.draft); return; }
    float w = app.win.x - 40 < 980 ? app.win.x - 40 : 980, h = app.win.y - 40 < 600 ? app.win.y - 40 : 600;
    bool small = w < 800;
    float pad = small ? 18.0f : 24.0f, lw = small ? 274.0f : 360.0f, gap = small ? 14.0f : 22.0f, rw = w - 2 * pad - lw - gap - 2;
    bare_stack(.id = BARE_ID("pf_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
               .a11y = { .role = BARE_ROLE_DIALOG, .label = "What do you use this PC for?" },
               .align = BARE_CENTER, .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110)) {
        bare_column(.id = BARE_ID("pf_sheet"), .width = w, .height = h, .padding = pad, .gap = small ? 12.0f : 16.0f,
                    .radius = L.liquid ? 26.0f : 8.0f, .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },
                    .color = L.liquid ? BARE_CLEAR : L.bar, .border = 1, .border_color = L.edge, .shadow = L.float_shadow, .animate = L.ui) {
            bare_column(.width = BARE_GROW, .gap = 5) {
                bare_text("What do you use this PC for?", .font = app.display ? app.display : app.font, .size = small ? 20.0f : 24.0f,
                          .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
                bare_text("Choose one or more. Every feature stays, and you can change this later in Settings > Profiles.",
                          .font = app.font, .size = 13, .color = L.muted, .shadow = L.text_shadow);
            }
            bare_row(.width = BARE_GROW, .height = BARE_GROW, .gap = gap) {
                bare_column(.id = BARE_ID("pf_list"), .width = lw, .height = BARE_GROW, .scroll = BARE_SCROLL_Y)
                    list("pf_row", small ? 48.0f : 56.0f, false);
                bare_column(.id = BARE_ID("pf_right"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .gap = 12) {
                    model(S.draft ? S.draft : skip, false, rw, small ? 200.0f : 250.0f);
                    words(S.draft);
                }
            }
            bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER, .justify = BARE_END) {
                if (ui_button(BARE_ID("pf_skip"), 0, "Skip", true, false).clicked) answer(skip);
                else if (ui_button(BARE_ID("pf_use"), 0, "Use these", S.draft != 0, true).clicked) answer(S.draft);
            }
        }
    }
}

/* ---- the page of Settings ---------------------------------------------------------------------------------------- */

void ui_profiles_page_reset(void) { S.draft = ui_profiles_chosen(); S.force = false; }

static void changes(ProfileSet set, const ProfilePlan *plan) {
    char on[900] = "", off[900] = "", kept[900] = "", in[400] = "", out[400] = "", width[80];
    for (int s = 0; s < PS_COUNT; s++) {
        if (s == PS_GITFIRST) continue;         /* first_strip */
        int part = ui_profile_side((ProfileSetting)s);
        if (part >= 0 && plan->step[s] == PSTEP_CHANGE) {
            add_word(plan->to[s] ? in : out, plan->to[s] ? sizeof in : sizeof out, side_part((SidePart)part)->name);
            continue;
        }
        if (part >= 0) {
            char name[80];
            snprintf(name, sizeof name, "%s in the sidebar", side_part((SidePart)part)->name);
            if (plan->step[s] == PSTEP_KEPT) add_word(kept, sizeof kept, name);
            continue;
        }
        if (s == PS_SIDE_SIZE) {
            if (plan->step[s] == PSTEP_KEPT) add_word(kept, sizeof kept, parts[s]);
            continue;
        }
        bool to = shows((ProfileSetting)s, plan->to[s]), from = shows((ProfileSetting)s, plan->from[s]);
        const char *name = s == PS_PANE && (plan->from[s] == PANE_DETAILS || plan->to[s] == PANE_DETAILS) ? "Details pane" : parts[s];
        if (plan->step[s] == PSTEP_KEPT) add_word(kept, sizeof kept, name);
        else if (plan->step[s] == PSTEP_CHANGE && to != from) add_word(to ? on : off, to ? sizeof on : sizeof off, name);
    }
    if (on[0]) line(L.good, "Turns on", on);
    if (off[0]) line(L.faint, "Turns off", off);
    if (in[0]) line(L.good, "Shows in the sidebar", in);
    if (out[0]) line(L.faint, "Hides from the sidebar", out);
    bool wide = plan->step[PS_SIDE_SIZE] == PSTEP_CHANGE;
    snprintf(width, sizeof width, "The sidebar gets %s.", sizes[plan->to[PS_SIDE_SIZE] < SIDE_SIZES ? plan->to[PS_SIDE_SIZE] : SIDE_SIZES]);
    if (wide && plan->to[PS_SIDE_SIZE] >= SIDE_SIZES) snprintf(width, sizeof width, "The width you dragged comes back.");
    if (wide) line(part_hue(set, PS_SIDE_SIZE), "Sidebar width", width);
    if (kept[0]) line(L.warn, "Stays as you set it", kept);
    first_strip(set, plan);
    if (!on[0] && !off[0] && !in[0] && !out[0] && !wide && !kept[0] && plan->step[PS_GITFIRST] == PSTEP_SAME) line(L.faint, "No setting changes", "Only the order of Home can change.");
}

void ui_profiles_page(void) {
    ProfileSet chosen = ui_profiles_chosen();
    ProfilePlan plan, own;
    if (!S.draft) S.force = false;      /* its check box does not show without a profile: the values of the user stay */
    ui_profiles_plan(S.draft, S.force, &plan);
    ui_profiles_plan(S.draft, false, &own);
    bool dirty = S.draft != chosen || S.force;
    bare_text("Profiles", .font = app.display ? app.display : app.font, .size = 20, .weight = BARE_SEMIBOLD, .color = L.text,
              .shadow = L.text_shadow);
    bare_text("Choose what you use this PC for. Profiles set what shows first, and every feature stays.",
              .font = app.font, .size = 12, .color = L.muted, .shadow = L.text_shadow);
    float w = bare_this().rect.w - 32;          /* the page without its padding */
    if (w < 300) w = 300;
    bare_column(.width = BARE_GROW, .padding = 4, .radius = L.liquid ? 14.0f : 6.0f, .color = L.liquid ? BARE_RGBA(255, 255, 255, L.dark ? 10 : 60) : L.panel,
                .border = 1, .border_color = L.hairline) {
        ui_settings_note("Profiles", "Everyday, Programmer, Media fan, Creator, Student or office, Gamer, Power user.");
        list("pf_set", 42, true);
    }
    bare_column(.width = BARE_GROW, .pad = { 10, 14, 12, 14 }, .gap = 6, .radius = L.liquid ? 14.0f : 6.0f,
                .color = L.liquid ? BARE_RGBA(255, 255, 255, L.dark ? 10 : 60) : L.panel, .border = 1, .border_color = L.hairline) {
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {    /* above the words: the buttons are always in view */
            bare_text(dirty ? "What changes" : "On now", .font = app.font, .size = 13.5f, .weight = BARE_SEMIBOLD, .color = L.text, .nowrap = true,
                      .shadow = L.text_shadow);
            bare_box(.width = BARE_GROW, .height = 1);
            if (chosen && !dirty && ui_button(BARE_ID("pf_none"), 0, "Use no profile", true, false).clicked) S.draft = 0;
            if (dirty && ui_button(BARE_ID("pf_cancel"), 0, "Cancel", true, false).clicked) ui_profiles_page_reset();
            if (ui_button(BARE_ID("pf_apply"), 0, S.draft || !chosen ? "Use these" : "Go back", dirty, true).clicked) {
                ui_profiles_apply(S.draft, S.force);
                S.force = false;
            }
        }
        if (dirty) changes(S.draft, &plan);
        else if (!chosen) line(L.faint, "No profile is on", "Conqueror uses its own start values and what you set yourself.");
        else words(chosen);
        if (dirty && !S.draft && chosen)
            bare_text("Without a profile, the settings from before your first profile come back.", .font = app.font, .size = 12, .color = L.muted);
        if (own.kept && S.draft)
            bare_row(.id = BARE_ID("pf_force"), .gap = 10, .pad = { 5, 8, 5, 6 }, .align = BARE_CENTER, .radius = L.r_control, .focusable = true,
                     .hover = { .color = L.hover }, .animate = L.fast,
                     .a11y = { .role = BARE_ROLE_CHECKBOX, .label = "Also change what I set myself", .checked = S.force }) {
                BareState s = bare_this();
                if (s.clicked || (s.focused && (bare_key_pressed(BARE_KEY_SPACE) || bare_key_pressed(BARE_KEY_ENTER)))) S.force = !S.force;
                bare_stack(.width = 18, .height = 18, .radius = L.liquid ? 5.0f : 3.0f, .align = BARE_CENTER, .color = S.force ? L.accent : BARE_CLEAR,
                           .border = S.force ? 0.0f : 1.5f, .border_color = L.faint, .passthrough = true)
                    if (S.force) ui_icon(IC_CHECK, 11, L.on_accent);
                bare_text("Also change what I set myself", .font = app.font, .size = 12.5f, .color = L.text, .nowrap = true);
            }
    }
    model(S.draft, S.force, w, 230);
}
