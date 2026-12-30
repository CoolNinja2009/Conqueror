/* ui_rules.c: rule runs on the UI thread, the dry run sheet and a simple Rules sheet (see ui_rules.h).
 *
 * A run goes through these stages:
 * 1. IDLE: a run waits in the queue of the engine. It waits JOIN_DELAY more, so that events that come at the same
 *    time join it, and it waits while a sheet is open or a job runs.
 * 2. The plan: each action of the rule becomes one or more steps. A step is one ui_cmd_run call with the
 *    placeholders put in, word by word (rules_expand), so a file name never becomes a new word or a new command.
 *    When {file} is the only item placeholder of a move, copy or delete, one step gets all items of the run: one
 *    rule run is then one job and one Undo entry. Otherwise there is one step for each item. notify and tab new
 *    always have one step: their placeholders get the first item. A script action is one script step.
 * 3. DRY: when the run needs the dry run and has a script step, each script runs with dry_run true (script.h). Each
 *    command call of the script becomes a temporary step, with the same command lookup and checks as a real call. Its
 *    dry run lines are added, and the script gets "done" with no change to a file.
 * 4. ASK: the dry run sheet, when the rule changes files and the user did not accept this version of it, or the
 *    run has many items. Run saves the version that the sheet showed as accepted. Don't run pauses the rule.
 * 5. RUN and WAIT: each step runs in the unattended mode of ui_commands.h, and the run waits until the job ends. A
 *    script step starts the script from the reviewed bytes (rules_script_read). Each command call of the script runs
 *    as a temporary step through the same code, and the script gets the counts. A script that stops with an error, or
 *    that does not stop in time (the watchdog), stops the run: the steps after it do not run.
 * 6. The end: the run log (rules_run_done) and a toast with Undo.
 *
 * A script thread never calls Bare, the command registry or the database: the UI thread does the command calls. See
 * docs/plans/m11-lua-scripts.md, section 2.5.
 *
 * A plugin command (ui_rules_run_plugin, docs/plans/m14-workspaces.md, 3.3) goes through the same stages: a run with
 * one script step, from the bytes of the trusted digest (plugins_script), the same dry run before the first run of each
 * digest, the same command calls and the same run log (the file "plugin:<id>"). R.plugin marks it. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "plat/plat_text.h"
#include "ui_rules.h"
#include "ui_commands.h"
#include "rules_engine.h"
#include "plugins.h"
#include "script.h"
#include "plat/plat_file.h"
#include "plat/plat_hotkey.h"
#include "plat/plat_sync.h"
#include "plat/plat_time.h"

#define SHOWN 8                 /* lines of the dry run */
#define LOAD_DELAY 1.0          /* the rules load this long after the first frame */
#define RELOAD_DELAY 0.5        /* after a change in the rules folder */
#define JOIN_DELAY 0.4          /* a run waits this long in the queue */
#define LOG_CAP RULES_LOG_ITEMS
#define VIEW_LINES 400          /* lines of the Rules sheet */
#define RETRY_DELAY 2.0         /* a reload that could not read a file runs again after this time ... */
#define RETRY_MAX 5             /* ... this many times in a row at most */
#define STEP_SCRIPT (-1)        /* Step.id of a script step */
#define MADE_MAX 16             /* the dry run: folders with a "Make the folder" line */
#define STALE_TEXT "Can't read this file. The last version still applies."

typedef enum Role { ROLE_TEXT, ROLE_DEST, ROLE_ITEM } Role;

/* One ui_cmd_run call, or one script (id STEP_SCRIPT). */
typedef struct Step {
    int id;                     /* UiCmd, or STEP_SCRIPT */
    const char *verb;           /* the action in the run log */
    int argc;
    char *argv[CMD_MAX_ARGS];   /* the words that are not items, with the placeholders put in */
    int n;
    wchar_t **paths;            /* the items */
    wchar_t *make;              /* a destination folder that does not exist yet, or NULL */
    char *script;               /* STEP_SCRIPT: the script name, such as sort.lua */
    char fail[256];             /* the step can't run: the reason */
} Step;

typedef enum Stage { ST_IDLE, ST_DRY, ST_ASK, ST_RUN, ST_WAIT } Stage;

static struct {
    bool started, start_failed;
    double load_at, reload_at, take_at;
    Stage stage;
    bool have;                  /* `run` holds a run of the engine */
    RuleRun run;
    char file[260], name[128];
    Step *steps;
    int nsteps, cap, cur;
    bool checked;               /* pause and review were checked again before the first step */
    bool wait_ops;              /* the step waits for a delete job (ui_ops_last), else for a transfer job */
    uint64_t seq_before;
    RuleLogItem items[LOG_CAP];
    char *strs[LOG_CAP * 2];
    int nitems, nstrs;
    bool ran;                   /* a step ran */
    int done, failed, skipped, moved, copied, deleted, file_steps;
    int answer;                 /* the dry run: 1 Run, 2 Don't run */
    char lines[SHOWN][700];
    int nlines, more;
    bool caution;
    wchar_t *made[MADE_MAX];    /* the dry run: the folders that have a "Make the folder" line */
    int nmade;
    char why[300];              /* the first reason that a step did not run (ui_cmd_unattended_last) */
    uint8_t ver[32];            /* rules_version of the run when the plan was made: the version that the dry run shows */
    bool has_script;            /* the plan has a script step */
    Script *script;             /* the script that runs now (in the dry run or in the real run), or NULL */
    Step call;                  /* the temporary step of a command call of the script */
    bool call_job;              /* `call` waits for its job */
    int call_done, call_failed, call_skipped;   /* the counts before the call */
    bool last_refused;          /* the last step_run changed nothing: it was refused or it could not run */
    char last_why[300];         /* and the reason */
    char stop[600];             /* a script stopped the run: the toast */
    int retries;                /* reloads in a row that could not read all files */
    /* a plugin command (R.plugin): its run has this rule, for the run log; R.file is "plugin:<id>", R.name the label */
    bool plugin;
    Rule prule;
    char pid[PLUGIN_ID_MAX], pword[33], pscript[PLUGIN_SCRIPT_NAME], pdigest[65];
} R;

/* A plugin command that waits for the run code (one at a time). */
static struct {
    bool have;
    char id[PLUGIN_ID_MAX], word[33], script[PLUGIN_SCRIPT_NAME], digest[65], label[128];
    char **paths;
    int npaths;
} PQ;

/* "Rule" or "Plugin command", for the toasts. */
static const char *what(void) { return R.plugin ? "Plugin command" : "Rule"; }

/* The Rules sheet. */
enum { TAB_RULES = 0, TAB_LOG = 1 };
static struct {
    bool open;
    int tab;
    RuleLogRow *rows;           /* the run log, newest first */
    int nrows;
    uint64_t log_gen;           /* the generation of `rows` (R.log_gen when they were read) */
    int64_t shown_run;          /* the run whose items show, 0: none */
    RuleLogItemRow *items;
    int nitems;
    bool close_after;           /* close the sheet at the end of the frame */
} V;

/* The review sheet. */
static struct {
    bool open;
    char file[260];
    RuleSource source;
    bool script;                /* a .lua file */
    char *text;                 /* the file text, read only */
    bool text_cut;
    char hash[65];              /* rules_bytes_hash of the bytes that the sheet read: Turn on approves only these */
    int answer;                 /* 1 Turn on, 2 Keep off */
} Rv;

/* Hotkeys of the rules that are on. */
#define HK_MAX 64
typedef struct HkEntry { int id; char file[260], name[128]; } HkEntry;
typedef struct HkFail { char file[260], name[128], text[96]; } HkFail;
static struct {
    PlatHotkeys *h;
    PlatLock lock;              /* keeps `e`, `n`, `pend` and `npend`: the hotkey thread reads and writes them */
    HkEntry e[HK_MAX];
    int n, next_id;
    HkEntry pend[8];            /* hotkeys that fired: the UI thread starts their runs with the selection */
    int npend;
    HkFail fail[HK_MAX];
    int nfail;
    bool dirty;
} H;

/* The rules of the item menu. */
#define CTX_MAX 32
static struct {
    struct { char file[260], name[128], label[256]; } rule[CTX_MAX];   /* label: 60 characters of 4 bytes */
    int n;
    char **paths;
    int npaths;
} X;

static uint64_t log_gen;        /* counts the runs that ended: the run log is read again */

static void wake(void *ctx) { (void)ctx; app_wake(); }

static void hk_sync(void);
static void hk_take(void);

/* Reads the rules folder again. The hotkeys are made again after it. When Conqueror can't read a file now (-1), the
 * engine keeps the last version of the file, and the reload runs again after RETRY_DELAY, RETRY_MAX times in a row
 * at most. */
static int reload(void) {
    H.dirty = true;
    int n = rules_reload();
    if (n >= 0) {
        R.retries = 0;
    } else if (R.retries < RETRY_MAX) {
        R.retries++;
        R.reload_at = bare_time() + RETRY_DELAY;
        bare_wake_in((float)RETRY_DELAY);
    }
    return n;
}

static bool ensure_started(void) {
    if (R.started) return true;
    if (R.start_failed) return false;
    R.started = rules_engine_start(wake, NULL);
    if (!R.started) { R.start_failed = true; return false; }
    reload();
    return true;
}

void ui_rules_init(void) {
    memset(&R, 0, sizeof R);
    R.load_at = -1;   /* the first update plans the load */
    memset(&H, 0, sizeof H);
    plat_lock_init(&H.lock);
    H.next_id = 1;
}

/* ---- the plan ---------------------------------------------------------------------------------------------------- */

static bool is_xfer(int id) { return id == UC_MOVE_TO || id == UC_COPY_TO; }
static bool changes(int id) { return is_xfer(id) || id == UC_DELETE; }

static bool has_item_ph(const char *w) {
    static const char *const ph[] = { "{file}", "{name}", "{stem}", "{ext}", "{dir}" };
    for (int i = 0; i < countof(ph); i++)
        if (strstr(w, ph[i])) return true;
    return false;
}

/* ":move {file} <folder>", the form of the PRODUCT_SPEC example: the item first, then the destination. rules.c finds
 * this form when it reads the file (RuleAction.items_first), also when the destination has {ext} or {dir}. */
static bool items_first(const RuleAction *a) { return a->def && is_xfer(a->def->id) && a->items_first; }

static Role role_of(int id, int i, bool swap) {
    if (is_xfer(id)) return ((i == 0) != swap) ? ROLE_DEST : ROLE_ITEM;
    if (id == UC_DELETE || id == UC_TAB_NEW) return ROLE_ITEM;
    return ROLE_TEXT;
}

static const char *verb_of(int id) {
    switch (id) {
    case UC_MOVE_TO: return "move";
    case UC_COPY_TO: return "copy";
    case UC_DELETE: return "delete";
    case UC_TAB_NEW: return "tab new";
    case UC_NOTIFY: return "notify";
    case UC_CLEAN_SAFE: return "clean safe";
    case UC_CLEAN_AUTO: return "clean auto";
    default: return "command";
    }
}

static Step *step_add(int id, const char *verb) {
    if (R.nsteps == R.cap) {
        int c = R.cap ? R.cap * 2 : 8;
        Step *s = realloc(R.steps, sizeof *s * (size_t)c);
        if (!s) return NULL;
        R.steps = s;
        R.cap = c;
    }
    Step *s = &R.steps[R.nsteps++];
    memset(s, 0, sizeof *s);
    s->id = id;
    s->verb = verb ? verb : verb_of(id);
    return s;
}

static void step_free(Step *s) {
    for (int i = 0; i < s->argc; i++) free(s->argv[i]);
    for (int i = 0; i < s->n; i++) free(s->paths[i]);
    free(s->paths);
    free(s->make);
    free(s->script);
    memset(s, 0, sizeof *s);
}

static bool step_path(Step *s, const char *u8) {
    wchar_t w[ADDR_MAX], full[ADDR_MAX];
    w_from_u8(w, ADDR_MAX, u8, -1);
    if (!path_normalize(full, ADDR_MAX, w)) return false;
    wchar_t **p = realloc(s->paths, sizeof *p * (size_t)(s->n + 1));
    if (!p) return false;
    s->paths = p;
    if (!(p[s->n] = w_dup(full))) return false;
    s->n++;
    return true;
}

/* True when item j of the run is inside a folder that is an item too (subfolders: true). A move or a delete of the
 * folder takes the item with it, so a step for the item would fail. */
static bool goes_with_folder(int id, int j) {
    if (id != UC_MOVE_TO && id != UC_DELETE) return false;
    const char *p = R.run.paths[j];
    for (int i = 0; i < R.run.npaths; i++) {
        size_t n = strlen(R.run.paths[i]);
        if (i != j && !strncmp(p, R.run.paths[i], n) && plat_is_sep(p[n])) return true;
    }
    return false;
}

static void add_run_items(Step *s) {
    for (int j = 0; j < R.run.npaths; j++)
        if (!goes_with_folder(s->id, j)) step_path(s, R.run.paths[j]);
}

static void item_of(RuleItem *it, const char *path) {
    memset(it, 0, sizeof *it);
    it->path = path;
    it->peer = R.run.peer;
    it->url = R.run.url;
}

/* The expanded words into the step: items into paths, the rest into argv. skip: a word that is left out. */
static void step_fill(Step *s, const RuleArgv *v, int id, bool swap, int skip) {
    for (int i = 0; i < v->argc; i++) {
        if (i == skip) continue;
        Role ro = role_of(id, i, swap);
        if (ro == ROLE_ITEM) {
            if (!step_path(s, v->argv[i]) && !s->fail[0]) snprintf(s->fail, sizeof s->fail, "\"%s\" isn't a full path.", v->argv[i]);
            continue;
        }
        if (ro == ROLE_DEST && !s->make) {
            wchar_t w[ADDR_MAX], full[ADDR_MAX];
            w_from_u8(w, ADDR_MAX, v->argv[i], -1);
            if (path_normalize(full, ADDR_MAX, w) && plat_attrs(full) == PLAT_ATTR_INVALID) s->make = w_dup(full);
        }
        if (s->argc < CMD_MAX_ARGS) s->argv[s->argc++] = _strdup(v->argv[i]);
    }
}

static void plan_command(const Rule *r, const RuleAction *a) {
    const CmdDef *d = a->def;
    if (!d) return;
    bool swap = items_first(a);
    int b = a->batch_word;
    bool per_item = false;
    for (int i = 0; i < a->argc; i++)
        if (i != b && has_item_ph(a->argv[i])) per_item = true;
    int nrun = R.run.npaths;
    char err[256];
    RuleItem it;
    RuleArgv v;
    if ((b >= 0 || per_item) && !nrun) return;   /* the action needs the items of the run, and it has none */
    /* notify and tab new run at most one time for each run (plan 2.8): the placeholders get the first item */
    if (d->id == UC_NOTIFY || d->id == UC_TAB_NEW) per_item = false;

    if (b >= 0 && !per_item) {   /* batched: one step with all items */
        Step *s = step_add(d->id, NULL);
        if (!s) return;
        item_of(&it, R.run.paths[0]);
        if (!rules_expand(r, a, &it, R.run.time, &v, err, sizeof err)) {
            snprintf(s->fail, sizeof s->fail, "%s", err);
            add_run_items(s);
            return;
        }
        step_fill(s, &v, d->id, swap, b);
        add_run_items(s);
        rules_argv_free(&v);
        return;
    }
    if (per_item) {   /* one step for each item */
        for (int j = 0; j < nrun; j++) {
            if (goes_with_folder(d->id, j)) continue;
            Step *s = step_add(d->id, NULL);
            if (!s) return;
            item_of(&it, R.run.paths[j]);
            if (!rules_expand(r, a, &it, R.run.time, &v, err, sizeof err)) {
                snprintf(s->fail, sizeof s->fail, "%s", err);
                step_path(s, R.run.paths[j]);
                continue;
            }
            step_fill(s, &v, d->id, swap, -1);
            if (!s->n && changes(d->id)) step_path(s, R.run.paths[j]);
            rules_argv_free(&v);
        }
        return;
    }
    /* no item placeholder, or notify and tab new: one step for the run (not one step for each item) */
    Step *s = step_add(d->id, NULL);
    if (!s) return;
    if (nrun) item_of(&it, R.run.paths[0]);
    else item_of(&it, NULL);
    if (!rules_expand(r, a, &it, R.run.time, &v, err, sizeof err)) {
        snprintf(s->fail, sizeof s->fail, "%s", err);
        add_run_items(s);
        return;
    }
    step_fill(s, &v, d->id, swap, -1);
    rules_argv_free(&v);
    if (!s->n && changes(d->id)) {
        /* ":move <folder>" and ":delete" with no items: as the selection on the ":" line, the items of the run */
        if (nrun) add_run_items(s);
        else { step_free(s); R.nsteps--; }
    }
}

static void plan_build(void) {
    const Rule *r = R.run.rule;
    for (int k = 0; k < r->nact; k++) {
        const RuleAction *a = &r->act[k];
        switch (a->kind) {
        case RULE_ACT_COMMAND:
            plan_command(r, a);
            break;
        case RULE_ACT_SCRIPT: {   /* one step: the script decides what to do when it runs */
            Step *s = step_add(STEP_SCRIPT, "script");
            if (!s) break;
            R.has_script = true;
            if (!a->script || !(s->script = _strdup(a->script))) snprintf(s->fail, sizeof s->fail, "There is no script name.");
            break;
        }
        }
    }
}

/* ---- the command calls of a script ------------------------------------------------------------------------------- */

/* A drive path (C:\...) or a UNC path (\\server\...). path_normalize alone accepts a relative path. */
static bool full_u8(const char *p) {
#ifdef _WIN32
    if (p[0] == '/' && plat_is_sep(p[1])) return true;   /* "//server/share", which path_normalize changes to "\\\\" */
#endif
    return plat_is_abs8(p);
}

static void call_fail(Step *s, const char *fmt, const char *word) {
    if (!s->fail[0]) snprintf(s->fail, sizeof s->fail, fmt, word);
}

/* A command call of a script as a temporary step: the same command lookup and the same checks as an action of a
 * rule. Each word stays one word. The items and the path words must be full paths. A step with `fail` set does not
 * run, and the script gets false and the reason. */
static void call_build(const ScriptCall *c, Step *s) {
    memset(s, 0, sizeof *s);
    char name[64];
    snprintf(name, sizeof name, "%s", c->command);
    char *sub = strchr(name, ' ');
    if (sub) {
        *sub++ = 0;
        while (*sub == ' ') sub++;
    }
    const CmdDef *d = name[0] ? cmd_find(name, sub && *sub ? sub : NULL) : NULL;
    s->id = d ? d->id : UC_NONE;
    s->verb = d ? verb_of(d->id) : "command";
    bool can = d && (d->flags & CMD_IN_RULES);
    if (!can) call_fail(s, "%s", "This command can't run in a script.");
    for (int i = 0; i < c->npaths; i++)   /* the items, also for the run log of a refused call */
        if (!full_u8(c->paths[i]) || !step_path(s, c->paths[i])) call_fail(s, "\"%s\" isn't a full path.", c->paths[i]);
    if (!can) return;
    for (int i = 0; i < c->argc; i++) {
        const char *w = c->argv[i] ? c->argv[i] : "";
        if (d->id != UC_NOTIFY && !_stricmp(w, "permanent")) {   /* in a message it is only a word */
            call_fail(s, "%s", "A script can't delete items permanently. They go to the " W_BIN ".");
            continue;
        }
        Role ro = role_of(d->id, i, false);
        if (ro == ROLE_TEXT) {
            if (s->argc < CMD_MAX_ARGS) s->argv[s->argc++] = _strdup(w);
            continue;
        }
        if (!full_u8(w)) { call_fail(s, "\"%s\" must be a full path, such as " W_EX_DATA ".", w); continue; }
        if (ro == ROLE_ITEM) {
            if (!step_path(s, w)) call_fail(s, "\"%s\" isn't a full path.", w);
            continue;
        }
        wchar_t wb[ADDR_MAX], full[ADDR_MAX];   /* the destination folder: made when it does not exist, as for a rule */
        char u8[ADDR_MAX * 3];
        w_from_u8(wb, ADDR_MAX, w, -1);
        if (!path_normalize(full, ADDR_MAX, wb) || u8_from_w(u8, sizeof u8, full, -1) <= 0) {
            call_fail(s, "\"%s\" isn't a full path.", w);
            continue;
        }
        if (!s->make && plat_attrs(full) == PLAT_ATTR_INVALID) s->make = w_dup(full);
        if (s->argc < CMD_MAX_ARGS) s->argv[s->argc++] = _strdup(u8);
    }
    if (is_xfer(d->id) && !s->argc) call_fail(s, "%s", "Name the destination folder.");
    if (changes(d->id) && !s->n) call_fail(s, "%s", "The command has no items.");
}

/* ---- the dry run ------------------------------------------------------------------------------------------------- */

static void dry_line(const char *fmt, ...) {
    if (R.nlines == SHOWN) { R.more++; return; }
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(R.lines[R.nlines++], sizeof R.lines[0], fmt, ap);
    va_end(ap);
}

static void dry_reset(void) {
    R.nlines = R.more = 0;
    R.caution = false;
    for (int i = 0; i < R.nmade; i++) free(R.made[i]);
    R.nmade = 0;
}

/* True when the dry run has a "Make the folder" line for this folder already. Else it keeps the folder. */
static bool made_before(const wchar_t *dir) {
    for (int k = 0; k < R.nmade; k++)
        if (!plat_path_cmp(R.made[k], dir)) return true;
    if (R.nmade < MADE_MAX && (R.made[R.nmade] = w_dup(dir))) R.nmade++;
    return false;
}

/* The dry run lines of one step (a step of the plan, or a command call of a script). */
static void dry_step(const Step *s) {
    char a[ADDR_MAX * 3], b[ADDR_MAX * 3];
    if (s->id == STEP_SCRIPT) { dry_line("Run the script %s", s->script ? s->script : ""); return; }
    if (s->fail[0]) { dry_line("Can't %s: %s", s->verb, s->fail); return; }
    if (s->make && !made_before(s->make)) {
        u8_from_w(a, sizeof a, s->make, -1);
        dry_line("Make the folder %s", a);
    }
    switch (s->id) {
    case UC_MOVE_TO: case UC_COPY_TO:
        if (R.run.rule->conflict == RULE_CONFLICT_REPLACE) R.caution = true;
        for (int k = 0; k < s->n; k++) {
            u8_from_w(a, sizeof a, path_leaf(s->paths[k]), -1);
            dry_line("%s %s to %s", s->id == UC_MOVE_TO ? "Move" : "Copy", a, s->argc ? s->argv[0] : "");
        }
        break;
    case UC_DELETE:
        for (int k = 0; k < s->n; k++) {
            u8_from_w(a, sizeof a, path_leaf(s->paths[k]), -1);
            dry_line("Put %s in the " W_BIN, a);
        }
        break;
    case UC_TAB_NEW:
        if (!s->n) dry_line("Open a new tab");
        for (int k = 0; k < s->n; k++) {
            u8_from_w(a, sizeof a, s->paths[k], -1);
            dry_line("Open %s in a new tab", a);
        }
        break;
    default: {
        int n = 0;
        b[0] = 0;
        for (int k = 0; k < s->argc && n < (int)sizeof b; k++) n += snprintf(b + n, sizeof b - (size_t)n, "%s%s", k ? " " : "", s->argv[k]);
        if (s->id == UC_NOTIFY) dry_line("Show the message \"%s\"", b);
        else if (s->id == UC_CLEAN_SAFE && b[0]) dry_line("Move the safe items in %s to the " W_BIN, b);
        else if (s->id == UC_CLEAN_SAFE) dry_line("Move the safe items of this PC to the " W_BIN);
        else if (s->id == UC_CLEAN_AUTO && s->argc > 1) dry_line("Move the safe items of the level %s in %s to the " W_BIN, s->argv[0], s->argv[1]);
        else if (s->id == UC_CLEAN_AUTO && s->argc > 0) dry_line("Move the safe items of the level %s on this PC to the " W_BIN, s->argv[0]);
        else dry_line("Run %s %s", s->verb, b);
        break;
    }
    }
}

/* The dry run lines of the plan, for a plan with no script step (a script step runs in ST_DRY). */
static void dry_build(void) {
    dry_reset();
    for (int i = 0; i < R.nsteps; i++) dry_step(&R.steps[i]);
}

/* ---- the run log ------------------------------------------------------------------------------------------------- */

static const char *keep(char *owned) {
    if (!owned) return NULL;
    if (R.nstrs == countof(R.strs)) { free(owned); return NULL; }
    R.strs[R.nstrs++] = owned;
    return owned;
}

static void log_item(const char *action, const char *src, const char *dst, RuleItemOutcome o, uint32_t err) {
    if (R.nitems == LOG_CAP) return;
    RuleLogItem *li = &R.items[R.nitems++];
    li->action = action;
    li->src = src ? keep(_strdup(src)) : NULL;
    li->dst = dst ? keep(_strdup(dst)) : NULL;
    li->outcome = o;
    li->error = err;
}

static void log_item_w(const char *action, const wchar_t *src, const wchar_t *dst, RuleItemOutcome o, uint32_t err) {
    if (R.nitems == LOG_CAP) return;
    RuleLogItem *li = &R.items[R.nitems++];
    li->action = action;
    li->src = src ? keep(u8_dup_w(src)) : NULL;
    li->dst = dst ? keep(u8_dup_w(dst)) : NULL;
    li->outcome = o;
    li->error = err;
}

static void count(int id, RuleItemOutcome o) {
    if (o == RULE_ITEM_DONE) {
        R.done++;
        if (id == UC_MOVE_TO) R.moved++;
        else if (id == UC_COPY_TO) R.copied++;
        else if (id == UC_DELETE) R.deleted++;
    } else if (o == RULE_ITEM_SKIPPED) {
        R.skipped++;
    } else {
        R.failed++;
    }
}

/* Each item of the step with one outcome (the step did not start a job). */
static void step_all(const Step *s, RuleItemOutcome o, uint32_t err) {
    if (!s->n) { log_item(s->verb, NULL, NULL, o, err); count(s->id, o); return; }
    for (int i = 0; i < s->n; i++) {
        log_item_w(s->verb, s->paths[i], NULL, o, err);
        count(s->id, o);
    }
}

static void take_outcome(const Step *s, const UiJobOutcome *o) {
    for (int i = 0; i < o->pairs; i++) {
        const UiJobPair *p = &o->pair[i];
        RuleItemOutcome io = p->state == OPS_ITEM_DONE ? RULE_ITEM_DONE : p->state == OPS_ITEM_SKIPPED ? RULE_ITEM_SKIPPED
                                                                                                         : RULE_ITEM_FAILED;
        log_item_w(s->verb, p->from, p->to, io, p->error);
        if (io == RULE_ITEM_DONE && s->id == UC_MOVE_TO && p->from) {
            /* Undo puts the item back where it was: that is not a new event for the rule (in 10 seconds) */
            char *from = u8_dup_w(p->from);
            if (from) rules_loop_guard_undo(from);
            free(from);
        }
        if (io == RULE_ITEM_DONE && p->to) {   /* here for each item: the log keeps only the first LOG_CAP */
            char *to = u8_dup_w(p->to);
            if (to) rules_loop_guard_add(to);
            free(to);
            /* The folder of the new item changed too. With `event: any`, the rule would move the folder into itself. */
            wchar_t up[ADDR_MAX];
            char u8[ADDR_MAX * 3];
            if (path_parent(p->to, up, ADDR_MAX) && u8_from_w(u8, sizeof u8, up, -1) > 0) rules_loop_guard_add(u8);
        }
    }
    const OpsResult *r = &o->result;
    int left = r->count - r->done - r->failed - r->skipped;   /* not reached: the job was stopped */
    if (left < 0) left = 0;
    R.done += r->done;
    R.failed += r->failed + left + r->missing;                /* missing: items inside a copied folder */
    R.skipped += r->skipped;
    if (s->id == UC_MOVE_TO) R.moved += r->done;
    else if (s->id == UC_COPY_TO) R.copied += r->done;
    else if (s->id == UC_DELETE) R.deleted += r->done;
}

static const char *items_word(int n) { return n == 1 ? "item" : "items"; }

static void run_reset(void) {
    if (R.script) {   /* cancels it; a script that does not stop is abandoned (script_free) */
        script_free(R.script);
        R.script = NULL;
    }
    step_free(&R.call);
    R.call_job = false;
    for (int i = 0; i < R.nsteps; i++) step_free(&R.steps[i]);
    free(R.steps);
    for (int i = 0; i < R.nstrs; i++) free(R.strs[i]);
    R.steps = NULL;
    R.nsteps = R.cap = R.cur = R.nstrs = R.nitems = 0;
    R.ran = R.checked = R.have = R.has_script = false;
    R.done = R.failed = R.skipped = R.moved = R.copied = R.deleted = R.file_steps = 0;
    R.answer = 0;
    R.why[0] = R.stop[0] = R.last_why[0] = 0;
    R.last_refused = false;
    R.plugin = false;
    dry_reset();
    R.stage = ST_IDLE;
}

static void drop_run(void) {
    if (R.have) rules_run_free(&R.run);
    R.have = false;
    run_reset();
}

static void finish(void) {
    RuleOutcome oc;
    char msg[256];
    int total = R.done + R.failed + R.skipped;
    if (!R.ran) oc = RULE_OUT_NOTHING;
    else if (!R.failed) oc = RULE_OUT_DONE;
    else if (R.done) oc = RULE_OUT_PARTIAL;
    else oc = RULE_OUT_FAILED;
    if (!R.ran) snprintf(msg, sizeof msg, "No items match.");
    else if (R.failed && R.why[0]) snprintf(msg, sizeof msg, "%d of %d failed: %s", R.failed, total, R.why);
    else if (R.failed) snprintf(msg, sizeof msg, "%d of %d failed", R.failed, total);
    else {
        int n = 0;
        msg[0] = 0;
        if (R.moved) n += snprintf(msg + n, sizeof msg - (size_t)n, "%sMoved %d %s", n ? ". " : "", R.moved, items_word(R.moved));
        if (R.copied) n += snprintf(msg + n, sizeof msg - (size_t)n, "%sCopied %d %s", n ? ". " : "", R.copied, items_word(R.copied));
        if (R.deleted)
            n += snprintf(msg + n, sizeof msg - (size_t)n, "%sPut %d %s in the " W_BIN, n ? ". " : "", R.deleted, items_word(R.deleted));
        if (R.skipped) n += snprintf(msg + n, sizeof msg - (size_t)n, "%sSkipped %d %s", n ? ". " : "", R.skipped, items_word(R.skipped));
        if (!n) snprintf(msg, sizeof msg, "Done");
    }
    rules_run_done(&R.run, oc, R.done, R.failed, msg, R.items, R.nitems);
    log_gen++;
    R.have = false;

    if (R.stop[0]) {   /* a script stopped the run */
        app_toast("%s", R.stop);
        if (R.moved + R.copied + R.deleted > 0 && ui_undo_available()) {
            app.toast_undo = true;
            bare_wake_in(6.2f);
        }
    } else if (R.file_steps) {   /* notify and tab new show their own message */
        char t[600];
        int n = snprintf(t, sizeof t, "%s \"%s\" ", what(), R.name), parts = 0;
        if (R.moved) n += snprintf(t + n, sizeof t - (size_t)n, "%smoved %d %s", parts++ ? " and " : "", R.moved, items_word(R.moved));
        if (R.copied) n += snprintf(t + n, sizeof t - (size_t)n, "%scopied %d %s", parts++ ? " and " : "", R.copied, items_word(R.copied));
        if (R.deleted)
            n += snprintf(t + n, sizeof t - (size_t)n, "%sput %d %s in the " W_BIN, parts++ ? " and " : "", R.deleted, items_word(R.deleted));
        if (!parts) n += snprintf(t + n, sizeof t - (size_t)n, "changed no items");
        n += snprintf(t + n, sizeof t - (size_t)n, ".");
        if (R.skipped) n += snprintf(t + n, sizeof t - (size_t)n, " %d skipped.", R.skipped);
        if (R.failed) snprintf(t + n, sizeof t - (size_t)n, " %d failed.", R.failed);
        app_toast("%s", t);
        if (R.moved + R.copied + R.deleted > 0 && ui_undo_available()) {
            app.toast_undo = true;
            bare_wake_in(6.2f);
        }
    }
    run_reset();
}

/* ---- running ----------------------------------------------------------------------------------------------------- */

/* Rules wait while a sheet, a menu or the palette is open, while a job runs, and during a drag. */
static bool blocked(void) { return app_sheet_open() || ui_xfer_busy() || ui_ops_busy() || ui_dnd_active(); }

/* A plugin command: the plugin is still trusted, with the digest of the plan. */
static bool plugin_same(void) {
    const Plugin *p = plugins_find(R.pid);
    return p && plugins_runs(p) && !strcmp(p->digest, R.pdigest);
}

/* Pause and review, again: the state can change after the event. A manual run (:run) does not look at the pause. */

static bool still_allowed(void) {
    if (R.plugin) return plugin_same();   /* trusted, and the digest of the plan */
    RuleStatus s = rules_status(R.run.set, R.run.rule_index, NULL, 0);
    if (s == RULE_STATUS_NEEDS_REVIEW || s == RULE_STATUS_OFF) return false;
    if (s == RULE_STATUS_PAUSED && R.run.trigger != RULE_RUN_MANUAL) return false;
    return true;
}

static OpsConflict conflict_of(const Rule *r) {
    switch (r->conflict) {
    case RULE_CONFLICT_SKIP: return OPS_SKIP;
    case RULE_CONFLICT_REPLACE: return OPS_REPLACE;
    default: return OPS_KEEP_BOTH;
    }
}

/* True when the rule set now has the version of the rule that the plan has (R.ver, rules_version): a reload can come
 * while the dry run sheet is open or while the run waits. */
static bool same_version(void) {
    if (R.plugin) return plugin_same();
    const RuleSet *set = rules_acquire();
    bool same = false, found = false;
    for (int i = 0; set && i < set->count && !found; i++) {
        const Rule *r = &set->rules[i];
        if (strcmp(r->file, R.file) || strcmp(r->name, R.name)) continue;
        found = true;
        uint8_t v[32];
        rules_version(set, i, v);
        same = !memcmp(v, R.ver, sizeof v);
    }
    if (set) rules_release(set);
    return same;
}

/* Starts the script of a script step from the reviewed bytes (rules_script_read), only when the rule set has the
 * version of the plan. NULL when it can't start: why gets the reason. */
static Script *script_begin(const Step *s, bool dry, char *why, int cap) {
    if (s->fail[0]) { snprintf(why, (size_t)cap, "%s", s->fail); return NULL; }
    if (!same_version()) {
        snprintf(why, (size_t)cap, "The rule or the script %s changed after the check. Run the rule again.", s->script);
        return NULL;
    }
    size_t len = 0;
    char *text = NULL;
    if (R.plugin) {   /* the bytes of the trusted digest; script_start copies them */
        const char *b = plugins_script(plugins_find(R.pid), s->script, &len);
        if (b && (text = malloc(len + 1)) != NULL) { memcpy(text, b, len); text[len] = 0; }
    } else {
        text = rules_script_read(s->script, &len);
    }
    if (!text) {
        snprintf(why, (size_t)cap, "Can't read the script %s, or it changed after the review.", s->script);
        return NULL;
    }
    ScriptStart ss;
    memset(&ss, 0, sizeof ss);
    ss.name = s->script;
    ss.text = text;
    ss.len = len;
    ss.rule = R.name;
    ss.trigger = rules_trigger_name(R.run.trigger);
    ss.peer = R.run.peer;
    ss.url = R.run.url;
    ss.paths = (const char *const *)R.run.paths;
    ss.npaths = R.run.npaths;
    ss.dry_run = dry;
    ss.wake = wake;   /* the limits: the defaults of script.h */
    Script *sc = script_start(&ss);
    free(text);       /* script_start copies the bytes */
    if (!sc) snprintf(why, (size_t)cap, "The script %s can't start.", s->script);
    return sc;
}

/* The last step did not change anything: it was refused or it could not run. The first reason of the run goes in
 * the run message. */
static void refuse(const char *why) {
    R.last_refused = true;
    snprintf(R.last_why, sizeof R.last_why, "%s", why);
    if (!R.why[0]) snprintf(R.why, sizeof R.why, "%s", why);
}

/* A script stopped the run: one failed "script" item, and the steps after it do not run (run_steps looks at
 * R.stop). why is a full sentence. */
static void script_stopped(const char *name, const char *why) {
    log_item("script", name, NULL, RULE_ITEM_FAILED, 0);
    R.failed++;
    snprintf(R.why, sizeof R.why, "%s", why);
    snprintf(R.stop, sizeof R.stop, "%s \"%s\" stopped. %s", what(), R.name, why);
}

/* Folders that a run makes in a watched folder are not events for a rule: dir, and each parent that is not there. */
static void guard_new_dirs(const wchar_t *dir) {
    wchar_t p[ADDR_MAX], up[ADDR_MAX];
    if (wcslen(dir) >= ADDR_MAX) return;
    wcscpy(p, dir);
    while (plat_attrs(p) == PLAT_ATTR_INVALID) {
        char u8[ADDR_MAX * 3];
        u8_from_w(u8, sizeof u8, p, -1);
        rules_loop_guard_add(u8);
        if (!path_parent(p, up, ADDR_MAX)) break;
        wcscpy(p, up);
    }
}

/* Runs one step. True when it waits: for a job, or for its script (R.script). For a step that does not wait,
 * R.last_refused and R.last_why tell what happened. */
static bool step_run(const Step *s) {
    R.ran = true;
    R.last_refused = false;
    R.last_why[0] = 0;
    if (s->id == STEP_SCRIPT) {
        char why[300];
        if ((R.script = script_begin(s, false, why, sizeof why))) return true;
        script_stopped(s->script ? s->script : "", why);
        return false;
    }
    if (changes(s->id)) R.file_steps++;
    if (s->fail[0]) { refuse(s->fail); step_all(s, RULE_ITEM_FAILED, 0); return false; }
    if (s->make && plat_attrs(s->make) == PLAT_ATTR_INVALID) {
        guard_new_dirs(s->make);   /* before the folders are there: the events come at once */
        PlatErr e = plat_make_dirs(s->make);
        if (e) { refuse("Couldn't create the destination folder."); step_all(s, RULE_ITEM_FAILED, e); return false; }
    }
    Tab *t = active_tab();
    const char *argv[CMD_MAX_ARGS];
    for (int i = 0; i < s->argc; i++) argv[i] = s->argv[i];
    UiJobOutcome o;
    uint64_t xseq = ui_xfer_last(&o) ? o.seq : 0, oseq = ui_ops_last(&o) ? o.seq : 0;
    ui_cmd_unattended_begin(conflict_of(R.run.rule));
    bool ok = t && ui_cmd_run(s->id, t, argv, s->argc, (const wchar_t *const *)s->paths, s->n);
    ui_cmd_unattended_end();
    if (is_xfer(s->id) && ui_xfer_busy()) { R.wait_ops = false; R.seq_before = xseq; return true; }
    if (s->id == UC_DELETE && ui_ops_busy()) { R.wait_ops = true; R.seq_before = oseq; return true; }
    /* no job: a move or copy changed nothing (the items are in that folder already), or the command refused */
    char why[160];
    UiNote note = ui_cmd_unattended_last(why, sizeof why);
    if (changes(s->id)) {
        bool skipped = ok && note == UI_NOTE_NOTHING_TO_DO;
        if (!skipped) refuse(why[0] ? why : "The command didn't run.");
        step_all(s, skipped ? RULE_ITEM_SKIPPED : RULE_ITEM_FAILED, 0);
    } else {
        if (!ok) refuse(why[0] ? why : "The command didn't run.");
        log_item_w(s->verb, s->n ? s->paths[0] : NULL, NULL, ok ? RULE_ITEM_DONE : RULE_ITEM_FAILED, 0);
        count(s->id, ok ? RULE_ITEM_DONE : RULE_ITEM_FAILED);
    }
    return false;
}

static void run_steps(void) {
    if (!R.checked) {
        if (!still_allowed()) { drop_run(); return; }
        R.checked = true;
    }
    while (R.cur < R.nsteps && !R.stop[0]) {   /* a script that stopped stops the steps after it */
        if (blocked()) { bare_wake_in(0.25f); return; }
        if (step_run(&R.steps[R.cur])) { R.stage = ST_WAIT; return; }
        R.cur++;
    }
    finish();
}

/* ---- scripts ----------------------------------------------------------------------------------------------------- */

/* A command call of the script gets the counts of its temporary step. A call that was refused or could not run
 * gets false and the reason. */
static void call_answer(void) {
    ScriptAnswer a;
    memset(&a, 0, sizeof a);
    a.done = R.done - R.call_done;
    a.failed = R.failed - R.call_failed;
    a.skipped = R.skipped - R.call_skipped;
    a.ok = !R.last_refused;
    if (R.last_why[0] && (a.failed || !a.ok)) snprintf(a.message, sizeof a.message, "%s", R.last_why);
    step_free(&R.call);
    R.call_job = false;
    if (R.script) script_answer(R.script, &a);
}

/* The log lines of the script (print, conqueror.log, warnings) as run log items. */
static void script_log_items(void) {
    const char *lines[SCRIPT_LOG_LINES];
    int n = R.script ? script_log(R.script, lines, SCRIPT_LOG_LINES) : 0;
    for (int i = 0; i < n; i++) log_item("log", lines[i], NULL, RULE_ITEM_DONE, 0);
}

/* The script step of the real run, in ST_WAIT. Each command call runs as a temporary step with the code of step_run
 * (the same ui_cmd_run path in the unattended mode) and waits for its job, as a step of the plan. True when the
 * script step ended. */
static bool script_tick(void) {
    const char *name = R.steps[R.cur].script ? R.steps[R.cur].script : "";
    if (R.call_job) {   /* a command call waits for its job */
        UiJobOutcome o;
        bool got = R.wait_ops ? ui_ops_last(&o) : ui_xfer_last(&o);
        if (!got || o.seq == R.seq_before) {
            if (R.wait_ops ? ui_ops_busy() : ui_xfer_busy()) return false;   /* the job runs: its end wakes the UI */
            step_all(&R.call, RULE_ITEM_FAILED, 0);   /* it ended with no outcome: should not happen */
        } else {
            take_outcome(&R.call, &o);
        }
        call_answer();
    }
    if (!R.script) return true;
    bool answered = false;
    uint64_t t0 = 0;
    for (;;) {
        const ScriptCall *c = NULL;
        ScriptState st = script_poll(R.script, &c);
        if (st == SCRIPT_RUNNING) {
            if (script_overdue(R.script)) {   /* the watchdog: the script is in a long C call */
                char why[300];
                snprintf(why, sizeof why, "The script %s didn't stop in time.", name);
                script_log_items();
                script_free(R.script);   /* abandons the thread: it frees the run when the C call ends */
                R.script = NULL;
                script_stopped(name, why);
                return true;
            }
            /* A script that runs one call after the other: wait a short time for the next call, not one frame */
            if (answered && plat_ticks_ms() - t0 < 4) { plat_sleep(0); continue; }
            bare_wake_in(0.25f);   /* the watchdog looks again; a call or the end wakes the UI before */
            return false;
        }
        if (st == SCRIPT_CALL) {
            if (!c) return false;
            if (blocked()) { bare_wake_in(0.25f); return false; }
            call_build(c, &R.call);
            R.call_done = R.done;
            R.call_failed = R.failed;
            R.call_skipped = R.skipped;
            if (step_run(&R.call)) { R.call_job = true; return false; }
            call_answer();
            answered = true;
            t0 = plat_ticks_ms();
            continue;
        }
        script_log_items();
        if (st == SCRIPT_DONE) {
            script_free(R.script);
            R.script = NULL;
            return true;
        }
        char why[600];
        snprintf(why, sizeof why, "The script %s stopped: %s", name, script_error(R.script));
        script_free(R.script);
        R.script = NULL;
        script_stopped(name, why);
        return true;
    }
}

/* A script failed in the dry run: the run is logged "failed", the sheet does not open, and a toast tells why. why
 * is a full sentence. */
static void dry_failed(const char *name, const char *why) {
    char script[260], msg[600];
    snprintf(script, sizeof script, "%s", name);   /* name can be in R.steps, and run_reset frees them */
    snprintf(msg, sizeof msg, "%s", why);
    RuleLogItem li;
    memset(&li, 0, sizeof li);
    li.action = "script";
    li.src = script;
    li.outcome = RULE_ITEM_FAILED;
    rules_run_done(&R.run, RULE_OUT_FAILED, 0, 1, msg, &li, 1);
    log_gen++;
    R.have = false;
    app_toast("%s \"%s\" didn't run. %s", what(), R.name, msg);
    run_reset();
}

/* ST_DRY: the dry run lines of each step, in order. A script step runs its script with dry_run true. Each command
 * call becomes a temporary step with the same lookup and checks as a real call; its lines are added, and the script
 * gets "done" with the number of items. Nothing changes on the disk. Then the dry run sheet opens (ST_ASK). */
static void dry_tick(void) {
    bool answered = false;
    uint64_t t0 = 0;
    while (R.cur < R.nsteps) {
        Step *s = &R.steps[R.cur];
        if (s->id != STEP_SCRIPT) { dry_step(s); R.cur++; continue; }
        const char *name = s->script ? s->script : "";
        if (!R.script) {
            char why[300];
            if (!(R.script = script_begin(s, true, why, sizeof why))) { dry_failed(name, why); return; }
            R.call_done = 0;   /* the command calls of this script */
            dry_line("Run the script %s:", name);
        }
        const ScriptCall *c = NULL;
        ScriptState st = script_poll(R.script, &c);
        if (st == SCRIPT_RUNNING) {
            if (script_overdue(R.script)) {
                char why[300];
                snprintf(why, sizeof why, "The script %s didn't stop in time.", name);
                script_free(R.script);
                R.script = NULL;
                dry_failed(name, why);
                return;
            }
            if (answered && plat_ticks_ms() - t0 < 4) { plat_sleep(0); continue; }
            bare_wake_in(0.25f);
            return;
        }
        if (st == SCRIPT_CALL) {
            if (!c) return;
            Step t;
            call_build(c, &t);
            dry_step(&t);
            ScriptAnswer a;
            memset(&a, 0, sizeof a);
            a.ok = !t.fail[0];
            if (t.fail[0]) snprintf(a.message, sizeof a.message, "%s", t.fail);
            else a.done = t.n ? t.n : 1;
            step_free(&t);
            script_answer(R.script, &a);
            R.call_done++;
            answered = true;
            t0 = plat_ticks_ms();
            continue;
        }
        if (st == SCRIPT_FAILED) {
            char why[600];
            snprintf(why, sizeof why, "The script %s stopped: %s", name, script_error(R.script));
            script_free(R.script);
            R.script = NULL;
            dry_failed(name, why);
            return;
        }
        script_free(R.script);   /* SCRIPT_DONE */
        R.script = NULL;
        if (!R.call_done) dry_line("The script didn't run a command in the check.");
        R.cur++;
    }
    R.cur = 0;
    R.call_done = 0;
    R.answer = 0;
    R.stage = ST_ASK;
    bare_wake_in(0.0f);
}

/* A plugin command from PQ: one script step, and the dry run when the user did not run this digest of the command. */
static void take_plugin_run(void) {
    PQ.have = false;
    memset(&R.run, 0, sizeof R.run);
    R.run.paths = PQ.paths;
    R.run.npaths = PQ.npaths;
    PQ.paths = NULL;
    PQ.npaths = 0;
    R.run.trigger = RULE_RUN_MANUAL;
    R.run.time = plat_time_now();
    R.plugin = true;
    snprintf(R.pid, sizeof R.pid, "%s", PQ.id);
    snprintf(R.pword, sizeof R.pword, "%s", PQ.word);
    snprintf(R.pscript, sizeof R.pscript, "%s", PQ.script);
    snprintf(R.pdigest, sizeof R.pdigest, "%s", PQ.digest);
    snprintf(R.file, sizeof R.file, "plugin:%s", PQ.id);
    snprintf(R.name, sizeof R.name, "%s", PQ.label);
    memset(&R.prule, 0, sizeof R.prule);
    R.prule.file = R.file;
    R.prule.name = R.name;
    R.prule.enabled = true;
    R.prule.conflict = RULE_CONFLICT_KEEP_BOTH;
    R.prule.changes_files = true;
    R.run.rule = &R.prule;
    R.have = true;
    if (!still_allowed()) {
        app_toast("Plugin command \"%s\" can't run: the plugin changed or isn't trusted.", R.name);
        drop_run();
        return;
    }
    Step *s = step_add(STEP_SCRIPT, "script");
    if (!s || !(s->script = _strdup(R.pscript))) { drop_run(); return; }
    R.has_script = true;
    bool ask = !plugins_accepted(R.pid, R.pword, R.pdigest) || R.run.npaths > RULES_DRY_RUN_ITEMS;
    if (ask) {
        R.answer = 0;
        dry_reset();
        R.cur = 0;
        R.stage = ST_DRY;
        dry_tick();
        return;
    }
    R.stage = ST_RUN;
    run_steps();
}

bool ui_rules_run_plugin(const UiPluginRun *r) {
    if (!r || !r->plugin || !r->word || !r->script || !r->digest) return false;
    if (!ensure_started()) { app_toast("Automation can't start, so plugin commands can't run."); return false; }
    if (PQ.have || R.stage != ST_IDLE) { app_toast("A run is in progress. Wait until it finishes."); return false; }
    memset(&PQ, 0, sizeof PQ);
    snprintf(PQ.id, sizeof PQ.id, "%s", r->plugin);
    snprintf(PQ.word, sizeof PQ.word, "%s", r->word);
    snprintf(PQ.script, sizeof PQ.script, "%s", r->script);
    snprintf(PQ.digest, sizeof PQ.digest, "%s", r->digest);
    snprintf(PQ.label, sizeof PQ.label, "%s", r->label ? r->label : r->word);
    int n = r->npaths < RULES_RUN_MAX_ITEMS ? r->npaths : RULES_RUN_MAX_ITEMS;
    if (n > 0 && !(PQ.paths = calloc((size_t)n, sizeof *PQ.paths))) return false;
    for (int i = 0; i < n; i++)
        if (r->paths[i] && (PQ.paths[PQ.npaths] = _strdup(r->paths[i])) != NULL) PQ.npaths++;
    PQ.have = true;
    bare_wake();
    return true;
}

static void take_run(void) {
    if (!rules_next_run(&R.run)) return;
    R.have = true;
    snprintf(R.file, sizeof R.file, "%s", R.run.rule->file);
    snprintf(R.name, sizeof R.name, "%s", R.run.rule->name);
    rules_version(R.run.set, R.run.rule_index, R.ver);   /* the version that the dry run shows and Run accepts */
    if (!still_allowed()) { drop_run(); return; }
    plan_build();
    if (!R.nsteps) { finish(); return; }
    bool ask = R.run.needs_dry_run || rules_needs_dry_run(R.run.set, R.run.rule_index);
    if (ask) {
        R.answer = 0;
        if (R.has_script) {   /* the scripts run in the dry run first */
            dry_reset();
            R.cur = 0;
            R.stage = ST_DRY;
            dry_tick();
            return;
        }
        dry_build();
        R.stage = ST_ASK;
        return;
    }
    R.stage = ST_RUN;
    run_steps();
}

static void notices(double now) {
    RuleNotice nt;
    while (rules_take_notice(&nt)) {
        switch (nt.kind) {
        case RULE_NOTICE_FOLDER_CHANGED:
            R.reload_at = now + RELOAD_DELAY;
            bare_wake_in((float)RELOAD_DELAY);
            break;
        case RULE_NOTICE_NEEDS_REVIEW:
            app_toast("A new rule file or script needs review.");
            app.toast_review = true;
            break;
        case RULE_NOTICE_RATE_PAUSED:
            app_toast("Rule \"%s\" is paused. It ran too often.", nt.name);
            H.dirty = true;
            break;
        }
    }
    if (R.reload_at > 0 && now >= R.reload_at) {
        R.reload_at = 0;
        reload();
    } else if (R.reload_at > 0) {
        bare_wake_in((float)(R.reload_at - now));
    }
}

void ui_rules_update(void) {
    double now = bare_time();
    if (!R.started) {
        if (R.start_failed) return;
        if (R.load_at < 0) { R.load_at = now + LOAD_DELAY; bare_wake_in((float)LOAD_DELAY); return; }
        if (now < R.load_at) { bare_wake_in((float)(R.load_at - now)); return; }
        if (!ensure_started()) return;
    }
    notices(now);
    if (H.dirty) hk_sync();
    hk_take();
    switch (R.stage) {
    case ST_IDLE:
        if (PQ.have) {   /* a plugin command: it starts when no sheet is open and no job runs */
            if (blocked()) { bare_wake_in(0.25f); return; }
            take_plugin_run();
            return;
        }
        if (!rules_queue_count()) { R.take_at = 0; return; }
        if (R.take_at <= 0) { R.take_at = now + JOIN_DELAY; bare_wake_in((float)JOIN_DELAY); return; }
        if (now < R.take_at) { bare_wake_in((float)(R.take_at - now)); return; }
        if (blocked()) { bare_wake_in(0.25f); return; }
        R.take_at = 0;
        take_run();
        break;
    case ST_DRY:
        dry_tick();
        break;
    case ST_ASK:
        /* more events of the same rule can come while the sheet is open: they join this run, and the sheet shows them.
         * A rule with a script does not join: its dry run would run the script again (the engine refuses it too). */
        if (!R.answer && R.have && !R.has_script && rules_queue_count()) {
            int missed = 0;
            if (rules_join_queued(&R.run, RULES_DRY_RUN_ITEMS, &missed) > 0) {
                for (int i = 0; i < R.nsteps; i++) step_free(&R.steps[i]);
                R.nsteps = 0;
                plan_build();
                dry_build();
            }
        }
        if (R.answer == 1) {
            /* only the version that the sheet showed (R.ver), and only when the rule set still has it */
            if (!same_version()) {
                app_toast(R.plugin ? "The plugin changed. Run the command again." : "The rule changed. Run it again.");
                R.answer = 0;
                rules_run_done(&R.run, RULE_OUT_DECLINED, 0, 0, "Not run: the rule changed after the check", NULL, 0);
                log_gen++;
                R.have = false;
                run_reset();
                break;
            }
            if (R.plugin) plugins_accept(R.pid, R.pword, R.pdigest);
            else rules_accept(R.file, R.name, R.ver);
            R.answer = 0;
            R.stage = ST_RUN;
            run_steps();
        } else if (R.answer == 2 && R.plugin) {   /* a plugin command is not paused: it runs only when you choose it */
            rules_run_done(&R.run, RULE_OUT_DECLINED, 0, 0, "Not run: you chose Don't run", NULL, 0);
            log_gen++;
            R.have = false;
            app_toast("Plugin command \"%s\" didn't run. Nothing was changed.", R.name);
            run_reset();
        } else if (R.answer == 2) {
            rules_pause(R.file, R.name, true);
            H.dirty = true;
            rules_run_done(&R.run, RULE_OUT_DECLINED, 0, 0, "Not run: you chose Don't run", NULL, 0);
            log_gen++;
            R.have = false;
            app_toast("Rule \"%s\" is paused. Nothing was changed.", R.name);
            run_reset();
        }
        break;
    case ST_RUN:
        run_steps();
        break;
    case ST_WAIT: {
        if (R.steps[R.cur].id == STEP_SCRIPT) {   /* a script step: its calls, its end and the watchdog */
            if (script_tick()) {
                R.cur++;
                R.stage = ST_RUN;
                run_steps();
            }
            return;
        }
        UiJobOutcome o;
        bool got = R.wait_ops ? ui_ops_last(&o) : ui_xfer_last(&o);
        if (!got || o.seq == R.seq_before) {
            /* the job runs: its end wakes the UI */
            if (!(R.wait_ops ? ui_ops_busy() : ui_xfer_busy())) {   /* it ended with no outcome: should not happen */
                step_all(&R.steps[R.cur], RULE_ITEM_FAILED, 0);
                R.cur++;
                R.stage = ST_RUN;
                run_steps();
            }
            return;
        }
        take_outcome(&R.steps[R.cur], &o);
        R.cur++;
        R.stage = ST_RUN;
        run_steps();
        break;
    }
    }
}

static void view_free(void) {
    free(V.rows);
    free(V.items);
    memset(&V, 0, sizeof V);
    free(Rv.text);
    memset(&Rv, 0, sizeof Rv);
}

static void ctx_free(void) {
    for (int i = 0; i < X.npaths; i++) free(X.paths[i]);
    free(X.paths);
    X.paths = NULL;
    X.npaths = X.n = 0;
}

void ui_rules_shutdown(void) {
    drop_run();   /* run_reset frees a script that runs (script_free) before rules_engine_stop */
    view_free();
    ctx_free();
    if (H.h) plat_hotkeys_stop(H.h);   /* it removes the hotkeys; the hotkey thread ends before the rules thread */
    H.h = NULL;
    H.n = 0;
    if (R.started) rules_engine_stop();
    R.started = false;
    R.start_failed = true;   /* no start after this */
}

/* ---- commands ---------------------------------------------------------------------------------------------------- */

/* The selected items of a tab that lists a folder, as UTF-8 full paths. Returns the count. */
static int selection_u8(Tab *t, char ***out) {
    *out = NULL;
    if (!t || !tab_lists(t)) return 0;
    wchar_t **w = NULL;
    int k = ui_xfer_selection(t, &w), n = 0;
    char **sel = k ? calloc((size_t)k, sizeof *sel) : NULL;
    for (int i = 0; i < k; i++) {
        if (sel && (sel[n] = u8_dup_w(w[i]))) n++;
        free(w[i]);
    }
    free(w);
    *out = sel;
    return n;
}

static void selection_free(char **sel, int n) {
    for (int i = 0; i < n; i++) free(sel[i]);
    free(sel);
}

static bool has_ci(const char *s, const char *sub) {
    size_t n = strlen(sub);
    for (; *s; s++)
        if (!_strnicmp(s, sub, n)) return true;
    return false;
}

int ui_rules_names(const char *prefix, UiRuleName *out, int cap) {
    if (!prefix) prefix = "";
    const RuleSet *set = R.started ? rules_acquire() : NULL;
    int n = 0;
    for (int pass = 0; set && pass < 2; pass++)   /* pass 0: starts with the prefix; pass 1: only contains it */
        for (int i = 0; i < set->count && n < cap; i++) {
            const Rule *r = &set->rules[i];
            bool starts = !_strnicmp(r->name, prefix, strlen(prefix));
            if (pass == 0 ? !starts : (starts || !has_ci(r->name, prefix))) continue;
            static const char *const words[] = { "on", "paused", "off", "needs review", "waits" };
            RuleStatus st = rules_status(set, i, NULL, 0);
            UiRuleName *o = &out[n++];
            snprintf(o->name, sizeof o->name, "%s", r->name);
            snprintf(o->file, sizeof o->file, "%s", r->file);
            snprintf(o->state, sizeof o->state, "%s", (unsigned)st < 5 ? words[st] : "");
        }
    if (set) rules_release(set);
    return n;
}

/* file: the rules file of the rule, or NULL for the first rule with this name (a name is used one time in a file). */
static bool run_now(const char *in_file, const char *name, Tab *t) {
    if (!name || !name[0]) { app_toast("Enter the name of a rule."); return false; }
    if (!ensure_started()) { app_toast("Rules aren't available."); return false; }
    const RuleSet *set = rules_acquire();
    int found = -1;
    for (int i = 0; set && i < set->count && found < 0; i++)
        if (!_stricmp(set->rules[i].name, name) && (!in_file || !strcmp(set->rules[i].file, in_file))) found = i;
    if (found < 0) {
        if (set) rules_release(set);
        app_toast("There is no rule \"%s\". Enter :rules show to see them.", name);
        return false;
    }
    const Rule *r = &set->rules[found];
    char msg[200];
    RuleStatus st = rules_status(set, found, msg, sizeof msg);
    if (st == RULE_STATUS_NEEDS_REVIEW || st == RULE_STATUS_OFF) {
        bool enabled = r->enabled;   /* on in its file: msg tells the problem of its script */
        rules_release(set);
        if (st == RULE_STATUS_OFF && enabled && msg[0]) app_toast("%s", msg);
        else app_toast(st == RULE_STATUS_OFF ? "This rule is off. Set enabled: true in its file." : "Review the rules file first.");
        return false;
    }
    bool listed = false;   /* a schedule or hotkey trigger with an `in` folder: the rules thread lists it */
    for (int j = 0; j < r->ntrig; j++)
        if ((r->trig[j].kind == RULE_TRIG_SCHEDULE || r->trig[j].kind == RULE_TRIG_HOTKEY) && r->trig[j].path) listed = true;
    char file[260], rname[128];
    snprintf(file, sizeof file, "%s", r->file);
    snprintf(rname, sizeof rname, "%s", r->name);
    rules_release(set);
    char **sel = NULL;
    int n = listed ? 0 : selection_u8(t, &sel);   /* else the selection of the tab */
    bool ok = rules_fire(file, rname, RULE_RUN_MANUAL, (const char *const *)sel, n);
    selection_free(sel, n);
    if (!ok) app_toast(n ? "The selected items don't match the rule." : "Couldn't run rule \"%s\".", rname);
    return ok;
}

bool ui_rules_run_now(const char *name, Tab *t) { return run_now(NULL, name, t); }

void ui_rules_pause_all(bool paused) {
    if (!ensure_started()) { app_toast("Rules aren't available."); return; }
    rules_pause_all(paused);
    H.dirty = true;
    app_toast(paused ? "All rules are paused." : "All rules can run again.");
}

bool ui_rules_reload_now(void) {
    if (!ensure_started()) { app_toast("Rules aren't available."); return false; }
    int got = reload(), n = got;
    const RuleSet *set = rules_acquire();
    int errors = set ? rules_error_count(set) : 0;
    if (set) rules_release(set);
    if (got < 0) app_toast("Couldn't read all rules files. The last version still applies, "
                            "and Conqueror tries again.");
    else if (errors) app_toast("Read %d %s with %d %s. Enter :rules show.", n,
                              n == 1 ? "rule" : "rules", errors, errors == 1 ? "error" : "errors");
    else app_toast("Read %d %s.", n, n == 1 ? "rule" : "rules");
    return true;
}

bool ui_rules_open_folder(void) {
    if (!ensure_started() || !rules_folder()) { app_toast("Rules aren't available."); return false; }
    app_new_tab(LOC_DIR, rules_folder(), true);
    return true;
}

static const wchar_t new_rule_text[] =
    L"# A rule for Conqueror. Change it, then set enabled: true and save the file.\r\n"
    L"name: My new rule\r\n"
    L"enabled: false\r\n"
    L"on:\r\n"
    L"  - context: My new rule\r\n"
    L"do:\r\n"
    L"  - \":notify Hello from a rule\"\r\n";

bool ui_rules_new(void) {
    if (!ensure_started() || !rules_folder()) { app_toast("Rules aren't available."); return false; }
    const wchar_t *dir = rules_folder();
    wchar_t name[64], full[ADDR_MAX];
    bool free_name = false;
    for (int i = 1; i < 100 && !free_name; i++) {
        if (i == 1) _snwprintf(name, countof(name), L"new-rule.yaml");
        else _snwprintf(name, countof(name), L"new-rule-%d.yaml", i);
        name[countof(name) - 1] = 0;
        free_name = path_join(full, ADDR_MAX, dir, name) && plat_attrs(full) == PLAT_ATTR_INVALID;
    }
    if (!free_name) { app_toast("Couldn't find a free name in the rules folder."); return false; }
    uint32_t e = ops_new_text(dir, name, new_rule_text);
    if (e) { app_toast("Couldn't create the rules file (" W_ERROR " 0x%08X).", e); return false; }
    char u8[64];
    u8_from_w(u8, sizeof u8, name, -1);
    rules_mark_created(u8);
    reload();
    app_new_tab(LOC_DIR, dir, true);
    Tab *t = active_tab();
    if (t) tab_select_soon(t, u8);
    app_toast("Created %s. Edit it in a text editor, then save it.", u8);
    return true;
}

bool ui_rules_new_clean(const wchar_t *folder, const char *level) {
    if (!level || !*level) return false;
    if (!ensure_started() || !rules_folder()) { app_toast("Rules aren't available."); return false; }
    const wchar_t *dir = rules_folder();
    wchar_t name[64], full[ADDR_MAX];
    bool free_name = false;
    for (int i = 1; i < 100 && !free_name; i++) {
        if (i == 1) _snwprintf(name, countof(name), L"clean-weekly.yaml");
        else _snwprintf(name, countof(name), L"clean-weekly-%d.yaml", i);
        name[countof(name) - 1] = 0;
        free_name = path_join(full, ADDR_MAX, dir, name) && plat_attrs(full) == PLAT_ATTR_INVALID;
    }
    if (!free_name) { app_toast("Couldn't find a free name in the rules folder."); return false; }
    /* the folder in a YAML string in double quotes: \ for each \, and a command word in \" when it has a space */
    char f8[ADDR_MAX * 3] = "", esc[ADDR_MAX * 6] = "", leaf[NAME_MAX_U8] = W_PC;
    if (folder && folder[0]) {
        u8_from_w(f8, sizeof f8, folder, -1);
        if (strpbrk(f8, "{};")) {   /* a command of a rule can't have them (rules.c) */
            app_toast("A rule can't use a folder with {, } or ; in its path.");
            return false;
        }
        size_t k = 0;
        bool space = strchr(f8, ' ') != NULL;
        if (space) { esc[k++] = '\\'; esc[k++] = '"'; }
        for (const char *p = f8; *p && k + 4 < sizeof esc; p++) {
            if (*p == '\\' || *p == '"') esc[k++] = '\\';
            esc[k++] = *p;
        }
        if (space) { esc[k++] = '\\'; esc[k++] = '"'; }
        esc[k] = 0;
        const wchar_t *lw = path_leaf(folder);
        u8_from_w(leaf, sizeof leaf, lw && lw[0] ? lw : folder, -1);
    }
    /* the name in a YAML string in single quotes: '' for each '. A name has 100 bytes at most. */
    char title[180];
    size_t tn = 0, used = 0;
    for (const char *p = leaf; *p;) {
        size_t c = 1;
        while (((unsigned char)p[c] & 0xC0) == 0x80) c++;
        if (used + c > 80) break;
        if (*p == '\'') title[tn++] = '\'';
        memcpy(title + tn, p, c);
        tn += c;
        used += c;
        p += c;
    }
    title[tn] = 0;
    char text[ADDR_MAX * 8];
    snprintf(text, sizeof text,
             "# Made by the Clean screen. Each Sunday at 10:00 it moves the safe items of the level %s to the " W_BIN ".\r\n"
             "# It never moves a \"Review first\" item. Before its first run, Conqueror shows what it will do. Undo puts the items back.\r\n"
             "name: 'Clean %s every week'\r\n"
             "enabled: true\r\n"
             "on:\r\n"
             "  - schedule: \"weekly sun 10:00\"\r\n"
             "do:\r\n"
             "  - \":clean auto %s%s%s\"\r\n",
             level, title, level, esc[0] ? " " : "", esc);
    wchar_t *wt = w_dup_u8(text);
    if (!wt) return false;
    uint32_t e = ops_new_text(dir, name, wt);
    free(wt);
    if (e) { app_toast("Couldn't create the rules file (" W_ERROR " 0x%08X).", e); return false; }
    char u8[64];
    u8_from_w(u8, sizeof u8, name, -1);
    rules_mark_created(u8);
    reload();
    app_toast("Created the rule %s, which cleans every Sunday at 10:00. Enter :rules show to change it.", u8);
    return true;
}

/* ---- hotkeys ----------------------------------------------------------------------------------------------------- */

/* The hotkey thread calls this. It takes the lock for a short time only: the UI thread never waits for the hotkey
 * thread while it holds the lock. The items of a hotkey run can be the selection of the active tab (plan 2.4), and
 * only the UI thread can read it: hk_take starts the run. */
static void hk_fired(int id, void *ctx) {
    (void)ctx;
    bool found = false;
    plat_lock(&H.lock);
    for (int i = 0; i < H.n && !found; i++) {
        if (H.e[i].id != id) continue;
        found = true;
        if (H.npend < countof(H.pend)) H.pend[H.npend++] = H.e[i];   /* more are dropped, as a flood guard */
    }
    plat_unlock(&H.lock);
    if (found) app_wake();
}

/* Starts the runs of the hotkeys that fired. UI thread. The items: the `in` folder of the hotkey trigger (the rules
 * thread lists it), or else the selection of the active tab, with the conditions of the rule. */
static void hk_take(void) {
    HkEntry pend[countof(H.pend)];
    plat_lock(&H.lock);
    int np = H.npend;
    memcpy(pend, H.pend, sizeof pend[0] * (size_t)np);
    H.npend = 0;
    plat_unlock(&H.lock);
    for (int k = 0; k < np; k++) {
        const RuleSet *set = rules_acquire();
        bool found = false, listed = false;
        for (int i = 0; set && i < set->count && !found; i++) {
            const Rule *r = &set->rules[i];
            if (strcmp(r->file, pend[k].file) || strcmp(r->name, pend[k].name)) continue;
            found = true;
            for (int j = 0; j < r->ntrig; j++)
                if (r->trig[j].kind == RULE_TRIG_HOTKEY && r->trig[j].path) listed = true;
        }
        if (set) rules_release(set);
        if (!found) continue;
        char **sel = NULL;
        int n = listed ? 0 : selection_u8(active_tab(), &sel);
        bool ok = rules_fire(pend[k].file, pend[k].name, RULE_TRIG_HOTKEY, (const char *const *)sel, n);
        selection_free(sel, n);
        if (!ok && n) app_toast("The selected items don't match rule \"%s\".", pend[k].name);
    }
}

static void hk_remove_all(void) {
    if (!H.h) return;
    int ids[HK_MAX], n;
    plat_lock(&H.lock);
    n = H.n;
    for (int i = 0; i < n; i++) ids[i] = H.e[i].id;
    H.n = 0;
    plat_unlock(&H.lock);
    for (int i = 0; i < n; i++) plat_hotkey_remove(H.h, ids[i]);
}

static const char *hk_error_text(PlatErr e) {
    if (e == PLAT_ERR_HOTKEY_ALREADY_REGISTERED) return "Another app uses this hotkey.";
    if (e == PLAT_ERR_INVALID_PARAMETER) return W_OS " can't use this hotkey.";
    return W_OS " can't set this hotkey.";
}

static bool hk_in(const HkFail *list, int n, const char *file, const char *name) {
    for (int i = 0; i < n; i++)
        if (!strcmp(list[i].file, file) && !strcmp(list[i].name, name)) return true;
    return false;
}

/* Removes all hotkeys and makes them again for the rules that are on (reviewed, enabled and not paused). */
static void hk_sync(void) {
    static HkFail old[HK_MAX];
    H.dirty = false;
    hk_remove_all();
    int nold = H.nfail;
    memcpy(old, H.fail, sizeof(HkFail) * (size_t)nold);
    H.nfail = 0;
    const RuleSet *set = rules_acquire();
    char toast[300] = "";
    for (int i = 0; set && i < set->count; i++) {
        const Rule *r = &set->rules[i];
        bool has = false;
        for (int j = 0; j < r->ntrig; j++)
            if (r->trig[j].kind == RULE_TRIG_HOTKEY && r->trig[j].key) has = true;
        if (!has || rules_status(set, i, NULL, 0) != RULE_STATUS_ON) continue;
        for (int j = 0; j < r->ntrig; j++) {
            const RuleTrigger *t = &r->trig[j];
            if (t->kind != RULE_TRIG_HOTKEY || !t->key) continue;
            const char *why = NULL;
            if (!H.h) H.h = plat_hotkeys_start(hk_fired, NULL);
            if (!H.h) {
                why = W_OS " can't set hotkeys.";
            } else if (H.n >= HK_MAX) {
                why = "You can set up to 64 hotkeys.";
            } else {
                int id = H.next_id;
                H.next_id = id >= 0xBFFF ? 1 : id + 1;
                plat_lock(&H.lock);   /* the entry is there before the key can fire */
                HkEntry *e = &H.e[H.n++];
                e->id = id;
                snprintf(e->file, sizeof e->file, "%s", r->file);
                snprintf(e->name, sizeof e->name, "%s", r->name);
                plat_unlock(&H.lock);
                PlatErr err = plat_hotkey_add(H.h, id, t->mods, t->key);
                if (err) {
                    plat_lock(&H.lock);
                    for (int k = 0; k < H.n; k++)
                        if (H.e[k].id == id) { H.e[k] = H.e[--H.n]; break; }
                    plat_unlock(&H.lock);
                    why = hk_error_text(err);
                }
            }
            if (why && !hk_in(H.fail, H.nfail, r->file, r->name) && H.nfail < HK_MAX) {
                HkFail *f = &H.fail[H.nfail++];
                snprintf(f->file, sizeof f->file, "%s", r->file);
                snprintf(f->name, sizeof f->name, "%s", r->name);
                snprintf(f->text, sizeof f->text, "%s", why);
                if (!toast[0] && !hk_in(old, nold, r->file, r->name)) snprintf(toast, sizeof toast, "Rule \"%s\": %s", r->name, why);
            }
        }
    }
    if (set) rules_release(set);
    if (toast[0]) app_toast("%s", toast);
}

static const char *hk_fail_text(const char *file, const char *name) {
    for (int i = 0; i < H.nfail; i++)
        if (!strcmp(H.fail[i].file, file) && !strcmp(H.fail[i].name, name)) return H.fail[i].text;
    return NULL;
}

/* ---- the item menu ----------------------------------------------------------------------------------------------- */

/* Finds the rules that the item menu shows: rules that are on, with a `context` trigger, whose conditions match all
 * of the items. ui_context.c calls this when the menu opens (the files are read one time, not each frame). */
void ui_rules_context_prepare(const wchar_t *const *paths, int n) {
    ctx_free();
    if (!paths || n <= 0 || !R.started) return;
    const RuleSet *set = rules_acquire();
    if (!set) return;
    bool any = false;
    for (int i = 0; i < set->count && !any; i++) {
        bool ctx = false;
        for (int j = 0; j < set->rules[i].ntrig; j++)
            if (set->rules[i].trig[j].kind == RULE_TRIG_CONTEXT) ctx = true;
        any = ctx && rules_status(set, i, NULL, 0) == RULE_STATUS_ON;
    }
    if (!any) { rules_release(set); return; }
    X.paths = calloc((size_t)n, sizeof *X.paths);
    RuleItem *items = calloc((size_t)n, sizeof *items);
    if (!X.paths || !items) { free(items); rules_release(set); ctx_free(); return; }
    for (int k = 0; k < n; k++) {
        char *u8 = u8_dup_w(paths[k]);
        if (!u8) continue;
        X.paths[X.npaths++] = u8;
        RuleItem *it = &items[X.npaths - 1];
        it->path = u8;
        wchar_t api[ADDR_MAX + 8];
        PlatFileInfo fi;
        path_for_api(api, countof(api), paths[k]);
        if (plat_path_info(api, true, &fi)) {
            it->is_dir = (fi.attrs & PLAT_ATTR_DIRECTORY) != 0;
            it->size = fi.size;
            it->modified = fi.written;
            it->created = fi.created;
        }
    }
    uint64_t now = plat_time_now();
    for (int i = 0; i < set->count && X.n < CTX_MAX; i++) {
        const Rule *r = &set->rules[i];
        const char *label = NULL;
        for (int j = 0; j < r->ntrig && !label; j++)
            if (r->trig[j].kind == RULE_TRIG_CONTEXT) label = r->trig[j].label ? r->trig[j].label : r->name;
        if (!label || rules_status(set, i, NULL, 0) != RULE_STATUS_ON) continue;
        bool all = X.npaths > 0;
        for (int k = 0; k < X.npaths && all; k++) all = rules_match(r, &items[k], now);
        if (!all) continue;
        snprintf(X.rule[X.n].file, sizeof X.rule[0].file, "%s", r->file);
        snprintf(X.rule[X.n].name, sizeof X.rule[0].name, "%s", r->name);
        snprintf(X.rule[X.n].label, sizeof X.rule[0].label, "%s", label);
        X.n++;
    }
    free(items);
    rules_release(set);
}

int ui_rules_context_count(void) { return X.n; }
const char *ui_rules_context_label(int i) { return i >= 0 && i < X.n ? X.rule[i].label : ""; }

bool ui_rules_context_run(int i) {
    if (i < 0 || i >= X.n) return false;
    bool ok = rules_fire(X.rule[i].file, X.rule[i].name, RULE_TRIG_CONTEXT, (const char *const *)X.paths, X.npaths);
    if (!ok) app_toast("Couldn't run rule \"%s\".", X.rule[i].name);
    return ok;
}

/* ---- the Rules sheet --------------------------------------------------------------------------------------------- */

static BareColor tint(BareColor c, int a) { c.a = (uint8_t)a; return c; }

static void title_row(uint32_t glyph, const char *text, BareColor c) {
    bare_row(.gap = 10, .align = BARE_CENTER) {
        ui_icon(glyph, 18, c);
        bare_text(text, .font = app.font, .size = 17, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
    }
}

static void body(const char *text, BareColor c) {
    bare_text(text, .font = app.font, .size = L.font, .color = c, .shadow = L.text_shadow);
}

static void chip(const char *text, BareColor c) {
    bare_stack(.height = 22, .pad = { 0, 9, 0, 9 }, .align = BARE_CENTER, .radius = L.r_chip, .color = tint(c, 46),
               .border = 1, .border_color = tint(c, 130)) {
        bare_text(text, .font = app.font, .size = 11.5f, .weight = BARE_SEMIBOLD, .color = L.text, .nowrap = true);
    }
}

static const char *status_text(RuleStatus s) {
    switch (s) {
    case RULE_STATUS_ON: return "On";
    case RULE_STATUS_PAUSED: return "Paused";
    case RULE_STATUS_OFF: return "Off";
    case RULE_STATUS_NEEDS_REVIEW: return "Needs review";
    case RULE_STATUS_WAITS: return "Waiting for the network";
    }
    return "";
}

static BareColor status_color(RuleStatus s) {
    switch (s) {
    case RULE_STATUS_ON: return L.good;
    case RULE_STATUS_PAUSED: case RULE_STATUS_NEEDS_REVIEW: return L.warn;
    default: return L.faint;
    }
}

static void log_read(void) {
    if (!V.rows) V.rows = calloc(50, sizeof *V.rows);
    V.nrows = V.rows ? rules_log_read(V.rows, 50) : 0;
    V.log_gen = log_gen;
    if (V.shown_run) {   /* keep the run that is open, when it is still in the log */
        bool there = false;
        for (int i = 0; i < V.nrows; i++) there = there || V.rows[i].id == V.shown_run;
        if (!there) V.shown_run = 0;
    }
}

static void log_items_read(int64_t id) {
    if (!V.items) V.items = calloc(100, sizeof *V.items);
    V.nitems = V.items ? rules_log_items(id, V.items, 100) : 0;
}

/* Makes each byte of t (n bytes, a NUL after them) visible on the review sheet, so the sheet never hides a part of
 * the text that Lua or YAML reads. bare_text stops at a NUL byte: it becomes the mark <NUL>. bare_text shows a CR
 * as a space, but Lua and YAML start a new line at a CR without a LF: it becomes a LF. A CR LF or LF CR pair stays
 * (one line end, as Lua reads it). YAML also starts a new line at NEL (U+0085), LS (U+2028) and PS (U+2029): each
 * becomes a LF. Gives t, or a new buffer (and frees t). */
static char *review_visible(char *t, size_t n) {
    static const char mark[] = "<NUL>";
    char *v = malloc(n * (sizeof mark - 1) + 1);
    if (!v) {   /* no memory: one byte for each byte */
        for (size_t i = 0; i < n; i++) if (!t[i]) t[i] = '?'; else if (t[i] == '\r') t[i] = '\n';
        return t;
    }
    const unsigned char *u = (const unsigned char *)t;
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = u[i];
        if (!c) {
            memcpy(v + k, mark, sizeof mark - 1);
            k += sizeof mark - 1;
        } else if (c == '\n' || c == '\r') {
            v[k++] = (char)c;
            if (i + 1 < n && (u[i + 1] == '\n' || u[i + 1] == '\r') && u[i + 1] != c) v[k++] = (char)u[++i];
            else v[k - 1] = '\n';
        } else if (c == 0xC2 && i + 1 < n && u[i + 1] == 0x85) {
            v[k++] = '\n';
            i++;
        } else if (c == 0xE2 && i + 2 < n && u[i + 1] == 0x80 && (u[i + 2] == 0xA8 || u[i + 2] == 0xA9)) {
            v[k++] = '\n';
            i += 2;
        } else v[k++] = (char)c;
    }
    v[k] = 0;
    free(t);
    return v;
}

/* Opens the review sheet: it reads the text of the file in the rules folder. */
static bool review_open(const char *file) {
    RuleFileInfo fi;
    if (!rules_file_info(file, &fi) || !rules_folder()) return false;
    free(Rv.text);
    memset(&Rv, 0, sizeof Rv);
    Rv.text = calloc((size_t)RULES_MAX_FILE_BYTES + 2, 1);
    if (!Rv.text) return false;
    wchar_t w[300], full[ADDR_MAX], api[ADDR_MAX + 8];
    w_from_u8(w, countof(w), file, -1);
    if (!path_join(full, ADDR_MAX, rules_folder(), w)) return false;
    path_for_api(api, countof(api), full);
    PlatFile *f = plat_file_open(api, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    if (f) {
        uint64_t size = 0;
        plat_file_size(f, &size);
        uint32_t got = 0;
        /* the same bytes as rules_reload: at most RULES_MAX_FILE_BYTES + 1 (a longer file is an error) */
        plat_file_read(f, Rv.text, (uint32_t)(size > RULES_MAX_FILE_BYTES ? RULES_MAX_FILE_BYTES + 1 : size), &got);
        rules_bytes_hash(Rv.text, got, Rv.hash);
        Rv.text_cut = size > RULES_MAX_FILE_BYTES;
        Rv.text[got > RULES_MAX_FILE_BYTES ? RULES_MAX_FILE_BYTES : got] = 0;
        Rv.text = review_visible(Rv.text, got > RULES_MAX_FILE_BYTES ? RULES_MAX_FILE_BYTES : got);
        plat_file_close(f);
    } else {
        snprintf(Rv.text, 200, "Couldn't read this file.");
    }
    snprintf(Rv.file, sizeof Rv.file, "%s", file);
    Rv.source = fi.source;
    Rv.script = fi.script;
    Rv.open = true;
    app.menu = MENU_NONE;
    return true;
}

void ui_rules_show(bool log) {
    if (!ensure_started()) { app_toast("Rules aren't available."); return; }
    V.open = true;
    V.tab = log ? TAB_LOG : TAB_RULES;
    V.shown_run = 0;
    if (log) log_read();
    app.menu = MENU_NONE;
}

/* The toast "A new rule file needs review." has a Review button. */
void ui_rules_review_first(void) {
    RuleFileInfo files[64];
    int n = ensure_started() ? rules_files(files, countof(files)) : 0;
    for (int i = 0; i < n; i++)
        if (files[i].needs_review) { review_open(files[i].name); return; }
    ui_rules_show(false);
}

bool ui_rules_sheet_open(void) { return R.stage == ST_ASK || V.open || Rv.open; }

static void tab_button(int i, const char *name) {
    bool on = V.tab == i;
    bare_row(.id = BARE_IDI("rules_tab", (uint32_t)i), .height = 30, .pad = { 0, 14, 0, 14 }, .align = BARE_CENTER,
             .radius = L.r_chip, .color = on ? L.accent_soft : BARE_CLEAR, .border = 1,
             .border_color = on ? tint(L.accent, 120) : L.hairline, .hover = { .color = on ? L.accent_soft : L.hover },
             .a11y = { .role = BARE_ROLE_TAB, .label = name, .selected = on, .index = i + 1, .count = 2 },
             .focusable = true, .focus = { .border_color = L.accent }, .animate = L.fast) {
        BareState s = bare_this();
        if (s.clicked || (s.focused && bare_key_pressed(BARE_KEY_ENTER))) {
            if (V.tab != i) {
                V.tab = i;
                V.shown_run = 0;
                if (i == TAB_LOG) log_read();
            }
        }
        bare_text(name, .font = app.font, .size = 12.5f, .color = on ? L.text : L.muted, .nowrap = true,
                  .weight = on ? BARE_SEMIBOLD : BARE_REGULAR, .shadow = L.text_shadow);
    }
}

/* A rule in the Rules tab: its state, its buttons and its errors. */
static void rule_card(const RuleSet *set, int i) {
    const Rule *r = &set->rules[i];
    char msg[200] = "", trig[300] = "", label[400], sub[700];
    RuleStatus st = rules_status(set, i, msg, sizeof msg);
    bool all = rules_paused_all();
    if (r->ntrig) rules_describe(&r->trig[0], trig, sizeof trig);
    if (r->ntrig > 1) {
        size_t n = strlen(trig);
        snprintf(trig + n, sizeof trig - n, " (and %d more)", r->ntrig - 1);
    }
    snprintf(label, sizeof label, "Rule %s, %s", r->name, status_text(st));
    snprintf(sub, sizeof sub, "%s. File: %s", trig, r->file);
    const char *hk = hk_fail_text(r->file, r->name);
    char b_pause[200], b_run[200], b_review[200];
    snprintf(b_pause, sizeof b_pause, "%s rule %s", st == RULE_STATUS_PAUSED && !all ? "Resume" : "Pause", r->name);
    snprintf(b_run, sizeof b_run, "Run rule %s now", r->name);
    snprintf(b_review, sizeof b_review, "Review rule file %s", r->file);
    bare_column(.id = BARE_IDI("rules_card", (uint32_t)i), .width = BARE_GROW, .padding = 10, .gap = 4, .radius = L.r_card,
                .color = L.card, .border = 1, .border_color = L.card_border,
                .a11y = { .role = BARE_ROLE_GROUP, .label = label }) {
        bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
            chip(status_text(st), status_color(st));
            bare_column(.width = BARE_GROW, .gap = 1) {
                bare_text(r->name, .font = app.font, .size = L.font + 0.5f, .weight = BARE_SEMIBOLD, .color = L.text,
                          .shadow = L.text_shadow);
                bare_text(sub, .font = app.font, .size = 12, .color = L.muted, .shadow = L.text_shadow);
            }
            if (st == RULE_STATUS_NEEDS_REVIEW) {
                if (ui_button_named(BARE_IDI("rules_review", (uint32_t)i), 0, "Review", b_review, true, true).clicked)
                    review_open(r->file);
            }
            if (st == RULE_STATUS_ON || st == RULE_STATUS_PAUSED) {
                bool resume = st == RULE_STATUS_PAUSED && !all;
                if (ui_button_named(BARE_IDI("rules_pause", (uint32_t)i), 0, resume ? "Resume" : "Pause", b_pause, !all, false).clicked) {
                    rules_pause(r->file, r->name, !resume);
                    H.dirty = true;
                }
                if (ui_button_named(BARE_IDI("rules_runnow", (uint32_t)i), IC_PLAY, "Run now", b_run, true, false).clicked) {
                    if (run_now(r->file, r->name, active_tab())) V.close_after = true;
                }
            }
        }
        if (hk) bare_text(hk, .font = app.font, .size = 12, .color = L.danger, .shadow = L.text_shadow);
        RuleFileInfo fi;
        if (rules_file_info(r->file, &fi) && fi.stale)
            bare_text(STALE_TEXT, .font = app.font, .size = 12, .color = L.warn, .shadow = L.text_shadow);
        if (msg[0]) bare_text(msg, .font = app.font, .size = 12, .color = L.danger, .shadow = L.text_shadow);
        for (int k = 0; k < set->issue_count; k++) {
            const RuleIssue *is = &set->issues[k];
            if (strcmp(is->file, r->file) || strcmp(is->rule, r->name)) continue;
            char line[400];
            snprintf(line, sizeof line, "%s, line %d: %s", is->file, is->line, is->text);
            bare_text(line, .font = app.font, .size = 12, .color = is->warning ? L.muted : L.danger, .shadow = L.text_shadow);
        }
    }
}

/* Errors of a rule that did not load, grouped by file and rule name. */
static void issue_cards(const RuleSet *set) {
    for (int k = 0; k < set->issue_count; k++) {
        const RuleIssue *is = &set->issues[k];
        bool loaded = false;
        for (int i = 0; i < set->count && !loaded; i++)
            loaded = !strcmp(set->rules[i].file, is->file) && !strcmp(set->rules[i].name, is->rule);
        if (loaded) continue;
        bool first = true;   /* the first issue of this file and rule */
        for (int m = 0; m < k && first; m++)
            first = strcmp(set->issues[m].file, is->file) || strcmp(set->issues[m].rule, is->rule);
        if (!first) continue;
        char label[400];
        snprintf(label, sizeof label, "Rule %s in %s, has errors", is->rule[0] ? is->rule : "with no name", is->file);
        bare_column(.id = BARE_IDI("rules_bad", (uint32_t)k), .width = BARE_GROW, .padding = 10, .gap = 4, .radius = L.r_card,
                    .color = L.card, .border = 1, .border_color = tint(L.danger, 130),
                    .a11y = { .role = BARE_ROLE_GROUP, .label = label }) {
            bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
                chip("Has errors", L.danger);
                bare_text(is->rule[0] ? is->rule : is->file, .font = app.font, .size = L.font + 0.5f, .weight = BARE_SEMIBOLD,
                          .color = L.text, .shadow = L.text_shadow);
            }
            for (int m = k; m < set->issue_count; m++) {
                const RuleIssue *o = &set->issues[m];
                if (strcmp(o->file, is->file) || strcmp(o->rule, is->rule)) continue;
                char line[400];
                snprintf(line, sizeof line, "%s, line %d: %s", o->file, o->line, o->text);
                bare_text(line, .font = app.font, .size = 12, .color = o->warning ? L.muted : L.danger, .shadow = L.text_shadow);
            }
        }
    }
}

/* A script (.lua file) in the Scripts group: its state, the rules that use it, and Review when it needs review. */
static void script_card(const RuleSet *set, const RuleFileInfo *fi, int f) {
    const char *state = fi->needs_review ? "Needs review" : fi->stale ? "Can't read it" : "On";
    BareColor c = fi->needs_review ? L.warn : fi->stale ? L.danger : L.good;
    char used[400] = "", label[600], b[400];
    int n = 0, users = 0;
    for (int i = 0; set && i < set->count; i++) {
        const Rule *r = &set->rules[i];
        bool uses = false;
        for (int k = 0; k < r->nact && !uses; k++) uses = r->act[k].kind == RULE_ACT_SCRIPT && r->act[k].script && !strcmp(r->act[k].script, fi->name);
        if (!uses || n >= (int)sizeof used - 1) continue;
        n += snprintf(used + n, sizeof used - (size_t)n, "%s%s", users++ ? ", " : "Used by: ", r->name);
    }
    if (!users) snprintf(used, sizeof used, "No rule uses this script.");
    snprintf(label, sizeof label, "Script %s, %s. %s", fi->name, state, used);
    snprintf(b, sizeof b, "Review script %s", fi->name);
    bare_column(.id = BARE_IDI("rules_script", (uint32_t)f), .width = BARE_GROW, .padding = 10, .gap = 4, .radius = L.r_card,
                .color = L.card, .border = 1, .border_color = L.card_border,
                .a11y = { .role = BARE_ROLE_GROUP, .label = label }) {
        bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
            chip(state, c);
            bare_column(.width = BARE_GROW, .gap = 1) {
                bare_text(fi->name, .font = app.font, .size = L.font + 0.5f, .weight = BARE_SEMIBOLD, .color = L.text,
                          .shadow = L.text_shadow);
                bare_text(used, .font = app.font, .size = 12, .color = L.muted, .shadow = L.text_shadow);
            }
            if (fi->needs_review && ui_button_named(BARE_IDI("rules_script_review", (uint32_t)f), 0, "Review", b, true, true).clicked)
                review_open(fi->name);
        }
        if (fi->stale) bare_text(STALE_TEXT, .font = app.font, .size = 12, .color = L.warn, .shadow = L.text_shadow);
    }
}

static void rules_tab(void) {
    const RuleSet *set = rules_acquire();
    RuleFileInfo files[64];
    int nf = rules_files(files, countof(files)), nscripts = 0;
    for (int f = 0; f < nf; f++) nscripts += files[f].script;
    bare_column(.id = BARE_ID("rules_list"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .gap = 6,
                .a11y = { .role = BARE_ROLE_LIST, .label = "Rules" }) {
        if (rules_paused_all()) body("All rules are paused.", L.warn);
        for (int i = 0; set && i < set->count; i++) rule_card(set, i);
        if (set) issue_cards(set);
        for (int f = 0; f < nf; f++) {   /* a rules file that needs review and has no rule that loaded */
            if (!files[f].needs_review || files[f].script) continue;
            bool has = false;
            for (int i = 0; set && i < set->count && !has; i++) has = !strcmp(set->rules[i].file, files[f].name);
            if (has) continue;
            char label[400], b[400];
            snprintf(label, sizeof label, "Rule file %s, needs review", files[f].name);
            snprintf(b, sizeof b, "Review rule file %s", files[f].name);
            bare_row(.id = BARE_IDI("rules_file", (uint32_t)f), .width = BARE_GROW, .padding = 10, .gap = 10, .radius = L.r_card,
                     .align = BARE_CENTER, .color = L.card, .border = 1, .border_color = L.card_border,
                     .a11y = { .role = BARE_ROLE_GROUP, .label = label }) {
                chip("Needs review", L.warn);
                bare_text(files[f].name, .font = app.font, .size = L.font + 0.5f, .weight = BARE_SEMIBOLD, .color = L.text,
                          .shadow = L.text_shadow);
                bare_box(.width = BARE_GROW);
                if (ui_button_named(BARE_IDI("rules_file_review", (uint32_t)f), 0, "Review", b, true, true).clicked)
                    review_open(files[f].name);
            }
        }
        if (nscripts) {   /* the Scripts group, after the rules */
            bare_column(.id = BARE_ID("rules_scripts"), .width = BARE_GROW, .gap = 6, .pad = { 8, 0, 0, 0 },
                        .a11y = { .role = BARE_ROLE_GROUP, .label = "Scripts" }) {
                bare_text("Scripts", .font = app.font, .size = 13, .weight = BARE_SEMIBOLD, .color = L.muted,
                          .shadow = L.text_shadow);
                for (int f = 0; f < nf; f++)
                    if (files[f].script) script_card(set, &files[f], f);
            }
        }
        if ((!set || !set->count) && !(set && set->issue_count) && nf == 0)
            body("There are no rules. Enter :rules new to create one.", L.muted);
    }
    if (set) rules_release(set);
}

static void time_text(char *out, int cap, int64_t ms) {
    PlatDate d = { 0 };
    uint64_t ft = (uint64_t)ms * 10000ull + 116444736000000000ull;   /* ms since 1970 to a file time */
    plat_time_to_local(ft, &d);
    snprintf(out, (size_t)cap, "%04d-%02d-%02d %02d:%02d", d.year, d.month, d.day, d.hour, d.minute);
}

static void log_tab(void) {
    if (V.log_gen != log_gen) log_read();
    bare_column(.id = BARE_ID("rules_log"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .gap = 4,
                .a11y = { .role = BARE_ROLE_LIST, .label = "Run log" }) {
        if (!V.nrows) body("No rules have run yet.", L.muted);
        for (int i = 0; i < V.nrows; i++) {
            const RuleLogRow *row = &V.rows[i];
            char when[32], label[700];
            const char *what = row->message[0] ? row->message : row->outcome;
            time_text(when, sizeof when, row->started_at);
            snprintf(label, sizeof label, "%s, rule %s, %s: %s", when, row->name, row->trigger, what);
            bool open = V.shown_run == row->id;
            bare_column(.width = BARE_GROW, .gap = 2) {
                bare_row(.id = BARE_IDI("rules_logrow", (uint32_t)i), .width = BARE_GROW, .padding = 8, .gap = 10,
                         .align = BARE_CENTER, .radius = L.r_control, .color = open ? L.sel : L.card, .border = 1,
                         .border_color = L.card_border, .hover = { .color = open ? L.sel_hover : L.card_hover },
                         .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = label, .selected = open, .index = i + 1,
                                   .count = V.nrows },
                         .focusable = true, .focus = { .border_color = L.accent }, .animate = L.fast) {
                    BareState s = bare_this();
                    if (s.clicked || (s.focused && bare_key_pressed(BARE_KEY_ENTER))) {
                        V.shown_run = open ? 0 : row->id;
                        if (!open) log_items_read(row->id);
                    }
                    ui_icon(open ? IC_CHEVRON_D : IC_CHEVRON_R, 12, L.muted);
                    bare_text(when, .font = app.font, .size = 12, .color = L.muted, .nowrap = true);
                    bare_text(row->name, .font = app.font, .size = L.font, .weight = BARE_SEMIBOLD, .color = L.text,
                              .nowrap = true);
                    bare_text(row->trigger, .font = app.font, .size = 12, .color = L.muted, .nowrap = true);
                    bare_box(.width = BARE_GROW);
                    bare_text(what, .font = app.font, .size = 12.5f, .color = L.text, .nowrap = true);
                }
                if (open) {
                    bare_column(.width = BARE_GROW, .pad = { 2, 10, 6, 28 }, .gap = 2) {
                        if (!V.nitems) body("No items were saved for this run.", L.muted);
                        for (int k = 0; k < V.nitems; k++) {
                            const RuleLogItemRow *it = &V.items[k];
                            char line[2200];
                            snprintf(line, sizeof line, "%s: %s %s%s%s", it->outcome, it->action, it->src,
                                     it->dst[0] ? " to " : "", it->dst);
                            bare_text(line, .font = app.font, .size = 12, .color = L.muted, .nowrap = true, .ellipsis = true);
                        }
                    }
                }
            }
        }
    }
}

/* Esc for the sheets. Bare uses the first Esc to remove the focus from a button, and then bare_key_pressed does not
 * show it. A sheet must close at the first Esc (Esc means Don't run or Keep off), so this also looks at the key
 * state: a key that went down since the last frame. ui_rules_sheet calls it one time for each frame. */
static bool esc_now;
static void esc_update(void) {
    static bool prev;
    bool down = bare_key_down(BARE_KEY_ESCAPE);
    esc_now = bare_key_pressed(BARE_KEY_ESCAPE) || (down && !prev);
    prev = down;
}

static void rules_sheet(bool top) {
    if (top && esc_now) { V.open = false; return; }
    float w = app.win.x - 60 < 780 ? app.win.x - 60 : 780, h = app.win.y - 80 < 600 ? app.win.y - 80 : 600;
    char folder[ADDR_MAX * 3] = "";
    if (rules_folder()) u8_from_w(folder, sizeof folder, rules_folder(), -1);
    bool all = rules_paused_all();
    bare_stack(.id = BARE_ID("rules_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
               .a11y = { .role = BARE_ROLE_DIALOG, .label = "Rules" },
               .align = BARE_CENTER, .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110)) {
        bare_column(.id = BARE_ID("rules_sheet"), .width = w, .height = h, .padding = 22, .gap = 12,
                    .radius = L.liquid ? 26.0f : 8.0f, .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },
                    .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar, .border = 1, .border_color = L.edge,
                    .shadow = L.float_shadow, .animate = L.ui) {
            bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_CENTER) {
                title_row(IC_AUTOMATION, "Rules", L.accent);
                bare_box(.width = BARE_GROW);
                bare_row(.gap = 6, .a11y = { .role = BARE_ROLE_TAB_LIST, .label = "Rules sections" }) {
                    tab_button(TAB_RULES, "Rules");
                    tab_button(TAB_LOG, "Run log");
                }
            }
            bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
                if (V.tab == TAB_RULES) {
                    if (ui_button(BARE_ID("rules_pause_all"), 0, all ? "Resume all" : "Pause all", true, false).clicked) {
                        rules_pause_all(!all);
                        H.dirty = true;
                        app_toast(all ? "All rules can run again." : "All rules are paused.");
                    }
                    if (ui_button(BARE_ID("rules_folder"), IC_FOLDER, "Open folder", true, false).clicked) {
                        ui_rules_open_folder();
                        V.close_after = true;
                    }
                    if (ui_button(BARE_ID("rules_reload"), IC_REFRESH, "Reload", true, false).clicked) ui_rules_reload_now();
                } else if (ui_button(BARE_ID("rules_log_refresh"), IC_REFRESH, "Refresh", true, false).clicked) {
                    log_read();
                }
                bare_text(folder, .font = app.font, .size = 11.5f, .color = L.faint, .nowrap = true, .ellipsis = true);
            }
            if (V.tab == TAB_RULES) rules_tab();
            else log_tab();
            bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
                if (ui_button(BARE_ID("rules_close"), 0, "Close", true, true).clicked) V.open = false;
            }
        }
    }
    if (V.close_after) { V.open = false; V.close_after = false; }
}

/* ---- the review sheet -------------------------------------------------------------------------------------------- */

static const char *origin_text(RuleSource s) {
    switch (s) {
    case RULE_SRC_INTERNET: return "It came from the internet.";
    case RULE_SRC_DOWNLOAD: return "It came from a download.";
    case RULE_SRC_ARCHIVE: return "It came from an archive.";
    case RULE_SRC_PEER: return "It came from another computer.";
    default: return "Conqueror didn't make it.";
    }
}

static void review_sheet(void) {
    if (esc_now) Rv.answer = 2;   /* Esc: Keep off */
    const bool sc = Rv.script;   /* a .lua file: the sheet lists the rules that use it */
    const char *title = sc ? "Review this script" : "Review this rule file";
    char head[400];
    snprintf(head, sizeof head, "%s File: %s", origin_text(Rv.source), Rv.file);
    const RuleSet *set = rules_acquire();
    float w = app.win.x - 60 < 680 ? app.win.x - 60 : 680;
    bare_stack(.id = BARE_ID("rules_review_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
               .a11y = { .role = BARE_ROLE_DIALOG, .label = title },
               .align = BARE_CENTER, .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110)) {
        bare_column(.id = BARE_ID("rules_review_sheet"), .width = w, .padding = 22, .gap = 12, .radius = L.liquid ? 26.0f : 8.0f,
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar,
                    .border = 1, .border_color = L.edge, .shadow = L.float_shadow, .animate = L.ui) {
            title_row(IC_LOCK, title, L.warn);
            body(head, L.text);
            body(sc ? "The rules that use this script:" : "The rules in this file:", L.muted);
            bare_column(.id = BARE_ID("rules_review_rules"), .width = BARE_GROW, .height = 120, .scroll = BARE_SCROLL_Y,
                        .padding = 10, .gap = 6, .radius = L.liquid ? 12.0f : 4.0f, .color = L.field, .border = 1,
                        .border_color = L.hairline,
                        .a11y = { .role = BARE_ROLE_LIST, .label = sc ? "Rules that use this script" : "Rules in this file" }) {
                int shown = 0;
                for (int i = 0; set && i < set->count; i++) {
                    const Rule *r = &set->rules[i];
                    bool uses = false;
                    for (int k = 0; sc && k < r->nact && !uses; k++)
                        uses = r->act[k].kind == RULE_ACT_SCRIPT && r->act[k].script && !strcmp(r->act[k].script, Rv.file);
                    if (sc ? !uses : strcmp(r->file, Rv.file) != 0) continue;
                    shown++;
                    char trig[300] = "";
                    if (r->ntrig) rules_describe(&r->trig[0], trig, sizeof trig);
                    bare_column(.width = BARE_GROW, .gap = 1) {
                        bare_text(r->name, .font = app.font, .size = L.font, .weight = BARE_SEMIBOLD, .color = L.text);
                        bare_text(trig, .font = app.font, .size = 12, .color = L.muted);
                        for (int a = 0; a < r->nact; a++) {
                            char line[700];
                            if (r->act[a].kind == RULE_ACT_SCRIPT)
                                snprintf(line, sizeof line, "Then: run the script %s", r->act[a].script ? r->act[a].script : "");
                            else snprintf(line, sizeof line, "Then: %s", r->act[a].text ? r->act[a].text : "");
                            bare_text(line, .font = app.font, .size = 12, .color = L.text);
                        }
                    }
                }
                if (!shown && sc) body("No rule uses this script.", L.muted);
                else if (!shown) body("No rules loaded from this file. Check the errors in the Rules sheet.", L.muted);
            }
            if (sc) body(Rv.text_cut ? "The text of the script (the first 256 KB):" : "The text of the script:", L.muted);
            else body(Rv.text_cut ? "The text of the file (the first 256 KB):" : "The text of the file:", L.muted);
            /* Plain text in a scroll area, not a field: a field takes the first Esc to leave itself, and Esc must
             * always mean "Keep off". */
            bare_column(.id = BARE_ID("rules_review_text"), .width = BARE_GROW, .height = 190, .scroll = BARE_SCROLL_Y,
                        .padding = 10, .radius = 10, .color = L.field, .border = 1, .border_color = L.hairline,
                        .a11y = { .role = BARE_ROLE_GROUP, .label = sc ? "Text of the script" : "Text of the rule file" }) {
                bare_text(Rv.text, .font = BARE_MONO, .size = 12, .color = L.text);
            }
            bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
                if (ui_button_named(BARE_ID("rules_review_off"), 0, "Keep off", sc ? "Keep this script off" : "Keep this rule file off",
                                    true, false).clicked)
                    Rv.answer = 2;
                if (ui_button_named(BARE_ID("rules_review_on"), IC_CHECK, "Turn on", sc ? "Turn on this script" : "Turn on this rule file",
                                    true, true).clicked)
                    Rv.answer = 1;
            }
            if (sc) body("A script is a program. Turn it on only when you know what it does. If you choose Keep off, the rules "
                         "that use this script don't run.", L.muted);
            else body("If you choose Keep off, the rules of this file don't run.", L.muted);
        }
    }
    if (set) rules_release(set);
    if (Rv.answer == 1) {
        if (rules_review(Rv.file, Rv.hash, true)) {
            reload();
            app_toast(Rv.script ? "Turned on the script %s." : "Turned on the rules of %s.", Rv.file);
        } else {   /* the file changed after the sheet read it: show the new text, and keep the file in review */
            char file[260];
            snprintf(file, sizeof file, "%s", Rv.file);
            reload();
            if (review_open(file)) {
                app_toast("The file changed. Review it again.");
                bare_wake_in(0.0f);
                return;
            }
        }
    }
    if (Rv.answer) {
        free(Rv.text);
        memset(&Rv, 0, sizeof Rv);
        bare_wake_in(0.0f);
    }
}

/* ---- the dry run sheet ------------------------------------------------------------------------------------------- */

static void dry_sheet(void) {
    if (esc_now) { R.answer = 2; bare_wake_in(0.0f); return; }   /* Esc: Don't run */
    const char *title = R.plugin ? "Check what this plugin command does" : "Check what this rule does";
    char head[200], more[64];
    snprintf(head, sizeof head, "%s \"%s\" will:", what(), R.name);
    bare_stack(.id = BARE_ID("rules_dry_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
               .a11y = { .role = BARE_ROLE_DIALOG, .label = title },
               .align = BARE_CENTER, .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110)) {
        bare_column(.id = BARE_ID("rules_dry_sheet"), .width = 560, .padding = 22, .gap = 12, .radius = L.liquid ? 26.0f : 8.0f,
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar,
                    .border = 1, .border_color = L.edge, .shadow = L.float_shadow, .animate = L.ui) {
            title_row(IC_PLAY, title, L.accent);
            body(head, L.text);
            bare_column(.width = BARE_GROW, .padding = 10, .gap = 3, .radius = L.liquid ? 12.0f : 4.0f, .color = L.field,
                        .border = 1, .border_color = L.hairline,
                        .a11y = { .role = BARE_ROLE_LIST, .label = "What the rule will do" }) {
                for (int i = 0; i < R.nlines; i++)
                    bare_text(R.lines[i], .font = app.font, .size = 12.5f, .color = L.text, .nowrap = true, .ellipsis = true);
                if (R.more) {
                    snprintf(more, sizeof more, "and %d more", R.more);
                    bare_text(more, .font = app.font, .size = 12.5f, .color = L.muted, .nowrap = true);
                }
            }
            if (R.has_script) body("The script decides what to do when it runs. Its run can be different from this list.", L.muted);
            if (R.caution) body("Items with the same name in the destination will be replaced.", L.danger);
            bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
                bool no = ui_button_named(BARE_ID("rules_dry_no"), 0, "Don't run", "Don't run the rule", true, false).clicked;
                bool go = ui_button_named(BARE_ID("rules_dry_run"), IC_PLAY, "Run", "Run the rule", true, true).clicked;
                if (no) R.answer = 2;
                else if (go) R.answer = 1;
            }
            body(R.plugin ? "If you choose Don't run, nothing changes." : "If you choose Don't run, the rule is paused.", L.muted);
        }
    }
    if (R.answer) bare_wake_in(0.0f);
}

void ui_rules_sheet(void) {
    esc_update();
    if (R.stage == ST_ASK) {
        dry_sheet();
    } else if (Rv.open) {
        if (V.open) rules_sheet(false);   /* under the review sheet: it does not take Esc */
        review_sheet();
    } else if (V.open) {
        rules_sheet(true);
    }
}
