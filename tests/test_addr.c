/* Address bar fixtures (PRODUCT_SPEC: quoted paths, ampersands in names, CMD
 * built-ins, executable arguments, UNC folders, virtual locations). Only
 * classifies and builds command lines: nothing is launched. */
#include "test.h"
#include <shellapi.h>
#include "addr.h"
#include "util.h"

static AddrResult r;
static wchar_t cwd[MAX_PATH * 2];

static void setup(void) {
    fx_begin(L"addr");
    fx_dir(L"Projects");
    fx_dir(L"Projects\\nested");
    fx_dir(L"Projects\\nested\\deeper");
    fx_dir(L"empty");
    fx_dir(L"cmd");                         /* a folder named like a command */
    fx_dir(L"with space");
    fx_dir(L"Ünïcødé ✓");
    fx_file(L"Tom & Jerry.txt", "hi");
    fx_dir(L"A&B");
    fx_file(L"A&B\\report&final.txt", "amp");
    fx_file(L"notes.txt", "notes");
    fx_file(L"run me.bat", "@echo hi");
    fx_path(cwd, L"Projects");
}

TEST(existing_paths_navigate_or_open) {
    wchar_t want[MAX_PATH * 2];
    addr_classify(fixture_root, cwd, &r);
    CHECK(r.kind == ADDR_FOLDER);
    CHECK_WSTR(r.path, fixture_root);

    addr_classify(L"nested", cwd, &r);                              /* relative to the active pane */
    fx_path(want, L"Projects\\nested");
    CHECK(r.kind == ADDR_FOLDER);
    CHECK_WSTR(r.path, want);

    addr_classify(L"nested\\deeper\\..\\..", cwd, &r);
    CHECK(r.kind == ADDR_FOLDER);
    CHECK_WSTR(r.path, cwd);

    addr_classify(L"..\\Tom & Jerry.txt", cwd, &r);                  /* an ampersand is just a character */
    fx_path(want, L"Tom & Jerry.txt");
    CHECK(r.kind == ADDR_FILE);
    CHECK_WSTR(r.path, want);

    wchar_t quoted[MAX_PATH * 2 + 4];
    fx_path(want, L"with space");
    _snwprintf(quoted, countof(quoted), L"  \"%ls\"  ", want);
    addr_classify(quoted, NULL, &r);                                 /* quoted, padded, from a virtual location */
    CHECK(r.kind == ADDR_FOLDER);
    CHECK_WSTR(r.path, want);

    addr_classify(L"..\\Ünïcødé ✓", cwd, &r);
    fx_path(want, L"Ünïcødé ✓");
    CHECK(r.kind == ADDR_FOLDER);
    CHECK_WSTR(r.path, want);

#ifdef _WIN32
    addr_classify(L"%SystemRoot%", NULL, &r);                         /* environment variables */
    CHECK(r.kind == ADDR_FOLDER);
    wchar_t sysroot[MAX_PATH];
    GetEnvironmentVariableW(L"SystemRoot", sysroot, MAX_PATH);
    CHECK(_wcsicmp(r.path, sysroot) == 0);

    addr_classify(L"NESTED\\DEEPER\\", cwd, &r);                     /* typed in other capitals: the disk's names */
    fx_path(want, L"Projects\\nested\\deeper");
    CHECK(r.kind == ADDR_FOLDER);
    CHECK_WSTR(r.path, want);

    addr_classify(L"..\\tom & JERRY.TXT", cwd, &r);
    fx_path(want, L"Tom & Jerry.txt");
    CHECK(r.kind == ADDR_FILE);
    CHECK_WSTR(r.path, want);

    addr_classify(L"c:\\WINDOWS\\system32", NULL, &r);
    CHECK(r.kind == ADDR_FOLDER);
    CHECK(wcsncmp(r.path, L"C:\\Windows\\", 11) == 0);

    addr_classify(L"c:", NULL, &r);

    CHECK(r.kind == ADDR_FOLDER);
    CHECK_WSTR(r.path, L"C:\\");

    addr_classify(L"C:/Windows/", NULL, &r);
    CHECK(r.kind == ADDR_FOLDER);
    CHECK(_wcsicmp(r.path, L"C:\\Windows") == 0);
#else
    addr_classify(L"$HOME", NULL, &r);
    CHECK(r.kind == ADDR_FOLDER);
    addr_classify(L"~", NULL, &r);
    CHECK(r.kind == ADDR_FOLDER);
    addr_classify(L"/", NULL, &r);
    CHECK(r.kind == ADDR_FOLDER);
    CHECK_WSTR(r.path, L"/");
    addr_classify(L"NESTED/DEEPER/", cwd, &r);                       /* the capitals count */
    CHECK(r.kind == ADDR_UNRESOLVED && r.looks_like_path);
    fx_dir(L"Projects/cost $HOME?");                                 /* a name on the disk wins over a variable */
    fx_path(want, L"Projects/cost $HOME?");
    addr_classify(L"cost $HOME?", cwd, &r);
    CHECK(r.kind == ADDR_FOLDER);
    CHECK_WSTR(r.path, want);
#endif
}

TEST(existing_paths_win_over_command_names) {
    wchar_t up[MAX_PATH * 2];
    wcscpy(up, fixture_root);
    addr_classify(L"cmd", up, &r);
    CHECK(r.kind == ADDR_FOLDER);                                     /* the folder "cmd", not cmd.exe */
    addr_classify(L"cmd", cwd, &r);
    CHECK(r.kind == ADDR_CMD);
}

#ifdef _WIN32
TEST(cmd_forms) {
    addr_classify(L"cmd.exe", cwd, &r);
    CHECK(r.kind == ADDR_CMD);
    addr_classify(L"CMD /k dir /a", cwd, &r);
    CHECK(r.kind == ADDR_CMD_TAIL && r.keep_open);
    CHECK_WSTR(r.args, L"/k dir /a");
    addr_classify(L"cmd /c dir \"a b\" && echo \"x|y\"", cwd, &r);
    CHECK(r.kind == ADDR_CMD_TAIL && !r.keep_open);
    CHECK_WSTR(r.args, L"/c dir \"a b\" && echo \"x|y\"");            /* quoting and operators preserved */

    AddrLaunch l;
    CHECK(addr_build(&r, cwd, &l));
    CHECK(wcsstr(l.cmdline, L"cmd.exe\" /c dir \"a b\" && echo \"x|y\"") != NULL);
    CHECK_WSTR(l.workdir, cwd);                                       /* passed separately from the text */

    addr_classify(L">git status --short", cwd, &r);
    CHECK(r.kind == ADDR_CMD_PREFIX);
    CHECK_WSTR(r.args, L"git status --short");
    CHECK(addr_build(&r, cwd, &l));
    CHECK(wcsstr(l.cmdline, L"/s /k \"git status --short\"") != NULL);

    addr_classify(L">", cwd, &r);
    CHECK(r.kind == ADDR_CMD);
}
#else
TEST(cmd_forms) {
    AddrLaunch l;
    addr_classify(L"bash", cwd, &r);
    CHECK(r.kind == ADDR_CMD);
    CHECK(addr_build(&r, cwd, &l) && l.console && l.app[0] == L'/');
    CHECK_WSTR(l.workdir, cwd);
    addr_classify(L"sh -c 'ls | wc -l'", cwd, &r);
    CHECK(r.kind == ADDR_EXEC);
    CHECK_WSTR(r.args, L"-c 'ls | wc -l'");
    CHECK(addr_build(&r, cwd, &l) && l.console);                      /* no window of its own: in a terminal */
    CHECK(wcsstr(l.cmdline, L"sh' -c 'ls | wc -l'\nexec /") != NULL);
    addr_classify(L">git log --format=\"%h x\"", cwd, &r);
    CHECK(r.kind == ADDR_CMD_PREFIX);
    CHECK(addr_build(&r, cwd, &l) && l.console);
    CHECK(wcsstr(l.cmdline, L" -c \"git log --format=\\\"%h x\\\"\nexec /") != NULL);
    addr_classify(L">", cwd, &r);
    CHECK(r.kind == ADDR_CMD);
}
#endif

#ifdef _WIN32
TEST(programs_resolve_with_arguments) {
    addr_classify(L"notepad notes.txt", cwd, &r);
    CHECK(r.kind == ADDR_EXEC);
    CHECK(wcsstr(r.path, L"notepad.exe") != NULL || wcsstr(r.path, L"Notepad.exe") != NULL ||
          wcsstr(r.path, L"NOTEPAD.EXE") != NULL);
    CHECK_WSTR(r.args, L"notes.txt");
    AddrLaunch l;
    CHECK(addr_build(&r, cwd, &l));
    CHECK_WSTR(l.app, r.path);
    CHECK_WSTR(l.workdir, cwd);

    wchar_t bat[MAX_PATH * 2 + 8];
    _snwprintf(bat, countof(bat), L"\"..\\run me.bat\" one two");
    addr_classify(bat, cwd, &r);
    CHECK(r.kind == ADDR_EXEC && r.script);
    CHECK_WSTR(r.args, L"one two");
}
#else
TEST(programs_resolve_with_arguments) {
    addr_classify(L"sleep notes.txt", cwd, &r);
    CHECK(r.kind == ADDR_EXEC && wcsstr(r.path, L"/sleep"));
    CHECK_WSTR(r.args, L"notes.txt");
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"run me.bat");
    addr_classify(L"\"../run me.bat\" one two", cwd, &r);              /* no permission to run it */
    CHECK(r.kind == ADDR_UNRESOLVED);
    CHECK(chmod(wx(p), 0755) == 0);
    addr_classify(L"\"../run me.bat\" one two", cwd, &r);
    CHECK(r.kind == ADDR_EXEC);
    CHECK_WSTR(r.path, p);
    CHECK_WSTR(r.args, L"one two");
}
#endif

TEST(protocols_and_shell_targets_go_to_the_shell) {
    addr_classify(L"ms-settings:display", cwd, &r);
    CHECK(r.kind == ADDR_SHELL);
    CHECK_WSTR(r.path, L"ms-settings:display");
    addr_classify(L"shell:Downloads", NULL, &r);
    CHECK(r.kind == ADDR_SHELL);
    addr_classify(L"https://example.com", NULL, &r);                 /* no space: still a URL, not a path */
    CHECK(r.kind == ADDR_SHELL);
    addr_classify(L"https://example.com/a b", NULL, &r);
    CHECK(r.kind == ADDR_SHELL);
    #ifdef _WIN32
    addr_classify(L"C:", NULL, &r);                                   /* a drive is not a scheme */
    CHECK(r.kind == ADDR_FOLDER);
#endif
}

TEST(misspelled_paths_and_text_never_run) {
    addr_classify(L"C:\\Windwos\\Sytem32", NULL, &r);
    CHECK(r.kind == ADDR_UNRESOLVED && r.looks_like_path);
    addr_classify(L"nestd\\deeper", cwd, &r);
    CHECK(r.kind == ADDR_UNRESOLVED && r.looks_like_path);
    addr_classify(L"holiday photos 2024", cwd, &r);
    CHECK(r.kind == ADDR_UNRESOLVED && !r.looks_like_path);
    addr_classify(L"notes.txt", cwd, &r);                             /* not in this folder, not a program */
    CHECK(r.kind == ADDR_UNRESOLVED);
    addr_classify(L"   ", cwd, &r);
    CHECK(r.kind == ADDR_EMPTY);
    AddrLaunch l;
    CHECK(!addr_build(&r, cwd, &l));
}

TEST(virtual_locations_have_no_working_folder) {
    addr_classify(L"cmd", NULL, &r);
    CHECK(r.kind == ADDR_CMD && r.needs_folder);
    AddrLaunch l;
    CHECK(!addr_build(&r, NULL, &l));
    addr_classify(L">dir", NULL, &r);
    CHECK(r.needs_folder);
    addr_classify(L"sort", NULL, &r);
    CHECK(r.kind == ADDR_EXEC && r.needs_folder);
    addr_classify(L"nested", NULL, &r);                               /* relative needs a folder too */
    CHECK(r.kind != ADDR_FOLDER);
}

#ifdef _WIN32
TEST(unc_folders_go_through_pushd) {
    const wchar_t *unc = L"\\\\server\\share\\dir";
    AddrLaunch l;
    addr_classify(L"cmd", unc, &r);
    CHECK(addr_build(&r, unc, &l));
    CHECK(wcsstr(l.cmdline, L"/k pushd \"\\\\server\\share\\dir\" ||") != NULL);
    CHECK(wcsstr(l.workdir, L"\\\\") != l.workdir);                   /* never a UNC working folder for cmd */

    addr_classify(L"cmd /c dir /b", unc, &r);
    CHECK(addr_build(&r, unc, &l));
    CHECK(wcsstr(l.cmdline, L"/s /c \"pushd \"\\\\server\\share\\dir\"") != NULL);
    CHECK(wcsstr(l.cmdline, L"& dir /b\"") != NULL);

    addr_classify(L">echo \"a&b\"", unc, &r);
    CHECK(addr_build(&r, unc, &l));
    CHECK(wcsstr(l.cmdline, L"& echo \"a&b\"\"") != NULL);
}
#endif

TEST(ampersands_in_names_are_plain_characters) {
    wchar_t want[MAX_PATH * 2];
    addr_classify(L"..\\A&B\\report&final.txt", cwd, &r);               /* an ampersand in a name, not a separator */
    fx_path(want, L"A&B\\report&final.txt");
    CHECK(r.kind == ADDR_FILE);
    CHECK_WSTR(r.path, want);

    addr_classify(L"..\\A&B", cwd, &r);
    fx_path(want, L"A&B");
    CHECK(r.kind == ADDR_FOLDER);
    CHECK_WSTR(r.path, want);

    wchar_t quoted[MAX_PATH * 2 + 4];
    _snwprintf(quoted, countof(quoted), L"\"%ls\"", want);
    addr_classify(quoted, NULL, &r);
    CHECK(r.kind == ADDR_FOLDER);
    CHECK_WSTR(r.path, want);
}

TEST(quoted_paths_and_trailing_spaces) {
    wchar_t want[MAX_PATH * 2], typed[MAX_PATH * 2 + 16];
    fx_path(want, L"with space");

    _snwprintf(typed, countof(typed), L"  \"%ls\"  \t", want);     /* quotes, padding and a trailing tab */
    addr_classify(typed, NULL, &r);
    CHECK(r.kind == ADDR_FOLDER);
    CHECK_WSTR(r.path, want);

    _snwprintf(typed, countof(typed), L"\"%ls\"\r\n", want);      /* line ending after the closing quote */
    addr_classify(typed, NULL, &r);
    CHECK(r.kind == ADDR_FOLDER);
    CHECK_WSTR(r.path, want);

    _snwprintf(typed, countof(typed), L"%ls   ", want);            /* unquoted, padded with spaces */
    addr_classify(typed, cwd, &r);
    CHECK(r.kind == ADDR_FOLDER);
    CHECK_WSTR(r.path, want);

    fx_path(want, L"notes.txt");
    _snwprintf(typed, countof(typed), L"\"%ls", want);            /* one quote: never silently opens the file */
    addr_classify(typed, NULL, &r);
    CHECK(r.kind == ADDR_UNRESOLVED && r.looks_like_path);
}

#ifdef _WIN32
TEST(cmd_c_with_ampersands) {
    AddrLaunch l;
    addr_classify(L"cmd /c echo a & echo b", cwd, &r);             /* "&" stays with cmd, not the shell */
    CHECK(r.kind == ADDR_CMD_TAIL && !r.keep_open);
    CHECK_WSTR(r.args, L"/c echo a & echo b");
    CHECK(addr_build(&r, cwd, &l));
    CHECK(wcsstr(l.cmdline, L"cmd.exe\" /c echo a & echo b") != NULL);

    addr_classify(L"cmd /C dir /b & pause", cwd, &r);
    CHECK(r.kind == ADDR_CMD_TAIL && !r.keep_open);
    CHECK_WSTR(r.args, L"/C dir /b & pause");

    addr_classify(L"cmd /k dir & cd ..", cwd, &r);
    CHECK(r.kind == ADDR_CMD_TAIL && r.keep_open);
    CHECK_WSTR(r.args, L"/k dir & cd ..");
}
#endif

#ifdef _WIN32
TEST(unc_folder_with_spaces_and_ampersands) {
    const wchar_t *unc = L"\\\\server\\share\\my dir & more";
    AddrLaunch l;
    addr_classify(L"cmd /c echo a & echo b", unc, &r);
    CHECK(r.kind == ADDR_CMD_TAIL && !r.keep_open);
    CHECK(addr_build(&r, unc, &l));
    CHECK(wcsstr(l.cmdline, L"/s /c \"pushd \"\\\\server\\share\\my dir & more\" ||") != NULL);
    CHECK(wcsstr(l.cmdline, L"& echo a & echo b\"") != NULL);       /* the user's text survives pushd */
    CHECK(wcsstr(l.workdir, L"\\\\") != l.workdir);               /* never a UNC working folder for cmd */

    addr_classify(L"cmd", unc, &r);
    CHECK(addr_build(&r, unc, &l));
    CHECK(wcsstr(l.cmdline, L"pushd \"\\\\server\\share\\my dir & more\"") != NULL);
}
#endif

TEST(folder_suggestions) {
    wchar_t list[8][ADDR_MAX];
    int n = addr_suggest(L"nested\\de", cwd, list, 8);
    CHECK(n == 1);
    if (n == 1) CHECK(wcsstr(list[0], L"Projects\\nested\\deeper") != NULL);
    wchar_t typed[MAX_PATH * 2];
    _snwprintf(typed, countof(typed), L"%ls\\", fixture_root);
    n = addr_suggest(typed, NULL, list, 8);
    CHECK(n == 6);                                                    /* every folder, no files */
    CHECK(addr_suggest(L"cmd", cwd, list, 8) == 0);
}

TEST(literal_program_arguments) {
    const wchar_t *args[] = {L"C:\\Program Files\\Editor\\Code.exe", L"--new-window", L"C:\\project & notes\\",
                             L"\\\\server\\share\\\x6771\x4EAC %notes%.txt"};
    wchar_t command[512];
    int at = 0;
    for (int i = 0; i < countof(args); i++) CHECK(win_arg_append(command, countof(command), &at, args[i]));
    int n = 0;
    wchar_t **parsed = CommandLineToArgvW(command, &n);
    CHECK(parsed && n == countof(args));
    if (parsed) {
        for (int i = 0; i < n && i < countof(args); i++) CHECK_WSTR(parsed[i], args[i]);
        LocalFree(parsed);
    }
}

#ifdef _WIN32
/* The first folder of PATH wins, and a dot in a name is not an extension. */
TEST(path_search_order_and_dots) {
    wchar_t a[MAX_PATH * 2], b[MAX_PATH * 2], path[MAX_PATH * 5], want[MAX_PATH * 2];
    static wchar_t old[32767];
    fx_dir(L"bin a");
    fx_dir(L"binb");
    fx_file(L"bin a\\conqshim.bat", "@echo hi");
    fx_file(L"bin a\\conqdot3.11.exe", "x");
    fx_file(L"binb\\conqshim.exe", "x");
    fx_path(a, L"bin a");
    fx_path(b, L"binb");
    DWORD had = GetEnvironmentVariableW(L"PATH", old, countof(old));
    _snwprintf(path, countof(path), L"\"%ls\";%ls", a, b);
    SetEnvironmentVariableW(L"PATH", path);
    addr_classify(L"conqshim x", cwd, &r);
    fx_path(want, L"bin a\\conqshim.bat");
    CHECK(r.kind == ADDR_EXEC && !_wcsicmp(r.path, want));
    addr_classify(L"conqdot3.11 x", cwd, &r);
    fx_path(want, L"bin a\\conqdot3.11.exe");
    CHECK(r.kind == ADDR_EXEC && !_wcsicmp(r.path, want));
    SetEnvironmentVariableW(L"PATH", had ? old : NULL);
}
#endif

int main(void) {
    SetConsoleOutputCP(CP_UTF8);
    setup();
    RUN(existing_paths_navigate_or_open);
    RUN(existing_paths_win_over_command_names);
    RUN(cmd_forms);
    RUN(programs_resolve_with_arguments);
    RUN(protocols_and_shell_targets_go_to_the_shell);
    RUN(misspelled_paths_and_text_never_run);
    RUN(virtual_locations_have_no_working_folder);
#ifdef _WIN32
    RUN(unc_folders_go_through_pushd);
#endif
    RUN(ampersands_in_names_are_plain_characters);
    RUN(quoted_paths_and_trailing_spaces);
#ifdef _WIN32
    RUN(cmd_c_with_ampersands);
#endif
#ifdef _WIN32
    RUN(unc_folder_with_spaces_and_ampersands);
#endif
    RUN(folder_suggestions);
    RUN(literal_program_arguments);
#ifdef _WIN32
    RUN(path_search_order_and_dots);
#endif
    fx_end();
    return TEST_EXIT();
}
