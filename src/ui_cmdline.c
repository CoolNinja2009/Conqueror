/* ui_cmdline.c: the ":" line of the address bar (PRODUCT_SPEC "Bare commands in the address bar").
 *
 * Text that starts with ":" is a Conqueror command, never a path or a program (addr.c gives ADDR_COMMAND). While
 * it is typed, the dropdown shows what Enter will do, or what is wrong, and the candidates for the word at the
 * caret: command names, subcommands, choices, items of the folder, a link from the clipboard. Tab completes the
 * highlighted candidate (or the first). Up and Down move the highlight. Ctrl+R searches the commands run before.
 * None of these runs anything: only Enter runs, and only a valid text. A text with more than one command (";" or
 * a line break) goes to the review sheet first. {sel}, {dir} and {clip} are shown as they will be put in. */
#include "app.h"
#include "ui_commands.h"
#include "ui_rules.h"
#include "ui_workspace.h"
#include "plat/plat_file.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_ROWS 8

typedef enum RowKind { ROW_NAME, ROW_SUB, ROW_CHOICE, ROW_PATH, ROW_URL, ROW_HISTORY, ROW_NOTE } RowKind;

typedef struct Row {
    RowKind kind;
    uint32_t icon;
    char title[300];
    char detail[300];
    char with[1024];                /* the word it puts in (ROW_HISTORY: the whole text) */
    bool open;                      /* a folder: completes further, no space after it */
} Row;

static struct {
    char seen[ADDR_MAX * 3];
    bool hist;                      /* Ctrl+R: the rows are commands run before */
    CmdParse parse;
    bool parsed_ok;
    CmdCursor cur;
    char expanded[CMD_LINE_MAX];
    char expand_err[200];
    bool has_placeholders;
    Row rows[MAX_ROWS];
    int count, sel;
    char help[20480];               /* ":help" and ":help disks" have about 10,000 bytes */
} M;

static const char *skip_spaces(const char *s) { while (*s == ' ' || *s == '\t') s++; return s; }

bool ui_cmdline_on(void) { return M.hist || skip_spaces(app.addr)[0] == ':'; }

static Row *add_row(RowKind k, uint32_t icon, const char *title, const char *detail, const char *with, bool open) {
    if (M.count >= MAX_ROWS) return NULL;
    Row *r = &M.rows[M.count++];
    r->kind = k;
    r->icon = icon;
    snprintf(r->title, sizeof r->title, "%s", title);
    snprintf(r->detail, sizeof r->detail, "%s", detail ? detail : "");
    snprintf(r->with, sizeof r->with, "%s", with ? with : "");
    r->open = open;
    return r;
}

/* Items of a folder whose names start with the word ("sub\na" lists "sub" for "na"). */
static void path_rows(const CmdContext *ctx, const char *word, bool folders_only) {
    char dir_part[1024] = "";
    const char *slash = strrchr(word, PLAT_SEPC), *fwd = strrchr(word, '/');
    if (fwd && (!slash || fwd > slash)) slash = fwd;
    const char *prefix = slash ? slash + 1 : word;
    if (slash) snprintf(dir_part, sizeof dir_part, "%.*s", (int)(slash - word + 1), word);
    wchar_t w_dir[ADDR_MAX], base[ADDR_MAX], pattern[ADDR_MAX + 8], api[ADDR_MAX + 8];
    w_from_u8(w_dir, ADDR_MAX, dir_part, -1);
    bool absolute = plat_has_root(w_dir);
    if (absolute) wcscpy(base, w_dir);
    else if (ctx->dir) {
        wchar_t here[ADDR_MAX];
        w_from_u8(here, ADDR_MAX, ctx->dir, -1);
        if (!w_dir[0]) wcscpy(base, here);
        else if (!path_join(base, ADDR_MAX, here, w_dir)) return;
    } else return;
    wchar_t w_prefix[512];
    w_from_u8(w_prefix, 512, prefix, -1);
    size_t bl = wcslen(base);
    _snwprintf(pattern, ADDR_MAX + 8, L"%ls%ls%ls*", base, bl && base[bl - 1] == PLAT_SEP ? L"" : PLAT_SEPW, w_prefix);
    pattern[ADDR_MAX + 7] = 0;
    path_for_api(api, ADDR_MAX + 8, pattern);
    PlatDir *d = plat_dir_open(api, PLAT_DIR_PATTERN);
    PlatDirEntry e;
    while (d && plat_dir_next(d, &e) && M.count < MAX_ROWS) {
        if (!wcscmp(e.name, L".") || !wcscmp(e.name, L"..")) continue;
        if (!app.show_hidden && (e.attrs & PLAT_ATTR_HIDDEN)) continue;
        bool folder = (e.attrs & PLAT_ATTR_DIRECTORY) != 0;
        if (folders_only && !folder) continue;
        char name[NAME_MAX_U8], with[1024];
        u8_from_w(name, sizeof name, e.name, -1);
        snprintf(with, sizeof with, "%s%s%s", dir_part, name, folder ? PLAT_SEPS : "");
        add_row(ROW_PATH, folder ? IC_FOLDER : IC_DOC, with, folder ? "Folder" : "File", with, folder);
    }
    plat_dir_close(d);
}

static void name_rows(const char *word) {
    const CmdDef *defs[MAX_ROWS];
    int n = cmd_match_names(word, defs, MAX_ROWS);
    for (int i = 0; i < n; i++) {
        char title[96];
        bool subs = cmd_has_subs(defs[i]->name);
        snprintf(title, sizeof title, ":%s%s", defs[i]->name, subs ? " \xE2\x80\xA6" : "");
        add_row(ROW_NAME, defs[i]->icon ? defs[i]->icon : IC_CMD, title, subs ? "Press Tab to see its subcommands." : defs[i]->help,
                defs[i]->name, false);   /* a space after the name: the subcommands show next */
    }
}

/* Where the argument of the last command starts: after its name (and subcommand), so the argument can hold many words. */
static int arg_start(const char *line) {
    int base = 0;
    bool quote = false;
    for (int i = 0; line[i]; i++) {
        if (line[i] == '"') quote = !quote;
        else if ((line[i] == ';' && !quote) || line[i] == '\n' || line[i] == '\r') { base = i + 1; quote = false; }
    }
    const char *p = line + base;
    while (*p == ' ' || *p == '\t') p++;
    if (*p == ':') p++;
    while (*p == ' ' || *p == '\t') p++;
    while (*p && *p != ' ' && *p != '\t') p++;
    while (*p == ' ' || *p == '\t') p++;
    return (int)(p - line);
}

/* ":run <rule>": the rules whose name starts with, or has, the text after ":run ". Completion only puts the name in
 * the field; Enter runs it. */
static void run_rows(void) {
    int start = arg_start(app.addr);
    char prefix[256];
    snprintf(prefix, sizeof prefix, "%s", app.addr + start);
    char *q = prefix;
    if (*q == '"') q++;
    size_t len = strlen(q);
    if (len && q[len - 1] == '"') q[len - 1] = 0;
    M.cur.word_start = start;   /* the name replaces all the words of the argument */
    UiRuleName names[MAX_ROWS];
    int n = ui_rules_names(q, names, MAX_ROWS);
    for (int i = 0; i < n; i++) {
        char detail[320];
        snprintf(detail, sizeof detail, "%s  \xC2\xB7  %s", names[i].file, names[i].state);
        add_row(ROW_CHOICE, IC_PLAY, names[i].name, detail, names[i].name, false);
    }
}

/* ":workspace open <name>" and ":workspace delete <name>": the saved workspaces (ui_workspace.c), as run_rows. */
static void workspace_rows(void) {
    int start = arg_start(app.addr);
    char prefix[256];
    snprintf(prefix, sizeof prefix, "%s", app.addr + start);
    char *q = prefix;
    if (*q == '"') q++;
    size_t len = strlen(q);
    if (len && q[len - 1] == '"') q[len - 1] = 0;
    M.cur.word_start = start;
    char names[MAX_ROWS][64];
    int n = ui_workspace_names(q, names, MAX_ROWS);
    for (int i = 0; i < n; i++)
        add_row(ROW_CHOICE, IC_WORKSPACE, names[i], !_stricmp(names[i], ui_workspace_current()) ? "Open now" : "Workspace",
                names[i], false);
}

static void sub_rows(const char *name, const char *word) {
    const CmdDef *defs[MAX_ROWS];
    int n = cmd_match_subs(name, word, defs, MAX_ROWS);
    for (int i = 0; i < n; i++) {
        char usage[256];
        cmd_usage(defs[i], usage, sizeof usage);
        add_row(ROW_SUB, defs[i]->icon ? defs[i]->icon : IC_CMD, usage, defs[i]->help, defs[i]->sub, false);
    }
}

static void history_rows(const char *query, bool prefix) {
    const char *m[16];
    int n = history_match(HIST_COMMAND, query, prefix, m, 16);
    for (int i = 0; i < n && M.count < MAX_ROWS; i++) {
        if (m[i][0] != ':' && !M.hist) continue;   /* the ">" and program commands, only in Ctrl+R */
        if (!M.hist && !strcmp(m[i], app.addr)) continue;
        add_row(ROW_HISTORY, IC_HISTORY, m[i], "Run before", m[i], false);
    }
}

/* Recomputes the parse, the cursor and the rows for the text. */
static void update(Tab *t) {
    snprintf(M.seen, sizeof M.seen, "%s", app.addr);
    M.count = 0;
    M.sel = -1;
    M.help[0] = 0;
    if (M.hist) {
        const char *q = skip_spaces(app.addr);
        history_rows(q[0] ? q : NULL, false);
        if (!M.count) add_row(ROW_NOTE, IC_HISTORY, q[0] ? "No past command has this text" : "No past commands", NULL, NULL, false);
        return;
    }
    CmdContext ctx;
    ui_cmd_context(t, &ctx);
    M.has_placeholders = cmd_has_placeholders(app.addr);
    M.expand_err[0] = 0;
    const char *text = app.addr;
    if (M.has_placeholders) {
        if (cmd_expand(app.addr, &ctx, M.expanded, sizeof M.expanded, M.expand_err, sizeof M.expand_err)) text = M.expanded;
        else M.expanded[0] = 0;
    }
    M.parsed_ok = cmd_parse(text, &ctx, &M.parse) && !M.expand_err[0];
    cmd_cursor(app.addr, &M.cur);

    /* :help and :help <command> */
    if (M.parse.def && M.parse.def->id == UC_HELP) {
        if (!cmd_help(M.parse.argc ? M.parse.argv[0] : NULL, M.help, sizeof M.help))
            snprintf(M.help, sizeof M.help, "There's no command :%s. Enter :help for the list.", M.parse.argv[0]);
    }

    switch (M.cur.part) {
    case CMD_PART_NAME: name_rows(M.cur.word); break;
    case CMD_PART_SUB: sub_rows(M.cur.name, M.cur.word); break;
    case CMD_PART_ARG: {
        const CmdArg *a = M.cur.arg;
        if (!a) break;
        if (M.cur.def && M.cur.def->id == UC_HELP) { name_rows(M.cur.word); break; }
        if (M.cur.def && M.cur.def->id == UC_RUN) { run_rows(); break; }
        if (M.cur.def && (M.cur.def->id == UC_WS_OPEN || M.cur.def->id == UC_WS_DELETE)) { workspace_rows(); break; }
        switch (a->type) {
        case CMD_ARG_CHOICE: {
            const char *c[MAX_ROWS];
            int n = cmd_match_choices(a, M.cur.word, c, MAX_ROWS);
            for (int i = 0; i < n; i++) add_row(ROW_CHOICE, IC_CHECK, c[i], a->name, c[i], false);
            break;
        }
        case CMD_ARG_PATH: case CMD_ARG_FOLDER:
            path_rows(&ctx, M.cur.word, a->type == CMD_ARG_FOLDER);
            break;
        case CMD_ARG_URL: {
            const char *clip = ctx.clip;
            if (clip && strstr(clip, "://") && !strpbrk(clip, " \r\n") && !strncmp(clip, M.cur.word, strlen(M.cur.word)))
                add_row(ROW_URL, IC_LINK, clip, "From the clipboard", clip, false);
            break;
        }
        case CMD_ARG_PEER:
            add_row(ROW_NOTE, IC_INFO, "No computers are paired yet", "Pair a computer in Conqueror network first", NULL, false);
            break;
        default:
            break;
        }
        break;
    }
    default:
        break;
    }
    /* commands run before that start with the text */
    if (skip_spaces(app.addr)[1]) history_rows(app.addr, true);
}

/* Puts row r into the field. Never runs it. */
static void apply(const Row *r) {
    if (r->kind == ROW_NOTE) return;
    if (r->kind == ROW_HISTORY) {
        snprintf(app.addr, sizeof app.addr, "%s", r->with);
        M.hist = false;
    } else {
        char out[ADDR_MAX * 3];
        cmd_complete(app.addr, &M.cur, r->with, r->open, out, (int)sizeof out);
        snprintf(app.addr, sizeof app.addr, "%s", out);
    }
    bare_focus(BARE_ID("address"));
    bare_edit(BARE_ID("address"), BARE_EDIT_TEXT_END);
}

/* The review sheet text that came from the expansion of placeholders. Run it as it is: a second expansion would
 * change a file name like "{dir}x.txt". The sheet text is editable: an edited text expands again when it runs. */
static char reviewed_expanded[ADDR_MAX * 3];


/* Enter. */
static void commit(Tab *t) {
    if (M.hist) {
        if (M.count && M.rows[M.sel >= 0 ? M.sel : 0].kind == ROW_HISTORY) apply(&M.rows[M.sel >= 0 ? M.sel : 0]);
        return;   /* into the field: Enter again runs it */
    }
    update(t);
    if (M.parse.status == CMD_EMPTY) return;
    if (M.parse.def && M.parse.def->id == UC_HELP && M.parsed_ok) return;   /* the help is on screen */
    if (!M.parsed_ok) {
        app_toast("%s", M.expand_err[0] ? M.expand_err : M.parse.error);
        return;
    }
    const char *text = M.has_placeholders ? M.expanded : app.addr;
    if (M.parse.review || app.paste_review) {   /* more than one command: review first */
        app.review_open = true;
        snprintf(app.review_text, sizeof app.review_text, "%s", text);
        snprintf(reviewed_expanded, sizeof reviewed_expanded, "%s", M.has_placeholders ? text : "");
        return;
    }
    char err[300];
    char typed[ADDR_MAX * 3];
    snprintf(typed, sizeof typed, "%s", app.addr);
    app_end_edit();
    bool ran = M.has_placeholders ? ui_cmd_run_expanded(text, t, err, (int)sizeof err) : ui_cmd_run_text(text, t, err, (int)sizeof err);
    if (ran) history_add(HIST_COMMAND, typed);
    else if (err[0]) app_toast("%s", err);
}

/* The review sheet's Run, for a ":" text. True when the text was one. */
bool ui_cmdline_review_run(Tab *t, const char *text) {
    if (skip_spaces(text)[0] != ':') return false;
    char err[300];
    app_end_edit();
    bool done = reviewed_expanded[0] && !strcmp(text, reviewed_expanded);
    reviewed_expanded[0] = 0;
    bool ran = done ? ui_cmd_run_expanded(text, t, err, (int)sizeof err) : ui_cmd_run_text(text, t, err, (int)sizeof err);
    if (ran) history_add(HIST_COMMAND, text);
    else if (err[0]) app_toast("%s", err);
    return true;
}

/* After the address field each frame: keys and Enter. True when the ":" line had the frame. */
bool ui_cmdline_field(Tab *t, BareState s) {
    bool ctrl = bare_key_down(BARE_KEY_CTRL);
    if (s.focused && ctrl && bare_key_pressed(BARE_KEY_R)) {
        M.hist = !M.hist;
        /* the search starts from a command being typed, else from nothing (not from the folder's path) */
        const char *now = skip_spaces(app.addr);
        if (M.hist && now[0] != ':' && now[0] != '>') {
            app.addr[0] = 0;
            bare_edit(BARE_ID("address"), BARE_EDIT_TEXT_END);
        }
        M.seen[0] = 1;   /* differs: recompute */
    }
    if (!s.focused) M.hist = false;
    if (!ui_cmdline_on()) return false;
    if (strcmp(M.seen, app.addr) != 0) update(t);
    if (s.focused && M.count) {
        int move = bare_key_pressed(BARE_KEY_DOWN) ? 1 : bare_key_pressed(BARE_KEY_UP) ? -1 : 0;
        if (move) {   /* the highlight only: nothing runs, the text stays */
            M.sel += move;
            if (M.sel < -1) M.sel = M.count - 1;
            if (M.sel >= M.count) M.sel = -1;
        }
        if (bare_key_pressed(BARE_KEY_TAB)) {
            int i = M.sel >= 0 ? M.sel : 0;
            if (M.rows[i].kind != ROW_NOTE) apply(&M.rows[i]);
        }
    }
    if (s.focused && bare_key_pressed(BARE_KEY_ESCAPE) && M.hist) M.hist = false;
    if (s.submitted) commit(t);
    return true;
}

/* ---- the dropdown ---------------------------------------------------------------------------------------------- */

static bool row_ui(BareId id, uint32_t glyph, const char *title, const char *detail, bool highlight, BareColor title_color) {
    bool clicked = false;
    bare_row(.id = id, .width = BARE_GROW, .min_height = 36, .pad = { 6, 12, 6, 12 }, .gap = 10, .align = BARE_CENTER,
             .radius = L.liquid ? 12.0f : 4.0f, .color = highlight ? L.sel : BARE_CLEAR, .hover = { .color = L.hover },
             .press = { .scale = L.liquid ? 0.98f : 0 }, .animate = L.fast) {
        clicked = bare_this().clicked;
        ui_icon(glyph, 14, L.muted);
        bare_column(.width = BARE_GROW, .gap = 1) {
            bare_text(title, .font = app.font, .size = L.font, .color = title_color, .nowrap = true, .ellipsis = true,
                      .shadow = L.text_shadow);
            if (detail && detail[0])
                bare_text(detail, .font = app.font, .size = 11, .color = L.muted, .nowrap = true, .ellipsis = true,
                          .shadow = L.text_shadow);
        }
    }
    return clicked;
}

/* What Enter does, or what is wrong. */
static void status_row(void) {
    char title[400], detail[400];
    if (M.hist) {
        row_ui(BARE_ID("cl_status"), IC_HISTORY, "Search past commands",
               "Enter text to filter the list.", false, L.text);
        return;
    }
    if (M.help[0]) return;
    if (M.parse.status == CMD_EMPTY) {
        row_ui(BARE_ID("cl_status"), IC_CMD, "Enter a command", "Enter :help for a list of commands.", false, L.text);
        return;
    }
    /* a text still being typed, with candidates to choose from: a hint, not an error */
    CmdStatus st = M.parse.status;
    if (!M.parsed_ok && !M.expand_err[0] && M.count && M.rows[0].kind != ROW_HISTORY &&
        (st == CMD_UNKNOWN || st == CMD_NEEDS_SUB || st == CMD_UNKNOWN_SUB || st == CMD_MISSING_ARG ||
         (st == CMD_BAD_ARG && M.parse.error_at == M.cur.word_start))) {
        if (st == CMD_MISSING_ARG) snprintf(title, sizeof title, "%s", M.parse.error);
        else if (st == CMD_BAD_ARG && M.cur.arg) snprintf(title, sizeof title, "Choose the %s", M.cur.arg->name);
        else if (M.cur.part == CMD_PART_SUB) snprintf(title, sizeof title, "Choose what :%s does", M.cur.name);
        else snprintf(title, sizeof title, "Choose a command");
        char usage[256] = "";
        if (M.parse.def) cmd_usage(M.parse.def, usage, sizeof usage);
        row_ui(BARE_ID("cl_status"), IC_CMD, title, usage[0] ? usage : "Tab completes the first one.", false, L.text);
        return;
    }
    if (!M.parsed_ok) {
        const char *why = M.expand_err[0] ? M.expand_err : M.parse.error;
        char usage[256] = "";
        if (M.parse.def) cmd_usage(M.parse.def, usage, sizeof usage);
        row_ui(BARE_ID("cl_status"), IC_INFO, why, usage, false, L.danger);
        return;
    }
    const CmdDef *d = M.parse.def;
    if (M.parse.commands > 1)
        snprintf(title, sizeof title, "Review %d commands, then run them", M.parse.commands);
    else
        snprintf(title, sizeof title, "%s", d->label);
    int n = snprintf(detail, sizeof detail, "Enter: %s", M.parse.review ? "shows them first" : d->help);
    if (M.parse.argc && n < (int)sizeof detail) {
        n += snprintf(detail + n, sizeof detail - (size_t)n, "  \xC2\xB7 ");
        for (int i = 0; i < M.parse.argc && n < (int)sizeof detail; i++)
            n += snprintf(detail + n, sizeof detail - (size_t)n, " %s", M.parse.argv[i]);
    }
    row_ui(BARE_ID("cl_status"), d->icon ? d->icon : IC_CMD, title, detail, M.sel < 0, L.text);
}

/* Inside the address popup's column. */
void ui_cmdline_popup(Tab *t) {
    (void)t;
    status_row();
    if (M.has_placeholders && M.expanded[0] && !M.hist) {
        char detail[CMD_LINE_MAX + 16];
        snprintf(detail, sizeof detail, "%s", M.expanded);
        row_ui(BARE_ID("cl_expanded"), IC_INFO, "With placeholders filled in", detail, false, L.text);
    }
    if (M.help[0]) {
        /* at most about half the window high; the rest scrolls */
        float most = app.win.y * 0.55f < 120 ? 120 : app.win.y * 0.55f;
        bare_column(.id = BARE_ID("cl_help"), .width = BARE_GROW, .max_height = most, .scroll = BARE_SCROLL_Y,
                    .pad = { 6, 12, 6, 12 }, .gap = 2) {
            const char *p = M.help;
            int line = 0;
            while (*p && line < 200) {
                const char *e = strchr(p, '\n');
                int len = e ? (int)(e - p) : (int)strlen(p);
                char one[400];
                snprintf(one, sizeof one, "%.*s", len, p);
                bare_text(one, .font = line == 0 ? app.font : BARE_MONO, .size = line == 0 ? L.font : 12,
                          .color = line == 0 ? L.text : L.muted, .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
                line++;
                p = e ? e + 1 : p + len;
            }
        }
    }
    for (int i = 0; i < M.count; i++) {
        const Row *r = &M.rows[i];
        if (row_ui(BARE_IDI("cl_row", (uint32_t)i), r->icon, r->title, r->detail, i == M.sel,
                   r->kind == ROW_NOTE ? L.muted : L.text) && r->kind != ROW_NOTE) {
            Row copy = *r;
            apply(&copy);
            break;
        }
    }
    if (M.count && !M.hist)
        bare_row(.width = BARE_GROW, .pad = { 2, 12, 2, 12 }, .passthrough = true)
        bare_text("Tab completes  \xC2\xB7  Ctrl+R past commands", .font = app.font,
                  .size = 11, .color = L.faint, .nowrap = true, .shadow = L.text_shadow);
}
