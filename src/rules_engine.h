/* rules_engine.h: the rules engine (PRODUCT_SPEC "Automation"; docs/plans/m11-rules-engine.md, sections 2.6 to
 * 2.10, and docs/plans/m11-lua-scripts.md, sections 2.2, 2.3 and 2.6).
 *
 * The engine holds the rules folder, the review state of each rules file, the pause state of each rule, the
 * rules thread (folder watches and the schedule timer), the queue of runs, the rate limit, the loop guard and the
 * run log in the database. It has no Bare. The UI thread takes runs from the queue (rules_next_run), runs their
 * actions through the command registry, and gives the result back (rules_run_done).
 *
 * Threads:
 * - rules_engine_start, rules_engine_stop, rules_reload, rules_mark_created, rules_script_read and the log queries:
 *   the UI thread.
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
/* For tests: a folder item that changes for this time and its settle time is dropped with a "missed" row. 0 gives
 * the default (10 minutes). */
void rules_engine_set_give_up_ms(uint32_t ms);
/* For tests: the time of rules_arrived before and after the call. 0 gives the default (60 seconds). */
void rules_engine_set_arrival_ms(uint32_t ms);

/* ---- the rules files ------------------------------------------------------------------------------------------- */

/* Reads each *.yaml, *.yml and *.lua file of the rules folder, finds its review state, parses the rules files, and
 * gives the new rule set to the rules thread. A .lua file is a script: it gets a review state and a row, but it is
 * not parsed. UI thread.
 *
 * A file that is in the folder listing but that Conqueror can't read now (a lock or a sharing violation) is
 * "stale": the engine keeps the bytes that it read last time, with the same review state, and parses them again.
 * The engine removes a file and its row only when the folder listing does not have the file. When the listing of
 * the folder fails, nothing changes.
 *
 * Returns the number of rules, or -1 when the listing failed or a file is stale (reload again later). */
int  rules_reload(void);
/* Marks a file that Conqueror made (:rules new) as made here and reviewed. Call it after the file is written and
 * before rules_reload. */
bool rules_mark_created(const char *file);
/* Copies a rules file (.yaml, .yml) or a script (.lua) into the rules folder with a free name. It never replaces a
 * file. The copy needs review (source: download, archive or peer). The name of the copy goes in name_out (can be
 * NULL). */
bool rules_import(const wchar_t *path, RuleSource source, char *name_out, int cap);
/* Turns a file that needs review on, or keeps it off. hash is rules_bytes_hash of the text that the review sheet
 * showed. With on, the file is reviewed only when hash is the hash of its bytes at the last reload; else the
 * function returns false and the file stays in review (it changed after the sheet read it). */
bool rules_review(const char *file, const char *hash, bool on);
/* The SHA-256 of bytes, as 64 hex digits: the hash that rules_review compares. */
void rules_bytes_hash(const void *data, size_t n, char out[65]);
/* Tells the engine that files come into the rules folder from somewhere else (for example, an extraction from an
 * archive). Call rules_arrival_end one time for each call when the files are in the folder (also when the job
 * failed). Between the two calls, each reload gives this source to each rules file or script that is new, or whose
 * bytes changed since the last reload, and the file needs review. rules_arrival_end asks for one more reload (a
 * RULE_NOTICE_FOLDER_CHANGED notice and a wake), which marks the last files. RULE_SRC_LOCAL and RULE_SRC_CREATED
 * do nothing. Any thread. */
void rules_arrival_begin(RuleSource source);
void rules_arrival_end(void);
/* As rules_arrival_begin and rules_arrival_end, for a time: for a drop out of an archive, whose target can write
 * the files after the drag ends. It asks for a reload now. Each reload in the 60 seconds after the call marks new
 * and changed files, and a file whose bytes changed at a reload in the 60 seconds before the call is marked too.
 * RULE_SRC_LOCAL and RULE_SRC_CREATED do nothing. Any thread. */
void rules_arrived(RuleSource source);
/* True when path (UTF-16, a full path) is the rules folder or is inside it. */
bool rules_in_folder(const wchar_t *path);
/* Reads the script `name` (a .lua file of the rules folder) for a run. It gives the bytes (malloc, with a NUL after
 * them; free them) only when the script is reviewed and the SHA-256 of the bytes is the hash of the last reload.
 * Else it gives NULL and, when the file changed or can't be read, a RULE_NOTICE_FOLDER_CHANGED notice (reload).
 * Run the script from these bytes, so a change after this check does not run. UI thread. */
char *rules_script_read(const char *name, size_t *len);

typedef struct RuleFileInfo {
    char name[260];
    RuleSource source;
    bool needs_review;
    bool is_new;                    /* no row in rule_files before this reload */
    int zone;                       /* the ZoneId, -1 when there is no Zone.Identifier stream */
    bool script;                    /* a .lua file */
    bool stale;                     /* Conqueror can't read the file now: it uses the bytes that it read last */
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
    RULE_STATUS_WAITS,              /* only triggers that do not fire yet (transfer, peer) */
} RuleStatus;
/* The state of rule i of a set from rules_acquire. msg (can be NULL) gets a problem of the engine for this rule
 * ("Conqueror can watch 60 folders at most."), or "". A rule with a script action that needs review is
 * RULE_STATUS_NEEDS_REVIEW. A rule with a script that is not in the rules folder is RULE_STATUS_OFF with the
 * message "The script sort.lua is not in the rules folder.". */
RuleStatus rules_status(const RuleSet *set, int i, char *msg, int cap);
/* The version of rule i of a set from rules_acquire. For a rule with no script action it is Rule.hash. For a rule
 * with script actions it is the SHA-256 of Rule.hash followed by the bytes hash (64 hex digits) of each script, in
 * the order of the actions, at the reload that made the set. An edit of a script gives a new version. */
void rules_version(const RuleSet *set, int i, uint8_t out[32]);
/* True when a run of this rule shows the dry run first: the rule changes files and the user did not accept this
 * version of it. */
bool rules_needs_dry_run(const RuleSet *set, int i);

bool rules_pause(const char *file, const char *name, bool paused);
void rules_pause_all(bool paused);
bool rules_paused_all(void);
/* Saves `version` (rules_version of the run that the dry run showed) as accepted: the user chose Run in the dry
 * run. It saves the version only when it is the version of the rule in the rule set now. Else (the rule or a script
 * changed while the dry run sheet was open) it saves nothing and returns false. */
bool rules_accept(const char *file, const char *name, const uint8_t version[32]);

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
/* Joins runs that wait in the queue into `run` (a run from rules_next_run that waits for the dry run answer). It
 * takes each queued run of the same file, name and version, with the same peer and link, whose trigger is folder,
 * schedule, download or transfer. Hotkey, context, peer and manual runs stay in the queue. It adds their paths to
 * run->paths with no duplicates (case is not important), up to max_items in all. The items that do not fit go in
 * *missed (can be NULL), with one "missed" row in the run log. A rule with a script action does not join (its dry
 * run would run the script again). Returns the number of items that it added. Any thread. */
int  rules_join_queued(RuleRun *run, int max_items, int *missed);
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

/* Adds a path that a rule run makes to the loop guard (any thread). A folder run that waits in the queue loses this
 * item too. */
void rules_loop_guard_add(const char *path);
/* As rules_loop_guard_add, for a path that an undo of a run makes again. It does not change the runs in the queue,
 * so a second rule still gets the event of an item that this run moved. */
void rules_loop_guard_undo(const char *path);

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
/* rules_set_tag_reader is in rules.h. */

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
