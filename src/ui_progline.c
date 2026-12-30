/* ui_progline.c: completion for a program line in the address bar ("ffmpeg -i clip.mp4", ">git status").
 *
 * While a program line is typed, the dropdown shows candidates for the word at the end of the text:
 *   - the first word: programs on the search path whose names start with it, and folders opened lately;
 *   - a word that starts with "-" or "/": the options that the help text of the program lists;
 *   - the first argument: the subcommands that the help text lists ("winget install");
 *   - any other word: the files and folders whose names start with it (relative to the working folder);
 *   - after these: the lines run before that start with the text.
 * Tab completes the highlighted candidate (or the first one). Up and Down move the highlight. Enter puts a
 * highlighted candidate in the field. None of these runs the line: only Enter with no highlight runs it (ui_chrome.c).
 *
 * The help text: the first time that a line names a console program, a worker thread starts the program one time
 * with "--help" (then "-h", "-help" and "/?", until a text lists options; a program in the Windows folder gets "/?"
 * only). The program gets no window, no input, the temporary folder as its working folder and 3 seconds, and the
 * thread reads what it writes. Window programs and scripts are never started for their help. cliargs.c reads the
 * text. Each program is read once while Conqueror runs. */
#include "app.h"
#include "cliargs.h"
#include "plat/plat_file.h"
#include "plat/plat_launch.h"
#include "plat/plat_shell.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#define MAX_ROWS 8
#define MAX_COMPLETIONS 6       /* the rest is for lines run before */
#define HELP_OPTS 600
#define HELP_TEXT (256 * 1024)
#define HELP_SECONDS 3

/* ---- the help text of programs ------------------------------------------------------------------------------- */

enum { HELP_READING = 1, HELP_DONE = 2 };

typedef struct Help {
    wchar_t path[ADDR_MAX];
    char name[128];             /* "ffmpeg", for the dropdown */
    PlatAtomic state;
    bool skipped;               /* a window program or a script: never started */
    CliOpt *opts;               /* set by the worker before state becomes HELP_DONE */
    int count;
} Help;

static Help *helps[96];
static int help_count;

/* Starts exe with the arguments and reads what it writes (stdout and stderr) into out. Returns the length. */
static int run_help(const wchar_t *exe, const wchar_t *const *args, int n_args, char *out, int cap) {
    static const int cl_cap = ADDR_MAX + 64;
    wchar_t *cl = malloc(sizeof(wchar_t) * (size_t)cl_cap);
    wchar_t tmp[ADDR_MAX];
    int n = 0, len = 0;
    if (!cl) return 0;
    PlatFile *r = NULL, *w = NULL, *nul = NULL;
    PlatProc *p = NULL;
    bool ok = win_arg_append(cl, cl_cap, &n, exe);
    for (int i = 0; ok && i < n_args; i++) ok = win_arg_append(cl, cl_cap, &n, args[i]);
    if (ok && plat_temp_dir(tmp, ADDR_MAX) && plat_pipe(&r, &w, 1 << 16, false, true)) {
        nul = plat_file_open(L"NUL", PLAT_OPEN_READ | PLAT_SHARE_READ | PLAT_SHARE_WRITE | PLAT_OPEN_INHERIT);
        if (nul) {
            PlatProcSpec spec = { .exe = exe, .cmdline = cl, .cwd = tmp,
                                  .flags = PLAT_PROC_NO_WINDOW | PLAT_PROC_KILL_ON_CLOSE | PLAT_PROC_INHERIT |
                                           PLAT_PROC_LOW_PRIORITY,
                                  .std_in = nul, .std_out = w, .std_err = w };
            bool create_failed = false;
            p = plat_launch_helper(&spec, &create_failed);
        }
    }
    if (w) plat_file_close(w);   /* only the child has the write end now: the pipe breaks when it ends */
    if (nul) plat_file_close(nul);
    free(cl);
    if (p) {
        uint64_t until = plat_ticks_ms() + HELP_SECONDS * 1000;
        bool ended = false;
        while (len < cap) {
            uint32_t ready = 0, got = 0;
            if (plat_pipe_available(r, &ready) && ready) {
                uint32_t want = ready < (uint32_t)(cap - len) ? ready : (uint32_t)(cap - len);
                if (!plat_file_read(r, out + len, want, &got) || !got) break;
                len += (int)got;
                continue;
            }
            if (ended || plat_ticks_ms() > until) break;
            ended = plat_wait(p, 20);   /* when it ended, one more look at the pipe */
        }
        if (!ended) plat_proc_kill(p, 1);
        plat_proc_free(p);   /* the job ends what it started too */
    }
    if (r) plat_file_close(r);
    return len;
}

static unsigned read_help(void *arg) {
    Help *h = arg;
    static const wchar_t *const general[] = { L"--help", L"-h", L"-help", L"/?" };
    static const wchar_t *const windows[] = { L"/?" };
    wchar_t os[ADDR_MAX];
    int os_len = plat_os_dir(os, ADDR_MAX);
    bool in_windows = os_len > 0 && !plat_path_ncmp(h->path, os, (size_t)os_len) && h->path[os_len] == PLAT_SEP;
    const wchar_t *const *tries = in_windows ? windows : general;
    int n_tries = in_windows ? 1 : (int)countof(general);
    char *text = malloc(HELP_TEXT + 1);
    CliOpt *best = malloc(sizeof(CliOpt) * HELP_OPTS), *now = malloc(sizeof(CliOpt) * HELP_OPTS);
    int best_n = 0;
    char more[2][32];
    int n_more = 0;
    for (int i = 0; text && best && now && i < n_tries && best_n < 3; i++) {
        int len = run_help(h->path, &tries[i], 1, text, HELP_TEXT);
        if (len <= 0) continue;
        text[len] = 0;
        int n = cli_parse_help(text, now, HELP_OPTS);
        if (n > best_n) {
            CliOpt *t = best; best = now; now = t; best_n = n;
            n_more = cli_more_help(text, more);
        }
    }
    if (n_more && text && best && now) {   /* the help says where more options are ("-h long"): read that too */
        wchar_t w_more[2][32];
        const wchar_t *args[2] = { w_more[0], w_more[1] };
        for (int i = 0; i < n_more; i++) w_from_u8(w_more[i], 32, more[i], -1);
        int len = run_help(h->path, args, n_more, text, HELP_TEXT);
        text[len > 0 ? len : 0] = 0;
        int n = len > 0 ? cli_parse_help(text, now, HELP_OPTS) : 0;
        if (n > best_n) { CliOpt *t = best; best = now; now = t; best_n = n; }
    }
    free(text);
    free(now);
    h->opts = best;
    h->count = best_n;
    plat_atomic_set(&h->state, HELP_DONE);
    app_wake();
    return 0;
}

static bool is_script(const wchar_t *p) {
    const wchar_t *dot = wcsrchr(p, L'.');
    return dot && (!_wcsicmp(dot, L".bat") || !_wcsicmp(dot, L".cmd"));
}

/* The help of a program: from the list, or a new entry (a console program starts its read now). */
static Help *help_for(const wchar_t *path) {
    for (int i = 0; i < help_count; i++)
        if (!plat_path_cmp(helps[i]->path, path)) return helps[i];
    if (help_count >= (int)countof(helps)) return NULL;
    Help *h = calloc(1, sizeof *h);
    if (!h) return NULL;
    wcsncpy(h->path, path, ADDR_MAX - 1);
    const wchar_t *slash = wcsrchr(path, PLAT_SEP);
    u8_from_w(h->name, sizeof h->name, slash ? slash + 1 : path, -1);
    char *dot = strrchr(h->name, '.');
    if (dot && (!_stricmp(dot, ".exe") || !_stricmp(dot, ".com"))) *dot = 0;
    helps[help_count++] = h;
    if (is_script(path) || !plat_exe_is_console(path)) {
        h->skipped = true;
        h->state = HELP_DONE;
    } else {
        h->state = HELP_READING;
        if (!plat_thread_detach(read_help, h)) h->state = HELP_DONE;
    }
    return h;
}

/* ---- the rows ------------------------------------------------------------------------------------------------- */

typedef enum RowKind { ROW_PROGRAM, ROW_OPTION, ROW_SUB, ROW_PATH, ROW_PLACE, ROW_HISTORY } RowKind;

typedef struct Row {
    RowKind kind;
    uint32_t icon;
    char title[300];
    char detail[300];
    char with[ADDR_MAX];        /* the word it puts in (ROW_HISTORY: the whole text, ROW_PLACE: the folder) */
    bool open;                  /* a folder: completes further, no space after it */
} Row;

static struct {
    char seen[ADDR_MAX * 3];
    long seen_state;            /* the help state the rows were made with */
    int base;                   /* where the program line starts in the text (after a ">") */
    CliWord word;
    Help *help;                 /* the program of the line, when it is known */
    Row rows[MAX_ROWS];
    int count, sel;
} P;

static const char *skip_spaces(const char *s) { while (*s == ' ' || *s == '\t') s++; return s; }

static Row *add_row(RowKind k, uint32_t icon, const char *title, const char *detail, const char *with, bool open) {
    if (P.count >= MAX_ROWS) return NULL;
    Row *r = &P.rows[P.count++];
    r->kind = k;
    r->icon = icon;
    snprintf(r->title, sizeof r->title, "%s", title);
    snprintf(r->detail, sizeof r->detail, "%s", detail ? detail : "");
    snprintf(r->with, sizeof r->with, "%s", with ? with : "");
    r->open = open;
    return r;
}

static bool has_row(RowKind k, const char *with) {
    for (int i = 0; i < P.count; i++)
        if (P.rows[i].kind == k && !_stricmp(P.rows[i].with, with)) return true;
    return false;
}

#ifdef _WIN32
static bool executable(const wchar_t *name, const wchar_t *pathext) {
    const wchar_t *dot = wcsrchr(name, L'.');
    if (!dot) return false;
    size_t n = wcslen(dot);
    for (const wchar_t *e = pathext; *e;) {
        const wchar_t *end = wcschr(e, L';');
        size_t len = end ? (size_t)(end - e) : wcslen(e);
        if (len == n && !_wcsnicmp(e, dot, n)) return true;
        if (!end) break;
        e = end + 1;
    }
    return false;
}
#endif

/* Programs on the search path whose names start with word. */
static void program_rows(const char *word, int limit) {
    static wchar_t path[32767];
    wchar_t prefix[512];
    if (!word[0] || strpbrk(word, "\\/:\"") || !plat_env_get(L"PATH", path, (int)countof(path))) return;
#ifdef _WIN32
    wchar_t pathext[512];
    if (!plat_env_get(L"PATHEXT", pathext, (int)countof(pathext))) wcscpy(pathext, L".COM;.EXE;.BAT;.CMD");
#endif
    w_from_u8(prefix, (int)countof(prefix), word, -1);
    wchar_t *ctx = NULL;
    for (wchar_t *dir = wcstok_s(path, PLAT_PATH_LIST, &ctx); dir && P.count < limit; dir = wcstok_s(NULL, PLAT_PATH_LIST, &ctx)) {
        size_t dl = wcslen(dir);
        if (dl >= 2 && dir[0] == L'"' && dir[dl - 1] == L'"') { dir[dl - 1] = 0; dir++; dl -= 2; }
        if (!dl || dl > ADDR_MAX - 600) continue;
        wchar_t pattern[ADDR_MAX];
        _snwprintf(pattern, ADDR_MAX, L"%ls%ls%ls*", dir, dir[dl - 1] == PLAT_SEP ? L"" : PLAT_SEPW, prefix);
        pattern[ADDR_MAX - 1] = 0;
        PlatDir *d = plat_dir_open(pattern, PLAT_DIR_PATTERN);
        PlatDirEntry e;
        while (d && P.count < limit && plat_dir_next(d, &e)) {
            if (e.attrs & PLAT_ATTR_DIRECTORY) continue;
#ifdef _WIN32
            if (!executable(e.name, pathext)) continue;
#else
            wchar_t full[ADDR_MAX];
            if (!path_join(full, ADDR_MAX, dir, e.name) || !plat_shell_is_program(full)) continue;
#endif
            char name[NAME_MAX_U8], where[ADDR_MAX];
            u8_from_w(name, sizeof name, e.name, -1);
            char *dot = PLAT_ROOT_LEN > 1 ? strrchr(name, '.') : NULL;
            if (dot) *dot = 0;   /* typed without the extension, as the search path finds it */
            if (!_stricmp(name, word) || has_row(ROW_PROGRAM, name)) continue;
            u8_from_w(where, sizeof where, dir, -1);
            add_row(ROW_PROGRAM, IC_CMD, name, where, name, false);
        }
        plat_dir_close(d);
    }
}

/* Folders opened lately whose path has the word: picking one opens it. */
static void place_rows(const char *word, int limit) {
    const char *m[8];
    int n = history_match(HIST_LOCATION, word, false, m, 8);
    for (int i = 0; i < n && P.count < limit; i++)
        if (!has_row(ROW_PLACE, m[i])) add_row(ROW_PLACE, IC_FOLDER, m[i], "Recent", m[i], false);
}

/* Files and folders whose names start with the word ("sub\na" lists "sub\name.txt"). */
static void path_rows(const char *word, int limit) {
    char dir_part[ADDR_MAX] = "";
    const char *slash = strrchr(word, PLAT_SEPC);
    const char *fwd = strrchr(word, '/');
    if (fwd && (!slash || fwd > slash)) slash = fwd;
    const char *prefix = slash ? slash + 1 : word;
    if (slash) snprintf(dir_part, sizeof dir_part, "%.*s", (int)(slash - word + 1), word);
    if (!slash && word[0] && word[1] == ':' && !word[2]) return;   /* "C:": the next key is the "\" */
    wchar_t w_dir[ADDR_MAX], base[ADDR_MAX], w_prefix[512];
    w_from_u8(w_dir, ADDR_MAX, dir_part, -1);
    for (wchar_t *c = w_dir; *c; c++) if (*c == L'/') *c = PLAT_SEP;
    bool absolute = plat_has_root(w_dir);
    if (absolute) wcscpy(base, w_dir);
    else if (app.addr_workdir[0]) {
        if (!w_dir[0]) wcscpy(base, app.addr_workdir);
        else if (!path_join(base, ADDR_MAX, app.addr_workdir, w_dir)) return;
    } else return;
    w_from_u8(w_prefix, (int)countof(w_prefix), prefix, -1);
    if (wcspbrk(w_prefix, L"*?<>|\"")) return;
    size_t bl = wcslen(base);
    wchar_t pattern[ADDR_MAX + 8], api[ADDR_MAX + 8];
    _snwprintf(pattern, ADDR_MAX + 8, L"%ls%ls%ls*", base, bl && base[bl - 1] == PLAT_SEP ? L"" : PLAT_SEPW, w_prefix);
    pattern[ADDR_MAX + 7] = 0;
    path_for_api(api, ADDR_MAX + 8, pattern);
    PlatDir *d = plat_dir_open(api, PLAT_DIR_PATTERN);
    PlatDirEntry e;
    while (d && P.count < limit && plat_dir_next(d, &e)) {
        if (!wcscmp(e.name, L".") || !wcscmp(e.name, L"..")) continue;
        if (!app.show_hidden && (e.attrs & PLAT_ATTR_HIDDEN)) continue;
        bool folder = (e.attrs & PLAT_ATTR_DIRECTORY) != 0;
        char name[NAME_MAX_U8], with[ADDR_MAX];
        u8_from_w(name, sizeof name, e.name, -1);
        snprintf(with, sizeof with, "%s%s%s", dir_part, name, folder ? PLAT_SEPS : "");
        if (!strcmp(with, word)) continue;
        add_row(ROW_PATH, folder ? IC_FOLDER : IC_DOC, with, folder ? "Folder" : "File", with, folder);
    }
    plat_dir_close(d);
}

static void option_rows(const char *word, bool subs, int limit) {
    if (!P.help || plat_atomic_get(&P.help->state) != HELP_DONE || !P.help->count) return;
    const CliOpt *m[MAX_ROWS];
    int want = limit - P.count;
    if (want <= 0) return;
    int n = cli_match(P.help->opts, P.help->count, word, subs, m, want);
    for (int i = 0; i < n; i++)
        add_row(subs ? ROW_SUB : ROW_OPTION, subs ? IC_LIST : IC_SETTINGS, m[i]->name,
                m[i]->help[0] ? m[i]->help : subs ? "Command" : "Option", m[i]->name, false);
}

/* Lines run before that start with the text. */
static void history_rows(void) {
    const char *m[16];
    int n = history_match(HIST_COMMAND, app.addr, true, m, 16);
    for (int i = 0; i < n && P.count < MAX_ROWS; i++) {
        if (m[i][0] == ':' || !strcmp(m[i], app.addr) || has_row(ROW_HISTORY, m[i])) continue;
        add_row(ROW_HISTORY, IC_HISTORY, m[i], "Run before", m[i], false);
    }
}

/* The program that the line names: app.cls for a program line, or the text after ">". */
static Help *line_program(void) {
    if (app.cls.kind == ADDR_EXEC) return help_for(app.cls.path);
    if (app.cls.kind == ADDR_CMD_PREFIX) {
        static wchar_t w[ADDR_MAX];
        static AddrResult r;
        w_from_u8(w, ADDR_MAX, app.addr + P.base, -1);
        addr_classify(w, app.addr_workdir[0] ? app.addr_workdir : NULL, &r);
        if (r.kind == ADDR_EXEC) return help_for(r.path);
    }
    return NULL;
}

static void update(void) {
    snprintf(P.seen, sizeof P.seen, "%s", app.addr);
    P.count = 0;
    P.sel = -1;
    const char *start = skip_spaces(app.addr);
    if (*start == '>') start = skip_spaces(start + 1);
    P.base = (int)(start - app.addr);
    cli_last_word(app.addr + P.base, &P.word);
    P.word.start += P.base;
    P.help = P.word.index > 0 ? line_program() : NULL;
    P.seen_state = P.help ? plat_atomic_get(&P.help->state) : 0;

    const char *w = P.word.word;
    if (P.word.index == 0) {
        if (app.cls.kind == ADDR_UNRESOLVED) place_rows(w, 3);
        program_rows(w, MAX_COMPLETIONS);
    } else if (w[0] == '-' || (w[0] == '/' && !strpbrk(w + 1, "\\/"))) {
        option_rows(w, false, MAX_COMPLETIONS);
        if (w[0] == '/' && !P.count) path_rows(w, MAX_COMPLETIONS);
    } else {
        if (P.word.index == 1 && app.cls.kind != ADDR_CMD_TAIL) option_rows(w, true, MAX_COMPLETIONS);
        path_rows(w, MAX_COMPLETIONS);
    }
    if (skip_spaces(app.addr)[0]) history_rows();
}

/* Puts row r in the field, or opens its folder. Never runs the line. */
static void apply(Tab *t, const Row *r) {
    if (r->kind == ROW_PLACE) {
        wchar_t w[ADDR_MAX];
        w_from_u8(w, ADDR_MAX, r->with, -1);
        app_end_edit();
        tab_go(t, LOC_DIR, w, NULL);
        return;
    }
    if (r->kind == ROW_HISTORY) snprintf(app.addr, sizeof app.addr, "%s", r->with);
    else {
        static char out[ADDR_MAX * 3];
        cli_complete(app.addr, &P.word, r->with, r->open, out, (int)sizeof out);
        snprintf(app.addr, sizeof app.addr, "%s", out);
    }
    bare_focus(BARE_ID("address"));
    bare_edit(BARE_ID("address"), BARE_EDIT_TEXT_END);
}

/* ---- the address field and its dropdown ----------------------------------------------------------------------- */

bool ui_progline_on(void) {
    if (ui_cmdline_on()) return false;
    switch (app.cls.kind) {
    case ADDR_EXEC: case ADDR_CMD_PREFIX: case ADDR_CMD_TAIL:
        return true;
    case ADDR_UNRESOLVED: {   /* a program name being typed */
        const char *s = skip_spaces(app.addr);
        return !app.cls.looks_like_path && *s != '"' && *s != '>' && !strpbrk(s, " \t\\/");
    }
    default:
        return false;
    }
}

int ui_progline_sel(void) { return ui_progline_on() ? P.sel : -1; }

bool ui_progline_field(Tab *t, BareState s) {
    if (!ui_progline_on()) { P.seen[0] = 1; P.count = 0; P.sel = -1; return false; }
    if (strcmp(P.seen, app.addr) != 0 || (P.help && plat_atomic_get(&P.help->state) != P.seen_state)) {
        /* Only the help state changed: the highlight stays on its row, or Enter would run the incomplete line. */
        static Row held;
        bool keep = !strcmp(P.seen, app.addr) && P.sel >= 0 && P.sel < P.count;
        if (keep) held = P.rows[P.sel];
        update();
        if (keep) {
            int i = 0;
            while (i < P.count && (P.rows[i].kind != held.kind || strcmp(P.rows[i].with, held.with))) i++;
            if (i == P.count) {   /* the new rows pushed it out */
                if (P.count < MAX_ROWS) P.count++;
                else i = MAX_ROWS - 1;
                P.rows[i] = held;
            }
            P.sel = i;
        }
    }
    if (!s.focused) return false;
    if (P.count) {
        int move = bare_key_pressed(BARE_KEY_DOWN) ? 1 : bare_key_pressed(BARE_KEY_UP) ? -1 : 0;
        if (move) {   /* the highlight only: the text stays, nothing runs */
            P.sel += move;
            if (P.sel < -1) P.sel = P.count - 1;
            if (P.sel >= P.count) P.sel = -1;
        }
        if (bare_key_pressed(BARE_KEY_TAB)) {
            Row r = P.rows[P.sel >= 0 ? P.sel : 0];
            apply(t, &r);
            return true;
        }
    }
    if (s.submitted && P.sel >= 0 && P.sel < P.count) {   /* Enter on a candidate: it goes in the field */
        Row r = P.rows[P.sel];
        apply(t, &r);
        return true;
    }
    return false;
}

static bool row_ui(BareId id, uint32_t glyph, const char *title, const char *detail, bool highlight) {
    bool clicked = false;
    bare_row(.id = id, .width = BARE_GROW, .min_height = 36, .pad = { 5, 12, 5, 12 }, .gap = 10, .align = BARE_CENTER,
             .radius = L.liquid ? 12.0f : 4.0f, .color = highlight ? L.sel : BARE_CLEAR, .hover = { .color = L.hover },
             .press = { .scale = L.liquid ? 0.98f : 0 }, .animate = L.fast) {
        clicked = bare_this().clicked;
        ui_icon(glyph, 14, L.muted);
        bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_CENTER) {
            /* the name stays whole; the description gives way (a very long path ends with "...") */
            bare_text(title, .font = BARE_MONO, .size = L.font - 0.5f, .color = L.text, .nowrap = true,
                      .ellipsis = strlen(title) > 60, .shadow = L.text_shadow);
            if (detail && detail[0])
                bare_text(detail, .font = app.font, .size = 11.5f, .color = L.muted, .nowrap = true, .ellipsis = true,
                          .shadow = L.text_shadow);
        }
    }
    return clicked;
}

void ui_progline_popup(Tab *t) {
    if (!ui_progline_on()) return;
    for (int i = 0; i < P.count; i++) {
        const Row *r = &P.rows[i];
        if (row_ui(BARE_IDI("pl_row", (uint32_t)i), r->icon, r->title, r->detail, i == P.sel)) {
            Row copy = *r;
            apply(t, &copy);
            break;
        }
    }
    /* what the program's help gave, and the keys */
    char note[300] = "";
    const Help *h = P.help;
    long state = h ? plat_atomic_get((PlatAtomic *)&h->state) : 0;
    if (h && state == HELP_READING)
        snprintf(note, sizeof note, "Reading the options of %s\xE2\x80\xA6", h->name);
    else if (h && state == HELP_DONE && h->count) {
        int subs = 0;
        for (int i = 0; i < h->count; i++) subs += h->opts[i].sub;
        if (subs && h->count - subs)
            snprintf(note, sizeof note, "%s: %d options, %d commands", h->name, h->count - subs, subs);
        else if (subs) snprintf(note, sizeof note, "%s: %d commands", h->name, subs);
        else snprintf(note, sizeof note, P.word.word[0] == '-' ? "%s: %d options" : "%s: %d options. Add - to see them.",
                      h->name, h->count);
    } else if (h && state == HELP_DONE && !h->skipped && P.word.word[0] == '-')
        snprintf(note, sizeof note, "%s's help lists no options", h->name);
    char line[400];
    snprintf(line, sizeof line, "%s%s%s", P.count ? "Tab completes" : "",
             P.count && note[0] ? "  \xC2\xB7  " : "", note);
    if (line[0])
        bare_row(.width = BARE_GROW, .pad = { 2, 12, 2, 12 }, .passthrough = true)
        bare_text(line, .font = app.font, .size = 11, .color = L.faint, .nowrap = true, .ellipsis = true,
                  .shadow = L.text_shadow);
}
