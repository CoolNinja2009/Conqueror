/* ui_theme.c: see ui_theme.h.
 *
 * The theme in use is kept as text in the settings (theme.text), next to its file in <state folder>\themes. A start reads
 * the file first. When the file is gone or wrong, the kept text still works, so the window opens as the user left it.
 * A theme that stops Conqueror two times before it ran for three seconds is left out at the third start.
 *
 * A change of the theme changes colours, sizes and forms only. Tabs, selection, focus and jobs are in other state, so
 * nothing there has to be saved or put back. */
#include "app.h"
#include "ui_theme.h"
#include "ui_settings.h"
#include "ui_commands.h"
#include "db.h"
#include "plat/plat_spare.h"
#include "picker.h"
#include "themes_builtin.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define USER_MAX 60

typedef struct Entry { Theme t; ThemeIssues issues; bool ok; wchar_t file[ADDR_MAX]; } Entry;

static Entry *user[USER_MAX];
static int users;
static bool list_read;
static struct { bool set, has; Appearance style; Theme theme; } before;      /* for Go back */
static char save_name[81];
static int confirm = -1;                      /* the card that asks "Delete it?" */
static struct { wchar_t path[ADDR_MAX]; uint64_t written; double next; ThemeIssues issues; bool ok; } trying;
static bool starting;                         /* the start check still runs */

const Theme *ui_theme_builtin(const char *id) {
    static Theme t[countof(builtin_themes)];
    static bool read;
    if (!read) {
        read = true;
        for (int i = 0; i < countof(builtin_themes); i++) theme_parse(builtin_themes[i].text, builtin_themes[i].len, &t[i], NULL);
    }
    for (int i = 0; i < countof(builtin_themes); i++) if (!strcmp(builtin_themes[i].id, id)) return &t[i];
    return NULL;
}

/* ---- files --------------------------------------------------------------------------------------------------- */

const wchar_t *ui_theme_folder(void) {
    static wchar_t dir[ADDR_MAX];
    if (!dir[0]) {
        db_state_dir(dir, ADDR_MAX - 16);
        wcscat(dir, PLAT_SEPW L"themes");
    }
    plat_make_dirs(dir);
    return dir;
}

static char *read_file(const wchar_t *path, size_t *len) {
    wchar_t api[ADDR_MAX];
    path_for_api(api, ADDR_MAX, path);
    PlatFile *f = plat_file_open(api, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    uint64_t size = 0;
    char *buf = NULL;
    if (f && plat_file_size(f, &size) && size <= THEME_FILE_MAX && (buf = malloc((size_t)size + 1)) != NULL) {
        if (plat_file_read_all(f, buf, (size_t)size)) buf[size] = 0, *len = (size_t)size;
        else { free(buf); buf = NULL; }
    }
    if (f) plat_file_close(f);
    return buf;
}

static bool write_file(const wchar_t *path, const char *text) {
    wchar_t api[ADDR_MAX], tmp[ADDR_MAX];
    path_for_api(api, ADDR_MAX, path);
    if (swprintf(tmp, ADDR_MAX, L"%ls.tmp", api) < 0) return false;
    PlatFile *f = plat_file_open(tmp, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
    if (!f) return false;
    bool ok = plat_file_write_all(f, text, strlen(text));
    plat_file_close(f);
    if (ok) ok = plat_move(tmp, api, PLAT_MOVE_REPLACE);
    if (!ok) plat_delete_file(tmp);
    return ok;
}

static ThemeColour tc(BareColor c) { return (ThemeColour){ c.r, c.g, c.b, c.a }; }

/* Text that nobody can read is an error: the user could not find the way back. Low contrast is a warning. */
static void check_contrast(const Theme *t, ThemeIssues *is) {
    bool dark_now = app.dark, contrast_now = app.high_contrast;
    app.high_contrast = false;
    for (int m = 0; m < 2; m++) {
        if ((t->mode == THEME_MODE_DARK && m) || (t->mode == THEME_MODE_LIGHT && !m)) continue;
        app.dark = !m;
        Look l = look_build((Appearance)t->base, t);
        const char *mode = m ? "light" : "dark";
        BareColor panel = l.liquid && l.part[TP_BACKDROP] == 0 ? l.glass_panel.tint : l.panel;
        if (l.sheet && panel.a < 200) panel = l.window;
        BareColor menu = l.liquid ? l.glass_menu.tint : l.bar;
        struct { const char *text, *on; BareColor t, s, u; } pair[] = {
            { "text", "panel", l.text, panel, l.window }, { "text", "sidebar", l.text, l.liquid && l.part[TP_BACKDROP] == 0 ? panel : l.side, l.window },
            { "text", "menu", l.text, menu, l.window }, { "text", "selection", l.text, l.sel, panel.a > 200 ? panel : l.window },
            { "text", "field", l.text, l.field, panel.a > 200 ? panel : l.window }, { "muted", "panel", l.muted, panel, l.window },
            { "accent", "panel", l.accent, panel, l.window },
        };
        for (int i = 0; i < countof(pair); i++) {
            pair[i].u.a = 255;
            double c = theme_contrast(tc(pair[i].t), tc(pair[i].s), tc(pair[i].u));
            bool body = !strcmp(pair[i].text, "text");
            char where[64];
            snprintf(where, sizeof where, "%s on %s", pair[i].text, pair[i].on);
            if (body && c < 2.5) theme_issue(is, true, where, "This text is not readable in %s mode. The contrast is %.1f:1.", mode, c);
            else if (c < (body ? 4.5 : 3) && (strcmp(pair[i].text, "accent") || theme_colour(t, TC_ACCENT, app.dark)))   /* the accent of Windows is not the work of the author */ theme_issue(is, false, where, "The contrast in %s mode is %.1f:1. Use %s or more.", mode, c, body ? "4.5:1" : "3:1");
        }
    }
    app.dark = dark_now;
    app.high_contrast = contrast_now;
}

static bool load_file(const wchar_t *path, Theme *t, ThemeIssues *is) {
    size_t len = 0;
    char *text = read_file(path, &len);
    if (!text) {
        memset(is, 0, sizeof *is);
        theme_issue(is, true, "file", "Couldn't read this file, or it is larger than 128 KB.");
        return false;
    }
    bool ok = theme_parse(text, len, t, is);
    free(text);
    if (ok) check_contrast(t, is);
    return is->errors == 0;
}

static const ThemeIssue *first_error(const ThemeIssues *is) {
    for (int i = 0; i < is->count; i++) if (is->at[i].error) return &is->at[i];
    return is->count ? &is->at[0] : NULL;
}

static void tell(const char *what, const ThemeIssues *is) {
    const ThemeIssue *e = first_error(is);
    if (e) app_toast("%s %s: %s", what, e->where, e->text);
}

static void read_list(void) {
    if (list_read) return;
    list_read = true;
    for (int i = 0; i < users; i++) free(user[i]);
    users = 0;
    PlatDir *d = plat_dir_open(ui_theme_folder(), 0);
    PlatDirEntry e;
    while (d && plat_dir_next(d, &e) && users < USER_MAX) {
        size_t n = wcslen(e.name);
        if ((e.attrs & PLAT_ATTR_DIRECTORY) || n < 9 || _wcsicmp(e.name + n - 8, L".cqtheme")) continue;
        Entry *u = calloc(1, sizeof *u);
        if (!u) break;
        swprintf(u->file, ADDR_MAX, L"%ls" PLAT_SEPW L"%ls", ui_theme_folder(), e.name);
        u->ok = load_file(u->file, &u->t, &u->issues);
        if (!u->t.name[0]) u8_from_w(u->t.name, sizeof u->t.name, e.name, -1);
        user[users++] = u;
    }
    if (d) plat_dir_close(d);
}

static void path_of(const char *id, wchar_t *out) {
    wchar_t w[THEME_ID_MAX];
    w_from_u8(w, THEME_ID_MAX, id, -1);
    swprintf(out, ADDR_MAX, L"%ls" PLAT_SEPW L"%ls.cqtheme", ui_theme_folder(), w);
}

static bool id_taken(const char *id) {
    static const char *const styles[] = { "liquid", "normal" };
    wchar_t path[ADDR_MAX];
    path_of(id, path);
    return ui_theme_builtin(id) || !strcmp(id, styles[0]) || !strcmp(id, styles[1]) || plat_attrs(path) != PLAT_ATTR_INVALID;
}

/* Copies at most max bytes of a name, and never cuts a character in two. */
static void copy_name(char *out, size_t cap, const char *name, size_t max) {
    size_t n = strlen(name);
    if (max > cap - 1) max = cap - 1;
    if (n > max) for (n = max; n && ((unsigned char)name[n] & 0xC0) == 0x80; n--) {}
    memcpy(out, name, n);
    out[n] = 0;
}

/* A theme never replaces another one: a second "ember" becomes "ember-2". */
static void free_id(Theme *t) {
    char base[THEME_ID_MAX];
    snprintf(base, sizeof base, "%.36s", t->id);
    for (int i = 2; id_taken(t->id) && i < 1000; i++) snprintf(t->id, sizeof t->id, "%s-%d", base, i);
}

static bool store(const Theme *t) {
    char *text = malloc(THEME_FILE_MAX);
    wchar_t path[ADDR_MAX];
    path_of(t->id, path);
    bool ok = text && theme_write(t, text, THEME_FILE_MAX) && write_file(path, text);
    free(text);
    list_read = false;
    return ok;
}

/* ---- use ----------------------------------------------------------------------------------------------------- */

static void keep(const Theme *t) {
    char *text = malloc(THEME_FILE_MAX);
    if (text && theme_write(t, text, THEME_FILE_MAX)) {
        db_set_text("theme.text", text);
        db_set_text("theme.id", t->id);
    }
    free(text);
}

static void remember(void) {
    before.set = true;
    before.style = app.appear;
    before.has = look_theme() != NULL;
    if (before.has) before.theme = *look_theme();
}

static void apply(const Theme *t) {
    look_set_theme(t);
    keep(t);
}

void ui_theme_off(void) {
    remember();
    trying.path[0] = 0;
    db_unset("theme.text");
    db_unset("theme.id");
}

bool ui_theme_undo(void) {
    if (!before.set) { app_toast("There is no earlier appearance to go back to."); return false; }
    struct { bool has; Appearance style; } to = { before.has, before.style };
    static Theme theme;
    if (to.has) theme = before.theme;
    remember();
    trying.path[0] = 0;
    if (to.has) apply(&theme);
    else { db_unset("theme.text"); db_unset("theme.id"); look_choose(to.style); }
    return true;
}

bool ui_theme_use(const char *name) {
    static const struct { const char *name; int cmd; } styles[] = { { "liquid", UC_LIQUID }, { "normal", UC_NORMAL }, { "nexus", UC_NEXUS } };
    for (int i = 0; i < countof(styles); i++) if (!_stricmp(name, styles[i].name)) return ui_cmd(styles[i].cmd, active_tab());
    const Theme *t = NULL;
    for (int i = 0; i < countof(builtin_themes) && !t; i++) {
        const Theme *b = ui_theme_builtin(builtin_themes[i].id);
        if (b && (!_stricmp(b->id, name) || !_stricmp(b->name, name))) t = b;
    }
    list_read = false;
    read_list();
    for (int i = 0; i < users && !t; i++) {
        if (_stricmp(user[i]->t.id, name) && _stricmp(user[i]->t.name, name)) continue;
        if (!user[i]->ok) { tell("Couldn't use this theme.", &user[i]->issues); return false; }
        t = &user[i]->t;
    }
    if (!t) { app_toast("There is no theme with the name \"%s\". Settings > Appearance shows them all.", name); return false; }
    remember();
    trying.path[0] = 0;
    apply(t);
    return true;
}

bool ui_theme_try(const wchar_t *path) {
    static Theme t;
    trying.ok = load_file(path, &t, &trying.issues);
    PlatStat st;
    if (plat_path_cmp(trying.path, path)) remember();
    wcsncpy(trying.path, path, ADDR_MAX - 1);
    trying.written = plat_stat(path, &st) ? st.written : 0;
    trying.next = bare_time() + 0.5;
    if (!trying.ok) { tell("The theme has an error.", &trying.issues); return false; }
    look_set_theme(&t);      /* the settings keep the old theme: a restart goes back to it */
    app_toast(trying.issues.count ? "%s, with %d warnings. Settings > Appearance shows them." : "%s", t.name, trying.issues.count);
    return true;
}

bool ui_theme_import(const wchar_t *path) {
    wchar_t chosen[ADDR_MAX];
    if (!path) {
        static const PlatFileType types[] = { { L"Conqueror themes", L"*.cqtheme;*.json" } };
        if (!picker_one(NULL, false, L"Import a theme", types, 1, chosen, ADDR_MAX)) return false;
        path = chosen;
    }
    static Theme t;
    ThemeIssues is;
    if (!load_file(path, &t, &is)) { tell("Couldn't import the theme.", &is); return false; }
    free_id(&t);
    if (!store(&t)) { app_toast("Couldn't write to the themes folder."); return false; }
    remember();
    trying.path[0] = 0;
    apply(&t);
    app_toast("Imported %s.", t.name);
    return true;
}

/* The theme in use, or an empty one on the built-in appearance. */
static Theme current(void) {
    Theme t;
    if (look_theme()) return *look_theme();
    theme_init(&t);
    t.base = (ThemeBase)app.appear;
    return t;
}

bool ui_theme_save(const char *name) {
    while (*name == ' ') name++;
    Theme t = current();
    copy_name(t.name, sizeof t.name, name, sizeof t.name - 1);
    if (!t.name[0]) { app_toast("Enter a name for the theme."); return false; }
    theme_id_from_name(t.name, t.id, sizeof t.id);
    free_id(&t);
    t.author[0] = t.description[0] = 0;
    snprintf(t.version, sizeof t.version, "1.0");
    if (!store(&t)) { app_toast("Couldn't write to the themes folder."); return false; }
    trying.path[0] = 0;
    apply(&t);
    save_name[0] = 0;
    app_toast("Saved the theme %s.", t.name);
    return true;
}

bool ui_theme_export(void) {
    Theme t = current();
    if (!t.name[0]) { snprintf(t.name, sizeof t.name, "My theme"); snprintf(t.id, sizeof t.id, "my-theme"); }
    PlatChar *dir = plat_known_folder(PLAT_FOLDER_DOWNLOADS, 0);
    char *text = malloc(THEME_FILE_MAX);
    wchar_t path[ADDR_MAX], id[THEME_ID_MAX];
    w_from_u8(id, THEME_ID_MAX, t.id, -1);
    bool ok = dir && text && theme_write(&t, text, THEME_FILE_MAX);
    for (int i = 1; ok && i < 1000; i++) {
        if (i == 1) swprintf(path, ADDR_MAX, L"%ls" PLAT_SEPW L"%ls.cqtheme", dir, id);
        else swprintf(path, ADDR_MAX, L"%ls" PLAT_SEPW L"%ls (%d).cqtheme", dir, id, i);
        if (plat_attrs(path) == PLAT_ATTR_INVALID) { ok = write_file(path, text); break; }
    }
    char leaf[128];
    if (ok) u8_from_w(leaf, sizeof leaf, path_leaf(path), -1);     /* without a Downloads folder there is no path */
    if (ok) app_toast("Saved %s in Downloads.", leaf);
    else app_toast("Couldn't write the theme to Downloads.");
    free(text);
    free(dir);
    return ok;
}

static char notice[200];   /* what went wrong at the start; the first frames show it, because the window is not there yet */

void ui_theme_load(void) {
    static char text[THEME_FILE_MAX];
    char id[THEME_ID_MAX];
    const char *forced = getenv("CONQUEROR_APPEARANCE");   /* a capture with a look of its own */
    if ((forced && forced[0]) || !db_get_text("theme.text", text, sizeof text)) return;
    if (!db_get_text("theme.id", id, sizeof id)) id[0] = 0;
    static Theme t;
    ThemeIssues is;
    wchar_t path[ADDR_MAX];
    int tries = (int)db_get_int("theme.starts", 0);
    if (!picker_active()) {
        wchar_t exe[PLAT_PATH_MAX];
        /* Three windows that open in the same three seconds are no crash: the ones before still run. */
        bool others = tries >= 2 && plat_exe_path(exe, countof(exe)) > 0 && plat_proc_other_runs(exe);
        if (tries >= 2 && !others) {
            snprintf(notice, sizeof notice, "Conqueror stopped twice with the theme \"%s\", so the built-in appearance is in use.", id);
            db_unset("theme.text");
            db_unset("theme.id");
            db_unset("theme.starts");
            return;
        }
        db_set_int("theme.starts", tries + 1);
        db_flush();
        starting = true;
    }
    bool ok = false;
    if (theme_id_ok(id)) {
        path_of(id, path);
        if (plat_attrs(path) != PLAT_ATTR_INVALID && !(ok = load_file(path, &t, &is)))
            snprintf(notice, sizeof notice, "The theme file \"%s\" has an error, so the last one that worked is in use.", id);
    }
    /* A built-in theme is always the one of this version. The saved text can be from an older version. (A changed
     * theme has an ID of its own, so nothing that the user set is lost.) */
    const Theme *own = !ok && theme_id_ok(id) ? ui_theme_builtin(id) : NULL;
    if (own) { t = *own; ok = true; }
    if (!ok) ok = theme_parse(text, strlen(text), &t, &is);
    if (ok) { look_set_theme(&t); look_apply_pending(); }
}

void ui_theme_frame(void) {
    if (notice[0] && bare_time() > 0.5) { app_toast("%s", notice); notice[0] = 0; }
    else if (notice[0]) bare_wake_in(0.6f);
    if (starting && bare_time() > 3) { starting = false; db_unset("theme.starts"); }
    else if (starting) bare_wake_in(3.1f);
    if (trying.path[0]) {   /* the author saves the file: show it */
        bare_wake_in(0.6f);
        if (bare_time() < trying.next) return;
        trying.next = bare_time() + 0.5;
        PlatStat st;
        if (plat_stat(trying.path, &st) && st.written != trying.written) {
            wchar_t path[ADDR_MAX];
            wcscpy(path, trying.path);
            ui_theme_try(path);
        }
    }
}

void ui_theme_quit(void) {      /* a normal end is no crash */
    if (starting) { starting = false; db_unset("theme.starts"); }
}

static void start_note(wchar_t *out) {
    db_state_dir(out, ADDR_MAX - 16);
    wcscat(out, PLAT_SEPW L"processor");
}

bool ui_theme_starts_on_processor(void) {
    const char *forced = getenv("CONQUEROR_APPEARANCE");
    if (forced && !strncmp(forced, "theme-", 6)) {
        char id[THEME_ID_MAX] = "";
        sscanf(forced + 6, "%40[^ ]", id);
        const Theme *t = ui_theme_builtin(id);
        return t && t->part[TP_DRAWING] == 1;
    }
    if (forced && forced[0]) return false;
    wchar_t path[ADDR_MAX];
    start_note(path);
    return plat_attrs(path) != PLAT_ATTR_INVALID;
}

void ui_theme_note_start(void) {
    static int noted = -1;
    int now = look_draws_on_processor();
    if (now == noted || trying.path[0]) return;     /* a restart does not use the tried file */
    bool change = noted >= 0;
    if (noted < 0) noted = ui_theme_starts_on_processor();
    if (now == noted) return;
    noted = now;
    wchar_t path[ADDR_MAX];
    start_note(path);
    if (now) write_file(path, "");
    else plat_delete_file(path);
    if (change && app_fast_start()) {       /* the process that waits for the next start has the memory of the old look */
        plat_spare_quit();
        plat_spare_start();
    }
}

int ui_theme_check_file(const wchar_t *path) {
    static Theme t;
    ThemeIssues is;
    bool ok = load_file(path, &t, &is);
    char line[320];
    for (int i = 0; i < is.count; i++) {
        snprintf(line, sizeof line, "%s: %s: %s", is.at[i].error ? "error" : "warning", is.at[i].where, is.at[i].text);
        plat_shell_result(line);
    }
    snprintf(line, sizeof line, ok ? "%s: correct" : "%s: not usable", t.name[0] ? t.name : "theme");
    plat_shell_result(line);
    return ok ? 0 : 1;
}

/* ---- Settings > Appearance ------------------------------------------------------------------------------------ */

static BareColor solid(BareColor c, BareColor under) {
    float a = c.a / 255.0f;
    return BARE_RGB((int)(under.r + (c.r - under.r) * a), (int)(under.g + (c.g - under.g) * a), (int)(under.b + (c.b - under.b) * a));
}

static void line(float w, BareColor c) { bare_box(.width = w, .height = 4, .radius = 2, .color = c); }

/* A small window in the colours and forms of a look. */
static void picture(const Look *l, float w) {
    static const float sizes[] = { 78, 30, 58, 12, 44, 20, 8 };      /* the size lines of the rows */
    BareColor win = l->part[TP_BACKDROP] == 1 && l->liquid ? l->gradient[0] : l->window;
    win.a = 255;
    BareColor side = solid(l->glassy ? l->glass_side.tint : l->liquid && l->part[TP_BACKDROP] == 0 ? l->glass_panel.tint : l->side, win);
    BareColor panel = l->glassy ? win : solid(l->liquid && l->part[TP_BACKDROP] == 0 ? l->glass_panel.tint : l->panel, win);
    float r = l->liquid ? l->radius / 3 : 0, gap = l->liquid ? 5.0f : 0;
    bool right = l->part[TP_SIDEBAR] == 1;
    bare_row(.width = w, .height = 92, .padding = gap, .gap = l->liquid ? gap : 1, .radius = 8, .clip = true, .color = win, .passthrough = true) {
        for (int k = 0; k < 2; k++) {
            if ((k == 0) != right) {
                bare_column(.width = l->compact ? 34.0f : 42.0f, .height = BARE_GROW, .padding = l->compact ? 5.0f : 6.0f, .gap = l->compact ? 4.0f : 6.0f, .radius = r, .color = side) {
                    if (l->glassy)      /* the liquid in the glass */
                        bare_box(.position = BARE_ABSOLUTE, .anchor = BARE_BOTTOM_LEFT, .width = l->compact ? 34.0f : 42.0f, .height = 52,
                                 .radius = r, .color = solid(BARE_RGBA(l->accent.r, l->accent.g, l->accent.b, 60), side));
                    if (l->part[TP_DRIVES] == 1)
                        bare_box(.width = 18, .height = 18, .radius = 9, .border = 3, .border_color = l->accent);
                    for (int i = 0; i < (l->compact ? 7 : 3); i++) line(i == 1 ? 18.0f : 24.0f, i == 1 ? l->accent : l->muted);
                }
            } else {
                bare_column(.width = BARE_GROW, .height = BARE_GROW, .padding = 7, .gap = l->compact ? 2.0f : 6.0f, .radius = r, .color = panel) {
                    line(44, l->text);
                    if (l->part[TP_TILES] == 1) {
                        bare_row(.gap = 5) for (int i = 0; i < 3; i++) bare_box(.width = 25, .height = 19, .radius = 4, .color = l->hue[i * 2]);
                        bare_row(.gap = 5) for (int i = 0; i < 3; i++)
                            bare_box(.width = 25, .height = 19, .radius = 4, .color = solid(l->card, panel), .border = 1,
                                     .border_color = i == 1 ? l->accent : l->hairline);
                    } else {
                        for (int i = 0; i < (l->size_lines ? 6 : l->compact ? 7 : 4); i++) {
                            bare_row(.width = BARE_GROW, .height = l->compact ? 7.0f : 12.0f, .pad = { 0, 4, 0, 4 }, .gap = 5, .align = BARE_CENTER,
                                     .radius = l->r_control / 2, .color = i == 1 ? solid(l->sel, panel) : BARE_CLEAR) {
                                bare_box(.width = l->compact ? 4.0f : 7.0f, .height = l->compact ? 4.0f : 7.0f, .radius = 2, .color = l->hue[i % 5]);
                                line(i % 2 ? 40.0f : 54.0f, l->text);
                            }
                            if (l->size_lines) bare_row(.pad = { 0, 0, 0, 13 }) bare_box(.width = sizes[i], .height = 1, .color = i == 1 ? l->accent : l->faint);
                        }
                    }
                }
            }
        }
    }
}

enum { CARD_NONE, CARD_USE, CARD_DELETE };

static int card(int n, const char *name, const char *note, const Theme *t, Appearance style, bool on, const Entry *own) {
    int did = CARD_NONE;
    float w = 180;
    char label[200];
    snprintf(label, sizeof label, "%s. %s", name, note);
    bare_column(.id = BARE_IDI("theme_card", (uint32_t)n), .width = w, .padding = 8, .gap = 7, .radius = L.r_card, .color = L.card,
                .border = on ? 2.0f : 1.0f, .border_color = on ? L.accent : L.card_border, .hover = { .color = L.card_hover },
                .a11y = { .role = BARE_ROLE_RADIO, .label = label, .checked = on }, .focusable = true, .animate = L.fast) {
        BareState s = bare_this();
        bool inner = false;
        if (own && !own->ok) {
            const ThemeIssue *e = first_error(&own->issues);
            bare_column(.width = w - 16, .height = 92, .gap = 4, .clip = true) {
                bare_text("This theme has an error", .font = app.font, .size = 12, .weight = BARE_SEMIBOLD, .color = L.danger);
                if (e) bare_text(e->where, .font = app.font, .size = 11.5f, .color = L.text);
                if (e) bare_text(e->text, .font = app.font, .size = 11.5f, .color = L.muted, .max_lines = 3, .ellipsis = true);
            }
        } else {
            Look l = look_build(style, t);
            picture(&l, w - 16);
        }
        bare_row(.width = BARE_GROW, .height = 26, .gap = 6, .align = BARE_CENTER) {
            if (on) ui_icon(IC_CHECK, 11, L.accent);
            bare_row(.width = BARE_GROW) bare_text(name, .font = app.font, .size = 13, .color = L.text, .nowrap = true, .ellipsis = true);
            if (own && confirm == n) {
                BareState y = ui_button(BARE_IDI("theme_del_yes", (uint32_t)n), 0, "Delete", true, false);
                inner = y.hovered || y.focused;
                if (y.clicked) did = CARD_DELETE;
            } else if (own) {
                BareState x = ui_icon_button(BARE_IDI("theme_del", (uint32_t)n), IC_DELETE, true, "Delete this theme");
                inner = x.hovered || x.focused;
                if (x.clicked) confirm = n;
            }
        }
        if (!inner && (s.clicked || (s.focused && (bare_key_pressed(BARE_KEY_ENTER) || bare_key_pressed(BARE_KEY_SPACE)))))
            did = CARD_USE;
    }
    return did;
}

static void label(const char *text) {
    bare_row(.width = 118) {
        ui_settings_note(text, NULL);
        bare_text(text, .font = app.font, .size = 13, .color = L.text, .nowrap = true);
    }
}

/* One setting with a few choices. Returns the chosen one, or -1. */
static int pick(const char *id, const char *title, const char *const *names, int n, int now) {
    int did = -1;
    bare_row(.width = BARE_GROW, .gap = 6, .align = BARE_CENTER, .a11y = { .role = BARE_ROLE_GROUP, .label = title }) {
        label(title);
        for (int i = 0; i < n; i++) {
            bool on = i == now;
            bare_row(.id = BARE_IDI(id, (uint32_t)i), .pad = { 5, 12, 5, 12 }, .radius = L.r_control, .border = 1,
                     .color = on ? L.accent_soft : BARE_CLEAR, .border_color = on ? L.accent : L.field_border,
                     .hover = { .color = on ? L.accent_soft : L.hover }, .focusable = true, .animate = L.fast,
                     .a11y = { .role = BARE_ROLE_RADIO, .label = names[i], .checked = on, .index = i + 1, .count = n }) {
                BareState s = bare_this();
                if (s.clicked || (s.focused && (bare_key_pressed(BARE_KEY_ENTER) || bare_key_pressed(BARE_KEY_SPACE)))) did = i;
                bare_text(names[i], .font = app.font, .size = 12.5f, .color = L.text, .nowrap = true);
            }
        }
    }
    return did;
}

static bool id_saved(const char *id) {
    for (int i = 0; i < users; i++) if (!strcmp(user[i]->t.id, id)) return true;
    return false;
}

static void edited(Theme *t) {
    if (!look_theme()) { t->id[0] = 0; snprintf(t->name, sizeof t->name, "My theme"); snprintf(t->id, sizeof t->id, "my-theme"); remember(); }
    if (ui_theme_builtin(t->id)) {   /* a changed copy, not the built-in one */
        remember();
        snprintf(t->name, sizeof t->name, "My theme");
        snprintf(t->id, sizeof t->id, "my-theme");
        t->author[0] = t->description[0] = 0;
    } else if (id_taken(t->id)) {    /* the file of a saved theme stays as it is until Save */
        remember();
        char name[81];
        copy_name(name, sizeof name, t->name, 70);
        strcat(name, " (changed)");
        snprintf(t->name, sizeof t->name, "%s", name);
        theme_id_from_name(name, t->id, sizeof t->id);
    }
    free_id(t);     /* the file of a theme with this id would replace the change at the next start */
    trying.path[0] = 0;     /* the change is kept, so the next save of a tried file must not replace it */
    apply(t);
}

static void number(Theme *t, ThemeNumberId id, float v) { t->has_num[id] = true; t->num[id] = v; }

static void change(void) {
    static const ThemeColour accents[] = { { 0, 0, 0, 0 }, { 0x3B, 0x82, 0xF6, 255 }, { 0x14, 0xA3, 0x8B, 255 }, { 0x4C, 0xA6, 0x3A, 255 },
                                           { 0xE0, 0x8A, 0x1E, 255 }, { 0xD9, 0x5B, 0x43, 255 }, { 0xD6, 0x4F, 0x8C, 255 }, { 0x8B, 0x6C, 0xF0, 255 } };
    static const char *const accent_names[] = { "From " W_OS, "Blue", "Teal", "Green", "Amber", "Red", "Pink", "Violet" };
    Theme t = current();
    bool did = false;
    const ThemeColour *now = theme_colour(&t, TC_ACCENT, L.dark);
    bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER, .a11y = { .role = BARE_ROLE_GROUP, .label = "Accent color" }) {
        label("Accent color");
        for (int i = 0; i < countof(accents); i++) {
            BareColor c = i ? BARE_RGB(accents[i].r, accents[i].g, accents[i].b) : shell_accent();
            bool on = i ? now && now->r == accents[i].r && now->g == accents[i].g && now->b == accents[i].b : !now && app.appear != APPEAR_NEXUS;
            bare_stack(.id = BARE_IDI("theme_accent", (uint32_t)i), .width = 28, .height = 28, .radius = 14, .align = BARE_CENTER,
                       .border = 2, .border_color = on ? L.text : BARE_CLEAR, .hover = { .color = L.hover }, .focusable = true,
                       .a11y = { .role = BARE_ROLE_RADIO, .label = accent_names[i], .checked = on, .index = i + 1, .count = countof(accents) }) {
                BareState s = bare_this();
                bare_stack(.width = 20, .height = 20, .radius = 10, .color = c, .align = BARE_CENTER, .passthrough = true) {
                    if (!i) bare_text(W_OS_LETTER, .font = app.font, .size = 11, .weight = BARE_SEMIBOLD, .color = BARE_WHITE);
                }
                if (s.clicked || (s.focused && (bare_key_pressed(BARE_KEY_ENTER) || bare_key_pressed(BARE_KEY_SPACE)))) {
                    did = true;
                    t.colours[1].has[TC_ACCENT] = t.colours[2].has[TC_ACCENT] = false;
                    /* the colours that follow the accent */
                    static const ThemeColourId follow[] = { TC_ON_ACCENT, TC_SEL, TC_SEL_HOVER, TC_SEL_BORDER, TC_ACCENT_SOFT, TC_RAIL, TC_SEL_GLOW };
                    for (int k = 0; k < 3; k++) for (int f = 0; f < countof(follow); f++) t.colours[k].has[follow[f]] = false;
                    t.colours[0].has[TC_ACCENT] = i > 0 || app.appear == APPEAR_NEXUS;
                    t.colours[0].c[TC_ACCENT] = i ? accents[i] : tc(c);
                }
            }
        }
    }
    static const char *const corners[] = { "Square", "Small", "Round" }, *const rows[] = { "Low", "Normal", "High" },
                      *const texts[] = { "Small", "Normal", "Large" }, *const sides[] = { "Left", "Right" },
                      *const tiles[] = { "Icons", "Cards" }, *const paths[] = { "Title and path", "Path only" },
                      *const backs[] = { "Desktop", "Gradient", "Plain color" }, *const drawing[] = { "Graphics card", "Processor (less memory)" };
    int v = pick("theme_corner", "Corners", corners, 3, L.r_card < 3 ? 0 : L.r_card < 10 ? 1 : 2);
    if (v >= 0) {
        static const float panel[] = { 2, 10, 20 }, small[] = { 1, 6, 14 }, ctl[] = { 1, 5, 10 }, chip[] = { 1, 3, 6 };
        number(&t, TN_RADIUS, app.appear == APPEAR_NORMAL ? 0 : panel[v]);
        number(&t, TN_R_CARD, small[v]); number(&t, TN_R_CONTROL, ctl[v]); number(&t, TN_R_CHIP, chip[v]);
        did = true;
    }
    float mid = app.appear == APPEAR_NORMAL ? 30.0f : 38.0f;
    if ((v = pick("theme_row", "Row height", rows, 3, L.row_h < mid - 2 ? 0 : L.row_h > mid + 2 ? 2 : 1)) >= 0) {
        number(&t, TN_ROW, mid + (v - 1) * (v ? 8.0f : 6.0f));
        number(&t, TN_SIDE_ROW, 34.0f + (v - 1) * 6.0f);
        did = true;
    }
    if ((v = pick("theme_text", "Text size", texts, 3, L.font < 12 ? 0 : L.font > 14 ? 2 : 1)) >= 0) {
        static const float size[] = { 11.5f, 13, 15 };
        number(&t, TN_FONT, size[v]);
        number(&t, TN_CAPTION, v == 2 ? 13.5f : 12);
        if (v == 2 && L.row_h < 34) number(&t, TN_ROW, 34);
        did = true;
    }
    if ((v = pick("theme_side", "Sidebar", sides, 2, L.part[TP_SIDEBAR])) >= 0) { t.part[TP_SIDEBAR] = v; did = true; }
    if ((v = pick("theme_tiles", "Large icons", tiles, 2, L.part[TP_TILES])) >= 0) { t.part[TP_TILES] = v; did = true; }
    if (app.appear != APPEAR_NORMAL) {
        if ((v = pick("theme_path", "Header", paths, 2, L.part[TP_HEADER])) >= 0) { t.part[TP_HEADER] = v; did = true; }
        if ((v = pick("theme_back", "Background", backs, 3, L.part[TP_BACKDROP])) >= 0) {
            t.part[TP_BACKDROP] = v;
            if (v == 1 && !t.has_gradient && app.appear != APPEAR_NEXUS) {   /* from the accent to the window colour */
                BareColor a = L.accent, w = L.window;
                for (int i = 0; i < 4; i++) {
                    float m = i == 0 ? 0.35f : i == 3 ? 0.22f : 0.06f;
                    t.gradient[i] = (ThemeColour){ (uint8_t)(w.r + (a.r - w.r) * m), (uint8_t)(w.g + (a.g - w.g) * m), (uint8_t)(w.b + (a.b - w.b) * m), 255 };
                }
                t.has_gradient = true;
            }
            did = true;
        }
    }
#ifdef _WIN32      /* bare_window_cpu does nothing on the other systems */
    if (!L.glassy && (v = pick("theme_drawing", "Drawing", drawing, 2, look_draws_on_processor())) >= 0) { t.part[TP_DRAWING] = v; did = true; }
#else
    (void)drawing;
#endif
    if (did) edited(&t);
}

void ui_theme_page(void) {
    read_list();
    const Theme *now = look_theme();
    static const struct { const char *name, *note; int cmd; Appearance style; } styles[] = {
        { "Liquid", "Glass over the desktop", UC_LIQUID, APPEAR_LIQUID },
        { "Normal", W_NORMAL_IS, UC_NORMAL, APPEAR_NORMAL },
        { "Nexus", "A dark workspace", UC_NEXUS, APPEAR_NEXUS },
    };
    int total = 3 + countof(builtin_themes) + users, n = 0, built = 0;
    char remove[THEME_ID_MAX] = "";
    int remove_at = -1;
    bare_column(.width = BARE_GROW, .gap = 10, .a11y = { .role = BARE_ROLE_GROUP, .label = "Themes" }) {
        ui_settings_note("Themes", "Liquid, Normal, Nexus, Compact, Ember, Ink, Paper and your own.");
        while (n < total) {
            bare_row(.width = BARE_GROW, .gap = 10) {
                for (int col = 0; col < 3 && n < total;) {
                    int i = n++;
                    if (i < 3) {
                        if (card(i, styles[i].name, styles[i].note, NULL, styles[i].style, !now && app.appear == styles[i].style, NULL) == CARD_USE)
                            ui_cmd(styles[i].cmd, active_tab());
                    } else if ((built = i - 3) < countof(builtin_themes)) {
                        const Theme *t = ui_theme_builtin(builtin_themes[built].id);
                        if (!t || !strcmp(t->id, "nexus")) continue;
                        if (card(i, t->name, t->description, t, (Appearance)t->base, now && !strcmp(now->id, t->id), NULL) == CARD_USE) {
                            const char *a[] = { t->id };
                            ui_cmd_run(UC_THEME_USE, active_tab(), a, 1, NULL, 0);
                        }
                    } else if (built - countof(builtin_themes) < users) {   /* a card above can read the list again */
                        const Entry *u = user[built - countof(builtin_themes)];
                        int did = card(i, u->t.name, u->t.description, &u->t, (Appearance)u->t.base, now && !strcmp(now->id, u->t.id), u);
                        if (did == CARD_USE && u->ok) { remember(); trying.path[0] = 0; apply(&u->t); }
                        if (did == CARD_DELETE) { snprintf(remove, sizeof remove, "%s", u->t.id); remove_at = built - countof(builtin_themes); }
                    }
                    col++;
                }
            }
        }
    }
    if (remove_at >= 0) {   /* a theme that is in use stays in use, from the kept text */
        if (!plat_delete_file(user[remove_at]->file)) app_toast("Couldn't delete this theme.");
        confirm = -1;
        list_read = false;
    }
    bare_row(.gap = 8) {
        if (ui_button(BARE_ID("theme_import"), IC_OPEN, "Import\xE2\x80\xA6", true, false).clicked) ui_cmd(UC_THEME_IMPORT, active_tab());
        if (ui_button(BARE_ID("theme_export"), IC_SHARE, "Export this theme", true, false).clicked) ui_cmd(UC_THEME_EXPORT, active_tab());
        if (before.set && ui_button(BARE_ID("theme_undo"), IC_BACK, "Go back", true, false).clicked) ui_cmd(UC_THEME_UNDO, active_tab());
    }
    if (now) {
        char use[200];
        bool kept = ui_theme_builtin(now->id) || id_saved(now->id);
        snprintf(use, sizeof use, trying.path[0] ? "In use: %s, a file that you're trying." : kept ? "In use: %s." : "In use: %s. Give it a name below to keep it in the list.", now->name);
        bare_text(use, .font = app.font, .size = 12.5f, .color = L.muted);
    }
    if (trying.path[0] && trying.issues.count) {
        bare_column(.width = BARE_GROW, .padding = 12, .gap = 4, .radius = L.r_card, .color = L.card, .border = 1, .border_color = L.warn) {
            bare_text(trying.ok ? "Warnings in the theme that you're trying" : "The theme that you're trying has an error. The last correct one stays.",
                      .font = app.font, .size = 13, .weight = BARE_SEMIBOLD, .color = L.text);
            for (int i = 0; i < trying.issues.count; i++) {
                char row[260];
                snprintf(row, sizeof row, "%s: %s", trying.issues.at[i].where, trying.issues.at[i].text);
                bare_text(row, .font = app.font, .size = 12, .color = trying.issues.at[i].error ? L.danger : L.muted);
            }
        }
    }
    if (app.high_contrast) {
        bare_text("High contrast is on in " W_OS ", so its colors are in use.", .font = app.font, .size = 12.5f, .color = L.muted);
        return;
    }
    bare_column(.width = BARE_GROW, .padding = 14, .gap = 10, .radius = L.liquid ? 14.0f : 6.0f, .color = L.card, .border = 1, .border_color = L.card_border) {
        bare_text("Change it", .font = app.font, .size = 14, .weight = BARE_SEMIBOLD, .color = L.text);
        change();
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            label("Save as");
            BareBox box = { .padding = 7, .radius = L.r_control, .color = L.field, .border = 1, .border_color = L.field_border };
            BareState f = bare_input(save_name, sizeof save_name, .id = BARE_ID("theme_name"), .style = &box, .width = 220, .caret = L.accent,
                                     .placeholder = "Theme name", .label = "Theme name");
            bool enter = f.focused && bare_key_pressed(BARE_KEY_ENTER);
            if ((ui_button(BARE_ID("theme_save"), IC_CHECK, "Save", save_name[0] != 0, false).clicked || enter) && save_name[0]) {
                const char *a[] = { save_name };
                char name[sizeof save_name];
                snprintf(name, sizeof name, "%s", save_name);
                a[0] = name;
                ui_cmd_run(UC_THEME_SAVE, active_tab(), a, 1, NULL, 0);
            }
        }
    }
}
