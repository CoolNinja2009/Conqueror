/* cmd.h: the command registry and the ":" command line (PRODUCT_SPEC "Bare commands in the address bar").
 *
 * Every command is defined once, as a CmdDef: its name, an optional subcommand word, typed arguments, help and
 * whether it changes files. The UI (ui_commands.c) registers the table and runs the commands; the palette, the
 * menus and the address bar's ":" line all use the same entries.
 *
 * This file only reads text. cmd_parse, cmd_cursor, the cmd_match_ functions, cmd_complete and cmd_expand never
 * run anything, so the address bar calls them on each key, on Tab and on arrows. Only the UI's cmd_run runs a
 * command, and only on Enter (after a review when the text has more than one command). */
#ifndef CONQUEROR_CMD_H
#define CONQUEROR_CMD_H

#include <stdbool.h>
#include <stdint.h>

#define CMD_LINE_MAX 4096
#define CMD_MAX_ARGS 32

typedef enum CmdArgType {
    CMD_ARG_TEXT,       /* any word */
    CMD_ARG_NAME,       /* a file name: no \ / : * ? " < > | */
    CMD_ARG_PATH,       /* an existing file or folder (relative to the folder of the tab) */
    CMD_ARG_FOLDER,     /* an existing folder */
    CMD_ARG_URL,        /* scheme://... */
    CMD_ARG_NUMBER,     /* 12, 0.5 */
    CMD_ARG_DURATION,   /* 90, 90s, 5m, 1h30m, 1:30, 1:02:03 */
    CMD_ARG_PEER,       /* a paired Conqueror, by name */
    CMD_ARG_CHOICE,     /* one word of `choices` */
} CmdArgType;

typedef struct CmdArg {
    const char *name;               /* "destination": shown in hints and help */
    CmdArgType type;
    bool optional;
    bool many;                      /* the last argument: takes all words that are left */
    const char *const *choices;     /* CMD_ARG_CHOICE: a NULL-terminated list */
} CmdArg;

enum {
    CMD_CHANGES_FILES = 1 << 0,     /* it creates, moves, renames or deletes items: it shows what it does first */
    CMD_SELECTION     = 1 << 1,     /* without path arguments it uses the selection */
    CMD_NO_PALETTE    = 1 << 2,     /* not in the palette (an address-bar-only command, such as help) */
    CMD_NO_LINE       = 1 << 3,     /* not on the ":" line (it needs a menu's target) */
    CMD_IN_RULES      = 1 << 4,     /* a rule (rules.h) can run it: it has a path that needs no person */
    CMD_RULE_DRY_RUN  = 1 << 5,     /* it changes files with no items (clean safe): its rule gets the dry run too */
};

typedef struct CmdDef {
    int id;                         /* the UI's number for the action */
    const char *name;               /* the command word: "copy" */
    const char *sub;                /* the subcommand word, or NULL: ":view details" is name "view", sub "details" */
    const char *label;              /* the palette's text: "View as details" */
    const char *help;               /* one sentence */
    const char *keys;               /* the shortcut, or "" */
    uint32_t icon;
    uint32_t flags;
    CmdArg args[4];
    int arg_count;
} CmdDef;

/* The registry. The table must live for the life of the program. Names are lower case. */
void          cmd_register(const CmdDef *defs, int count);
/* A second table after the first one: the commands of plugins (ui_plugins.c). It replaces the last second table; NULL
 * removes it. The table must live until the next call. */
void          cmd_register_extra(const CmdDef *defs, int count);
int           cmd_count(void);
const CmdDef *cmd_at(int i);
const CmdDef *cmd_by_id(int id);
/* The entry for "name" (no subcommand) or "name sub". NULL when there is none. */
const CmdDef *cmd_find(const char *name, const char *sub);
/* True when some entry has this name and a subcommand. */
bool          cmd_has_subs(const char *name);

/* ---- parse ----------------------------------------------------------------------------------------------------- */

typedef enum CmdStatus {
    CMD_OK = 0,
    CMD_EMPTY,          /* ":" and nothing else */
    CMD_UNKNOWN,        /* no command with this name */
    CMD_NEEDS_SUB,      /* the command needs a subcommand */
    CMD_UNKNOWN_SUB,
    CMD_MISSING_ARG,
    CMD_BAD_ARG,        /* a word that is not of the argument's type */
    CMD_TOO_MANY,       /* more words than the command takes */
    CMD_BAD_QUOTE,      /* a quote that does not close */
    CMD_NO_PEERS,       /* an @peer suffix that can not be used: in a rule (use :on), or with no name */
    CMD_NO_VALUE,       /* a placeholder with no value ({sel} with nothing selected, say) */
} CmdStatus;

typedef struct CmdParse {
    CmdStatus status;
    const CmdDef *def;              /* set when the command (and its subcommand) is known */
    int argc;                       /* the argument words, unquoted, after the name and the subcommand */
    const char *argv[CMD_MAX_ARGS];
    char error[200];                /* what is wrong, for the inline message ("" when status is CMD_OK) */
    int error_at;                   /* the byte offset of the wrong word in the text, -1 when none */
    int commands;                   /* commands in the text (separated by ";" or a line break) */
    bool review;                    /* more than one command, or a line break: review before it runs */
    char buf[CMD_LINE_MAX];         /* the words (argv points here) */
    char peer[64];                  /* "@NAME" at the end: the paired computer that runs the command (ui_net.c). The
                                       words are then checked for their syntax only: paths are on that computer. */
} CmdParse;

/* Where relative paths start, for CMD_ARG_PATH and CMD_ARG_FOLDER (UTF-8; NULL: paths must be full). */
typedef struct CmdContext {
    const char *dir;                /* the folder of the active tab, or NULL */
    const char *const *sel;         /* the full paths of the selection */
    int sel_count;
    bool sel_over;                  /* the selection had more items than sel holds: {sel} fails */
    const char *clip;               /* the clipboard text, or NULL */
    bool syntax_only;               /* check names, words and types only: no disk check for PATH and FOLDER words, and
                                       a word with a {placeholder} passes its type check (rules.c) */
} CmdContext;

/* Parses the first command of `line` (with or without the ":"). ctx may be NULL (no path checks against a folder;
 * full paths are still checked). Returns true for CMD_OK. */
bool cmd_parse(const char *line, const CmdContext *ctx, CmdParse *out);
/* Splits a text into its commands: each one's start and length (without the separator). Returns the count. */
int  cmd_split(const char *text, int *starts, int *lens, int max);

/* "copy <destination> [paths...]": the command with its arguments, for hints and help. */
void cmd_usage(const CmdDef *d, char *out, int cap);
/* The text for ":help" (all commands, one per line) or ":help <name>" (usage, help and the subcommands). False
 * when name is not a command. */
bool cmd_help(const char *name, char *out, int cap);

/* ---- completion ------------------------------------------------------------------------------------------------ */

typedef enum CmdPart { CMD_PART_NONE, CMD_PART_NAME, CMD_PART_SUB, CMD_PART_ARG } CmdPart;

/* What the word at the end of the text is. */
typedef struct CmdCursor {
    CmdPart part;
    const CmdDef *def;              /* PART_ARG: the command */
    const CmdArg *arg;              /* PART_ARG: the argument at the end (NULL: the command takes no more) */
    int arg_index;
    char name[64];                  /* PART_SUB: the command name */
    char word[1024];                /* the word so far, unquoted ("" after a space) */
    int word_start;                 /* where that word starts in the text */
} CmdCursor;
void cmd_cursor(const char *line, CmdCursor *out);

/* Candidates for a word. Each returns the count (at most max). Commands give one entry per name (the first of its
 * entries). */
int  cmd_match_names(const char *prefix, const CmdDef **out, int max);
int  cmd_match_subs(const char *name, const char *prefix, const CmdDef **out, int max);
int  cmd_match_choices(const CmdArg *a, const char *prefix, const char **out, int max);

/* The text with the word at the end replaced by `with`, quoted when it has a space, and a space after it unless
 * `open` (a folder that completes further). Never runs anything. */
void cmd_complete(const char *line, const CmdCursor *c, const char *with, bool open, char *out, int cap);

/* ---- placeholders ---------------------------------------------------------------------------------------------- */

/* True when the text has {sel}, {dir} or {clip}. */
bool cmd_has_placeholders(const char *line);
/* The text with {sel} (each selected path, quoted), {dir} (the folder, quoted) and {clip} (the clipboard's first
 * line, quoted) put in. False with a message in err when a placeholder has no value. */
bool cmd_expand(const char *line, const CmdContext *ctx, char *out, int cap, char *err, int err_cap);

/* Parses a duration ("90", "90s", "5m", "1h30m", "1:30", "1:02:03") into seconds. */
bool cmd_duration(const char *s, double *seconds);

#endif
