/* clean.h: the model of the Clean screen (docs/plans/m16-clean-screen.md) and the runs of ravager.exe.
 *
 * The model (CleanModel) reads the JSON lines of ravager.exe (version 1, `..\Ravager\DESIGN.md` section 7) and keeps
 * the candidates, the rows of the list, the marks and the results of a clean. The model functions use no process,
 * no thread and no lock: the caller holds a lock around each call that uses one CleanModel. Paths are UTF-8.
 *
 * The run object (CleanRun, at the end of this file) owns one CleanModel, one lock, one worker thread and the
 * process of Ravager. It has no Bare code. Its Windows calls go through plat_*. */
#ifndef CONQUEROR_CLEAN_H
#define CONQUEROR_CLEAN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <wchar.h>

#include "json.h"

#define CLEAN_MAX_LINE (1024 * 1024)   /* a longer line is skipped */

typedef enum CleanGroup { CLEAN_SAFE = 0, CLEAN_REVIEW = 1 } CleanGroup;
#define CLEAN_GROUPS 2

typedef enum CleanOutcome { CLEAN_NONE = 0, CLEAN_CLEANED, CLEAN_WOULD_CLEAN, CLEAN_KEPT } CleanOutcome;

typedef enum CleanMark { CLEAN_MARK_NONE = 0, CLEAN_MARK_SOME, CLEAN_MARK_ALL } CleanMark;

/* The clean levels (Ravager field `level`). A level holds the items of the levels before it: Surface (caches that apps
 * make again), Mid-level (also package caches, old installers and crash dumps), Deep (also build output and the
 * dependencies of projects), Extreme (also virtual environments, AI models, old and left items), All (all items). */
typedef enum CleanLevel {
    CLEAN_LEVEL_SURFACE = 0, CLEAN_LEVEL_MID, CLEAN_LEVEL_DEEP, CLEAN_LEVEL_EXTREME, CLEAN_LEVEL_ALL
} CleanLevel;
#define CLEAN_LEVELS 5
#define CLEAN_LEVEL_FIRST CLEAN_LEVEL_SURFACE   /* the level of the screen until the user chooses one */
typedef enum CleanSort { CLEAN_SORT_SIZE = 0, CLEAN_SORT_NAME, CLEAN_SORT_AGE, CLEAN_SORT_APP } CleanSort;
#define CLEAN_SORTS 4
typedef enum CleanBy { CLEAN_BY_CATEGORY = 0, CLEAN_BY_APP, CLEAN_BY_DRIVE, CLEAN_BY_PROJECT, CLEAN_BY_LEVEL } CleanBy;
#define CLEAN_BYS 5
/* What the list shows. The model keeps it through clean_reset (a new scan). An item that the view hides is not in the
 * rows and the totals, and the clean lists never have it: what the user sees is what moves. */
typedef struct CleanView {
    CleanLevel level;          /* the items of this level and the levels before it */
    CleanSort sort;            /* the order in a heading */
    CleanBy by;                /* the headings in a group */
    char filter[128];          /* a part of the name, folder, app, rule or reason (no case); empty: all */
    bool mark_review;          /* the first marks also take the review items (the screen). false: only the safe items (a rule) */
    /* The filters. 0 or an empty text: all. An item with no known time never passes an age filter. */
    uint64_t min_size;         /* only the items of this size or more */
    int min_days;              /* only the items not used for this number of days or more, counted from `now` */
    int64_t now;               /* seconds since 1970 (UTC), for min_days */
    char only[32];             /* one category code */
} CleanView;

/* One candidate of a scan. The strings belong to the model. */
typedef struct CleanItem {
    char id[40];
    char *path;                /* UTF-8, never has the \\?\ prefix */
    bool is_dir;               /* kind "dir"; else "file" */
    uint64_t size, files, shared;
    CleanGroup group;
    char *category;            /* a code of the wording note; "unknown" when the line has none */
    char *app, *rule, *text, *project;
    char **reasons;
    int n_reasons;
    char **blocked_by;         /* names of the processes that use the item; an item with a name has no mark */
    int n_blocked;
    double score_want;
    CleanLevel level;          /* the field `level`, else clean_level_default */
    int64_t last_used;         /* the field `last_used` in seconds since 1970 (UTC), 0 when not known */
    bool hidden;               /* the view hides it (set by clean_recount) */
    char *raw;                 /* the line, byte for byte, with no line end; clean_write_list writes it */
    bool marked;
    int cat;                   /* the index in CleanModel.cats (set by clean_recount) */
    CleanOutcome outcome;      /* the last result of a clean run for this item: CLEAN_NONE, WOULD_CLEAN or KEPT */
    char why[48];              /* the code of a kept item */
    char *why_error;           /* the detail of a kept item (the `error` field), or NULL */
} CleanItem;

/* A category inside a group. The entries stay for the life of the model (the open state stays too). */
typedef struct CleanCat {
    char *code;
    CleanGroup group;
    bool open;
    int count, n_markable, n_marked;
    uint64_t size, marked_size;
} CleanCat;

typedef struct CleanGroupInfo {
    bool open;                 /* Safe starts open, Review starts closed */
    int count, n_markable, n_marked;
    uint64_t size, marked_size;
} CleanGroupInfo;

typedef enum CleanRowKind { CLEAN_ROW_GROUP, CLEAN_ROW_CATEGORY, CLEAN_ROW_ITEM } CleanRowKind;

/* One row of the virtual list. `group` is always set. `cat` is an index in CleanModel.cats (category and item
 * rows). `item` is an index in CleanModel.items (item rows). The rows are valid until the next change of the list:
 * clean_feed, the remove functions and clean_apply build them again. */
typedef struct CleanRow {
    CleanRowKind kind;
    int group, cat, item;
} CleanRow;

/* A result of a clean run (outcome CLEANED, WOULD_CLEAN or KEPT). */
typedef struct CleanResult {
    CleanOutcome outcome;
    char *id, *path;           /* the original path */
    char *bin_path;            /* a cleaned item: its path in the Recycle Bin, or NULL */
    char *why, *error, *app;   /* a kept item: the code, the detail and the first name of blocked_by (else NULL) */
    bool is_dir;
    CleanGroup group;
    uint64_t size;
    int folded;                /* the number of parts that the fold renamed (0 when none) */
    bool deleted;              /* it went for good (or would go, in a dry run): --delete-safe */
    uint64_t left;             /* the bytes that stayed, because programs have the files open */
} CleanResult;

typedef struct CleanExclude { char *path, *time; } CleanExclude;   /* a line `exclude` */

typedef struct CleanPart { int n; char *path, *result, *why, *error; } CleanPart;   /* a line `part` */

typedef struct CleanModel {
    /* the stream */
    char *line;
    size_t line_len, line_cap;
    bool skipping;             /* inside a line that is too long */
    bool first_line;           /* the BOM check is for the first line only */
    int bad_lines;             /* lines that are not valid JSON or have no type, or a candidate with no id or path */
    int long_lines;            /* lines over CLEAN_MAX_LINE */

    /* hello */
    bool hello;
    bool wrong_version;        /* the tool is not "ravager" or v is not 1; the lines after it are ignored */
    char tool_version[32], rules_version[32];

    /* an `error` line of this stream (any process). other_stream: the stream is not a clean or a dry run, so an
     * `error` line does not set run_stopped. clean_begin_stream sets these three. */
    bool other_stream;
    bool error_line;
    char error_why[48];

    /* a scan */
    uint64_t dirs, files_seen, bytes_seen;   /* the last `progress` line */
    char *progress_path;
    int skipped, unread;       /* `skipped` lines; and those with the why `denied` or `error` */
    bool scan_done;
    int done_candidates, done_skipped;
    uint64_t done_bytes_safe, done_bytes_review, done_bytes_blocked, done_elapsed_ms;

    /* the list */
    CleanItem **items;
    int n_items, cap_items;
    CleanCat *cats;
    int n_cats, cap_cats;
    CleanGroupInfo groups[CLEAN_GROUPS];
    CleanRow *rows;
    int n_rows, cap_rows;
    int n_marked;              /* totals of the marked items */
    uint64_t marked_size;

    /* a clean run (also a dry run) */
    CleanResult *results;
    int n_results, cap_results;
    /* The work of the run, for the time left. The time of an item depends on its number of files. */
    uint64_t work_total, work_done, work_deleted;   /* work_deleted: the files of the items that went for good */
    bool clean_done;           /* the `done` line of a clean arrived */
    bool dry_run, stopped;     /* of that done line */
    int done_cleaned, done_would_clean, done_kept;
    uint64_t done_bytes_cleaned, done_bytes_would_clean, done_bytes_kept;
    bool run_stopped;          /* an `error` line arrived */
    char *stop_path, *stop_why, *stop_error;

    /* feedback and the exclusion list */
    CleanExclude *excludes;
    int n_excludes, cap_excludes;
    char feedback_decision[24];
    char *feedback_path;

    /* an unfold run */
    CleanPart *parts;
    int n_parts, cap_parts;
    bool unfold_done;
    int unfold_parts, unfold_restored, unfold_kept, unfold_in_place;
    bool unfold_removed;
    /* the view (it stays through clean_reset) */
    CleanView view;
} CleanModel;

void clean_init(CleanModel *m);
void clean_free(CleanModel *m);             /* frees all and leaves the model as clean_init does */
void clean_reset(CleanModel *m);            /* the same as clean_free: use it before a new scan */

/* Stream. clean_feed takes a chunk. A part of a line stays for the next chunk. `\n` and `\r\n` end a line. A line
 * over CLEAN_MAX_LINE is skipped. clean_finish reads a last line that has no line end. Both build the rows again
 * when the list changed. */
void clean_feed(CleanModel *m, const char *bytes, size_t n);
void clean_finish(CleanModel *m);

/* Starts the stream of a new process: removes the part of a line, the "too long" state, the BOM check, the `hello`
 * state, the wrong version, the `error` line state and the unfold sums and parts. The list and the results stay.
 * other: the process is not a clean or a dry run (an `error` line then does not set run_stopped). */
void clean_begin_stream(CleanModel *m, bool other);

/* Starts a clean run (a dry run or the real run) on the same list: calls clean_begin_stream(m, false), and clears the
 * results, the outcomes, the "run stopped" state and the `done` sums of the last run. The items and the marks stay. */
void clean_begin_run(CleanModel *m);

/* Clears the list of excluded paths (before `feedback list`). */
void clean_excludes_clear(CleanModel *m);

/* Rows. clean_rows_build sorts and builds the array again: the group `safe` then `review`; in a group the
 * categories by total size (largest first); in a category the items by size (largest first), then by path. A closed
 * heading hides its rows. It also calls clean_recount. */
void clean_rows_build(CleanModel *m);
void clean_group_open(CleanModel *m, CleanGroup g, bool open);    /* builds the rows again */
void clean_cat_open(CleanModel *m, int cat, bool open);           /* builds the rows again */

/* Marks. A blocked item (blocked_by has a name) never gets a mark. These functions call clean_recount. */
void clean_mark_item(CleanModel *m, int item, bool on);
void clean_mark_cat(CleanModel *m, int cat, bool on);
void clean_mark_group(CleanModel *m, CleanGroup g, bool on);
CleanMark clean_cat_state(const CleanModel *m, int cat);
CleanMark clean_group_state(const CleanModel *m, CleanGroup g);
void clean_unmark_kept(CleanModel *m);                            /* removes the mark of each kept item */
void clean_recount(CleanModel *m);       /* the totals of the items, the categories and the groups */

/* Lists. The callback gets bytes and returns false to stop (an error). clean_write_list writes the raw line of each
 * marked item (in the order of the scan), each with one `\n`. The memory form gives a malloc buffer (free it);
 * the FILE form uses fwrite. */
typedef bool (*CleanWriteFn)(const char *data, size_t n, void *user);
bool clean_write_list(const CleanModel *m, CleanWriteFn fn, void *user);
bool clean_write_list_file(const CleanModel *m, FILE *f);
char *clean_write_list_mem(const CleanModel *m, size_t *len);
bool clean_marked_has_review(const CleanModel *m);   /* a marked item is in the group `review` (add --review) */
/* The list of the real clean: only the items that still have a mark, that no program blocks and that the last dry run
 * gave as `would_clean` (the user saw them in the confirmation sheet). The same form as clean_write_list.
 * clean_confirmed_count gives their number, and has_review (can be NULL) tells if one is in the group `review`. */
bool clean_write_confirmed(const CleanModel *m, CleanWriteFn fn, void *user);
int clean_confirmed_count(const CleanModel *m, bool *has_review);
/* The same for a clean with administrator rights: also the marked items that the dry run kept with `needs_admin`.
 * clean_admin_count gives the number of these items only, and their bytes (can be NULL). */
bool clean_write_confirmed_admin(const CleanModel *m, CleanWriteFn fn, void *user);
int clean_admin_count(const CleanModel *m, uint64_t *bytes, bool *has_review);

/* A `clean` line: cleaned (the item leaves the list), would_clean and kept (the item keeps its row). An `error`
 * line sets run_stopped. A `done` line of a clean gives the sums and `stopped`. clean_feed calls this for each
 * line, so a caller needs it only for a line that it parsed itself. Returns false when the line has no `result`. */
bool clean_apply(CleanModel *m, const JsonNode *line);
int clean_result_stats(const CleanModel *m, CleanOutcome o, uint64_t *bytes, int *folded_items);

/* Removal. clean_remove_path removes the item with this path (Keep, Always keep); it ignores the case of ASCII
 * letters and the difference of `/` and `\`. clean_remove_missing removes each item for which exists() gives false.
 * They return the number of removed items and build the rows again. */
int clean_remove_path(CleanModel *m, const char *path);
int clean_remove_missing(CleanModel *m, bool (*exists)(const char *path, void *user), void *user);

int clean_find_id(const CleanModel *m, const char *id);       /* the index of an item, or -1 */
int clean_find_path(const CleanModel *m, const char *path);   /* the same, by path */

/* Texts of docs/notes/m16-cleaner-wording.md. clean_why_text writes the text of a code of a kept item, with {app}
 * replaced (an empty name gives a text with no name). An unknown code gives "It could not be cleaned ({code}).".
 * clean_item_why adds the detail of the item after the text. clean_category_text returns the name of a category
 * code, or the code itself when it is not known. */
void clean_why_text(const char *code, const char *blocked_by_first, char *buf, size_t cap);
void clean_item_why(const CleanItem *it, char *buf, size_t cap);
const char *clean_category_text(const char *code);

/* ---- levels and the view ---- */
CleanLevel clean_level_default(const char *category, const char *rule);   /* when a line has no `level` */
bool clean_level_parse(const char *word, CleanLevel *out);   /* surface, mid, deep, extreme, all (no case) */
const char *clean_level_word(CleanLevel l);   /* "surface" ... "all" */
const char *clean_level_text(CleanLevel l);   /* "Surface" ... "All" (the wording note) */
const char *clean_level_help(CleanLevel l);   /* one sentence for the level */
int64_t clean_time_parse(const char *iso);    /* "2026-11-21T07:54:16Z" to seconds since 1970, 0 when bad */
/* The view setters build the rows again. clean_set_level gives each item that the level now shows its first mark (an
 * item that no program uses; a review item only with view.mark_review), and it removes the mark of each item that the
 * level now hides. The items that the level showed before keep their marks. */
void clean_set_level(CleanModel *m, CleanLevel level);
/* The first marks again for each item that the view shows. Returns the number of items whose mark changed. */
int clean_mark_level(CleanModel *m);
void clean_set_filter(CleanModel *m, const char *text);
void clean_set_limits(CleanModel *m, uint64_t min_size, int min_days, int64_t now, const char *category);
/* The category codes of the items of the level, each one time, in the order of clean_category_text. At most cap. */
int clean_categories(const CleanModel *m, const char *codes[], int cap);

/* A report of the items that the view shows (also the items of a closed heading), in the order of the list. CSV: UTF-8
 * with a byte order mark, and a cell that a spreadsheet can read as a formula gets a ' before it. scope: the folder of the
 * scan, NULL for the PC. A malloc buffer, NULL when out of memory. */
typedef enum CleanReport { CLEAN_CSV = 0, CLEAN_JSON } CleanReport;
char *clean_report(const CleanModel *m, CleanReport kind, const char *scope, int64_t now, size_t *len);
void clean_set_sort(CleanModel *m, CleanSort sort);
void clean_set_by(CleanModel *m, CleanBy by);
/* The name of a heading row: the category text, the app, the drive, the project folder or the level text. */
const char *clean_cat_label(const CleanModel *m, int cat);
/* For each level, the count and the bytes of the items that the level shows (the filter is not used). */
void clean_level_totals(const CleanModel *m, int count[CLEAN_LEVELS], uint64_t bytes[CLEAN_LEVELS]);
/* Marks of the visible items. Each returns the number of items whose mark changed, and calls clean_recount. */
int clean_mark_visible(CleanModel *m, bool on);
int clean_mark_invert(CleanModel *m);
int clean_mark_older(CleanModel *m, int days, int64_t now);   /* marks the items not used for `days` days or more */
int clean_mark_app(CleanModel *m, const char *app, bool on);  /* the field app (or rule when app is empty) */
int clean_mark_group_safe(CleanModel *m);     /* the first marks again: safe items that no program uses */
/* The bytes of the marked visible items on each drive ("C:" or a mounted volume, or "" for network folders). Returns the number of
 * drives (at most cap). */
#define CLEAN_DRIVE 96
int clean_drive_totals(const CleanModel *m, char drive[][CLEAN_DRIVE], uint64_t *bytes, int cap);
/* Marks the visible items of one project folder (the field project). Returns the number of changed marks. */
int clean_mark_project(CleanModel *m, const char *project, bool on);

/* ---- the history of the cleans (a text in state.db: one line for each clean, the newest first) ---- */
typedef struct CleanHist {
    int64_t when;              /* seconds since 1970 (UTC) */
    int items;
    int deleted;               /* of the items: deleted permanently (0 also in a record of an older version) */
    uint64_t bytes;
    char kind[8];              /* "clean" (the screen), "rule" or "undo" */
    char scope[512];           /* the folder of the scan, "" for the PC */
} CleanHist;
#define CLEAN_HIST_MAX 100
/* A new text with e as its first line and at most max_lines lines (malloc; NULL when out of memory). */
char *clean_history_add(const char *old, const CleanHist *e, int max_lines);
/* "Moved 3 items (2 GB) to the Recycle Bin", "Deleted 3 items permanently (2 GB)", or both numbers. No period at the end. */
void clean_done_text(int64_t items, int64_t deleted, const char *size, char *out, size_t cap);
int clean_history_parse(const char *text, CleanHist *out, int cap);   /* the lines that parse, the newest first */

/* ---- the runs of ravager.exe ------------------------------------------------------------------------------------
 *
 * One CleanRun does one run at a time on one worker thread. A run is one process (scan, dry run, clean) or a queue of
 * processes (feedback, list and unfold jobs, one process for each job, in order). The command lines are in section 3
 * of docs/plans/m16-clean-screen.md.
 *
 * LOCK RULES.
 * 1. clean_run_lock gives the CleanModel and holds the lock. Call clean_run_unlock soon: the worker waits for the lock
 *    to give the next chunk of standard output to the model. Do not call a clean_run_* function (other than
 *    clean_run_unlock) while you hold the lock: the start functions take the lock themselves.
 * 2. With the lock, the UI thread can read the model and change the marks, the open state of headings and remove
 *    items (clean_mark_*, clean_*_open, clean_unmark_kept, clean_remove_*). It must not call clean_reset,
 *    clean_begin_run, clean_begin_stream, clean_feed or clean_finish: the run does that.
 * 3. Pointers into the model (items, rows, results, strings) are valid only while you hold the lock.
 * 4. Only one thread (the UI thread) calls the functions of one CleanRun. The worker calls `wake` (from the worker
 *    thread) after each change. The wake function must be thread-safe and must not take the lock.
 *
 * STOP. A scan, a dry run and a list only read: a stop kills the process. A clean gets a pipe as its standard input
 * (`--stdin-cancel`): a stop closes the pipe, and the worker reads on until Ravager ends (it completes the item in
 * work and keeps the others). A clean process is never killed. A stop of a queue lets the process in work end, and
 * starts no next job. Feedback and unfold processes are never killed. */

typedef enum CleanRunKind {
    CLEAN_IDLE = 0, CLEAN_RUN_SCAN, CLEAN_RUN_DRY, CLEAN_RUN_CLEAN, CLEAN_RUN_FEEDBACK, CLEAN_RUN_LIST, CLEAN_RUN_UNFOLD
} CleanRunKind;

typedef enum CleanRunResult {
    CLEAN_RES_NONE = 0,        /* no run ended yet */
    CLEAN_RES_OK,              /* the run is complete (a clean with kept items or an `error` line is OK too: see the model) */
    CLEAN_RES_FAILED,          /* the process did not start, had no `hello` line, no `done` line, or a bad exit code */
    CLEAN_RES_NOT_FOUND,       /* ravager.exe was not found */
    CLEAN_RES_WRONG_VERSION,   /* the `hello` line is not of ravager version 1 */
    CLEAN_RES_STOPPED,         /* the user stopped the run */
} CleanRunResult;

/* One job of a queue. decision: for CLEAN_RUN_FEEDBACK, "keep", "clean", "keep-always" or "forget". path: an absolute
 * path (UTF-8) for feedback and unfold; NULL for a list. */
typedef struct CleanJob {
    CleanRunKind kind;         /* CLEAN_RUN_FEEDBACK, CLEAN_RUN_LIST or CLEAN_RUN_UNFOLD */
    const char *decision;
    const char *path;
} CleanJob;

#define CLEAN_ERR_CAP 2048     /* the last bytes of standard error */

typedef struct CleanPoll {
    CleanRunKind state;        /* the run in work, CLEAN_IDLE when none */
    bool stopping;             /* a stop was asked for the run in work */
    long rev;                  /* counts each change of the model or of this state */
    long ended;                /* counts each end of a run (the UI compares it with its last value) */
    CleanRunKind last;         /* the kind of the last run that ended */
    CleanRunResult result;     /* its result */
    int exit_code;             /* the exit code of its last process (-1: none) */
    int jobs_done, jobs_total; /* a queue: the jobs that ended, and all jobs */
    bool dry_ready;            /* the last dry run is complete: clean_run_clean can start (a queue does not change it) */
    char error[CLEAN_ERR_CAP]; /* FAILED: the text for "The cleaner program stopped: {text}" */
} CleanPoll;

typedef struct CleanRun CleanRun;

/* A new run object. wake (can be NULL) is called from the worker after each change. NULL when memory is out. */
CleanRun *clean_run_new(void (*wake)(void));
/* Ends the run object with the quit rules: a scan, a dry run or a list is killed. A clean gets its pipe closed. Then
 * the worker waits at most 5 seconds for the process. A process that is still there (a clean, a feedback, an unfold)
 * is released, not killed: Ravager completes the item in work and ends by itself. Frees all. */
void clean_run_free(CleanRun *r);
/* The program to use, in place of fs_find_tool(CONQUEROR_RAVAGER, ravager.exe). NULL: the search again (tests). */
void clean_run_set_exe(CleanRun *r, const wchar_t *exe);

/* The start functions return false when a run works now (nothing changes), and when the run cannot start: then the
 * result of the poll tells why (NOT_FOUND, or FAILED with a text), and `ended` counts one more end.
 * scan, dry and clean also return false (nothing changes) while the end of a clean is not taken (see below): they
 * clear the results of the model.
 * clean_run_scan: `scan [folder] --json`. The model is reset first. folder: an absolute path (UTF-8) or NULL.
 * clean_run_dry: `clean --from <file> --dry-run --json [--review]` with the marked items. False when none is marked.
 * clean_run_clean: `clean --from <file> --json --stdin-cancel [--review]` with the items of clean_write_confirmed.
 *   False when the last run was not a complete dry run on this list, or when no item is confirmed.
 * clean_run_queue: the jobs in order (copied). A list job clears the excluded paths of the model first. */
bool clean_run_scan(CleanRun *r, const char *folder);
bool clean_run_dry(CleanRun *r);
bool clean_run_clean(CleanRun *r);
/* True when the detail of Ravager (an HRESULT, for example) helps next to the text of a why code. */
bool clean_why_detail(const char *code);
/* For the next dry run and the clean after it: the safe items that apps make again go for good (--delete-safe), so
 * they need no space in the Recycle Bin. A clean with administrator rights does not use it. Windows only. */
enum { CLEAN_DELETE_NONE, CLEAN_DELETE_SAFE, CLEAN_DELETE_MADE };   /* MADE: also the items of "Review first" (--delete-made) */
void clean_run_set_delete(CleanRun *r, int what);
/* For the next runs: the user removed this app, so its folders are leftovers at once (`--removed <app>`). NULL: none. Not for a clean with
 * administrator rights, which then keeps them. False: no memory, or a run works. */
/* The name of an app that `ravager --removed` takes: 3 letters or digits or more, and never an option. */
bool clean_removed_ok(const char *app);
bool clean_run_set_removed(CleanRun *r, const char *app);
/* How much of the dry run or the clean is done, 0 to 1. Call it with the lock held. */
double clean_progress(const CleanModel *m);
/* The apps that keep items from a clean: the names of blocked_by of the items that the view shows, each one time.
 * Returns their number (at most cap), with the items and their bytes. Call it with the lock held. */
#define CLEAN_APP_CAP 80
int clean_blocking_apps(const CleanModel *m, char (*names)[CLEAN_APP_CAP], int cap, int *items, uint64_t *bytes);
bool clean_run_queue(CleanRun *r, const CleanJob *jobs, int n);
/* The clean with administrator rights: ConquerorAdmin.exe (one prompt of Windows) starts ravager.exe. The list has the
 * items of clean_run_clean and the items that the dry run kept with the code `needs_admin`. When the user says no at the
 * prompt, nothing moves and the result is STOPPED. owner: the window of the prompt, or NULL. */
bool clean_run_clean_admin(CleanRun *r, void *owner);
/* The helper to use, in place of ConquerorAdmin.exe next to Conqueror. plain: start it with no prompt (tests). */
void clean_run_set_admin(CleanRun *r, const wchar_t *exe, bool plain);
bool clean_run_list(CleanRun *r);                     /* a queue of one list job */

void clean_run_stop(CleanRun *r);                     /* see STOP above; returns at once */
bool clean_run_busy(CleanRun *r);

/* The end of a clean. The worker sets a flag when a clean ends (also a clean that could not start), before `ended`
 * counts and before the run is idle. The flag stays until the UI calls clean_run_clean_handled, whatever runs end
 * after it (a feedback, a list, an unfold). While it is set, scan, dry and clean do not start, so the results of the
 * clean stay in the model. clean_run_take_clean_end gives its result and error text (true when the flag is set);
 * read the results in the model, then call clean_run_clean_handled. */
bool clean_run_clean_ended(CleanRun *r);
bool clean_run_take_clean_end(CleanRun *r, CleanRunResult *result, char *error, size_t cap);
void clean_run_clean_handled(CleanRun *r);
void clean_run_poll(CleanRun *r, CleanPoll *out);
/* The unfold jobs of the last queue that left parts in ".ravager-long" (a `kept` part, an error or a failed process).
 * Returns their number and copies the path of the first one to first (UTF-8, can be NULL). */
int clean_run_unfold_problems(CleanRun *r, char *first, size_t cap);

CleanModel *clean_run_lock(CleanRun *r);
void clean_run_unlock(CleanRun *r);

/* The folder of RAVAGER_DATA_DIR for the child: <portable data folder>\ravager in portable mode, else
 * <CONQUEROR_STATE_DIR>\ravager when that variable is set. *wanted (can be NULL) tells if one of the two cases
 * applies. True when the folder path is in out. When it is wanted and the path cannot be made, the result is false
 * and a run fails with a text: it never falls back to the data folder of Ravager. When it is not wanted, Ravager
 * uses its own folder, so the command line and Conqueror share the decisions. */
bool clean_data_dir(wchar_t *out, int cap, bool *wanted);

#endif
