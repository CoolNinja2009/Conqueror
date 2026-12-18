/* Program line completion (cliargs.h): options and subcommands from real shapes of help text, the word at the end
 * of a line, and the completed line. Only reads text: nothing is started. */
#include "test.h"
#include "cliargs.h"

#include <string.h>

static CliOpt opts[400];

static const CliOpt *find(int n, const char *name, bool sub) {
    for (int i = 0; i < n; i++)
        if (opts[i].sub == sub && !strcmp(opts[i].name, name)) return &opts[i];
    return NULL;
}

TEST(ffmpeg_style) {
    const char *text =
        "ffmpeg version 7.1 Copyright (c) 2000-2024 the FFmpeg developers\n"
        "usage: ffmpeg [options] [[infile options] -i infile]... {[outfile options] outfile}...\n"
        "\n"
        "Getting help:\n"
        "    -h      -- print basic options\n"
        "    -h long -- print more options\n"
        "\n"
        "Global options (affect whole program instead of just one file):\n"
        "-L                  show license\n"
        "-loglevel loglevel  set logging level\n"
        "-y                  overwrite output files\n"
        "\n"
        "Per-file main options:\n"
        "-f fmt              force format\n"
        "-c codec            codec name\n"
        "-t duration         record or transcode \"duration\" seconds of audio/video\n"
        "-i url              input file url\n";
    int n = cli_parse_help(text, opts, 400);
    const CliOpt *o = find(n, "-h", false);
    CHECK(o && !strcmp(o->help, "print basic options"));
    o = find(n, "-loglevel", false);
    CHECK(o && !strcmp(o->help, "set logging level"));
    o = find(n, "-i", false);
    CHECK(o && !strcmp(o->help, "input file url"));
    CHECK(find(n, "-y", false) && find(n, "-L", false) && find(n, "-t", false));
    CHECK(!find(n, "-i", true));                                         /* the usage line gives no commands */
    CHECK(!find(n, "usage", true) && !find(n, "ffmpeg", true));
    CHECK(n > 0 && !strcmp(opts[0].name, "-i"));                         /* first from the usage line, */
    CHECK(!strcmp(opts[0].help, "input file url"));                      /* described by its line below */
    CHECK(cli_parse_help("usage: tool [-q] [--dry-run] file\n", opts, 400) == 2 && !opts[0].help[0]);
    char more[2][32];
    CHECK(cli_more_help(text, more) == 2);
    CHECK(cli_more_help("    -h long -- print more options\n", more) == 2 && !strcmp(more[0], "-h") && !strcmp(more[1], "long"));
    CHECK(cli_more_help("Use \"--help all\" to list all options\n", more) == 2 && !strcmp(more[1], "all"));
    CHECK(cli_more_help("--help-all  all options\n", more) == 1 && !strcmp(more[0], "--help-all"));
    n = cli_parse_help(text, opts, 400);                                 /* again: the line above used opts */
    int dups = 0;
    for (int i = 0; i < n; i++) dups += !strcmp(opts[i].name, "-h");
    CHECK(dups == 1);
}

TEST(clap_style) {
    const char *text =
        "Usage: rg [OPTIONS] PATTERN [PATH ...]\n"
        "\n"
        "Options:\n"
        "  -e, --regexp=PATTERN        A pattern to search for.\n"
        "  -f, --file <PATTERNFILE>    Search for patterns from the given file.\n"
        "  -o FILE, --output FILE      Write to FILE.\n"
        "      --no-config\n"
        "          Never read configuration files.\n"
        "  -h, --help                  Print help\n";
    int n = cli_parse_help(text, opts, 400);
    const CliOpt *o = find(n, "--regexp", false);
    CHECK(o && !strcmp(o->help, "A pattern to search for."));
    CHECK(find(n, "-e", false) && !strcmp(find(n, "-e", false)->help, "A pattern to search for."));
    o = find(n, "--file", false);
    CHECK(o && !strcmp(o->help, "Search for patterns from the given file."));
    CHECK(find(n, "-o", false) && find(n, "--output", false));
    o = find(n, "--no-config", false);                                   /* its description on the next line */
    CHECK(o && !strcmp(o->help, "Never read configuration files."));
    CHECK(find(n, "--help", false) != NULL);
}

TEST(subcommands) {
    const char *git =
        "usage: git [-v | --version] [-h | --help] [-C <path>] <command> [<args>]\n"
        "\n"
        "These are common Git commands used in various situations:\n"
        "\n"
        "start a working area (see also: git help tutorial)\n"
        "   clone     Clone a repository into a new directory\n"
        "   init      Create an empty Git repository or reinitialize an existing one\n"
        "\n"
        "work on the current change (see also: git help everyday)\n"
        "   add       Add file contents to the index\n";
    int n = cli_parse_help(git, opts, 400);
    CHECK(find(n, "-v", false) && find(n, "--version", false) && find(n, "-C", false) && find(n, "--help", false));
    const CliOpt *o = find(n, "clone", true);
    CHECK(o && !strcmp(o->help, "Clone a repository into a new directory"));
    CHECK(find(n, "init", true) && find(n, "add", true));

    const char *winget =
        "usage: winget  [<command>] [<options>]\n"
        "\n"
        "The following commands are available:\n"
        "  install    Installs the given package\n"
        "  list       display installed packages\n"
        "\n"
        "The following options are available:\n"
        "  -v,--version              Display the version of the tool\n"
        "  --info                    Display general info of the tool\n";
    n = cli_parse_help(winget, opts, 400);
    CHECK(find(n, "install", true) && find(n, "list", true));           /* lower case is fine under a commands heading */
    CHECK(find(n, "-v", false) && find(n, "--version", false) && find(n, "--info", false));
    CHECK(!strcmp(find(n, "--version", false)->help, "Display the version of the tool"));
}

TEST(windows_style) {
    const char *text =
        "Displays a list of files and subdirectories in a directory.\n"
        "\n"
        "DIR [drive:][path][filename] [/A[[:]attributes]] [/B] [/C]\n"
        "\n"
        "  /A          Displays files with specified attributes.\n"
        "  /B          Uses bare format (no heading information or summary).\n"
        "  /?          Shows this help.\n"
        "  /usr/bin/x  is a path, not an option\n";
    int n = cli_parse_help(text, opts, 400);
    CHECK(find(n, "/A", false) && !strcmp(find(n, "/A", false)->help, "Displays files with specified attributes."));
    CHECK(find(n, "/B", false) && find(n, "/?", false));
    CHECK(!find(n, "/usr", false));
    const CliOpt *m[8];
    CHECK(cli_match(opts, n, "/a", false, m, 8) == 1 && !strcmp(m[0]->name, "/A"));   /* "/" switches: any case */
}

TEST(bad_bytes_and_limits) {
    char text[200];
    snprintf(text, sizeof text, "  -x   caf\xC3\xA9 \xFF\xFE ok\n  -%s  long\n", "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijklmn");
    int n = cli_parse_help(text, opts, 400);
    const CliOpt *o = find(n, "-x", false);
    CHECK(o && !strcmp(o->help, "caf\xC3\xA9 ?? ok"));
    CHECK(n == 1);                                                       /* a name too long for the list is left out */
    CHECK(cli_parse_help("  -a  one\n  -b  two\n  -c  three\n", opts, 2) == 2);
    CHECK(cli_parse_help("", opts, 400) == 0 && cli_parse_help(NULL, opts, 400) == 0);
}

TEST(matching) {
    int n = cli_parse_help("  -c  codec\n  -crf  quality\n  --copy  copy\n  -C  dir\n  build  Builds it\n", opts, 400);
    const CliOpt *m[8];
    CHECK(cli_match(opts, n, "-c", false, m, 8) == 1 && !strcmp(m[0]->name, "-crf"));   /* not "-C", not "-c" itself */
    CHECK(cli_match(opts, n, "--", false, m, 8) == 1 && !strcmp(m[0]->name, "--copy"));
    CHECK(cli_match(opts, n, "", true, m, 8) == 1 && !strcmp(m[0]->name, "build"));
    CHECK(cli_match(opts, n, "-", false, m, 2) == 2);
}

TEST(last_word) {
    CliWord w;
    cli_last_word("ffmpeg -i in", &w);
    CHECK(w.index == 2 && w.start == 10 && !strcmp(w.word, "in"));
    cli_last_word("ffmpeg ", &w);
    CHECK(w.index == 1 && w.start == 7 && !w.word[0]);
    cli_last_word("ffm", &w);
    CHECK(w.index == 0 && w.start == 0 && !strcmp(w.word, "ffm"));
    cli_last_word("", &w);
    CHECK(w.index == 0 && w.start == 0 && !w.word[0]);
    cli_last_word("copy \"C:\\Program Fi", &w);                          /* an open quote keeps the space in the word */
    CHECK(w.index == 1 && w.start == 5 && !strcmp(w.word, "C:\\Program Fi"));
    cli_last_word("a \"b c\" ", &w);
    CHECK(w.index == 2 && !w.word[0]);
}

TEST(completing) {
    char out[256];
    CliWord w;
    cli_last_word("ffmpeg -i cl", &w);
    cli_complete("ffmpeg -i cl", &w, "clip one.mp4", false, out, sizeof out);
    CHECK(!strcmp(out, "ffmpeg -i \"clip one.mp4\" "));
    cli_complete("ffmpeg -i cl", &w, "clips\\", true, out, sizeof out);
    CHECK(!strcmp(out, "ffmpeg -i clips\\"));
    cli_last_word("copy \"C:\\Program Fi", &w);
    cli_complete("copy \"C:\\Program Fi", &w, "C:\\Program Files\\", true, out, sizeof out);
    CHECK(!strcmp(out, "copy \"C:\\Program Files\\"));
    cli_last_word("ffmpeg -lo", &w);
    cli_complete("ffmpeg -lo", &w, "-loglevel", false, out, sizeof out);
    CHECK(!strcmp(out, "ffmpeg -loglevel "));
    cli_complete("ffmpeg -lo", &w, "-loglevel", false, out, 8);          /* cut, never past the end */
    CHECK(strlen(out) == 7);
}

int main(void) {
    RUN(ffmpeg_style);
    RUN(clap_style);
    RUN(subcommands);
    RUN(windows_style);
    RUN(bad_bytes_and_limits);
    RUN(matching);
    RUN(last_word);
    RUN(completing);
    return TEST_EXIT();
}
