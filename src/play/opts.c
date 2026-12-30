/* opts.c: see opts.h. mpv describes itself: the "options" property lists every option, "option-info/<name>" gives
 * its type, choices, range and default, "options/<name>" reads and sets it; "command-list" and "input-bindings" list
 * the commands and the keys. Nothing here is a hand-made list, so a newer libmpv shows its new options too. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "opts.h"
#include "ui.h"
#include "vis.h"
#include "../plat/plat.h"
#include "../plat/plat_media.h"
#include "../plat/plat_paths.h"

#define ACCENT BARE_RGB(72, 160, 255)
#define DIM BARE_RGBA(255, 255, 255, 165)
#define HOVER BARE_RGBA(255, 255, 255, 30)
#define MAX_SAVED 512

typedef enum Tab { TAB_OPTIONS, TAB_COMMANDS, TAB_KEYS, TAB_VISUALISER } Tab;

typedef struct Info {
    bool have;
    char type[24], def[128], range[64];
    char choices[640];     /* space separated */
} Info;

typedef struct Binding { char key[48], cmd[256], comment[128]; } Binding;

static struct {
    bool open, typing, hovered;
    Tab tab;
    char search[128], seen_search[128];
    char **names; int nnames;            /* every option */
    Info *infos;
    int *shown; int nshown;              /* indexes into names, filtered */
    int editing;                         /* index into names; -1 none */
    char edit[512];
    char **commands; char **command_args; int ncommands;
    Binding *bindings; int nbindings;
    char command[512];
    char result[256];
    char saved_names[MAX_SAVED][96], saved_values[MAX_SAVED][512];
    int nsaved;
    wchar_t conf[PLAT_PATH_MAX];
} O = { .editing = -1 };

/* ---- the config file ---- */

/* The folder of player.conf: CONQUEROR_STATE_DIR, or %APPDATA%\Conqueror. It is made when it is not there. */
static bool state_folder(wchar_t folder[PLAT_PATH_MAX]) {
    /* the whole value, so that one too long for the folder is told from none */
    wchar_t *value = malloc(sizeof(wchar_t) * PLAT_LONG_PATH_MAX);
    int n = value ? plat_env_get(L"CONQUEROR_STATE_DIR", value, PLAT_LONG_PATH_MAX) : 0;
    if (n > 0 && n < PLAT_PATH_MAX) wcscpy(folder, value);
    free(value);
    if (n >= PLAT_PATH_MAX || (!n && plat_test_run())) return false;   /* a hidden test never uses the files of the user */
    if (!n) {
        wchar_t app[PLAT_PATH_MAX];
        if (!plat_playwin_app_data(app)) return false;
        if (swprintf(folder, PLAT_PATH_MAX, L"%ls" PLAT_SEPW PLAT_APP_FOLDER, app) < 0) return false;
        wchar_t old[PLAT_PATH_MAX];
        if (swprintf(old, PLAT_PATH_MAX, L"%ls" PLAT_SEPW L"BareSplorer", app) >= 0 &&
            plat_attrs(folder) == PLAT_ATTR_INVALID && plat_attrs(old) != PLAT_ATTR_INVALID)
            plat_move(old, folder, PLAT_MOVE_COPY_ALLOWED);   /* as MoveFileW */
    }
    plat_make_dirs(folder);
    return true;
}

bool opts_state_file(const wchar_t *name, wchar_t *out) {
    wchar_t folder[PLAT_PATH_MAX];
    if (!state_folder(folder)) return false;
    int n = swprintf(out, PLAT_PATH_MAX, L"%ls" PLAT_SEPW L"%ls", folder, name);
    if (n < 0 || n >= PLAT_PATH_MAX) { out[0] = 0; return false; }
    return true;
}

static bool conf_path(void) {
    if (O.conf[0]) return true;
    return opts_state_file(L"player.conf", O.conf);
}

static void read_saved(void) {
    O.nsaved = 0;
    if (!conf_path()) return;
    FILE *f = _wfopen(O.conf, L"rb");
    if (!f) return;
    char line[700];
    while (fgets(line, sizeof line, f) && O.nsaved < MAX_SAVED) {
        line[strcspn(line, "\r\n")] = 0;
        char *eq = strchr(line, '=');
        if (line[0] == '#' || !eq) continue;
        *eq = 0;
        snprintf(O.saved_names[O.nsaved], 96, "%s", line);
        snprintf(O.saved_values[O.nsaved], 512, "%s", eq + 1);
        O.nsaved++;
    }
    fclose(f);
}

static void write_saved(void) {
    if (!conf_path()) return;
    FILE *f = _wfopen(O.conf, L"wb");
    if (!f) return;
    fputs("# Conqueror Player: options changed in its settings panel (mpv's config syntax).\n", f);
    for (int i = 0; i < O.nsaved; i++) fprintf(f, "%s=%s\n", O.saved_names[i], O.saved_values[i]);
    fclose(f);
}

static int saved_index(const char *name) {
    for (int i = 0; i < O.nsaved; i++)
        if (!strcmp(O.saved_names[i], name)) return i;
    return -1;
}

bool opts_saved(const char *name) { return saved_index(name) >= 0; }

static void remember(const char *name, const char *value) {
    int i = saved_index(name);
    if (value) {
        if (i < 0 && O.nsaved < MAX_SAVED) i = O.nsaved++;
        if (i < 0) return;
        snprintf(O.saved_names[i], 96, "%s", name);
        snprintf(O.saved_values[i], 512, "%s", value);
    } else if (i >= 0) {
        O.nsaved--;
        memmove(O.saved_names[i], O.saved_names[i + 1], (size_t)(O.nsaved - i) * 96);
        memmove(O.saved_values[i], O.saved_values[i + 1], (size_t)(O.nsaved - i) * 512);
    }
    write_saved();
}

void opts_load_config(void) {
    static int calls;   /* first before mpv_initialize (as options), then after it (as properties) */
    if (!calls++) read_saved();
    for (int i = 0; i < O.nsaved; i++) {
        if (calls == 1) M.mpv_set_option_string(P.mpv, O.saved_names[i], O.saved_values[i]);
        else {
            char prop[160];
            snprintf(prop, sizeof prop, "options/%s", O.saved_names[i]);
            M.mpv_set_property_string(P.mpv, prop, O.saved_values[i]);
        }
    }
}

/* ---- reading mpv ---- */

static char *dup(const char *s) {
    size_t n = strlen(s ? s : "") + 1;
    char *d = malloc(n);
    if (d) memcpy(d, s ? s : "", n);
    return d;
}

static void node_text(const mpv_node *n, char *out, size_t cap) {
    switch (n->format) {
    case MPV_FORMAT_STRING: snprintf(out, cap, "%s", n->u.string); break;
    case MPV_FORMAT_FLAG: snprintf(out, cap, "%s", n->u.flag ? "yes" : "no"); break;
    case MPV_FORMAT_INT64: snprintf(out, cap, "%lld", (long long)n->u.int64); break;
    case MPV_FORMAT_DOUBLE: snprintf(out, cap, "%g", n->u.double_); break;
    case MPV_FORMAT_NODE_ARRAY: {
        size_t len = 0;
        out[0] = 0;
        for (int i = 0; i < n->u.list->num && len + 2 < cap; i++) {
            char item[128];
            node_text(&n->u.list->values[i], item, sizeof item);
            len += (size_t)snprintf(out + len, cap - len, i ? ",%s" : "%s", item);
        }
        break;
    }
    default: out[0] = 0;
    }
}

static const mpv_node *node_get(const mpv_node *map, const char *key) {
    if (map->format != MPV_FORMAT_NODE_MAP) return NULL;
    for (int i = 0; i < map->u.list->num; i++)
        if (!strcmp(map->u.list->keys[i], key)) return &map->u.list->values[i];
    return NULL;
}

static void load_lists(void) {
    if (O.names) return;
    mpv_node n;
    if (M.mpv_get_property(P.mpv, "options", MPV_FORMAT_NODE, &n) >= 0) {
        if (n.format == MPV_FORMAT_NODE_ARRAY) {
            O.names = calloc((size_t)n.u.list->num + 1, sizeof *O.names);
            O.infos = calloc((size_t)n.u.list->num + 1, sizeof *O.infos);
            O.shown = calloc((size_t)n.u.list->num + 1, sizeof *O.shown);
            for (int i = 0; O.names && O.infos && O.shown && i < n.u.list->num; i++) {
                if (n.u.list->values[i].format != MPV_FORMAT_STRING) continue;
                /* only what "options/<name>" reads, as the panel does: command-line-only entries ("{", "v",
                 * "include", "profile", "list-options") have no value to show or set */
                char prop[160];
                mpv_node v;
                snprintf(prop, sizeof prop, "options/%s", n.u.list->values[i].u.string);
                if (M.mpv_get_property(P.mpv, prop, MPV_FORMAT_NODE, &v) < 0) continue;
                M.mpv_free_node_contents(&v);
                O.names[O.nnames++] = dup(n.u.list->values[i].u.string);
            }
        }
        M.mpv_free_node_contents(&n);
    }
    if (M.mpv_get_property(P.mpv, "command-list", MPV_FORMAT_NODE, &n) >= 0) {
        if (n.format == MPV_FORMAT_NODE_ARRAY) {
            O.commands = calloc((size_t)n.u.list->num + 1, sizeof *O.commands);
            O.command_args = calloc((size_t)n.u.list->num + 1, sizeof *O.command_args);
            for (int i = 0; O.commands && O.command_args && i < n.u.list->num; i++) {
                const mpv_node *c = &n.u.list->values[i], *name = node_get(c, "name"), *args = node_get(c, "args");
                if (!name || name->format != MPV_FORMAT_STRING) continue;
                char a[256] = "";
                size_t len = 0;
                for (int k = 0; args && args->format == MPV_FORMAT_NODE_ARRAY && k < args->u.list->num && len + 2 < sizeof a; k++) {
                    const mpv_node *an = node_get(&args->u.list->values[k], "name"), *opt = node_get(&args->u.list->values[k], "optional");
                    bool optional = opt && opt->format == MPV_FORMAT_FLAG && opt->u.flag;
                    if (an && an->format == MPV_FORMAT_STRING)
                        len += (size_t)snprintf(a + len, sizeof a - len, optional ? " [%s]" : " <%s>", an->u.string);
                }
                O.commands[O.ncommands] = dup(name->u.string);
                O.command_args[O.ncommands++] = dup(a);
            }
        }
        M.mpv_free_node_contents(&n);
    }
    if (M.mpv_get_property(P.mpv, "input-bindings", MPV_FORMAT_NODE, &n) >= 0) {
        if (n.format == MPV_FORMAT_NODE_ARRAY) {
            O.bindings = calloc((size_t)n.u.list->num + 1, sizeof *O.bindings);
            for (int i = 0; O.bindings && i < n.u.list->num; i++) {
                const mpv_node *b = &n.u.list->values[i];
                const mpv_node *k = node_get(b, "key"), *c = node_get(b, "cmd"), *m = node_get(b, "comment");
                if (!k || !c) continue;
                Binding *x = &O.bindings[O.nbindings++];
                node_text(k, x->key, sizeof x->key);
                node_text(c, x->cmd, sizeof x->cmd);
                if (m) node_text(m, x->comment, sizeof x->comment);
            }
        }
        M.mpv_free_node_contents(&n);
    }
}

static Info *info(int i) {
    Info *in = &O.infos[i];
    if (in->have) return in;
    in->have = true;
    char prop[160];
    snprintf(prop, sizeof prop, "option-info/%s", O.names[i]);
    mpv_node n;
    if (M.mpv_get_property(P.mpv, prop, MPV_FORMAT_NODE, &n) < 0) return in;
    const mpv_node *v;
    if ((v = node_get(&n, "type"))) node_text(v, in->type, sizeof in->type);
    if ((v = node_get(&n, "default-value"))) node_text(v, in->def, sizeof in->def);
    if ((v = node_get(&n, "choices")) && v->format == MPV_FORMAT_NODE_ARRAY) {
        size_t len = 0;
        for (int k = 0; k < v->u.list->num && len + 2 < sizeof in->choices; k++) {
            char c[96];
            node_text(&v->u.list->values[k], c, sizeof c);
            len += (size_t)snprintf(in->choices + len, sizeof in->choices - len, k ? " %s" : "%s", c);
        }
    }
    const mpv_node *lo = node_get(&n, "min"), *hi = node_get(&n, "max");
    if (lo || hi) {
        char a[32] = "", b[32] = "";
        if (lo) node_text(lo, a, sizeof a);
        if (hi) node_text(hi, b, sizeof b);
        snprintf(in->range, sizeof in->range, "%s to %s", a[0] ? a : "\xE2\x80\xA6", b[0] ? b : "\xE2\x80\xA6");
    }
    M.mpv_free_node_contents(&n);
    return in;
}

static void value_of(const char *name, char *out, size_t cap) {
    char prop[160];
    snprintf(prop, sizeof prop, "options/%s", name);
    char *v = M.mpv_get_property_string(P.mpv, prop);
    snprintf(out, cap, "%s", v ? v : "");
    if (v) M.mpv_free(v);
}

static bool set_option(const char *name, const char *value) {
    char prop[160];
    snprintf(prop, sizeof prop, "options/%s", name);
    int r = M.mpv_set_property_string(P.mpv, prop, value);
    if (r < 0) {
        snprintf(O.result, sizeof O.result, "%s: %s", name, M.mpv_error_string(r));
        return false;
    }
    snprintf(O.result, sizeof O.result, "%s = %s (saved)", name, value);
    remember(name, value);
    return true;
}

static bool contains(const char *hay, const char *needle) {
    if (!needle[0]) return true;
    size_t n = strlen(needle);
    for (const char *p = hay; *p; p++)
        if (!_strnicmp(p, needle, n)) return true;
    return false;
}

static void filter(void) {
    O.nshown = 0;
    for (int i = 0; i < O.nnames; i++)
        if (contains(O.names[i], O.search)) O.shown[O.nshown++] = i;
}

/* ---- the panel ---- */

void opts_toggle(void) {
    O.open = !O.open;
    if (O.open) {
        load_lists();
        filter();
        snprintf(O.seen_search, sizeof O.seen_search, "%s", O.search);
        bare_focus(BARE_ID("opt_search"));
    } else O.typing = false;
    bare_wake();
}

bool opts_open(void) { return O.open; }
bool opts_typing(void) { return O.open && O.typing; }
/* From the panel's last frame: the frame where Close shuts it still owns that click, so the video doesn't pause. */
bool opts_hovered(void) { return O.hovered; }

bool opts_chip(BareId id, const char *label, bool on, BareRole role) {
    bool clicked = false;
    bare_row(.id = id, .pad = { 4, 10, 4, 10 }, .radius = 8, .color = on ? ACCENT : BARE_RGBA(255, 255, 255, 18),
             .a11y = { .role = role, .label = label, .selected = role == BARE_ROLE_TAB && on,
                       .checked = role == BARE_ROLE_RADIO && on },
             .hover = { .color = on ? ACCENT : BARE_RGBA(255, 255, 255, 40) }, .cursor = BARE_CURSOR_HAND,
             .focusable = true) {
        BareState st = bare_this();
        clicked = st.clicked || (st.focused && (bare_key_pressed(BARE_KEY_ENTER) || bare_key_pressed(BARE_KEY_SPACE)));
        bare_text(label, .size = 12, .color = BARE_WHITE, .nowrap = true);
    }
    return clicked;
}
static bool chip(BareId id, const char *label, bool on) { return opts_chip(id, label, on, BARE_ROLE_BUTTON); }

static void tab_button(Tab t, const char *label) {
    if (opts_chip(BARE_IDI("opt_tab", t), label, O.tab == t, BARE_ROLE_TAB)) { O.tab = t; O.editing = -1; }
}

static void option_row(int k) {
    int i = O.shown[k];
    const char *name = O.names[i];
    char value[256];
    value_of(name, value, sizeof value);
    bool editing = O.editing == i, saved = saved_index(name) >= 0;
    bare_column(.id = BARE_IDI("opt", i), .width = BARE_GROW, .height = editing ? BARE_FIT : 36, .pad = { 0, 10, 0, 10 }, .radius = 8,
                .color = editing ? BARE_RGBA(255, 255, 255, 14) : BARE_CLEAR, .hover = { .color = HOVER }, .justify = BARE_CENTER) {
        bare_row(.id = BARE_IDI("opt_head", i), .width = BARE_GROW, .height = 36, .gap = 10, .align = BARE_CENTER,
                 .cursor = BARE_CURSOR_HAND,
                 .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = name, .value = value[0] ? value : "empty",
                           .help = saved ? "Kept for next time" : NULL, .expand = editing ? BARE_EXPANDED : BARE_COLLAPSED,
                           .index = k + 1, .count = O.nshown }) {
            if (bare_this().clicked) {
                O.editing = editing ? -1 : i;
                if (!editing) snprintf(O.edit, sizeof O.edit, "%s", value);
            }
            if (saved) bare_box(.width = 6, .height = 6, .radius = 3, .color = ACCENT);
            bare_text(name, .size = 13, .color = BARE_WHITE, .nowrap = true, .ellipsis = true, .max_lines = 1);
            bare_box(.width = BARE_GROW, .min_width = 8);
            bare_text(value[0] ? value : "(empty)", .size = 12, .color = DIM, .nowrap = true, .ellipsis = true, .max_lines = 1);
        }
        if (editing) {
            Info *in = info(i);
            bare_column(.width = BARE_GROW, .gap = 8, .pad = { 0, 0, 12, 0 }) {
                char meta[300];
                snprintf(meta, sizeof meta, "%s%s%s%s%s", in->type, in->range[0] ? ", " : "", in->range, in->def[0] ? ", default " : "", in->def);
                bare_text(meta, .size = 11, .color = DIM);
                bool flag = !_stricmp(in->type, "Flag");
                if (flag || in->choices[0]) {
                    bare_row(.width = BARE_GROW, .gap = 6) {
                        const char *list = flag ? "yes no" : in->choices;
                        char word[96];
                        int n = 0;
                        for (const char *p = list; *p;) {
                            while (*p == ' ') p++;
                            int len = (int)strcspn(p, " ");
                            if (!len) break;
                            snprintf(word, sizeof word, "%.*s", len, p);
                            if (opts_chip(BARE_IDI("opt_choice", n++), word, !strcmp(word, value), BARE_ROLE_RADIO))
                                set_option(name, word);
                            p += len;
                        }
                    }
                }
                if (!flag) {
                    bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
                        BareState s = bare_input(O.edit, sizeof O.edit, .id = BARE_ID("opt_edit"), .width = BARE_GROW, .size = 13,
                                                 .placeholder = "Value, as in mpv.conf");
                        if (s.focused) O.typing = true;
                        if (s.submitted) set_option(name, O.edit);
                        if (chip(BARE_ID("opt_apply"), "Apply", true)) set_option(name, O.edit);
                    }
                }
                bare_row(.gap = 6) {
                    if (in->def[0] && chip(BARE_ID("opt_default"), "Reset to default", false) && set_option(name, in->def)) remember(name, NULL);
                    if (saved && chip(BARE_ID("opt_forget"), "Don't keep", false)) {
                        remember(name, NULL);
                        snprintf(O.result, sizeof O.result, "%s is no longer saved", name);
                    }
                }
            }
        }
    }
}

static void options_tab(void) {
    if (strcmp(O.search, O.seen_search)) {
        filter();
        snprintf(O.seen_search, sizeof O.seen_search, "%s", O.search);
        O.editing = -1;
    }
    char count[64];
    snprintf(count, sizeof count, "%d of %d options", O.nshown, O.nnames);
    bare_text(count, .size = 11, .color = DIM);
    bare_column(.id = BARE_ID("opt_list"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .gap = 0,
                .a11y = { .role = BARE_ROLE_LIST, .label = "Options" }) {
        if (O.editing >= 0) {   /* a row that grows can't be in a fixed-height list: draw them all */
            for (int k = 0; k < O.nshown; k++) option_row(k);
        } else {
            bare_visible(k, O.nshown, 36) option_row(k);
        }
    }
}

static void commands_tab(void) {
    bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
        BareState s = bare_input(O.command, sizeof O.command, .id = BARE_ID("cmd_input"), .width = BARE_GROW, .size = 13, .font = BARE_MONO,
                                 .placeholder = "Any mpv command, for example cycle-values video-rotate 90 180 270 0");
        if (s.focused) O.typing = true;
        bool run = s.submitted;
        if (chip(BARE_ID("cmd_run"), "Run", true)) run = true;
        if (run && O.command[0]) {
            int r = M.mpv_command_string(P.mpv, O.command);
            snprintf(O.result, sizeof O.result, r < 0 ? "%s: %s" : "Ran %s", O.command, r < 0 ? M.mpv_error_string(r) : "");
        }
    }
    int shown = 0;
    static int idx[1024];
    for (int i = 0; i < O.ncommands && shown < 1024; i++)
        if (contains(O.commands[i], O.search)) idx[shown++] = i;
    bare_column(.id = BARE_ID("cmd_list"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y,
                .a11y = { .role = BARE_ROLE_LIST, .label = "Commands" }) {
        bare_visible(k, shown, 32) {
            int i = idx[k];
            bare_row(.id = BARE_IDI("cmd", i), .width = BARE_GROW, .height = 32, .pad = { 0, 10, 0, 10 }, .gap = 8, .radius = 8,
                     .align = BARE_CENTER, .hover = { .color = HOVER }, .cursor = BARE_CURSOR_HAND,
                     .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = O.commands[i], .value = O.command_args[i],
                               .index = k + 1, .count = shown }) {
                if (bare_this().clicked) { snprintf(O.command, sizeof O.command, "%s ", O.commands[i]); bare_focus(BARE_ID("cmd_input")); }
                bare_text(O.commands[i], .size = 13, .font = BARE_MONO, .color = BARE_WHITE, .nowrap = true);
                bare_text(O.command_args[i], .size = 12, .color = DIM, .nowrap = true, .ellipsis = true, .max_lines = 1);
            }
        }
    }
}

static void keys_tab(void) {
    int shown = 0;
    static int idx[4096];
    for (int i = 0; i < O.nbindings && shown < 4096; i++)
        if (contains(O.bindings[i].key, O.search) || contains(O.bindings[i].cmd, O.search) || contains(O.bindings[i].comment, O.search))
            idx[shown++] = i;
    bare_text("Keys come from mpv's defaults, your input.conf and scripts. Change them in input.conf.", .size = 11, .color = DIM);
    bare_column(.id = BARE_ID("key_list"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y,
                .a11y = { .role = BARE_ROLE_LIST, .label = "Keys" }) {
        bare_visible(k, shown, 32) {
            const Binding *b = &O.bindings[idx[k]];
            bare_row(.id = BARE_IDI("key", idx[k]), .width = BARE_GROW, .height = 32, .pad = { 0, 10, 0, 10 }, .gap = 10, .radius = 8,
                     .align = BARE_CENTER, .hover = { .color = HOVER },
                     .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = b->key, .value = b->comment[0] ? b->comment : b->cmd,
                               .index = k + 1, .count = shown }) {
                bare_row(.width = 130) {
                    bare_row(.pad = { 2, 7, 2, 7 }, .radius = 6, .color = BARE_RGBA(255, 255, 255, 22)) {
                        bare_text(b->key, .size = 12, .font = BARE_MONO, .color = BARE_WHITE, .nowrap = true);
                    }
                }
                bare_text(b->comment[0] ? b->comment : b->cmd, .size = 12, .color = b->comment[0] ? BARE_WHITE : DIM, .nowrap = true,
                          .ellipsis = true, .max_lines = 1);
            }
        }
    }
}

void opts_panel(BareVec2 size) {
    if (!O.open) { O.hovered = false; return; }
    O.typing = false;
    float w = size.x - 32 < 560 ? size.x - 32 : 560;
    bare_column(.id = BARE_ID("opts"), .position = BARE_ABSOLUTE, .anchor = BARE_TOP_RIGHT, .x = -16, .y = 60, .width = w,
                .height = size.y - 76 - 100, .padding = 14, .gap = 10, .radius = 18, .color = BARE_RGBA(20, 20, 26, 245),
                .border = 1, .border_color = BARE_RGBA(255, 255, 255, 18), .shadow = { 0, 12, 40, 0, BARE_RGBA(0, 0, 0, 140) },
                .a11y = { .role = BARE_ROLE_PANE, .label = "mpv options" }) {
        O.hovered = bare_this().hovered;
        bare_row(.width = BARE_GROW, .gap = 6, .align = BARE_CENTER, .a11y = { .role = BARE_ROLE_TAB_LIST, .label = "Sections" }) {
            bare_text("mpv", .size = 16, .weight = BARE_SEMIBOLD, .color = BARE_WHITE);
            bare_box(.width = 6);
            tab_button(TAB_OPTIONS, "Options");
            tab_button(TAB_COMMANDS, "Commands");
            tab_button(TAB_KEYS, "Keys");
            tab_button(TAB_VISUALISER, "Visualizer");
            bare_box(.width = BARE_GROW);
            if (chip(BARE_ID("opt_close"), "Close", false)) opts_toggle();
        }
        if (O.tab != TAB_VISUALISER) {   /* the tab Visualiser has no search field */
            BareState s = bare_input(O.search, sizeof O.search, .id = BARE_ID("opt_search"), .width = BARE_GROW, .size = 13,
                                     .placeholder = O.tab == TAB_OPTIONS ? "Search every mpv option" : O.tab == TAB_COMMANDS ? "Search commands"
                                                                                                                             : "Search keys");
            if (s.focused) O.typing = true;
        }
        switch (O.tab) {
        case TAB_OPTIONS: options_tab(); break;
        case TAB_COMMANDS: commands_tab(); break;
        case TAB_KEYS: keys_tab(); break;
        case TAB_VISUALISER: vis_options_tab(); break;
        }
        if (O.result[0]) bare_text(O.result, .size = 11, .color = DIM, .max_lines = 2, .ellipsis = true);
    }
}
