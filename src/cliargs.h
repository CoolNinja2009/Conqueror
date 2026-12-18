/* cliargs.h: completion for a program line in the address bar ("ffmpeg -i clip.mp4", ">git status").
 *
 * This file only reads text: the options ("-i", "--output", "/S") and subcommands ("install") that the help text
 * of a program lists, and the word at the end of a line. It never starts a program. ui_progline.c gets the help
 * text and shows the rows. */
#ifndef CONQUEROR_CLIARGS_H
#define CONQUEROR_CLIARGS_H

#include <stdbool.h>

typedef struct CliOpt {
    char name[64];       /* "-i", "--output", "/S", or a subcommand: "install" */
    char help[160];      /* what the help text says about it (UTF-8, can be empty) */
    bool sub;            /* a subcommand, not an option */
} CliOpt;

/* Reads the options and subcommands that a help text lists, in the order of the text, each name once. Returns the
 * count (at most max). Bytes that are not valid UTF-8 become "?". */
int cli_parse_help(const char *text, CliOpt *out, int max);

/* When the help text says that another argument lists more options ("-h long", "--help all", "--help-all"), writes
 * those arguments into args (at most 2, each up to 31 bytes) and returns their count; else 0. */
int cli_more_help(const char *text, char args[2][32]);

/* The word at the end of a line. Quotes group words, as cmd and CreateProcess do. */
typedef struct CliWord {
    int start;           /* where the word starts in the line (at its quote, if it has one) */
    int index;           /* 0: the program, 1: the first argument, ... */
    char word[1024];     /* the word so far, without quotes ("" after a space) */
} CliWord;
void cli_last_word(const char *line, CliWord *out);

/* The line with the last word replaced by `with`: in quotes when it has a space, then a space, unless `open` (a
 * folder that completes further: "C:\Program Files\ keeps its quote open). */
void cli_complete(const char *line, const CliWord *w, const char *with, bool open, char *out, int cap);

/* The options (or, with subs, the subcommands) whose names start with prefix, in the order of the list. A prefix
 * that starts with "/" matches without case. Returns the count (at most max). */
int cli_match(const CliOpt *opts, int count, const char *prefix, bool subs, const CliOpt **out, int max);

#endif
