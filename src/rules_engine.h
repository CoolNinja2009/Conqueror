/* rules_engine.h: the rules engine (PRODUCT_SPEC "Automation"; docs/plans/m11-rules-engine.md, sections 2.6 to
 * 2.10).
 *
 * The engine holds the rules folder, the review state of each rules file, the pause state of each rule, the
 * rules thread (folder watches and the schedule timer), the queue of runs, the rate limit, the loop guard and the
 * run log in the database. It has no Bare. The UI thread takes runs from the queue (rules_next_run), runs their
 * actions through the command registry, and gives the result back (rules_run_done).
 *
 * Threads:
 * - rules_engine_start, rules_engine_stop, rules_reload, rules_mark_created and the log queries: the UI thread.
 *   rules_reload parses the files, and the command parser uses static buffers.
 * - The rules thread: the folder watches, settle, the schedules, and the listing of `in` folders.
 * - The hooks, rules_fire, the pause and review functions, rules_next_run and rules_run_done: any thread.
 * Each push to the queue calls the wake function of rules_engine_start.
 *
 * The rules folder is <state folder>\rules (the folder of db_file()), or the folder in CONQUEROR_RULES_DIR.
 * Database writes go through db_post. Stop the engine before db_close. */
#ifndef CONQUEROR_RULES_ENGINE_H
#define CONQUEROR_RULES_ENGINE_H

#include "rules.h"

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

#define RULES_MAX_WATCHES 60        /* folder watches (plat_wait_any takes 64 objects) */
#define RULES_QUEUE_MAX 100         /* runs in the queue; more are "missed" */
#define RULES_RUN_MAX_ITEMS 1000    /* items in one run; more are "missed" */
#define RULES_DRY_RUN_ITEMS 200     /* a run with more items than this shows the dry run each time */
#define RULES_RATE_RUNS 30          /* a rule that runs more than this ... */
#define RULES_RATE_WINDOW_MS 60000  /* ... in this time is paused */
#define RULES_LOOP_GUARD_MS 10000   /* a folder event for a path that a run made in this time is dropped */
#define RULES_LOG_RUNS 1000         /* the run log keeps the newest runs */
#define RULES_LOG_ITEMS 200         /* and the first items of each run */

/* Where a rules file came from (rule_files.source). */
typedef enum RuleSource {
    RULE_SRC_LOCAL,                 /* the user put it in the folder */
    RULE_SRC_CREATED,               /* :rules new made it */
    RULE_SRC_INTERNET,              /* it has a Zone.Identifier stream with ZoneId 3 or more */
    RULE_SRC_DOWNLOAD,              /* rules_import from a download */
    RULE_SRC_ARCHIVE,               /* rules_import from an archive */
    RULE_SRC_PEER,                  /* rules_import from a paired computer */
} RuleSource;
const char *rules_source_name(RuleSource s);   /* "local", "created", ... */

/* The trigger of a run: a RuleTriggerKind, or RULE_RUN_MANUAL (:run). */
enum { RULE_RUN_MANUAL = RULE_TRIG_PEER + 1 };
const char *rules_trigger_name(int trigger);   /* "folder", ..., "manual" */

typedef enum RuleOutcome {
    RULE_OUT_DONE, RULE_OUT_PARTIAL, RULE_OUT_FAILED, RULE_OUT_DECLINED, RULE_OUT_PAUSED, RULE_OUT_MISSED,
    RULE_OUT_NOTHING,
} RuleOutcome;
const char *rules_outcome_name(RuleOutcome o); /* the rule_runs.outcome text */

typedef enum RuleItemOutcome { RULE_ITEM_DONE, RULE_ITEM_SKIPPED, RULE_ITEM_FAILED } RuleItemOutcome;

/* ---- start and stop -------------------------------------------------------------------------------------------- */

/* Makes the rules folder when it does not exist, reads the state tables (db_call), and starts the rules thread.
 * wake (can be NULL) is called from any thread when a run is in the queue or a notice comes. Call it after
 * db_open. Does not read the rules files: call rules_reload. */
bool rules_engine_start(void (*wake)(void *ctx), void *ctx);
/* Stops the rules thread, empties the queue and frees the rule set. Call it before db_close. */
void rules_engine_stop(void);
bool rules_engine_running(void);
/* The rules folder (valid after rules_engine_start). */
const wchar_t *rules_folder(void);

/* The clock of the engine, as a file time. Tests give a clock of their own; NULL gives plat_time_now. The clock
 * gives the schedule times and the time of each run. Settle, the rate limit and the loop guard use real time. */
typedef uint64_t (*RulesClock)(void);
void rules_engine_set_clock(RulesClock now);
/* Wakes the rules thread, so it reads the clock again. */
void rules_engine_poke(void);
/* For tests: waits until the rules thread uses the last rule set and review state. False after ms. */
bool rules_engine_wait_ready(uint32_t ms);
/* For tests: the id of the rules thread (the last one that started). */
uint32_t rules_engine_thread_id(void);

/* ---- the rules files ------------------------------------------------------------------------------------------- */

/* Reads each *.yaml and *.yml file of the rules folder, finds its review state, parses it, and gives the new rule
 * set to the rules thread. UI thread. Returns the number of rules. */
int  rules_reload(void);
/* Marks a file that Conqueror made (:rules new) as made here and reviewed. Call it after the file is written and
 * before rules_reload. */
bool rules_mark_created(const char *file);
/* Copies a rules file into the rules folder with a free name. It never replaces a file. The copy needs review
 * (source: download, archive or peer). The name of the copy goes in name_out (can be NULL). */
bool rules_import(const wchar_t *path, RuleSource source, char *name_out, int cap);
/* Turns a file that needs review on, or keeps it off. hash is rules_bytes_hash of the text that the review sheet
 * showed. With on, the file is reviewed only when hash is the hash of its bytes at the last reload; else the
 * function returns false and the file stays in review (it changed after the sheet read it). */
bool rules_review(const char *file, const char *hash, bool on);
/* The SHA-256 of bytes, as 64 hex digits: the hash that rules_review compares. */
void rules_bytes_hash(const void *data, size_t n, char out[65]);

typedef struct RuleFileInfo {
    char name[260];
    RuleSource source;
    bool needs_review;
    bool is_new;                    /* no row in rule_files before this reload */
    int zone;                       /* the ZoneId, -1 when there is no Zone.Identifier stream */
} RuleFileInfo;
/* The files of the last reload. Returns the count (up to cap). */
int  rules_files(RuleFileInfo *out, int cap);
bool rules_file_info(const char *file, RuleFileInfo *out);

/* ---- the rule set and the state of each rule ------------------------------------------------------------------- */

/* The rule set now, with a reference. Release it with rules_release. NULL before the first reload. */
const RuleSet *rules_acquire(void);
void rules_release(const RuleSet *set);

typedef enum RuleStatus {
    RULE_STATUS_ON,
    RULE_STATUS_PAUSED,
    RULE_STATUS_OFF,                /* enabled: false */
    RULE_STATUS_NEEDS_REVIEW,
    RULE_STATUS_WAITS,              /* only triggers that do not fire yet (download, transfer, peer) */
} RuleStatus;
/* The state of rule i of a set from rules_acquire. msg (can be NULL) gets a problem of the engine for this rule
 * ("Conqueror can watch 60 folders at most."), or "". */
RuleStatus rules_status(const RuleSet *set, int i, char *msg, int cap);
/* True when a run of this rule shows the dry run first: the rule changes files and the user did not accept this
 * version of it. */
bool rules_needs_dry_run(const RuleSet *set, int i);

bool rules_pause(const char *file, const char *name, bool paused);
void rules_pause_all(bool paused);
bool rules_paused_all(void);
/* Saves the hash of the rule now as accepted (the user chose Run in the dry run). */
bool rules_accept(const char *file, const char *name);

/* ---- runs ------------------------------------------------------------------------------------------------------ */

typedef struct RuleRun {
    uint64_t seq;                   /* a number for this run, from 1 */
    const RuleSet *set;             /* a reference, released by rules_run_done */
    const Rule *rule;               /* in `set` */
    int rule_index;
    int trigger;                    /* RuleTriggerKind or RULE_RUN_MANUAL */
    char **paths;                   /* the items: full paths, UTF-8 */
    int npaths;
    char *peer, *url;               /* or NULL */
    uint64_t time;                  /* the time of the event (the engine clock) */
    bool needs_dry_run;             /* the rule changes files and was not accepted, or the run has more than
                                     * RULES_DRY_RUN_ITEMS items */
} RuleRun;

/* Takes the next run from the queue. Runs of rules that were paused, turned off or marked for review after the
 * event are dropped here. False when the queue is empty. */
bool rules_next_run(RuleRun *out);
/* The number of runs in the queue. */
int  rules_queue_count(void);

/* An item of the run log. dst is the path that the run made, for the loop guard. */
typedef struct RuleLogItem {
    const char *action;             /* "move", "copy", ... */
    const char *src, *dst;          /* or NULL */
    RuleItemOutcome outcome;
    uint32_t error;                 /* PlatErr, 0 */
} RuleLogItem;
/* Writes the run log (db_post), adds each dst to the loop guard, releases the set and frees the run. */
void rules_run_done(RuleRun *run, RuleOutcome outcome, int done, int failed, const char *message,
                    const RuleLogItem *items, int nitems);
/* Drops the run without a log row. */
void rules_run_free(RuleRun *run);

/* Adds a path that a rule run makes to the loop guard (any thread). */
void rules_loop_guard_add(const char *path);

/* Starts a run of a rule now: trigger RULE_TRIG_HOTKEY, RULE_TRIG_CONTEXT or RULE_RUN_MANUAL. With paths, the
 * run has these items (the ones that match the conditions). With no paths and an `in` folder on a schedule or
 * hotkey trigger, the rules thread lists the folder. A manual run does not look at the pause state. */
bool rules_fire(const char *file, const char *name, int trigger, const char *const *paths, int n);

/* ---- notices for the UI ---------------------------------------------------------------------------------------- */

typedef enum RuleNoticeKind {
    RULE_NOTICE_FOLDER_CHANGED,     /* a file of the rules folder changed: reload in 500 ms */
    RULE_NOTICE_NEEDS_REVIEW,       /* a new file needs review (file) */
    RULE_NOTICE_RATE_PAUSED,        /* a rule ran too often and is paused (file, name) */
} RuleNoticeKind;
typedef struct RuleNotice {
    RuleNoticeKind kind;
    char file[260];
    char name[128];
} RuleNotice;
bool rules_take_notice(RuleNotice *out);

/* ---- hooks for later milestones (any thread) ------------------------------------------------------------------- */

void rules_on_download_finished(const wchar_t *path, const char *url);            /* milestone 12 */
void rules_on_transfer_received(const wchar_t *const *paths, int n, const char *peer);   /* milestone 9 */
void rules_on_peer_online(const char *peer);                                      /* milestone 9 */
/* rules_set_tag_reader and rules_set_script_runner are in rules.h. */

/* ---- the run log (UI thread, db_call) -------------------------------------------------------------------------- */

typedef struct RuleLogRow {
    int64_t id;
    char file[260], name[128];
    char trigger[16], outcome[16];
    int items, done, failed;
    char message[256];
    int64_t started_at, finished_at;   /* ms since 1970, UTC; finished_at 0: not known */
} RuleLogRow;
/* The newest runs first. Returns the count. */
int rules_log_read(RuleLogRow *out, int cap);

typedef struct RuleLogItemRow {
    char action[32];
    char src[1024], dst[1024];
    char outcome[12];
    uint32_t error;
} RuleLogItemRow;
int rules_log_items(int64_t run_id, RuleLogItemRow *out, int cap);

#endif
