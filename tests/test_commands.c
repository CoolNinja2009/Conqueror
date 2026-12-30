/* test_commands.c: the ":" command line (src/cmd.c) and its place in the address bar (src/addr.c).
 *
 * The registry here is a small table of its own, in the shape of ui_commands.c: the parser, completion and
 * placeholders do not depend on the UI. The cases: ":" commands next to programs and folders with the same name
 * (edit.exe on PATH, a folder named "edit"), quoting, placeholders, and text that must never run when it is
 * typed, completed or chosen with the arrows. A case that fails now is kept with a "// FAILS:" note. */
#include "test.h"
#include "plat/plat.h"
#include "../src/addr.h"
#include "../src/cmd.h"

#include <stdlib.h>

enum { T_COPY = 1, T_MOVE, T_DELETE, T_VIEW_DETAILS, T_VIEW_LIST, T_GO_HOME, T_GO_TO, T_EDIT, T_SORT_NAME, T_HELP, T_SEND,
       T_SEEK, T_OPEN_URL, T_RENAME, T_PLAY };

static const char *const order[] = { "ascending", "descending", NULL };
static const char *const how[] = { "permanent", NULL };

static const CmdDef table[] = {
    { T_COPY, "copy", NULL, "Copy to Folder", "Copies.", "", 0, CMD_CHANGES_FILES | CMD_SELECTION,
      { { "destination", CMD_ARG_FOLDER, true, false, NULL }, { "items", CMD_ARG_PATH, false, true, NULL } }, 2 },
    { T_MOVE, "move", NULL, "Move to Folder", "Moves.", "", 0, CMD_CHANGES_FILES | CMD_SELECTION,
      { { "destination", CMD_ARG_FOLDER, false, false, NULL }, { "items", CMD_ARG_PATH, false, true, NULL } }, 2 },
    { T_DELETE, "delete", NULL, "Delete", "Deletes.", "Del", 0, CMD_CHANGES_FILES | CMD_SELECTION,
      { { "how", CMD_ARG_CHOICE, true, false, how } }, 1 },
    { T_VIEW_DETAILS, "view", "details", "View as details", "Details.", "", 0, 0, { { 0 } }, 0 },
    { T_VIEW_LIST, "view", "list", "View as list", "List.", "", 0, 0, { { 0 } }, 0 },
    { T_GO_HOME, "go", "home", "Go Home", "Home.", "", 0, 0, { { 0 } }, 0 },
    { T_GO_TO, "go", NULL, "Go to a folder", "Goes.", "", 0, 0, { { "folder", CMD_ARG_FOLDER, false, false, NULL } }, 1 },
    { T_EDIT, "edit", NULL, "Edit", "Opens the editor.", "", 0, CMD_SELECTION, { { "file", CMD_ARG_PATH, true, false, NULL } }, 1 },
    { T_SORT_NAME, "sort", "name", "Sort by name", "Sorts.", "", 0, 0, { { "order", CMD_ARG_CHOICE, true, false, order } }, 1 },
    { T_HELP, "help", NULL, "Help", "Shows help.", "", 0, CMD_NO_PALETTE, { { "command", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { T_SEND, "send", NULL, "Send", "Sends to a peer.", "", 0, CMD_SELECTION, { { "peer", CMD_ARG_PEER, false, false, NULL } }, 1 },
    { T_SEEK, "seek", NULL, "Seek", "Seeks.", "", 0, 0, { { "time", CMD_ARG_DURATION, false, false, NULL } }, 1 },
    { T_OPEN_URL, "fetch", NULL, "Fetch", "Downloads.", "", 0, 0, { { "link", CMD_ARG_URL, false, false, NULL } }, 1 },
    { T_RENAME, "rename", NULL, "Rename", "Renames.", "F2", 0, CMD_CHANGES_FILES, { { "name", CMD_ARG_NAME, false, false, NULL } }, 1 },
    { T_PLAY, "play", NULL, "Play", "Plays.", "", 0, CMD_SELECTION, { { "player", CMD_ARG_CHOICE, true, false, (const char *const[]){ "mpv", "vlc", NULL } } }, 1 },
};

static char fx_u8[MAX_PATH * 3];
static CmdContext ctx;

static void setup(void) {
    cmd_register(table, (int)(sizeof table / sizeof table[0]));
    fx_begin(L"commands");
    WideCharToMultiByte(CP_UTF8, 0, fixture_root, -1, fx_u8, sizeof fx_u8, NULL, NULL);
    fx_dir(L"edit");                 /* a folder with a command's name */
    fx_dir(L"My Folder");
    fx_dir(L"sub");
    fx_file(L"a.txt", "a");
    fx_file(L"b c.txt", "b");
    fx_file(L"keep.txt", "keep");
    fx_file(L"sub\\inner.txt", "i");
    memset(&ctx, 0, sizeof ctx);
    ctx.dir = fx_u8;
}

static bool exists(const wchar_t *rel) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
}

/* ---- the address bar: ":" always means a command -------------------------------------------------------------- */

TEST(colon_text_is_a_command_not_a_folder_or_program) {
    /* edit.exe on PATH: a copy of cmd.exe named edit.exe in a folder put first on PATH */
    wchar_t bin[MAX_PATH * 2], sys[MAX_PATH], src[MAX_PATH], dst[MAX_PATH * 2];
    fx_path(bin, L"bin");
    CreateDirectoryW(bin, NULL);
#ifdef _WIN32
    GetSystemDirectoryW(sys, MAX_PATH);
    _snwprintf(src, MAX_PATH, L"%ls\\cmd.exe", sys);
    _snwprintf(dst, MAX_PATH * 2, L"%ls\\edit.exe", bin);
#else
    wcscpy(sys, L"/usr/bin");
    _snwprintf(src, MAX_PATH, L"%ls/true", sys);
    _snwprintf(dst, MAX_PATH * 2, L"%ls/edit", bin);
#endif
    CHECK(CopyFileW(src, dst, FALSE));
    static wchar_t path[32768], old[32768];
    GetEnvironmentVariableW(L"PATH", old, 32768);
    _snwprintf(path, 32768, L"%ls%c%ls", bin, PLAT_SEP == L'/' ? ':' : ';', old);
    SetEnvironmentVariableW(L"PATH", path);

    static AddrResult r;
    addr_classify(L":edit", fixture_root, &r);
    CHECK(r.kind == ADDR_COMMAND);
    CHECK(wcscmp(r.args, L"edit") == 0);
    addr_classify(L"  :edit a.txt", fixture_root, &r);
    CHECK(r.kind == ADDR_COMMAND && wcscmp(r.args, L"edit a.txt") == 0);
    addr_classify(L":", fixture_root, &r);
    CHECK(r.kind == ADDR_COMMAND && r.args[0] == 0);

    /* without the ":" the folder named edit wins, as before; in a folder without it, the program does */
    addr_classify(L"edit", fixture_root, &r);
    CHECK(r.kind == ADDR_FOLDER);
    wchar_t sub[MAX_PATH * 2];
    fx_path(sub, L"sub");
    addr_classify(L"edit", sub, &r);
    CHECK(r.kind == ADDR_EXEC);

    /* a command result never starts a process */
    addr_classify(L":edit", fixture_root, &r);
    static AddrLaunch l;
    CHECK(!addr_build(&r, fixture_root, &l));
    wchar_t err[256];
    CHECK(!addr_run(&r, fixture_root, err, 256));

#ifdef _WIN32
    /* Windows can't make a folder named ":edit" (":" is not allowed in a name), so it can't take the command */
    wchar_t colon[MAX_PATH * 2];
    fx_path(colon, L":edit");
    CHECK(!CreateDirectoryW(colon, NULL));
#else
    /* Linux can: the command still wins */
    wchar_t colon[MAX_PATH * 2];
    fx_path(colon, L":edit");
    CHECK(CreateDirectoryW(colon, NULL));
#endif
    addr_classify(L":edit", fixture_root, &r);
    CHECK(r.kind == ADDR_COMMAND);

    SetEnvironmentVariableW(L"PATH", old);
}

TEST(the_command_name_wins_over_a_folder_with_that_name) {
    CmdParse p;
    CHECK(cmd_parse(":edit", &ctx, &p) && p.def->id == T_EDIT && p.argc == 0);
    /* "edit" is a folder here: as an argument it is a path, as the first word it is the command */
    CHECK(cmd_parse(":edit a.txt", &ctx, &p) && p.argc == 1 && strcmp(p.argv[0], "a.txt") == 0);
    CHECK(cmd_parse("edit", &ctx, &p) && p.def->id == T_EDIT);   /* the ":" is optional in cmd_parse */
    CHECK(!cmd_parse(":editor", &ctx, &p) && p.status == CMD_UNKNOWN);
    CHECK(strstr(p.error, ":editor") != NULL);
}

/* ---- parsing ---------------------------------------------------------------------------------------------------- */

TEST(subcommands_and_arguments) {
    CmdParse p;
    CHECK(cmd_parse(":view details", &ctx, &p) && p.def->id == T_VIEW_DETAILS);
    CHECK(cmd_parse(":VIEW List", &ctx, &p) && p.def->id == T_VIEW_LIST);   /* words without case */
    CHECK(!cmd_parse(":view", &ctx, &p) && p.status == CMD_NEEDS_SUB);
    CHECK(!cmd_parse(":view tiles", &ctx, &p) && p.status == CMD_UNKNOWN_SUB);
    /* go has subcommands and a plain form with a folder */
    CHECK(cmd_parse(":go home", &ctx, &p) && p.def->id == T_GO_HOME);
    CHECK(cmd_parse(":go sub", &ctx, &p) && p.def->id == T_GO_TO && !strcmp(p.argv[0], "sub"));
    CHECK(!cmd_parse(":go nowhere", &ctx, &p) && p.status == CMD_BAD_ARG);
    CHECK(cmd_parse(":sort name descending", &ctx, &p) && !strcmp(p.argv[0], "descending"));
    CHECK(cmd_parse(":sort name Descending", &ctx, &p));
    CHECK(!cmd_parse(":sort name sideways", &ctx, &p) && p.status == CMD_BAD_ARG);
    CHECK(!cmd_parse(":view details now", &ctx, &p) && p.status == CMD_TOO_MANY);
    CHECK(!cmd_parse(":move", &ctx, &p) && p.status == CMD_MISSING_ARG);
    CHECK(cmd_parse(":move sub", &ctx, &p));   /* the items: the selection */
    CHECK(cmd_parse(":move sub a.txt keep.txt", &ctx, &p) && p.argc == 3);
    CHECK(!cmd_parse(":move a.txt", &ctx, &p) && p.status == CMD_BAD_ARG);   /* a file is not a folder */
    CHECK(!cmd_parse(":move sub missing.txt", &ctx, &p) && p.status == CMD_BAD_ARG);
    CHECK(cmd_parse(":seek 1:30", &ctx, &p) && cmd_parse(":seek 1h30m", &ctx, &p) && cmd_parse(":seek 90", &ctx, &p));
    CHECK(!cmd_parse(":seek soon", &ctx, &p));
    double s = 0;
    CHECK(cmd_duration("1:02:03", &s) && s == 3723);
    CHECK(cmd_duration("5m", &s) && s == 300);
    CHECK(cmd_parse(":fetch https://example.com/x.zip", &ctx, &p));
    CHECK(!cmd_parse(":fetch example", &ctx, &p));
    CHECK(cmd_parse(":rename new.txt", &ctx, &p));
    CHECK(!cmd_parse(":rename a/b", &ctx, &p));
    CHECK(!cmd_parse(":send laptop", &ctx, &p));               /* no peers yet */
    CHECK(cmd_parse(":copy sub @laptop", &ctx, &p) && !strcmp(p.peer, "laptop") && p.argc == 1);   /* paths are there */
    CHECK(!cmd_parse(":copy sub @", &ctx, &p) && p.status == CMD_NO_PEERS);
    fx_dir(L"@types");
    CHECK(cmd_parse(":go \"@types\"", &ctx, &p) && !p.peer[0] && p.argc == 1);   /* in quotes it is a name */
    CmdContext rule = ctx;
    rule.syntax_only = true;
    CHECK(!cmd_parse(":copy sub @laptop", &rule, &p) && p.status == CMD_NO_PEERS);
    CHECK(!cmd_parse(":", &ctx, &p) && p.status == CMD_EMPTY);
    CHECK(!cmd_parse("   ", &ctx, &p) && p.status == CMD_EMPTY);
}

/* A command without a subcommand can have one word more than argv holds. */
TEST(limits_of_one_command) {
    CmdParse p;
    char line[CMD_LINE_MAX + 200] = ":move sub";
    for (int i = 0; i < CMD_MAX_ARGS - 1; i++) strcat(line, " a.txt");
    CHECK(cmd_parse(line, &ctx, &p) && p.argc == CMD_MAX_ARGS);
    strcat(line, " a.txt");
    CHECK(!cmd_parse(line, &ctx, &p) && p.status == CMD_TOO_MANY && p.argc <= CMD_MAX_ARGS && strstr(p.error, "Too many"));
    /* a text over the limit is refused, and never cut */
    strcpy(line, ":help ");
    memset(line + 6, 'x', CMD_LINE_MAX);
    line[6 + CMD_LINE_MAX] = 0;
    CHECK(!cmd_parse(line, &ctx, &p) && p.status == CMD_TOO_MANY);
}

TEST(a_choice_gets_the_spelling_of_the_table) {
    CmdParse p;
    CHECK(cmd_parse(":sort name Descending", &ctx, &p) && !strcmp(p.argv[0], "descending"));
    CHECK(cmd_parse(":play VLC", &ctx, &p) && !strcmp(p.argv[0], "vlc"));
    CHECK(cmd_parse(":go SUB", &ctx, &p) || PLAT_SEP == L'/');
    char help[4096];
    CHECK(cmd_help("COPY", help, sizeof help) && strstr(help, "[destination]"));
    CHECK(!cmd_help("cop", help, sizeof help));
}

TEST(quoting) {
    CmdParse p;
    CHECK(cmd_parse(":copy \"My Folder\" \"b c.txt\" a.txt", &ctx, &p));
    CHECK(p.argc == 3 && !strcmp(p.argv[0], "My Folder") && !strcmp(p.argv[1], "b c.txt"));
    CHECK(!cmd_parse(":copy My Folder", &ctx, &p) && p.status == CMD_BAD_ARG);   /* "My" is not a folder */
    CHECK(!cmd_parse(":copy \"My Folder", &ctx, &p) && p.status == CMD_BAD_QUOTE);
    char full[MAX_PATH * 3 + 32];
    snprintf(full, sizeof full, ":copy \"%s\\My Folder\" a.txt", fx_u8);   /* a full path */
    CHECK(cmd_parse(full, &ctx, &p));
    snprintf(full, sizeof full, ":copy \"%s\\My Folder\" a.txt", fx_u8);
    CHECK(!cmd_parse(full, NULL, &p));   /* no folder to start from: a relative item can't be found */
    /* ";" splits commands, but not inside quotes */
    int st[8], ln[8];
    CHECK(cmd_split(":view list; :go home", st, ln, 8) == 2);
    CHECK(cmd_split(":rename \"a;b\"", st, ln, 8) == 1);
    CHECK(cmd_split(":view list\n:go home\r\n:delete", st, ln, 8) == 3);
    CHECK(cmd_parse(":view list; :go home", &ctx, &p) && p.commands == 2 && p.review);
    CHECK(cmd_parse(":view list", &ctx, &p) && p.commands == 1 && !p.review);
    CHECK(cmd_parse(":view list\n", &ctx, &p) && p.review);   /* a line break: review */
}

/* ---- placeholders ----------------------------------------------------------------------------------------------- */

TEST(placeholders) {
    char out[CMD_LINE_MAX], err[200];
    char a[MAX_PATH * 3], b[MAX_PATH * 3];
    snprintf(a, sizeof a, "%s\\a.txt", fx_u8);
    snprintf(b, sizeof b, "%s\\b c.txt", fx_u8);
    const char *sel[2] = { a, b };
    CmdContext c = ctx;
    c.sel = sel;
    c.sel_count = 2;
    c.clip = "https://example.com/file";
    CHECK(cmd_has_placeholders(":copy {dir} {sel}"));
    CHECK(!cmd_has_placeholders(":copy sub"));
    CHECK(cmd_expand(":copy sub {sel}", &c, out, sizeof out, err, sizeof err));
    char want[CMD_LINE_MAX];
    snprintf(want, sizeof want, ":copy sub %s \"%s\"", a, b);
    CHECK(!strcmp(out, want));
    CmdParse p;
    CHECK(cmd_parse(out, &c, &p) && p.argc == 3 && !strcmp(p.argv[2], b));
    CHECK(cmd_expand(":fetch {clip}", &c, out, sizeof out, err, sizeof err) && !strcmp(out, ":fetch https://example.com/file"));
    /* no value: an error, and nothing comes out */
    c.sel_count = 0;
    CHECK(!cmd_expand(":copy sub {sel}", &c, out, sizeof out, err, sizeof err) && strstr(err, "{sel}"));
    c.dir = NULL;
    CHECK(!cmd_expand(":go {dir}", &c, out, sizeof out, err, sizeof err) && strstr(err, "{dir}"));
    c.clip = "two\nlines";
    CHECK(!cmd_expand(":fetch {clip}", &c, out, sizeof out, err, sizeof err));
    /* a value can't add a command of its own: a quote in it is refused */
    c.clip = "x\"; :delete permanent; \"";
    CHECK(!cmd_expand(":rename {clip}", &c, out, sizeof out, err, sizeof err) && strstr(err, "quote"));
    /* ";" in a value stays inside quotes: still one command */
    c.clip = "a;b";
    CHECK(cmd_expand(":rename {clip}", &c, out, sizeof out, err, sizeof err) && !strcmp(out, ":rename \"a;b\""));
    CHECK(cmd_parse(out, &c, &p) && p.commands == 1 && !strcmp(p.argv[0], "a;b"));
}

/* ---- completion ------------------------------------------------------------------------------------------------- */

TEST(completion) {
    CmdCursor c;
    char out[CMD_LINE_MAX];
    const CmdDef *d[8];
    cmd_cursor(":vi", &c);
    CHECK(c.part == CMD_PART_NAME && !strcmp(c.word, "vi"));
    CHECK(cmd_match_names("vi", d, 8) == 1 && !strcmp(d[0]->name, "view"));
    cmd_complete(":vi", &c, "view", false, out, sizeof out);
    CHECK(!strcmp(out, ":view "));
    cmd_cursor(":view ", &c);
    CHECK(c.part == CMD_PART_SUB && !strcmp(c.name, "view"));
    CHECK(cmd_match_subs("view", "", d, 8) == 2);
    cmd_cursor(":view de", &c);
    CHECK(cmd_match_subs("view", c.word, d, 8) == 1 && !strcmp(d[0]->sub, "details"));
    /* go: "h" starts a subcommand; "s" is the plain form's folder */
    cmd_cursor(":go h", &c);
    CHECK(c.part == CMD_PART_SUB);
    cmd_cursor(":go s", &c);
    CHECK(c.part == CMD_PART_ARG && c.def->id == T_GO_TO && c.arg && c.arg->type == CMD_ARG_FOLDER);
    cmd_cursor(":sort name d", &c);
    const char *ch[4];
    CHECK(c.part == CMD_PART_ARG && cmd_match_choices(c.arg, c.word, ch, 4) == 1 && !strcmp(ch[0], "descending"));
    /* the last command of several */
    cmd_cursor(":view list; :go h", &c);
    CHECK(c.part == CMD_PART_SUB && !strcmp(c.name, "go") && !strcmp(c.word, "h"));
    /* a completion with a space is quoted; a folder stays open */
    cmd_cursor(":copy My", &c);
    cmd_complete(":copy My", &c, "My Folder\\", true, out, sizeof out);
    CHECK(!strcmp(out, ":copy \"My Folder\\"));
    cmd_cursor(":copy sub b", &c);
    CHECK(c.arg && c.arg->type == CMD_ARG_PATH && c.arg->many);
    cmd_complete(":copy sub b", &c, "b c.txt", false, out, sizeof out);
    CHECK(!strcmp(out, ":copy sub \"b c.txt\" "));
    char help[4096];
    CHECK(cmd_help(NULL, help, sizeof help) && strstr(help, ":view ...") && strstr(help, ":copy"));
    CHECK(cmd_help("copy", help, sizeof help) && strstr(help, "[destination]") && strstr(help, "changes files"));
    CHECK(!cmd_help("nothing", help, sizeof help));
    cmd_usage(&table[1], help, sizeof help);
    CHECK(!strcmp(help, ":move <destination> [items...]"));
}

/* Typing, completing and choosing with the arrows only read the text: these calls run nothing. Each dangerous
 * text goes through every function that the address bar calls before Enter, and the files stay. */
TEST(typing_and_completing_never_run_anything) {
    static const char *texts[] = {
        ":delete", ":delete permanent", ":move sub a.txt keep.txt", ":copy {sel}", ":rename x",
        ":delete; :delete", ":delete\n:delete permanent", ">del /q *", "cmd /c del /q *", ":go home & del /q *",
        ":edit \"; del /q * \"", ":\"", ":;;;", ":help delete",
    };
    const wchar_t *wide[] = { L":delete permanent", L">del /q *", L"cmd /c del /q *", L":edit & del /q *" };
    char out[CMD_LINE_MAX], err[200];
    for (size_t i = 0; i < sizeof texts / sizeof texts[0]; i++) {
        CmdParse p;
        CmdCursor c;
        const CmdDef *d[8];
        const char *ch[8];
        cmd_parse(texts[i], &ctx, &p);
        cmd_cursor(texts[i], &c);
        cmd_match_names(c.word, d, 8);
        if (c.part == CMD_PART_SUB) cmd_match_subs(c.name, c.word, d, 8);
        if (c.part == CMD_PART_ARG && c.arg) cmd_match_choices(c.arg, c.word, ch, 8);
        cmd_complete(texts[i], &c, "permanent", false, out, sizeof out);
        cmd_expand(texts[i], &ctx, out, sizeof out, err, sizeof err);
    }
    static AddrResult r;
    for (size_t i = 0; i < sizeof wide / sizeof wide[0]; i++) {
        addr_classify(wide[i], fixture_root, &r);
        wchar_t sugg[4][ADDR_MAX];
        addr_suggest(wide[i], fixture_root, sugg, 4);
    }
    CHECK(exists(L"a.txt") && exists(L"b c.txt") && exists(L"keep.txt") && exists(L"sub\\inner.txt"));
    CHECK(exists(L"edit") && exists(L"My Folder"));
}

int main(void) {
    SetErrorMode(SEM_FAILCRITICALERRORS);
    setup();
    RUN(colon_text_is_a_command_not_a_folder_or_program);
    RUN(the_command_name_wins_over_a_folder_with_that_name);
    RUN(subcommands_and_arguments);
    RUN(limits_of_one_command);
    RUN(a_choice_gets_the_spelling_of_the_table);
    RUN(quoting);
    RUN(placeholders);
    RUN(completion);
    RUN(typing_and_completing_never_run_anything);
    fx_end();
    return TEST_EXIT();
}
