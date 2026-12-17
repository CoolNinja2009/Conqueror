/* rules.h: the rule model (PRODUCT_SPEC "Automation"; docs/plans/m11-rules-engine.md, sections 2.3 to 2.6, and
 * docs/plans/m11-lua-scripts.md, section 2.2, for `script:` actions).
 *
 * This file reads rules files (YAML, through libyaml), checks them, and gives the pure functions that a rule
 * needs: the match of an item against the conditions, the expansion of placeholders, the next time of a schedule,
 * the text of a hotkey, and the hash of a rule. It has no threads, no files and no Bare.
 *
 * The parser of commands (cmd.c) uses static buffers: call rules_parse_file on the UI thread only. A RuleSet does
 * not change after it is made, so any thread can read it.
 *
 * Strings are UTF-8. Times are file times (plat_time.h). */
#ifndef CONQUEROR_RULES_H
#define CONQUEROR_RULES_H

#include "cmd.h"

#include <stddef.h>
#include <stdint.h>

#define RULES_MAX_FILE_BYTES (256 * 1024)
#define RULES_MAX_PER_FILE 100
#define RULES_MAX_TOTAL 500
#define RULES_MAX_DEPTH 8
#define RULES_MAX_SCALAR 4096

typedef enum RuleTriggerKind {
    RULE_TRIG_FOLDER,
    RULE_TRIG_SCHEDULE,
    RULE_TRIG_HOTKEY,
    RULE_TRIG_CONTEXT,
    RULE_TRIG_DOWNLOAD,
    RULE_TRIG_TRANSFER,
    RULE_TRIG_PEER,
} RuleTriggerKind;

typedef enum RuleFolderEvent { RULE_EV_CREATED, RULE_EV_CHANGED, RULE_EV_DELETED, RULE_EV_RENAMED, RULE_EV_ANY } RuleFolderEvent;

typedef enum RuleSchedKind {
    RULE_SCHED_EVERY,       /* every <duration> */
    RULE_SCHED_HOURLY,
    RULE_SCHED_DAILY,
    RULE_SCHED_WEEKDAYS,    /* Monday to Friday */
    RULE_SCHED_WEEKLY,      /* the days in `weekdays` */
    RULE_SCHED_MONTHLY,     /* day 1 to 28 */
} RuleSchedKind;

typedef struct RuleTrigger {
    RuleTriggerKind kind;
    int line;
    char *path;             /* folder: the watched folder; schedule and hotkey: the `in` folder (or NULL). Full path. */
    char *raw_path;         /* the same as the file has it (%NAME% not expanded), for the hash */
    bool subfolders;
    RuleFolderEvent event;  /* folder */
    int settle_ms;          /* folder: wait until the item stops changing */
    RuleSchedKind sched;    /* schedule */
    int interval_s;         /* RULE_SCHED_EVERY */
    int hour, minute;       /* local time of the day */
    unsigned weekdays;      /* RULE_SCHED_WEEKLY: bit 0 is Sunday */
    int month_day;          /* RULE_SCHED_MONTHLY */
    uint32_t mods, key;     /* hotkey: PLAT_MOD_ and PLAT_KEY_ values (plat_hotkey.h) */
    char *label;            /* context: the label in the item menu */
    char *peer;             /* transfer: the peer; peer: the peer. NULL: any */
} RuleTrigger;

typedef enum RuleCondKind {
    RC_ALL, RC_ANY, RC_NOT,
    RC_NAME, RC_PATH, RC_TYPE, RC_EXT, RC_SIZE, RC_MODIFIED, RC_CREATED, RC_TAGS, RC_FROM, RC_FOLDER,
} RuleCondKind;

typedef struct RuleCond {
    RuleCondKind kind;
    int line;
    struct RuleCond **kids;     /* RC_ALL, RC_ANY, RC_NOT */
    int nkids;
    wchar_t **globs;            /* RC_NAME, RC_PATH: lower case */
    char **strs;                /* RC_TYPE and RC_EXT: extensions (lower case); RC_TAGS: tags; RC_FROM, RC_FOLDER: one text */
    int nstrs;
    int group;                  /* RC_TYPE: a group, or 0 when `strs` has extensions */
    uint64_t lo, hi;            /* RC_SIZE in bytes (inclusive) */
    bool has_lo, has_hi;
    int tmode;                  /* RC_MODIFIED, RC_CREATED: 0 older than, 1 newer than, 2 before, 3 after */
    uint64_t tval;              /* an interval or a file time */
} RuleCond;

typedef enum RuleActionKind { RULE_ACT_COMMAND, RULE_ACT_SCRIPT } RuleActionKind;

typedef struct RuleAction {
    RuleActionKind kind;
    int line;
    const CmdDef *def;          /* RULE_ACT_COMMAND */
    int argc;                   /* the argument words after the name and the subcommand, as one word each */
    char *argv[CMD_MAX_ARGS];   /* with {placeholders} and with %NAME% of path words expanded */
    bool ph[CMD_MAX_ARGS];      /* the word has a placeholder */
    int batch_word;             /* the index of the word to replace with all items of the run, or -1 */
    bool items_first;           /* ":move {file} <folder>": word 0 is the item and word 1 is the destination */
    char *script;               /* RULE_ACT_SCRIPT: the file name in the rules folder (rules_script_name_ok) */
    char *text;                 /* the command as text, with the words in quotes: for the dry run and the log */
} RuleAction;

typedef enum RuleConflict { RULE_CONFLICT_KEEP_BOTH, RULE_CONFLICT_SKIP, RULE_CONFLICT_REPLACE } RuleConflict;

typedef struct Rule {
    char *file;                 /* the file name in the rules folder */
    char *name;
    int line;
    bool enabled;
    RuleTrigger *trig;
    int ntrig;
    RuleCond *cond;             /* NULL: matches all */
    RuleAction *act;
    int nact;
    RuleConflict conflict;
    bool changes_files;         /* an action has CMD_CHANGES_FILES, or an action is a script */
    uint8_t hash[32];           /* SHA-256 of `canon` */
    char *canon;                /* the canonical text */
} Rule;

typedef enum RuleIssueKind {
    RULE_ISSUE_YAML,            /* the YAML text is wrong, or a limit or a YAML feature that rules can't use */
    RULE_ISSUE_FORMAT,          /* the rule does not follow the format */
    RULE_ISSUE_COMMAND,         /* a command that does not exist, or can't run in a rule */
} RuleIssueKind;

typedef struct RuleIssue {
    char file[260];
    char rule[128];             /* the name of the rule, or "" */
    int line, column;           /* 1-based; 0: not known */
    RuleIssueKind kind;
    bool warning;
    char text[256];
} RuleIssue;

typedef struct RuleSet {
    Rule *rules;
    int count, cap;
    RuleIssue *issues;
    int issue_count, issue_cap;
} RuleSet;

/* An item for the conditions and the placeholders. */
typedef struct RuleItem {
    const char *path;           /* full path, UTF-8 */
    bool is_dir;
    uint64_t size;
    uint64_t modified, created; /* file times, 0: not known */
    const char *peer;           /* the peer of the event, or NULL */
    const char *url;            /* the link of a download, or NULL */
} RuleItem;

/* ---- read ------------------------------------------------------------------------------------------------------ */

/* Reads the text of one rules file and adds its rules to `set`. Rules with errors are not added: their errors
 * are in set->issues. A YAML error stops the file. Returns the number of rules added. */
int  rules_parse_file(const char *text, size_t len, const char *file_name, RuleSet *set);
void rules_free(RuleSet *set);
/* The number of issues that are errors (warnings are not counted). */
int  rules_error_count(const RuleSet *set);

/* ---- use ------------------------------------------------------------------------------------------------------- */

/* True when the item matches all conditions of the rule. `now` is a file time. */
bool rules_match(const Rule *r, const RuleItem *item, uint64_t now);

/* A rule that uses tags asks this function for the tags of an item. It gives true when the item has the tag. */
typedef bool (*RulesTagReader)(const char *path, const char *tag);
void rules_set_tag_reader(RulesTagReader fn);
/* True when `name` is a correct script name for `- script: name`: it ends in .lua, it has no \, /, : or .., and it
 * has 1 to 100 characters. The script is a file directly in the rules folder (rules_engine.h runs nothing: the UI
 * reads the reviewed bytes with rules_script_read and gives them to script.h). */
bool rules_script_name_ok(const char *name);

/* The arguments of an action with the placeholders in. One word stays one argument. */
typedef struct RuleArgv {
    int argc;
    char *argv[CMD_MAX_ARGS];   /* heap strings: free them with rules_argv_free */
} RuleArgv;

/* Expands each word of a command action for `item` and `run_time` (a file time, in local time for {year} and
 * so on). item can be NULL when the action has a batch word: that word is left out. On failure gives false and a
 * message in err. Path words must be full paths after the expansion. */
bool rules_expand(const Rule *r, const RuleAction *a, const RuleItem *item, uint64_t run_time, RuleArgv *out,
                  char *err, int err_cap);
void rules_argv_free(RuleArgv *v);

/* The SHA-256 of the canonical text of a rule. The text has the triggers, the conditions, the actions and
 * `conflict`. It has no comments, no spaces and no `name` or `enabled`. */
void rules_hash(const Rule *r, uint8_t out[32]);
/* The hash as 64 lower-case hex characters and a NUL. */
void rules_hash_hex(const uint8_t h[32], char out[65]);

/* The next time (a file time) after `now` that a schedule trigger fires, or 0 when the trigger is not a schedule.
 * For RULE_SCHED_EVERY it is now + the interval. Times of the day are local times. */
uint64_t rules_next_time(const RuleTrigger *t, uint64_t now);

/* Parses "Ctrl+Alt+I". On failure gives false and a message. */
bool rules_hotkey_parse(const char *text, uint32_t *mods, uint32_t *key, char *err, int err_cap);
/* The text of a hotkey in the same form: "Ctrl+Alt+I". */
void rules_hotkey_text(uint32_t mods, uint32_t key, char *out, int cap);

/* The trigger in words for the user: "When a file is added to Downloads", "Every day at 09:00", "Ctrl+Alt+I". */
void rules_describe(const RuleTrigger *t, char *out, int cap);

#endif
