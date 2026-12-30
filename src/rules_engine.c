/* rules_engine.c: the rules engine. See rules_engine.h, docs/plans/m11-rules-engine.md, sections 2.6 to 2.10, and
 * docs/plans/m11-lua-scripts.md, sections 2.2, 2.3 and 2.6 (scripts, versions, stale files, give-up and join).
 *
 * Locks: S.lock keeps the shared state (the rule set, the file and rule state tables, the queue, the requests, the
 * notices and the loop guard). Do not call the wake function, db_call or a file function while S.lock is held.
 * db_post is safe under S.lock (it takes only the lock of the writer), but the code posts after the unlock where
 * it can. The rules thread keeps its own state (watches, pending items, schedules) in a Thread structure that no
 * other thread reads. */
#include "rules_engine.h"

#include "db.h"
#include "util.h"

#include "plat/plat.h"
#include "plat/plat_paths.h"
#include "plat/plat_watch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PATH_CAP 1100
#define MAX_FILES 200
#define MAX_PENDING 4096
#define MAX_NOTICES 16
#define MAX_RECENT (2 * RULES_RUN_MAX_ITEMS + 512)   /* the undo and the result of each item of a full run */
#define RETRY_MS 30000u
#define GIVE_UP_MS (10u * 60u * 1000u)   /* a file that does not settle in 10 minutes is dropped */
#define ARRIVED_WINDOW_MS 60000u         /* rules_arrived: the changes of the reloads in this time before and after it */
#define LIST_LIMIT 100000                /* items to look at when a run lists an `in` folder */

/* ---- names ----------------------------------------------------------------------------------------------------- */

static const char *const source_names[] = { "local", "created", "internet", "download", "archive", "peer" };
static const char *const trigger_names[] = { "folder", "schedule", "hotkey", "context", "download", "transfer",
                                             "peer", "manual" };
static const char *const outcome_names[] = { "done", "partial", "failed", "declined", "paused", "missed", "nothing" };
static const char *const item_outcome_names[] = { "done", "skipped", "failed" };

const char *rules_source_name(RuleSource s) { return (unsigned)s < 6 ? source_names[s] : "local"; }
const char *rules_trigger_name(int t) { return (unsigned)t <= RULE_RUN_MANUAL ? trigger_names[t] : "manual"; }
const char *rules_outcome_name(RuleOutcome o) { return (unsigned)o < 7 ? outcome_names[o] : "failed"; }

static RuleSource source_of(const char *s) {
    for (int i = 0; s && i < 6; i++) if (!strcmp(s, source_names[i])) return (RuleSource)i;
    return RULE_SRC_LOCAL;
}

/* ---- state ----------------------------------------------------------------------------------------------------- */

typedef struct FileState {
    char name[260];
    RuleSource source;
    bool has_row;                   /* rule_files has a row */
    char reviewed[65];              /* reviewed_hash, "" for NULL */
    char bytes_hash[65];            /* SHA-256 of the bytes at the last reload */
    int zone;
    bool present;                   /* in the folder at the last reload */
    bool is_new;
    bool needs_review;
    bool notified;                  /* a NEEDS_REVIEW notice was given for this state */
    bool script;                    /* a .lua file */
    bool stale;                     /* in the listing, but the last read failed: `text` is the last bytes read */
    char *text;                     /* the bytes of the last read that worked (malloc), or NULL */
    size_t len;
    uint64_t changed_tick;          /* the tick of the reload that saw new bytes of a known file, or 0 */
} FileState;

typedef struct RuleState {
    char *file, *name;
    bool paused;
    char accepted[65];              /* "" for NULL */
    uint64_t ring[RULES_RATE_RUNS]; /* the ticks of the last runs */
    int nring, ring_pos;
    char msg[128];                  /* a problem of the engine for this rule */
} RuleState;

/* The immutable rule set with a reference count. `rs` is first, so a RuleSet pointer is an EngSet pointer. */
typedef struct EngSet {
    RuleSet rs;
    PlatAtomic refs;
    int *state;                     /* per rule: the index in S.states */
    uint8_t (*ver)[32];             /* per rule: rules_version (NULL: Rule.hash) */
} EngSet;

typedef struct RunNode { struct RunNode *next; RuleRun run; } RunNode;

typedef struct Request { struct Request *next; char *file, *name; int trigger; } Request;

typedef struct Recent {
    wchar_t *path;
    uint32_t hash;                  /* path_hash */
    bool made;                      /* a run made it: also its events that wait in the queue are dropped */
    uint64_t tick;
} Recent;

static struct {
    bool running;
    void (*wake)(void *ctx);
    void *wake_ctx;
    wchar_t folder[PATH_CAP];

    PlatLock lock;
    EngSet *set;
    uint64_t version, applied;      /* the version of the set and review state; the one the thread uses */
    FileState *files;
    int nfiles, files_cap;
    RuleState *states;
    int nstates, states_cap;
    RunNode *qhead, *qtail;
    int qcount;
    uint64_t seq;
    Request *reqs;
    RuleNotice notices[MAX_NOTICES];
    int nnotices;
    bool folder_notice;
    Recent recent[MAX_RECENT];
    int nrecent;
    bool arrived;                   /* the next reload marks new and changed files (arrival_end, rules_arrived) */
    RuleSource arrived_src;
    uint64_t arrived_tick;          /* rules_arrived: when; 0 after rules_arrival_end */
    int arriving;                   /* rules_arrival_begin calls without their rules_arrival_end */
    uint64_t arrived_until;         /* rules_arrived: each reload before this tick marks new and changed files */

    PlatThread *thread;
    PlatEvent *wake_ev;
    PlatAtomic quit;
    uint32_t thread_id;
} S = { .lock = PLAT_LOCK_INIT };

static volatile RulesClock clock_fn;
static volatile uint32_t give_up_ms;

void rules_engine_set_give_up_ms(uint32_t ms) { give_up_ms = ms; }
static uint64_t give_up(void) { uint32_t g = give_up_ms; return g ? g : GIVE_UP_MS; }

static volatile uint32_t arrival_ms;
void rules_engine_set_arrival_ms(uint32_t ms) { arrival_ms = ms; }
static uint64_t arrival_window(void) { uint32_t a = arrival_ms; return a ? a : ARRIVED_WINDOW_MS; }

void rules_engine_set_clock(RulesClock now) { clock_fn = now; }
static uint64_t clock_now(void) { RulesClock f = clock_fn; return f ? f() : plat_time_now(); }
static int64_t unix_ms(uint64_t ft) {
    return ft > PLAT_FILETIME_UNIX_EPOCH ? (int64_t)((ft - PLAT_FILETIME_UNIX_EPOCH) / PLAT_FILETIME_PER_MS) : 0;
}

static char *sdup(const char *s) { return s ? _strdup(s) : NULL; }

static void call_wake(void) { if (S.wake) S.wake(S.wake_ctx); }

void rules_engine_poke(void) {
    plat_lock(&S.lock);
    if (S.wake_ev) plat_event_set(S.wake_ev);
    plat_unlock(&S.lock);
}

bool rules_engine_running(void) { return S.running; }
uint32_t rules_engine_thread_id(void) { return S.thread_id; }

bool rules_engine_wait_ready(uint32_t ms) {
    uint64_t end = plat_ticks_ms() + ms;
    for (;;) {
        plat_lock(&S.lock);
        bool ready = !S.running || S.applied == S.version;
        plat_unlock(&S.lock);
        if (ready) return true;
        if (plat_ticks_ms() >= end) return false;
        plat_sleep(5);
    }
}
const wchar_t *rules_folder(void) { return S.folder; }

/* ---- sets ------------------------------------------------------------------------------------------------------ */

static void set_ref(EngSet *es) { if (es) plat_atomic_inc(&es->refs); }
static void set_unref(EngSet *es) {
    if (!es || plat_atomic_dec(&es->refs) != 0) return;
    rules_free(&es->rs);
    free(es->state);
    free(es->ver);
    free(es);
}

const RuleSet *rules_acquire(void) {
    plat_lock(&S.lock);
    EngSet *es = S.set;
    set_ref(es);
    plat_unlock(&S.lock);
    return es ? &es->rs : NULL;
}
void rules_release(const RuleSet *set) { set_unref((EngSet *)set); }

/* S.lock held. */
static FileState *file_find(const char *name) {
    for (int i = 0; name && i < S.nfiles; i++) if (!_stricmp(S.files[i].name, name)) return &S.files[i];
    return NULL;
}
static FileState *file_add(const char *name) {
    FileState *f = file_find(name);
    if (f) return f;
    if (S.nfiles == S.files_cap) {
        int cap = S.files_cap ? S.files_cap * 2 : 16;
        FileState *n = realloc(S.files, sizeof *n * (size_t)cap);
        if (!n) return NULL;
        S.files = n;
        S.files_cap = cap;
    }
    f = &S.files[S.nfiles++];
    memset(f, 0, sizeof *f);
    snprintf(f->name, sizeof f->name, "%s", name);
    f->zone = -1;
    return f;
}

static RuleState *state_find(const char *file, const char *name) {
    for (int i = 0; i < S.nstates; i++)
        if (!_stricmp(S.states[i].file, file) && !strcmp(S.states[i].name, name)) return &S.states[i];
    return NULL;
}
static int state_add(const char *file, const char *name) {
    RuleState *s = state_find(file, name);
    if (s) return (int)(s - S.states);
    if (S.nstates == S.states_cap) {
        int cap = S.states_cap ? S.states_cap * 2 : 32;
        RuleState *n = realloc(S.states, sizeof *n * (size_t)cap);
        if (!n) return -1;
        S.states = n;
        S.states_cap = cap;
    }
    s = &S.states[S.nstates];
    memset(s, 0, sizeof *s);
    s->file = sdup(file);
    s->name = sdup(name);
    if (!s->file || !s->name) { free(s->file); free(s->name); return -1; }
    return S.nstates++;
}

static RuleState *state_of(const EngSet *es, int i) {
    int k = es->state ? es->state[i] : -1;
    return k >= 0 && k < S.nstates ? &S.states[k] : NULL;
}

static bool all_paused(void) { return db_get_bool("rules.paused", false); }

/* The state of the scripts of a rule. */
typedef enum ScriptsState { SCRIPTS_OK, SCRIPTS_REVIEW, SCRIPTS_MISSING, SCRIPTS_UNREAD } ScriptsState;

/* S.lock held. The worst state of the scripts of rule r. *which gets the name of that script (or NULL). */
static ScriptsState scripts_state(const Rule *r, const char **which) {
    ScriptsState worst = SCRIPTS_OK;
    if (which) *which = NULL;
    for (int a = 0; a < r->nact; a++) {
        if (r->act[a].kind != RULE_ACT_SCRIPT || !r->act[a].script) continue;
        const FileState *f = file_find(r->act[a].script);
        ScriptsState s = SCRIPTS_OK;
        if (!f || !f->script || !f->present) s = SCRIPTS_MISSING;
        else if (!f->bytes_hash[0]) s = SCRIPTS_UNREAD;
        else if (f->needs_review) s = SCRIPTS_REVIEW;
        /* The order of importance: missing, then unread, then review. */
        static const int rank[] = { 0, 1, 3, 2 };
        if (rank[s] > rank[worst]) {
            worst = s;
            if (which) *which = r->act[a].script;
        }
    }
    return worst;
}

static bool has_script(const Rule *r) {
    for (int a = 0; a < r->nact; a++) if (r->act[a].kind == RULE_ACT_SCRIPT) return true;
    return false;
}

/* The version of rule i (rules_version). The set does not change, so no lock is necessary. */
static const uint8_t *version_of(const EngSet *es, int i) {
    return es->ver ? es->ver[i] : es->rs.rules[i].hash;
}

/* S.lock held. Can a rule of this set start a run now? */
static bool can_run(const EngSet *es, int i, bool manual) {
    const Rule *r = &es->rs.rules[i];
    const FileState *f = file_find(r->file);
    const RuleState *st = state_of(es, i);
    if (!r->enabled || !f || f->needs_review || !st) return false;
    if (scripts_state(r, NULL) != SCRIPTS_OK) return false;
    if (manual) return true;
    return !st->paused && !all_paused();
}

static void notice_add(RuleNoticeKind kind, const char *file, const char *name) {
    if (kind == RULE_NOTICE_FOLDER_CHANGED) {
        if (S.folder_notice) return;
        S.folder_notice = true;
    }
    if (S.nnotices == MAX_NOTICES) return;
    RuleNotice *n = &S.notices[S.nnotices++];
    memset(n, 0, sizeof *n);
    n->kind = kind;
    if (file) snprintf(n->file, sizeof n->file, "%s", file);
    if (name) snprintf(n->name, sizeof n->name, "%s", name);
}

bool rules_take_notice(RuleNotice *out) {
    plat_lock(&S.lock);
    bool got = S.nnotices > 0;
    if (got) {
        *out = S.notices[0];
        memmove(S.notices, S.notices + 1, sizeof S.notices[0] * (size_t)(S.nnotices - 1));
        S.nnotices--;
        if (out->kind == RULE_NOTICE_FOLDER_CHANGED) S.folder_notice = false;
    }
    plat_unlock(&S.lock);
    return got;
}

/* ---- database jobs --------------------------------------------------------------------------------------------- */

typedef struct FileRowJob { char *file; RuleSource source; char *reviewed; bool remove; } FileRowJob;

static bool file_row_job(sqlite3 *db, void *ctx) {
    FileRowJob *j = ctx;
    sqlite3_stmt *st = NULL;
    if (j->remove) {
        if (sqlite3_prepare_v2(db, "DELETE FROM rule_files WHERE file = ?", -1, &st, NULL) != SQLITE_OK) return false;
        sqlite3_bind_text(st, 1, j->file, -1, SQLITE_STATIC);
    } else {
        if (sqlite3_prepare_v2(db, "INSERT INTO rule_files (file, source, reviewed_hash, added_at) VALUES (?, ?, ?, ?) "
                                   "ON CONFLICT(file) DO UPDATE SET source = excluded.source, "
                                   "reviewed_hash = excluded.reviewed_hash", -1, &st, NULL) != SQLITE_OK)
            return false;
        sqlite3_bind_text(st, 1, j->file, -1, SQLITE_STATIC);
        sqlite3_bind_text(st, 2, rules_source_name(j->source), -1, SQLITE_STATIC);
        if (j->reviewed) sqlite3_bind_text(st, 3, j->reviewed, -1, SQLITE_STATIC);
        else sqlite3_bind_null(st, 3);
        sqlite3_bind_int64(st, 4, db_now());
    }
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}
static void file_row_free(void *ctx) {
    FileRowJob *j = ctx;
    free(j->file);
    free(j->reviewed);
    free(j);
}
static void post_file_row(const FileState *f, bool remove) {
    FileRowJob *j = calloc(1, sizeof *j);
    if (!j) return;
    j->file = sdup(f->name);
    j->source = f->source;
    j->reviewed = f->reviewed[0] ? sdup(f->reviewed) : NULL;
    j->remove = remove;
    if (!j->file) { file_row_free(j); return; }
    db_post(file_row_job, j, file_row_free);
}

typedef struct StateRowJob { char *file, *name; bool paused; char *accepted; } StateRowJob;

static bool state_row_job(sqlite3 *db, void *ctx) {
    StateRowJob *j = ctx;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, "INSERT INTO rule_state (file, name, paused, accepted_hash, updated_at) "
                               "VALUES (?, ?, ?, ?, ?) ON CONFLICT(file, name) DO UPDATE SET "
                               "paused = excluded.paused, accepted_hash = excluded.accepted_hash, "
                               "updated_at = excluded.updated_at", -1, &st, NULL) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, j->file, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 2, j->name, -1, SQLITE_STATIC);
    sqlite3_bind_int(st, 3, j->paused ? 1 : 0);
    if (j->accepted) sqlite3_bind_text(st, 4, j->accepted, -1, SQLITE_STATIC);
    else sqlite3_bind_null(st, 4);
    sqlite3_bind_int64(st, 5, db_now());
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}
static void state_row_free(void *ctx) {
    StateRowJob *j = ctx;
    free(j->file);
    free(j->name);
    free(j->accepted);
    free(j);
}
static void post_state_row(const RuleState *s) {
    StateRowJob *j = calloc(1, sizeof *j);
    if (!j) return;
    j->file = sdup(s->file);
    j->name = sdup(s->name);
    j->paused = s->paused;
    j->accepted = s->accepted[0] ? sdup(s->accepted) : NULL;
    if (!j->file || !j->name) { state_row_free(j); return; }
    db_post(state_row_job, j, state_row_free);
}

typedef struct LogItemCopy { char *action, *src, *dst; RuleItemOutcome outcome; uint32_t error; } LogItemCopy;
typedef struct LogJob {
    char *file, *name, *message;
    int trigger;
    RuleOutcome outcome;
    int items, done, failed;
    int64_t started, finished;
    LogItemCopy *it;
    int nit;
} LogJob;

static bool log_job(sqlite3 *db, void *ctx) {
    LogJob *j = ctx;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, "INSERT INTO rule_runs (file, name, trigger, outcome, items, done, failed, message, "
                               "started_at, finished_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)", -1, &st, NULL) != SQLITE_OK)
        return false;
    sqlite3_bind_text(st, 1, j->file, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 2, j->name, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 3, rules_trigger_name(j->trigger), -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 4, rules_outcome_name(j->outcome), -1, SQLITE_STATIC);
    sqlite3_bind_int(st, 5, j->items);
    sqlite3_bind_int(st, 6, j->done);
    sqlite3_bind_int(st, 7, j->failed);
    if (j->message) sqlite3_bind_text(st, 8, j->message, -1, SQLITE_STATIC);
    else sqlite3_bind_null(st, 8);
    sqlite3_bind_int64(st, 9, j->started);
    if (j->finished) sqlite3_bind_int64(st, 10, j->finished);
    else sqlite3_bind_null(st, 10);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    if (!ok) return false;
    sqlite3_int64 id = sqlite3_last_insert_rowid(db);

    if (j->nit > 0) {
        if (sqlite3_prepare_v2(db, "INSERT INTO rule_run_items (run_id, action, src_path, dst_path, outcome, error_code) "
                                   "VALUES (?, ?, ?, ?, ?, ?)", -1, &st, NULL) != SQLITE_OK)
            return false;
        for (int i = 0; i < j->nit && ok; i++) {
            const LogItemCopy *c = &j->it[i];
            sqlite3_reset(st);
            sqlite3_bind_int64(st, 1, id);
            sqlite3_bind_text(st, 2, c->action ? c->action : "", -1, SQLITE_STATIC);
            if (c->src) sqlite3_bind_text(st, 3, c->src, -1, SQLITE_STATIC); else sqlite3_bind_null(st, 3);
            if (c->dst) sqlite3_bind_text(st, 4, c->dst, -1, SQLITE_STATIC); else sqlite3_bind_null(st, 4);
            sqlite3_bind_text(st, 5, item_outcome_names[(unsigned)c->outcome < 3 ? c->outcome : 2], -1, SQLITE_STATIC);
            if (c->error) sqlite3_bind_int64(st, 6, c->error); else sqlite3_bind_null(st, 6);
            ok = sqlite3_step(st) == SQLITE_DONE;
        }
        sqlite3_finalize(st);
        if (!ok) return false;
    }
    /* Keep the newest RULES_LOG_RUNS runs. The items of older runs go with them (ON DELETE CASCADE). */
    char sql[160];
    snprintf(sql, sizeof sql, "DELETE FROM rule_runs WHERE id <= (SELECT id FROM rule_runs ORDER BY id DESC "
                              "LIMIT 1 OFFSET %d)", RULES_LOG_RUNS);
    return sqlite3_exec(db, sql, NULL, NULL, NULL) == SQLITE_OK;
}
static void log_free(void *ctx) {
    LogJob *j = ctx;
    for (int i = 0; i < j->nit; i++) { free(j->it[i].action); free(j->it[i].src); free(j->it[i].dst); }
    free(j->it);
    free(j->file);
    free(j->name);
    free(j->message);
    free(j);
}

static LogJob *log_new(const char *file, const char *name, int trigger, RuleOutcome outcome, int items,
                       const char *message, uint64_t started) {
    LogJob *j = calloc(1, sizeof *j);
    if (!j) return NULL;
    j->file = sdup(file);
    j->name = sdup(name);
    j->message = sdup(message);
    j->trigger = trigger;
    j->outcome = outcome;
    j->items = items;
    j->started = unix_ms(started);
    j->finished = unix_ms(clock_now());
    if (!j->file || !j->name) { log_free(j); return NULL; }
    return j;
}
static void log_post(LogJob *j) { if (j) db_post(log_job, j, log_free); }

/* ---- the loop guard -------------------------------------------------------------------------------------------- */

/* S.lock held. */
static void recent_prune(uint64_t now) {
    int k = 0;
    for (int i = 0; i < S.nrecent; i++) {
        if (now - S.recent[i].tick < RULES_LOOP_GUARD_MS) S.recent[k++] = S.recent[i];
        else free(S.recent[i].path);
    }
    S.nrecent = k;
}

/* Equal for paths that plat_path_equal calls equal: the case is not a part of it, and other letters are left out. */
static uint32_t path_hash(const wchar_t *p) {
    uint32_t h = 2166136261u;
    for (; *p; p++) {
        uint32_t c = (uint32_t)*p;
        if (c >= 'A' && c <= 'Z') c += 32;
        h = (h ^ (c < 128 ? c : 128u)) * 16777619u;
    }
    return h;
}

/* S.lock held. The index in S.recent, or -1. */
static int recent_find(const wchar_t *path) {
    uint32_t h = path_hash(path);
    for (int i = 0; i < S.nrecent; i++)
        if (S.recent[i].hash == h && plat_path_equal(S.recent[i].path, -1, path, -1)) return i;
    return -1;
}

static void guard_add(const char *path, bool made) {
    if (!path || !*path) return;
    wchar_t w[PATH_CAP], n[PATH_CAP];
    w_from_u8(w, PATH_CAP, path, -1);
    if (!path_normalize(n, PATH_CAP, w)) return;
    wchar_t *copy = w_dup(n);
    if (!copy) return;
    uint64_t now = plat_ticks_ms();
    plat_lock(&S.lock);
    recent_prune(now);
    int k = recent_find(n);
    if (k >= 0) made |= S.recent[k].made;
    else if (S.nrecent == MAX_RECENT) k = 0;   /* full: the oldest goes */
    if (k >= 0) {
        free(S.recent[k].path);
        memmove(S.recent + k, S.recent + k + 1, sizeof S.recent[0] * (size_t)(S.nrecent - k - 1));
        S.nrecent--;
    }
    S.recent[S.nrecent++] = (Recent){ copy, path_hash(n), made, now };
    plat_unlock(&S.lock);
}

void rules_loop_guard_add(const char *path) { guard_add(path, true); }
void rules_loop_guard_undo(const char *path) { guard_add(path, false); }

static bool guard_has(const wchar_t *path) {
    uint64_t now = plat_ticks_ms();
    plat_lock(&S.lock);
    recent_prune(now);
    bool found = recent_find(path) >= 0;
    plat_unlock(&S.lock);
    return found;
}

/* ---- the queue ------------------------------------------------------------------------------------------------- */

static void run_clear(RuleRun *run) {
    for (int i = 0; i < run->npaths; i++) free(run->paths[i]);
    free(run->paths);
    free(run->peer);
    free(run->url);
    run->paths = NULL;
    run->npaths = 0;
    run->peer = run->url = NULL;
}

static bool run_add_paths(RuleRun *run, const char *const *paths, int n, int *missed) {
    if (n <= 0) return true;
    int room = RULES_RUN_MAX_ITEMS - run->npaths;
    int take = n < room ? n : (room > 0 ? room : 0);
    if (take) {
        char **p = realloc(run->paths, sizeof *p * (size_t)(run->npaths + take));
        if (!p) { *missed += n; return false; }
        run->paths = p;
    }
    for (int i = 0; i < n; i++) {
        /* Two events or two triggers of a rule can name one item: the action runs one time on it. */
        bool dup = false;
        for (int j = 0; j < run->npaths && !dup && run->trigger == RULE_TRIG_FOLDER && paths[i]; j++)
            dup = !strcmp(run->paths[j], paths[i]);
        if (dup) continue;
        char *s = run->npaths < RULES_RUN_MAX_ITEMS ? sdup(paths[i]) : NULL;
        if (!s) { (*missed)++; continue; }
        run->paths[run->npaths++] = s;
    }
    return true;
}

static const char *const missed_text = "Missed: too many changes at the same time.";

/* Puts a run in the queue, from any thread. False when the event is dropped. */
static bool push_run(EngSet *es, int ri, int trigger, const char *const *paths, int n, int missed, const char *peer,
                     const char *url) {
    bool manual = trigger == RULE_RUN_MANUAL;
    const Rule *r = &es->rs.rules[ri];
    uint64_t now = clock_now();
    LogJob *log = NULL, *log2 = NULL;
    bool pushed = false, paused_now = false;
    RuleState snapshot;
    memset(&snapshot, 0, sizeof snapshot);

    plat_lock(&S.lock);
    if (!S.running || !can_run(es, ri, manual)) { plat_unlock(&S.lock); return false; }
    RuleState *st = state_of(es, ri);

    /* Events of a folder rule join a run of the same rule that waits in the queue. */
    if (trigger == RULE_TRIG_FOLDER) {
        for (RunNode *q = S.qhead; q; q = q->next) {
            if ((EngSet *)q->run.set != es || q->run.rule_index != ri || q->run.trigger != RULE_TRIG_FOLDER) continue;
            run_add_paths(&q->run, paths, n, &missed);
            if (missed) log = log_new(r->file, r->name, trigger, RULE_OUT_MISSED, missed, missed_text, now);
            plat_unlock(&S.lock);
            log_post(log);
            return true;
        }
    }

    if (!manual) {   /* the rate limit */
        uint64_t tick = plat_ticks_ms();
        if (st->nring == RULES_RATE_RUNS && tick - st->ring[st->ring_pos] < RULES_RATE_WINDOW_MS) {
            st->paused = true;
            paused_now = true;
            snapshot = *st;
            notice_add(RULE_NOTICE_RATE_PAUSED, r->file, r->name);
            log = log_new(r->file, r->name, trigger, RULE_OUT_PAUSED, n, "Paused: it ran too often.", now);
        } else {
            st->ring[st->ring_pos] = tick;
            st->ring_pos = (st->ring_pos + 1) % RULES_RATE_RUNS;
            if (st->nring < RULES_RATE_RUNS) st->nring++;
        }
    }

    if (!paused_now) {
        RunNode *node = S.qcount < RULES_QUEUE_MAX ? calloc(1, sizeof *node) : NULL;
        if (!node) {
            log = log_new(r->file, r->name, trigger, RULE_OUT_MISSED, n, missed_text, now);
        } else {
            RuleRun *run = &node->run;
            run->seq = ++S.seq;
            run->set = &es->rs;
            run->rule = r;
            run->rule_index = ri;
            run->trigger = trigger;
            run->peer = sdup(peer);
            run->url = sdup(url);
            run->time = now;
            run_add_paths(run, paths, n, &missed);
            set_ref(es);
            if (S.qtail) S.qtail->next = node; else S.qhead = node;
            S.qtail = node;
            S.qcount++;
            pushed = true;
            if (missed) log2 = log_new(r->file, r->name, trigger, RULE_OUT_MISSED, missed, missed_text, now);
        }
    }
    plat_unlock(&S.lock);

    if (paused_now) {
        StateRowJob *j = calloc(1, sizeof *j);
        if (j) {
            j->file = sdup(snapshot.file);
            j->name = sdup(snapshot.name);
            j->paused = true;
            j->accepted = snapshot.accepted[0] ? sdup(snapshot.accepted) : NULL;
            if (j->file && j->name) db_post(state_row_job, j, state_row_free);
            else state_row_free(j);
        }
    }
    log_post(log);
    log_post(log2);
    call_wake();
    return pushed;
}

static void hex_of(const EngSet *es, int i, char out[65]) { rules_hash_hex(version_of(es, i), out); }

static int rule_index(const EngSet *es, const char *file, const char *name) {
    for (int i = 0; es && i < es->rs.count; i++)
        if (!_stricmp(es->rs.rules[i].file, file) && !strcmp(es->rs.rules[i].name, name)) return i;
    return -1;
}

/* S.lock held. False when the rule went away or got enabled: false in a reload after the event. */
static bool still_on(const EngSet *es, int ri) {
    if (es == S.set) return true;
    int k = rule_index(S.set, es->rs.rules[ri].file, es->rs.rules[ri].name);
    return k >= 0 && S.set->rs.rules[k].enabled;
}

/* S.lock held. Removes the items that a run made from a folder run. The event of an item can come before the end of
 * the job that made it, and so before its loop guard. False when no item is left. */
static bool drop_made(RuleRun *run) {
    if (run->trigger != RULE_TRIG_FOLDER || !run->npaths) return true;
    recent_prune(plat_ticks_ms());
    int k = 0;
    for (int i = 0; i < run->npaths; i++) {
        wchar_t w[PATH_CAP];
        w_from_u8(w, PATH_CAP, run->paths[i], -1);
        int r = recent_find(w);
        if (r >= 0 && S.recent[r].made) free(run->paths[i]);
        else run->paths[k++] = run->paths[i];
    }
    run->npaths = k;
    return k > 0;
}

bool rules_next_run(RuleRun *out) {
    memset(out, 0, sizeof *out);
    for (;;) {
        plat_lock(&S.lock);
        RunNode *node = S.qhead;
        if (!node) { plat_unlock(&S.lock); return false; }
        S.qhead = node->next;
        if (!S.qhead) S.qtail = NULL;
        S.qcount--;
        EngSet *es = (EngSet *)node->run.set;
        int ri = node->run.rule_index;
        bool ok = can_run(es, ri, node->run.trigger == RULE_RUN_MANUAL) && still_on(es, ri) && drop_made(&node->run);
        if (ok) {
            const Rule *r = &es->rs.rules[ri];
            const RuleState *st = state_of(es, ri);
            char h[65];
            hex_of(es, ri, h);
            node->run.needs_dry_run = r->changes_files &&
                                      (!st || strcmp(st->accepted, h) != 0 || node->run.npaths > RULES_DRY_RUN_ITEMS);
        }
        plat_unlock(&S.lock);
        if (ok) {
            *out = node->run;
            free(node);
            return true;
        }
        run_clear(&node->run);   /* paused, off or in review after the event: dropped */
        set_unref(es);
        free(node);
    }
}

int rules_queue_count(void) {
    plat_lock(&S.lock);
    int n = S.qcount;
    plat_unlock(&S.lock);
    return n;
}

static bool same_text(const char *a, const char *b) { return (!a && !b) || (a && b && !strcmp(a, b)); }

static bool joins(int trigger) {
    return trigger == RULE_TRIG_FOLDER || trigger == RULE_TRIG_SCHEDULE || trigger == RULE_TRIG_DOWNLOAD ||
           trigger == RULE_TRIG_TRANSFER;
}

/* True when run->paths has path (case is not important). */
static bool run_has_path(const RuleRun *run, const char *path) {
    wchar_t a[PATH_CAP], b[PATH_CAP];
    w_from_u8(a, PATH_CAP, path, -1);
    for (int i = 0; i < run->npaths; i++) {
        w_from_u8(b, PATH_CAP, run->paths[i], -1);
        if (plat_path_equal(a, -1, b, -1)) return true;
    }
    return false;
}

int rules_join_queued(RuleRun *run, int max_items, int *missed) {
    if (missed) *missed = 0;
    if (!run || !run->rule || !run->set) return 0;
    const EngSet *mine = (const EngSet *)run->set;
    const Rule *r = run->rule;
    if (has_script(r)) return 0;   /* the dry run of a script would run it again: these runs wait */
    const uint8_t *ver = version_of(mine, run->rule_index);
    int added = 0, lost = 0, lost_trigger = run->trigger;
    RunNode *taken = NULL;

    plat_lock(&S.lock);
    for (RunNode **pp = &S.qhead; *pp;) {
        RunNode *q = *pp;
        const EngSet *es = (const EngSet *)q->run.set;
        int ri = q->run.rule_index;
        const Rule *qr = q->run.rule;
        bool same = joins(q->run.trigger) && !_stricmp(qr->file, r->file) && !strcmp(qr->name, r->name) &&
                    !memcmp(version_of(es, ri), ver, 32) && same_text(q->run.peer, run->peer) &&
                    same_text(q->run.url, run->url) && can_run(es, ri, false);
        if (!same) { pp = &q->next; continue; }
        /* Take the node out of the queue. */
        *pp = q->next;
        if (S.qtail == q) {
            S.qtail = NULL;
            for (RunNode *t = S.qhead; t; t = t->next) S.qtail = t;
        }
        S.qcount--;
        drop_made(&q->run);
        for (int i = 0; i < q->run.npaths; i++) {
            const char *p = q->run.paths[i];
            if (run_has_path(run, p)) continue;
            if (run->npaths >= max_items) { lost++; lost_trigger = q->run.trigger; continue; }
            char **np = realloc(run->paths, sizeof *np * (size_t)(run->npaths + 1));
            if (!np) { lost++; continue; }
            run->paths = np;
            run->paths[run->npaths++] = q->run.paths[i];   /* the path moves from the joined run */
            q->run.paths[i] = NULL;
            added++;
        }
        q->next = taken;
        taken = q;
    }
    if (run->npaths > RULES_DRY_RUN_ITEMS) run->needs_dry_run = true;
    plat_unlock(&S.lock);

    while (taken) {   /* free the joined runs and release their set references */
        RunNode *n = taken->next;
        rules_run_free(&taken->run);
        free(taken);
        taken = n;
    }
    if (lost) log_post(log_new(r->file, r->name, lost_trigger, RULE_OUT_MISSED, lost, missed_text, clock_now()));
    if (missed) *missed = lost;
    return added;
}

void rules_run_free(RuleRun *run) {
    if (!run) return;
    run_clear(run);
    set_unref((EngSet *)run->set);
    memset(run, 0, sizeof *run);
}

void rules_run_done(RuleRun *run, RuleOutcome outcome, int done, int failed, const char *message,
                    const RuleLogItem *items, int nitems) {
    if (!run || !run->rule) return;
    for (int i = 0; i < nitems; i++)
        if (items[i].dst && items[i].outcome == RULE_ITEM_DONE) guard_add(items[i].dst, true);
    LogJob *j = log_new(run->rule->file, run->rule->name, run->trigger, outcome, run->npaths, message, run->time);
    if (j) {
        j->done = done;
        j->failed = failed;
        int n = nitems < RULES_LOG_ITEMS ? nitems : RULES_LOG_ITEMS;
        if (n > 0 && (j->it = calloc((size_t)n, sizeof *j->it)) != NULL) {
            for (int i = 0; i < n; i++) {
                j->it[i].action = sdup(items[i].action);
                j->it[i].src = sdup(items[i].src);
                j->it[i].dst = sdup(items[i].dst);
                j->it[i].outcome = items[i].outcome;
                j->it[i].error = items[i].error;
            }
            j->nit = n;
        }
        log_post(j);
    }
    rules_run_free(run);
}

/* ---- items ----------------------------------------------------------------------------------------------------- */

static bool is_partial(const wchar_t *leaf) {
    /* .aria2 and .ytdl: the control files of the download manager. A download can't continue without them. */
    static const wchar_t *const ends[] = { L".crdownload", L".part", L".partial", L".tmp", L".aria2", L".ytdl" };
    int n = (int)wcslen(leaf);
    if (n >= 2 && leaf[0] == L'~' && leaf[1] == L'$') return true;
    for (int i = 0; i < countof(ends); i++) {
        int k = (int)wcslen(ends[i]);
        if (n > k && plat_equal_ci(leaf + n - k, k, ends[i], k)) return true;
    }
    return false;
}

static const wchar_t *leaf_w(const wchar_t *p) {
    const wchar_t *s = wcsrchr(p, PLAT_SEP);
    return s ? s + 1 : p;
}

static bool info_of(const wchar_t *path, PlatFileInfo *fi) {
    wchar_t api[PATH_CAP + 8];
    path_for_api(api, countof(api), path);
    return plat_path_info(api, true, fi);
}

/* The information of an item for the conditions. u8 must have PATH_CAP * 3 bytes. */
static void item_fill(RuleItem *it, char *u8, const wchar_t *path, const PlatFileInfo *fi) {
    memset(it, 0, sizeof *it);
    u8_from_w(u8, PATH_CAP * 3, path, -1);
    it->path = u8;
    if (fi) {
        it->is_dir = (fi->attrs & PLAT_ATTR_DIRECTORY) != 0;
        it->size = fi->size;
        it->modified = fi->written;
        it->created = fi->created;
    }
}

/* ---- the rules thread ------------------------------------------------------------------------------------------ */

typedef struct Watch {
    wchar_t path[PATH_CAP];         /* normalized */
    bool subtree;
    PlatWatch *w;
    uint64_t retry;                 /* tick of the next start when w is NULL */
} Watch;

typedef struct FolderTrig { int rule, trig, watch; } FolderTrig;

typedef struct Pending {
    wchar_t *path;
    int rule, trig;
    bool deleted;
    bool ready_now;                 /* set by process_pending */
    bool gave_up;                   /* set by process_pending: it changed for too long */
    uint64_t ready, first;          /* ticks */
    uint64_t size, written;
    PlatFileInfo fi;
} Pending;

typedef struct Sched { int rule, trig; uint64_t next; } Sched;

typedef struct Thread {
    EngSet *set;
    uint64_t version;
    PlatWatch *fw;                  /* the rules folder */
    uint64_t fw_retry;
    Watch w[RULES_MAX_WATCHES];
    int nw;
    FolderTrig *ft;
    int nft;
    Pending *pend;
    int npend, pend_cap;
    Sched *sched;
    int nsched;
    uint64_t clock;                 /* clock_now at the last process_schedules */
} Thread;

static void set_rule_msg(EngSet *es, int ri, const char *msg) {
    plat_lock(&S.lock);
    RuleState *st = state_of(es, ri);
    if (st) snprintf(st->msg, sizeof st->msg, "%s", msg);
    plat_unlock(&S.lock);
}

static PlatWatch *watch_start(const wchar_t *path, bool subtree) {
    wchar_t api[PATH_CAP + 8];
    path_for_api(api, countof(api), path);
    return plat_watch_items_start(api, subtree, PLAT_WATCH_FILE_NAME | PLAT_WATCH_DIR_NAME | PLAT_WATCH_SIZE |
                                                PLAT_WATCH_WRITE, 64 * 1024);
}

static void pending_clear(Thread *t) {
    for (int i = 0; i < t->npend; i++) free(t->pend[i].path);
    t->npend = 0;
}

static void watch_failed(Thread *t, int k) {
    for (int i = 0; i < t->nft; i++)
        if (t->ft[i].watch == k) set_rule_msg(t->set, t->ft[i].rule, "Couldn't watch this folder.");
}

/* The index in the new set of the rule that is the same (file, name and Rule.hash, so also the same triggers), or -1. */
static int same_rule(const EngSet *es, const EngSet *old, int i) {
    if (es == old || !old) return i;
    const Rule *o = &old->rs.rules[i];
    int k = rule_index(es, o->file, o->name);
    return k >= 0 && !memcmp(es->rs.rules[k].hash, o->hash, sizeof o->hash) ? k : -1;
}

static void rebuild(Thread *t, EngSet *es, uint64_t version) {
    bool new_set = es != t->set;
    /* A reload does not lose the items that wait for settle, and an interval does not start again. */
    for (int k = 0; new_set && k < t->nsched; k++) t->sched[k].rule = same_rule(es, t->set, t->sched[k].rule);
    int keep = 0;
    for (int i = 0; new_set && i < t->npend; i++) {
        int k = same_rule(es, t->set, t->pend[i].rule);
        if (k < 0) { free(t->pend[i].path); continue; }
        t->pend[i].rule = k;
        t->pend[keep++] = t->pend[i];
    }
    if (new_set) t->npend = keep;
    typedef struct Want { wchar_t path[PATH_CAP]; bool subtree; } Want;
    Want *want = calloc(RULES_MAX_WATCHES, sizeof *want);
    int nwant = 0;
    free(t->ft);
    t->ft = NULL;
    t->nft = 0;
    Sched *old_sched = t->sched;
    int old_nsched = t->nsched;
    t->sched = NULL;
    t->nsched = 0;
    int ntrig = 0;
    for (int i = 0; es && i < es->rs.count; i++) ntrig += es->rs.rules[i].ntrig;
    if (ntrig) {
        t->ft = calloc((size_t)ntrig, sizeof *t->ft);
        t->sched = calloc((size_t)ntrig, sizeof *t->sched);
    }
    uint64_t now = clock_now();

    plat_lock(&S.lock);
    for (int i = 0; es && i < es->rs.count; i++) {
        const Rule *r = &es->rs.rules[i];
        RuleState *st = state_of(es, i);
        if (st) st->msg[0] = 0;
        const FileState *f = file_find(r->file);
        if (!r->enabled || !f || f->needs_review || scripts_state(r, NULL) != SCRIPTS_OK) continue;
        for (int j = 0; j < r->ntrig; j++) {
            const RuleTrigger *tr = &r->trig[j];
            if (tr->kind == RULE_TRIG_SCHEDULE && t->sched) {
                Sched *s = &t->sched[t->nsched++];
                s->rule = i;
                s->trig = j;
                s->next = 0;
                for (int k = 0; k < old_nsched; k++)
                    if (old_sched[k].rule == i && old_sched[k].trig == j) s->next = old_sched[k].next;
                if (!s->next) s->next = rules_next_time(tr, now);
                if (!s->next) s->next = UINT64_MAX;
            }
            if (tr->kind != RULE_TRIG_FOLDER || !tr->path || !t->ft || !want) continue;
            wchar_t w[PATH_CAP], n[PATH_CAP];
            w_from_u8(w, PATH_CAP, tr->path, -1);
            if (!path_normalize(n, PATH_CAP, w)) continue;
            int k = 0;
            while (k < nwant && !plat_path_equal(want[k].path, -1, n, -1)) k++;
            if (k == nwant) {
                if (nwant == RULES_MAX_WATCHES) {
                    if (st) snprintf(st->msg, sizeof st->msg, "Conqueror can watch %d folders at most.", RULES_MAX_WATCHES);
                    continue;
                }
                wcscpy(want[nwant].path, n);
                want[nwant].subtree = false;
                nwant++;
            }
            if (tr->subfolders) want[k].subtree = true;   /* two rules on one folder share a watch: subfolders wins */
            FolderTrig *ft = &t->ft[t->nft++];
            ft->rule = i;
            ft->trig = j;
            ft->watch = k;
        }
    }
    plat_unlock(&S.lock);
    free(old_sched);

    /* Keep the watches that do not change, so no event is lost on a reload. */
    Watch *nw = calloc(RULES_MAX_WATCHES, sizeof *nw);
    if (nw && want) {
        for (int k = 0; k < nwant; k++) {
            wcscpy(nw[k].path, want[k].path);
            nw[k].subtree = want[k].subtree;
            for (int o = 0; o < t->nw; o++) {
                if (t->w[o].w && t->w[o].subtree == want[k].subtree && plat_path_equal(t->w[o].path, -1, want[k].path, -1)) {
                    nw[k].w = t->w[o].w;
                    t->w[o].w = NULL;
                    break;
                }
            }
        }
    }
    for (int o = 0; o < t->nw; o++) if (t->w[o].w) plat_watch_close(t->w[o].w);
    t->nw = 0;
    if (nw) {
        memcpy(t->w, nw, sizeof *nw * (size_t)nwant);
        t->nw = nwant;
    }
    free(nw);
    free(want);

    if (new_set) {
        set_unref(t->set);
        t->set = es;
    } else {
        set_unref(es);   /* the caller gave a reference; the thread keeps the one it has */
    }
    for (int k = 0; k < t->nw; k++) {
        if (t->w[k].w) continue;
        t->w[k].w = watch_start(t->w[k].path, t->w[k].subtree);
        if (!t->w[k].w) { t->w[k].retry = plat_ticks_ms() + RETRY_MS; watch_failed(t, k); }
    }
    t->version = version;
}

static Pending *pending_find(Thread *t, const wchar_t *path, int rule, int trig) {
    for (int i = 0; i < t->npend; i++)
        if (t->pend[i].rule == rule && t->pend[i].trig == trig && !wcscmp(t->pend[i].path, path)) return &t->pend[i];
    return NULL;
}

static void pending_drop_path(Thread *t, const wchar_t *path) {
    int k = 0;
    for (int i = 0; i < t->npend; i++) {
        if (plat_path_equal(t->pend[i].path, -1, path, -1)) free(t->pend[i].path);
        else t->pend[k++] = t->pend[i];
    }
    t->npend = k;
}

static void pending_refresh(Pending *p, int settle_ms) {
    uint64_t now = plat_ticks_ms();
    p->ready = now + (uint64_t)settle_ms;
    PlatFileInfo fi;
    if (!p->deleted && info_of(p->path, &fi)) { p->size = fi.size; p->written = fi.written; }
}

static bool event_matches(RuleFolderEvent want, PlatWatchAction act) {
    switch (want) {
    case RULE_EV_CREATED: return act == PLAT_WATCH_ADDED || act == PLAT_WATCH_RENAMED_NEW;
    case RULE_EV_CHANGED: return act == PLAT_WATCH_MODIFIED;
    case RULE_EV_DELETED: return act == PLAT_WATCH_REMOVED;
    case RULE_EV_RENAMED: return act == PLAT_WATCH_RENAMED_NEW;
    case RULE_EV_ANY: return act != PLAT_WATCH_RENAMED_OLD;
    }
    return false;
}

static void on_item(Thread *t, int k, const wchar_t *rel, int len, PlatWatchAction act) {
    wchar_t r[PATH_CAP], full[PATH_CAP];
    if (len <= 0 || len >= PATH_CAP) return;
    memcpy(r, rel, sizeof *r * (size_t)len);
    r[len] = 0;
    if (!path_join(full, PATH_CAP, t->w[k].path, r)) return;
    if (act == PLAT_WATCH_REMOVED || act == PLAT_WATCH_RENAMED_OLD) pending_drop_path(t, full);
    if (act == PLAT_WATCH_RENAMED_OLD) return;
    if (is_partial(leaf_w(full))) return;
    if (guard_has(full)) return;
    bool nested = wcschr(r, PLAT_SEP) != NULL;
    for (int i = 0; i < t->nft; i++) {
        const FolderTrig *f = &t->ft[i];
        if (f->watch != k) continue;
        const RuleTrigger *tr = &t->set->rs.rules[f->rule].trig[f->trig];
        if (nested && !tr->subfolders) continue;
        Pending *p = pending_find(t, full, f->rule, f->trig);
        if (p) {   /* it still changes: settle starts again */
            if (act != PLAT_WATCH_REMOVED && tr->event == RULE_EV_ANY) p->deleted = false;   /* deleted, then made again */
            pending_refresh(p, tr->settle_ms);
            continue;
        }
        if (!event_matches(tr->event, act)) continue;
        if (t->npend >= MAX_PENDING) {
            const Rule *ru = &t->set->rs.rules[f->rule];
            log_post(log_new(ru->file, ru->name, RULE_TRIG_FOLDER, RULE_OUT_MISSED, 1, missed_text, clock_now()));
            continue;
        }
        if (t->npend == t->pend_cap) {
            int cap = t->pend_cap ? t->pend_cap * 2 : 32;
            Pending *n = realloc(t->pend, sizeof *n * (size_t)cap);
            if (!n) continue;
            t->pend = n;
            t->pend_cap = cap;
        }
        Pending *n = &t->pend[t->npend];
        memset(n, 0, sizeof *n);
        n->path = w_dup(full);
        if (!n->path) continue;
        n->rule = f->rule;
        n->trig = f->trig;
        n->deleted = act == PLAT_WATCH_REMOVED;
        n->first = plat_ticks_ms();
        if (!n->deleted) {
            PlatFileInfo fi;
            if (!info_of(full, &fi)) { free(n->path); continue; }   /* gone already */
            n->size = fi.size;
            n->written = fi.written;
        }
        n->ready = n->first + (n->deleted ? 0 : (uint64_t)tr->settle_ms);
        t->npend++;
    }
}

static void handle_watch(Thread *t, int k) {
    PlatWatch *w = t->w[k].w;
    PlatWatchResult res = plat_watch_result(w);
    if (res == PLAT_WATCH_ITEMS) {
        size_t pos = 0;
        const PlatChar *name;
        int len;
        PlatWatchAction act;
        while (plat_watch_item_ex(w, &pos, &name, &len, &act)) on_item(t, k, name, len, act);
    } else if (res == PLAT_WATCH_OVERFLOW) {
        for (int i = 0; i < t->nft; i++) {
            if (t->ft[i].watch != k) continue;
            const Rule *r = &t->set->rs.rules[t->ft[i].rule];
            log_post(log_new(r->file, r->name, RULE_TRIG_FOLDER, RULE_OUT_MISSED, 0, missed_text, clock_now()));
        }
    }
    if (!plat_watch_next(w)) {
        plat_watch_close(w);
        t->w[k].w = NULL;
        t->w[k].retry = plat_ticks_ms() + RETRY_MS;
        watch_failed(t, k);
    }
}

static int settle_of(const Thread *t, const Pending *p) {
    int s = t->set->rs.rules[p->rule].trig[p->trig].settle_ms;
    return s;
}

static const char *const gave_up_text = "Missed: the item changed for 10 minutes.";

static void process_pending(Thread *t) {
    uint64_t now = plat_ticks_ms();
    uint64_t limit = give_up();
    for (int i = 0; i < t->npend; i++) {
        Pending *p = &t->pend[i];
        p->ready_now = false;
        p->gave_up = false;
        /* Before the ready check: each new event of the item moves `ready` forward, so an item that changes all the
         * time never gets past that check. */
        if (now - p->first > limit + (uint64_t)settle_of(t, p)) {
            p->ready = UINT64_MAX;   /* dropped below */
            p->gave_up = true;
            continue;
        }
        if (p->ready > now) continue;
        int settle = settle_of(t, p);
        int again = settle > 200 ? settle : 200;
        if (!p->deleted) {
            PlatFileInfo fi;
            if (!info_of(p->path, &fi)) { p->ready = UINT64_MAX; continue; }   /* gone: dropped below */
            if (fi.size != p->size || fi.written != p->written) {
                p->size = fi.size;
                p->written = fi.written;
                p->ready = now + (uint64_t)again;
                continue;
            }
            if (!(fi.attrs & PLAT_ATTR_DIRECTORY)) {
                wchar_t api[PATH_CAP + 8];
                path_for_api(api, countof(api), p->path);
                /* No write sharing: the open fails while another program has the file open for writing. */
                PlatFile *f = plat_file_open(api, PLAT_OPEN_READ | PLAT_SHARE_READ | PLAT_SHARE_DELETE);
                if (!f) {
                    PlatErr e = plat_last_error();
                    if (e == PLAT_ERR_FILE_NOT_FOUND || e == PLAT_ERR_PATH_NOT_FOUND)
                        p->ready = UINT64_MAX;
                    else
                        p->ready = now + (uint64_t)again;   /* the give-up check above ends this */
                    continue;
                }
                plat_file_close(f);
            }
            p->fi = fi;
        }
        if (guard_has(p->path)) { p->ready = UINT64_MAX; continue; }
        p->ready_now = true;
    }

    /* One "missed" row for each rule, with the count of its items that changed for too long. */
    for (int i = 0; i < t->npend; i++) {
        if (!t->pend[i].gave_up) continue;
        int rule = t->pend[i].rule, n = 0;
        for (int j = i; j < t->npend; j++)
            if (t->pend[j].gave_up && t->pend[j].rule == rule) { t->pend[j].gave_up = false; n++; }
        const Rule *r = &t->set->rs.rules[rule];
        const char *text = limit == GIVE_UP_MS ? gave_up_text : "Missed: the item changed for too long.";   /* tests */
        log_post(log_new(r->file, r->name, RULE_TRIG_FOLDER, RULE_OUT_MISSED, n, text, clock_now()));
    }

    /* One run for each rule, with all its items that are ready. */
    char u8[PATH_CAP * 3];
    for (int i = 0; i < t->npend; i++) {
        if (!t->pend[i].ready_now) continue;
        int rule = t->pend[i].rule;
        const Rule *r = &t->set->rs.rules[rule];
        int cap = 0, n = 0;
        for (int j = i; j < t->npend; j++) if (t->pend[j].ready_now && t->pend[j].rule == rule) cap++;
        char **paths = calloc((size_t)cap, sizeof *paths);
        uint64_t tnow = clock_now();
        for (int j = i; j < t->npend; j++) {
            Pending *p = &t->pend[j];
            if (!p->ready_now || p->rule != rule) continue;
            p->ready_now = false;
            p->ready = UINT64_MAX;   /* done: dropped below */
            RuleItem it;
            item_fill(&it, u8, p->path, p->deleted ? NULL : &p->fi);
            if (paths && rules_match(r, &it, tnow)) paths[n++] = sdup(u8);
        }
        if (n) push_run(t->set, rule, RULE_TRIG_FOLDER, (const char *const *)paths, n, 0, NULL, NULL);
        for (int j = 0; j < n; j++) free(paths[j]);
        free(paths);
    }
    int k = 0;
    for (int i = 0; i < t->npend; i++) {
        if (t->pend[i].ready == UINT64_MAX) free(t->pend[i].path);
        else t->pend[k++] = t->pend[i];
    }
    t->npend = k;
}

typedef struct List { char **paths; int n, cap, missed, seen; } List;

static void list_add(List *l, const char *p) {
    if (l->n >= RULES_RUN_MAX_ITEMS) { l->missed++; return; }
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 32;
        char **n = realloc(l->paths, sizeof *n * (size_t)cap);
        if (!n) { l->missed++; return; }
        l->paths = n;
        l->cap = cap;
    }
    char *s = sdup(p);
    if (s) l->paths[l->n++] = s; else l->missed++;
}

static void list_folder(const Rule *r, const wchar_t *dir, bool sub, int depth, uint64_t now, List *l) {
    wchar_t api[PATH_CAP + 8];
    path_for_api(api, countof(api), dir);
    PlatDir *d = plat_dir_open(api, PLAT_DIR_LARGE_FETCH);
    if (!d) return;
    PlatDirEntry e;
    char u8[PATH_CAP * 3];
    while (plat_dir_next(d, &e) && l->seen < LIST_LIMIT) {
        if (!wcscmp(e.name, L".") || !wcscmp(e.name, L"..")) continue;
        l->seen++;
        if ((e.attrs & PLAT_ATTR_HIDDEN) && (e.attrs & PLAT_ATTR_SYSTEM)) continue;   /* desktop.ini and the like */
        if (is_partial(e.name)) continue;
        wchar_t full[PATH_CAP];
        if (!path_join(full, PATH_CAP, dir, e.name)) continue;
        PlatFileInfo fi;
        memset(&fi, 0, sizeof fi);
        fi.attrs = e.attrs;
        fi.size = e.size;
        fi.written = e.written;
        fi.created = e.created;
        RuleItem it;
        item_fill(&it, u8, full, &fi);
        if (rules_match(r, &it, now)) list_add(l, u8);
        if (sub && (e.attrs & PLAT_ATTR_DIRECTORY) && !(e.attrs & PLAT_ATTR_REPARSE_POINT) && depth < 32)
            list_folder(r, full, sub, depth + 1, now, l);
    }
    plat_dir_close(d);
}

/* A run of a schedule, hotkey or manual trigger: with the items of the `in` folder when it has one. */
static void fire_listing(EngSet *es, int ri, int trigger, const RuleTrigger *tr) {
    plat_lock(&S.lock);
    bool ok = can_run(es, ri, trigger == RULE_RUN_MANUAL);
    plat_unlock(&S.lock);
    if (!ok) return;
    const Rule *r = &es->rs.rules[ri];
    if (!tr || !tr->path) { push_run(es, ri, trigger, NULL, 0, 0, NULL, NULL); return; }
    wchar_t w[PATH_CAP], n[PATH_CAP];
    w_from_u8(w, PATH_CAP, tr->path, -1);
    if (!path_normalize(n, PATH_CAP, w)) return;
    List l;
    memset(&l, 0, sizeof l);
    list_folder(r, n, tr->subfolders, 0, clock_now(), &l);
    if (l.n || has_script(r))   /* a script decides by itself what to do with no items */
        push_run(es, ri, trigger, (const char *const *)l.paths, l.n, l.missed, NULL, NULL);
    else if (trigger != RULE_TRIG_SCHEDULE)   /* a person asked for it: say that nothing matched */
        log_post(log_new(r->file, r->name, trigger, RULE_OUT_NOTHING, 0, "No items match.", clock_now()));
    for (int i = 0; i < l.n; i++) free(l.paths[i]);
    free(l.paths);
}

static const RuleTrigger *in_trigger(const Rule *r, int trigger) {
    for (int j = 0; j < r->ntrig; j++) {
        const RuleTrigger *tr = &r->trig[j];
        bool kind_ok = trigger == RULE_RUN_MANUAL ? (tr->kind == RULE_TRIG_SCHEDULE || tr->kind == RULE_TRIG_HOTKEY)
                                                  : (int)tr->kind == trigger;
        if (kind_ok && tr->path) return tr;
    }
    return NULL;
}

static void process_schedules(Thread *t) {
    uint64_t now = clock_now();
    if (now + 60 * PLAT_FILETIME_PER_SECOND < t->clock) {   /* the clock of the PC went back: the old times are too late */
        for (int i = 0; i < t->nsched; i++) {
            Sched *s = &t->sched[i];
            s->next = rules_next_time(&t->set->rs.rules[s->rule].trig[s->trig], now);
            if (!s->next) s->next = UINT64_MAX;
        }
    }
    t->clock = now;
    for (int i = 0; i < t->nsched; i++) {
        Sched *s = &t->sched[i];
        if (now < s->next) continue;
        const RuleTrigger *tr = &t->set->rs.rules[s->rule].trig[s->trig];
        fire_listing(t->set, s->rule, RULE_TRIG_SCHEDULE, tr);
        s->next = rules_next_time(tr, now);   /* one run after a sleep, not one run for each missed time */
        if (!s->next) s->next = UINT64_MAX;
    }
}

static uint32_t next_wait(const Thread *t) {
    uint64_t wait = 60000;
    uint64_t tick = plat_ticks_ms();
    uint64_t limit = give_up();
    for (int i = 0; i < t->npend; i++) {
        uint64_t d = t->pend[i].ready > tick ? t->pend[i].ready - tick : 0;
        if (d < wait) wait = d;
        uint64_t end = t->pend[i].first + limit + (uint64_t)settle_of(t, &t->pend[i]) + 1;   /* the give-up check */
        d = end > tick ? end - tick : 0;
        if (d < wait) wait = d;
    }
    for (int k = 0; k < t->nw; k++) {
        if (t->w[k].w) continue;
        uint64_t d = t->w[k].retry > tick ? t->w[k].retry - tick : 0;
        if (d < wait) wait = d;
    }
    if (!t->fw) {
        uint64_t d = t->fw_retry > tick ? t->fw_retry - tick : 0;
        if (d < wait) wait = d;
    }
    uint64_t now = clock_now();
    for (int i = 0; i < t->nsched; i++) {
        if (t->sched[i].next == UINT64_MAX) continue;
        uint64_t d = t->sched[i].next > now ? (t->sched[i].next - now + PLAT_FILETIME_PER_MS - 1) / PLAT_FILETIME_PER_MS : 0;
        if (d < wait) wait = d;
    }
    return (uint32_t)wait;
}

static PlatWatch *folder_watch_start(void) {
    wchar_t api[PATH_CAP + 8];
    path_for_api(api, countof(api), S.folder);
    return plat_watch_start(api, false, PLAT_WATCH_FILE_NAME | PLAT_WATCH_SIZE | PLAT_WATCH_WRITE);
}

static void folder_changed(void) {
    plat_lock(&S.lock);
    notice_add(RULE_NOTICE_FOLDER_CHANGED, NULL, NULL);
    plat_unlock(&S.lock);
    call_wake();
}

static unsigned rules_thread(void *arg) {
    (void)arg;
    S.thread_id = plat_thread_id();
    Thread *t = calloc(1, sizeof *t);
    if (!t) return 1;
    t->fw = folder_watch_start();
    if (!t->fw) t->fw_retry = plat_ticks_ms() + RETRY_MS;
    while (!plat_atomic_get(&S.quit)) {
        plat_lock(&S.lock);
        uint64_t v = S.version;
        EngSet *cur = NULL;
        if (v != t->version) { cur = S.set; set_ref(cur); }
        Request *reqs = S.reqs;
        S.reqs = NULL;
        plat_unlock(&S.lock);
        if (v != t->version) {
            rebuild(t, cur, v);
            plat_lock(&S.lock);
            S.applied = v;
            plat_unlock(&S.lock);
        }
        while (reqs) {
            Request *q = reqs;
            reqs = q->next;
            int ri = rule_index(t->set, q->file, q->name);
            if (ri >= 0) fire_listing(t->set, ri, q->trigger, in_trigger(&t->set->rs.rules[ri], q->trigger));
            free(q->file);
            free(q->name);
            free(q);
        }

        void *objs[64];
        int map[64];
        int n = 0;
        objs[n] = S.wake_ev; map[n++] = -1;
        int fw_at = -1;
        if (t->fw) { fw_at = n; objs[n] = t->fw; map[n++] = -1; }
        for (int k = 0; k < t->nw && n < 64; k++) if (t->w[k].w) { objs[n] = t->w[k].w; map[n++] = k; }
        int r = plat_wait_any(objs, n, next_wait(t));
        if (plat_atomic_get(&S.quit)) break;
        if (r >= 0 && r == fw_at) {
            if (!plat_watch_next(t->fw)) { plat_watch_close(t->fw); t->fw = NULL; t->fw_retry = plat_ticks_ms() + RETRY_MS; }
            folder_changed();
        } else if (r > 0 && map[r] >= 0) {
            handle_watch(t, map[r]);
        } else if (r == PLAT_WAIT_FAILED) {
            plat_sleep(50);
        }

        uint64_t tick = plat_ticks_ms();
        if (!t->fw && tick >= t->fw_retry) {
            t->fw = folder_watch_start();
            if (!t->fw) t->fw_retry = tick + RETRY_MS;
        }
        for (int k = 0; k < t->nw; k++) {
            if (t->w[k].w || tick < t->w[k].retry) continue;
            t->w[k].w = watch_start(t->w[k].path, t->w[k].subtree);
            if (!t->w[k].w) t->w[k].retry = tick + RETRY_MS;
            else
                for (int i = 0; i < t->nft; i++)
                    if (t->ft[i].watch == k) set_rule_msg(t->set, t->ft[i].rule, "");
        }
        process_pending(t);
        process_schedules(t);
    }
    for (int k = 0; k < t->nw; k++) if (t->w[k].w) plat_watch_close(t->w[k].w);
    if (t->fw) plat_watch_close(t->fw);
    pending_clear(t);
    free(t->pend);
    free(t->ft);
    free(t->sched);
    set_unref(t->set);
    free(t);
    return 0;
}

/* ---- start and stop -------------------------------------------------------------------------------------------- */

static bool load_job(sqlite3 *db, void *ctx) {
    (void)ctx;
    sqlite3_stmt *st;
    plat_lock(&S.lock);
    if (sqlite3_prepare_v2(db, "SELECT file, source, reviewed_hash FROM rule_files", -1, &st, NULL) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            const char *f = (const char *)sqlite3_column_text(st, 0);
            const char *src = (const char *)sqlite3_column_text(st, 1);
            const char *h = (const char *)sqlite3_column_text(st, 2);
            FileState *fs = f ? file_add(f) : NULL;
            if (!fs) continue;
            fs->has_row = true;
            fs->source = source_of(src);
            snprintf(fs->reviewed, sizeof fs->reviewed, "%s", h ? h : "");
        }
        sqlite3_finalize(st);
    }
    if (sqlite3_prepare_v2(db, "SELECT file, name, paused, accepted_hash FROM rule_state", -1, &st, NULL) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            const char *f = (const char *)sqlite3_column_text(st, 0);
            const char *n = (const char *)sqlite3_column_text(st, 1);
            const char *h = (const char *)sqlite3_column_text(st, 3);
            int k = f && n ? state_add(f, n) : -1;
            if (k < 0) continue;
            S.states[k].paused = sqlite3_column_int(st, 2) != 0;
            snprintf(S.states[k].accepted, sizeof S.states[k].accepted, "%s", h ? h : "");
        }
        sqlite3_finalize(st);
    }
    plat_unlock(&S.lock);
    return true;
}

static void find_folder(wchar_t *out, int cap) {
    out[0] = 0;
    if (plat_env_get(L"CONQUEROR_RULES_DIR", out, cap) > 0 && out[0]) return;
    out[0] = 0;
    wchar_t dir[PATH_CAP] = { 0 };
    const wchar_t *db = db_file();
    if (db && db[0] && path_parent(db, dir, PATH_CAP)) {
        path_join(out, cap, dir, L"rules");
        return;
    }
    if (plat_env_get(L"CONQUEROR_STATE_DIR", dir, PATH_CAP) > 0 && dir[0]) { path_join(out, cap, dir, L"rules"); return; }
    wchar_t *local = plat_known_folder(PLAT_FOLDER_LOCAL_APPDATA, 0);
    if (local) {
        _snwprintf(out, (size_t)cap, L"%ls" PLAT_SEPW PLAT_APP_FOLDER PLAT_SEPW L"rules", local);
        out[cap - 1] = 0;
        free(local);
    }
}

bool rules_engine_start(void (*wake)(void *ctx), void *ctx) {
    if (S.running) return true;
    wchar_t raw[PATH_CAP];
    find_folder(raw, PATH_CAP);
    if (!raw[0] || !path_normalize(S.folder, PATH_CAP, raw)) return false;
    wchar_t api[PATH_CAP + 8];
    path_for_api(api, countof(api), S.folder);
    plat_make_dirs(api);

    S.wake = wake;
    S.wake_ctx = ctx;
    if (db_status() != DB_CLOSED) db_call(load_job, NULL);

    PlatEvent *ev = plat_event_new(false, false);
    if (!ev) return false;
    plat_lock(&S.lock);
    S.wake_ev = ev;
    S.running = true;
    plat_atomic_set(&S.quit, 0);
    S.version++;
    plat_unlock(&S.lock);
    S.thread = plat_thread_start(rules_thread, NULL);
    if (!S.thread) { rules_engine_stop(); return false; }
    return true;
}

void rules_engine_stop(void) {
    if (!S.running && !S.wake_ev) return;
    plat_atomic_set(&S.quit, 1);
    if (S.thread) {
        plat_event_set(S.wake_ev);
        plat_thread_join(S.thread, PLAT_FOREVER);
        plat_thread_free(S.thread);
        S.thread = NULL;
    }
    plat_lock(&S.lock);
    S.running = false;
    PlatEvent *ev = S.wake_ev;
    S.wake_ev = NULL;
    RunNode *q = S.qhead;
    S.qhead = S.qtail = NULL;
    S.qcount = 0;
    Request *reqs = S.reqs;
    S.reqs = NULL;
    EngSet *set = S.set;
    S.set = NULL;
    for (int i = 0; i < S.nstates; i++) { free(S.states[i].file); free(S.states[i].name); }
    free(S.states);
    S.states = NULL;
    S.nstates = S.states_cap = 0;
    for (int i = 0; i < S.nfiles; i++) free(S.files[i].text);
    free(S.files);
    S.files = NULL;
    S.nfiles = S.files_cap = 0;
    S.arrived = false;
    S.arriving = 0;
    S.arrived_until = 0;
    for (int i = 0; i < S.nrecent; i++) free(S.recent[i].path);
    S.nrecent = 0;
    S.nnotices = 0;
    S.folder_notice = false;
    S.version++;
    plat_unlock(&S.lock);
    while (q) {
        RunNode *n = q->next;
        run_clear(&q->run);
        set_unref((EngSet *)q->run.set);
        free(q);
        q = n;
    }
    while (reqs) {
        Request *n = reqs->next;
        free(reqs->file);
        free(reqs->name);
        free(reqs);
        reqs = n;
    }
    set_unref(set);
    if (ev) plat_event_free(ev);
    S.wake = NULL;
    S.wake_ctx = NULL;
}

/* ---- the rules files ------------------------------------------------------------------------------------------- */

static bool is_rules_name(const wchar_t *name) {
    int n = (int)wcslen(name);
    return (n > 5 && plat_equal_ci(name + n - 5, 5, L".yaml", 5)) || (n > 4 && plat_equal_ci(name + n - 4, 4, L".yml", 4));
}

static bool is_script_name(const wchar_t *name) {
    int n = (int)wcslen(name);
    return n > 4 && plat_equal_ci(name + n - 4, 4, L".lua", 4);
}

/* Reads at most cap bytes. NULL when the file can't be read: *err (can be NULL) gets the error. */
static char *read_bytes(const wchar_t *path, size_t cap, size_t *len, uint64_t *full_size, PlatErr *err) {
    if (err) *err = 0;
    wchar_t api[PATH_CAP + 8];
    path_for_api(api, countof(api), path);
    PlatFile *f = plat_file_open(api, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    if (!f) { if (err) *err = plat_last_error(); return NULL; }
    uint64_t size = 0;
    if (!plat_file_size(f, &size)) { if (err) *err = plat_last_error(); plat_file_close(f); return NULL; }
    size_t n = size < cap ? (size_t)size : cap;
    char *b = malloc(n + 1);
    if (b && n && !plat_file_read_all(f, b, n)) { if (err) *err = plat_last_error(); free(b); b = NULL; }
    plat_file_close(f);
    if (!b) return NULL;
    b[n] = 0;
    *len = n;
    if (full_size) *full_size = size;
    return b;
}

static void sha_hex(const void *data, size_t n, char out[65]) {
    uint8_t h[32];
    if (!plat_sha256(data, n, h)) memset(h, 0, sizeof h);
    rules_hash_hex(h, out);
}

void rules_bytes_hash(const void *data, size_t n, char out[65]) { sha_hex(data, n, out); }

/* S.lock held. The version of a rule (plan 2.3): Rule.hash, or for a rule with scripts the SHA-256 of Rule.hash
 * and the bytes hash of each script in the order of the actions. */
static void version_make(const Rule *r, uint8_t out[32]) {
    if (!has_script(r)) { memcpy(out, r->hash, 32); return; }
    char *buf = malloc(32 + 64 * (size_t)r->nact);
    if (!buf) { memset(out, 0, 32); return; }   /* never the accepted value: the dry run shows */
    memcpy(buf, r->hash, 32);
    size_t n = 32;
    for (int a = 0; a < r->nact; a++) {
        if (r->act[a].kind != RULE_ACT_SCRIPT || !r->act[a].script) continue;
        const FileState *f = file_find(r->act[a].script);
        if (f && f->script && f->present) { memcpy(buf + n, f->bytes_hash, 64); n += 64; }
    }
    if (!plat_sha256(buf, n, out)) memset(out, 0, 32);
    free(buf);
}

typedef struct Loaded {
    char name[260];
    char *text;                     /* the bytes to parse, or NULL */
    size_t len;
    char hash[65];
    int zone;
    bool script;
    bool stale;                     /* the read failed, but the file is in the listing */
} Loaded;

static char *bytes_dup(const char *b, size_t n) {
    char *c = malloc(n + 1);
    if (c) { memcpy(c, b, n); c[n] = 0; }
    return c;
}

int rules_reload(void) {
    if (!S.running) return 0;
    wchar_t api[PATH_CAP + 8];
    path_for_api(api, countof(api), S.folder);
    PlatDir *d = plat_dir_open(api, 0);
    if (!d) return -1;   /* the listing failed: no file goes away, and the set stays */
    Loaded *files = calloc(MAX_FILES, sizeof *files);
    if (!files) { plat_dir_close(d); return -1; }
    int nfiles = 0;
    PlatDirEntry e;
    while (plat_dir_next(d, &e) && nfiles < MAX_FILES) {
        if (e.attrs & PLAT_ATTR_DIRECTORY) continue;
        bool script = is_script_name(e.name);
        if (!script && !is_rules_name(e.name)) continue;
        wchar_t full[PATH_CAP];
        if (!path_join(full, PATH_CAP, S.folder, e.name)) continue;
        Loaded *l = &files[nfiles];
        u8_from_w(l->name, sizeof l->name, e.name, -1);
        l->script = script;
        PlatErr err = 0;
        l->text = read_bytes(full, RULES_MAX_FILE_BYTES + 1, &l->len, NULL, &err);
        if (!l->text) {
            if (err == PLAT_ERR_FILE_NOT_FOUND || err == PLAT_ERR_PATH_NOT_FOUND) continue;   /* it went away */
            l->stale = true;   /* a lock, a sharing violation or no access: for a moment, we hope */
        } else {
            sha_hex(l->text, l->len, l->hash);
            path_for_api(api, countof(api), full);
            l->zone = plat_zone_id(api);
        }
        nfiles++;
    }
    plat_dir_close(d);

    /* The review state of each file (plan m11-rules-engine 2.6, m11-lua-scripts 2.2 and 2.6 b). */
    bool review_notice = false, any_stale = false;
    uint64_t tick = plat_ticks_ms();
    plat_lock(&S.lock);
    /* Files arrive while an extraction runs (rules_arrival_begin) or in the time after a drop (rules_arrived). Each
     * reload in that time marks the new and changed files, so a reload in the middle does not use up the mark. */
    bool arrived = S.arrived || S.arriving > 0 || (S.arrived_until && tick < S.arrived_until);
    RuleSource arrived_src = S.arrived_src;
    uint64_t arrived_tick = S.arrived_tick;
    S.arrived = false;
    for (int i = 0; i < S.nfiles; i++) S.files[i].present = false;
    for (int i = 0; i < nfiles; i++) {
        Loaded *l = &files[i];
        FileState *f = file_add(l->name);
        if (!f) continue;
        f->present = true;
        f->script = l->script;
        if (l->stale) {
            any_stale = true;
            f->stale = true;
            if (f->text) {
                /* Use the bytes of the last read, with the same hash and review state. */
                if (!l->script) {
                    l->text = bytes_dup(f->text, f->len);
                    l->len = l->text ? f->len : 0;
                }
            } else {
                /* Not read before: present, with no rules and no new row yet. */
                f->is_new = !f->has_row;
                f->needs_review = !f->has_row || !f->reviewed[0];
            }
            continue;
        }
        f->stale = false;
        bool new_now = !f->has_row;
        bool changed_now = f->bytes_hash[0] && strcmp(f->bytes_hash, l->hash) != 0;
        if (changed_now) f->changed_tick = tick;
        f->zone = l->zone;
        snprintf(f->bytes_hash, sizeof f->bytes_hash, "%s", l->hash);
        free(f->text);
        f->text = bytes_dup(l->text, l->len);
        f->len = f->text ? l->len : 0;
        f->is_new = new_now;
        bool changed_row = false;
        if (new_now) {   /* new, and Conqueror did not make it */
            f->has_row = true;
            f->source = l->zone >= 3 ? RULE_SRC_INTERNET : RULE_SRC_LOCAL;
            f->reviewed[0] = 0;
            changed_row = true;
        } else if (l->zone >= 3 && (f->source == RULE_SRC_LOCAL || f->source == RULE_SRC_CREATED)) {
            f->source = RULE_SRC_INTERNET;   /* it got a Mark of the Web: review it again */
            f->reviewed[0] = 0;
            changed_row = true;
        }
        /* Files that came from somewhere else (rules_arrived): a reviewed local file must not keep its trust when an
         * extraction replaces it. */
        bool recent = f->changed_tick && arrived_tick >= f->changed_tick && arrived_tick - f->changed_tick <= arrival_window();
        if (arrived && (new_now || changed_now || recent)) {
            f->source = arrived_src;
            f->reviewed[0] = 0;
            f->changed_tick = 0;
            changed_row = true;
        }
        bool trusted = f->source == RULE_SRC_LOCAL || f->source == RULE_SRC_CREATED;
        f->needs_review = !f->reviewed[0] || (!trusted && strcmp(f->reviewed, f->bytes_hash) != 0);
        if (f->needs_review && !f->notified) {
            f->notified = true;
            notice_add(RULE_NOTICE_NEEDS_REVIEW, f->name, NULL);
            review_notice = true;
        }
        if (!f->needs_review) f->notified = false;
        if (changed_row) post_file_row(f, false);
    }
    if (arrived && any_stale) S.arrived = true;   /* mark the stale files when they can be read */
    int k = 0;
    for (int i = 0; i < S.nfiles; i++) {
        if (S.files[i].present) { S.files[k++] = S.files[i]; continue; }
        post_file_row(&S.files[i], true);   /* the listing does not have the file: it went away */
        free(S.files[i].text);
    }
    S.nfiles = k;
    plat_unlock(&S.lock);

    /* Parse on this thread (the command parser uses static buffers). A script is not parsed. */
    EngSet *es = calloc(1, sizeof *es);
    if (es) {
        es->refs = 1;
        for (int i = 0; i < nfiles; i++)
            if (!files[i].script && files[i].text) rules_parse_file(files[i].text, files[i].len, files[i].name, &es->rs);
        if (es->rs.count) {
            es->state = calloc((size_t)es->rs.count, sizeof *es->state);
            es->ver = calloc((size_t)es->rs.count, sizeof *es->ver);
        }
    }
    for (int i = 0; i < nfiles; i++) free(files[i].text);
    free(files);
    if (!es) return -1;

    plat_lock(&S.lock);
    if ((!es->state || !es->ver) && es->rs.count) es->rs.count = 0;   /* no memory: no rules this time */
    for (int i = 0; i < es->rs.count; i++) {
        es->state[i] = state_add(es->rs.rules[i].file, es->rs.rules[i].name);
        version_make(&es->rs.rules[i], es->ver[i]);
    }
    EngSet *old = S.set;
    S.set = es;
    S.version++;
    if (S.wake_ev) plat_event_set(S.wake_ev);
    int count = es->rs.count;
    plat_unlock(&S.lock);
    set_unref(old);
    if (review_notice) call_wake();
    return any_stale ? -1 : count;
}

bool rules_mark_created(const char *file) {
    if (!S.running || !file || !*file) return false;
    wchar_t w[PATH_CAP], full[PATH_CAP];
    w_from_u8(w, PATH_CAP, file, -1);
    if (!path_join(full, PATH_CAP, S.folder, w)) return false;
    size_t len = 0;
    char *b = read_bytes(full, RULES_MAX_FILE_BYTES + 1, &len, NULL, NULL);
    if (!b) return false;
    char h[65];
    sha_hex(b, len, h);
    free(b);
    plat_lock(&S.lock);
    FileState *f = file_add(file);
    if (f) {
        f->has_row = true;
        f->source = RULE_SRC_CREATED;
        snprintf(f->reviewed, sizeof f->reviewed, "%s", h);
        snprintf(f->bytes_hash, sizeof f->bytes_hash, "%s", h);
        f->needs_review = false;
        post_file_row(f, false);
    }
    plat_unlock(&S.lock);
    return f != NULL;
}

bool rules_import(const wchar_t *path, RuleSource source, char *name_out, int cap) {
    if (name_out && cap > 0) name_out[0] = 0;
    if (!S.running || !path || source == RULE_SRC_LOCAL || source == RULE_SRC_CREATED) return false;
    const wchar_t *leaf = leaf_w(path);
    bool script = is_script_name(leaf);
    if (!script && !is_rules_name(leaf)) return false;
    size_t len = 0;
    uint64_t size = 0;
    char *b = read_bytes(path, RULES_MAX_FILE_BYTES, &len, &size, NULL);
    if (!b) return false;
    if (size > RULES_MAX_FILE_BYTES) { free(b); return false; }

    wchar_t stem[PATH_CAP];
    wcsncpy(stem, leaf, PATH_CAP - 1);
    stem[PATH_CAP - 1] = 0;
    wchar_t *dot = wcsrchr(stem, L'.');
    wchar_t ext[8] = L".yaml";
    if (dot) { wcsncpy(ext, dot, 7); ext[7] = 0; *dot = 0; }
    bool ok = false;
    char u8name[260] = { 0 };
    for (int n = 1; n <= 100 && !ok; n++) {
        wchar_t name[PATH_CAP], full[PATH_CAP], api[PATH_CAP + 8];
        if (n == 1) _snwprintf(name, PATH_CAP, L"%ls%ls", stem, ext);
        else _snwprintf(name, PATH_CAP, L"%ls (%d)%ls", stem, n, ext);
        name[PATH_CAP - 1] = 0;
        if (!path_join(full, PATH_CAP, S.folder, name)) break;
        path_for_api(api, countof(api), full);
        PlatFile *f = plat_file_open(api, PLAT_OPEN_WRITE | PLAT_CREATE_NEW);   /* never replaces a file */
        if (!f) {
            PlatErr e = plat_last_error();
            if (e == PLAT_ERR_FILE_EXISTS || e == PLAT_ERR_ALREADY_EXISTS) continue;
            break;
        }
        ok = !len || plat_file_write_all(f, b, len);
        plat_file_close(f);
        if (!ok) { plat_delete_file(api); break; }
        u8_from_w(u8name, sizeof u8name, name, -1);
    }
    if (ok) {
        char h[65];
        sha_hex(b, len, h);
        plat_lock(&S.lock);
        FileState *f = file_add(u8name);
        if (f) {
            f->has_row = true;
            f->source = source;
            f->script = script;
            f->reviewed[0] = 0;
            snprintf(f->bytes_hash, sizeof f->bytes_hash, "%s", h);
            f->needs_review = true;
            f->notified = false;
            post_file_row(f, false);
        }
        plat_unlock(&S.lock);
        if (name_out && cap > 0) snprintf(name_out, (size_t)cap, "%s", u8name);
    }
    free(b);
    return ok;
}

bool rules_review(const char *file, const char *hash, bool on) {
    plat_lock(&S.lock);
    FileState *f = file_find(file);
    bool ok = f != NULL;
    if (f && on) {   /* only the bytes that the user saw: a file can change while the review sheet is open */
        ok = f->bytes_hash[0] && hash && !strcmp(hash, f->bytes_hash);
        if (ok) {
            snprintf(f->reviewed, sizeof f->reviewed, "%s", f->bytes_hash);
            f->needs_review = false;
            f->notified = false;
            post_file_row(f, false);
            S.version++;
            if (S.wake_ev) plat_event_set(S.wake_ev);
        }
    }
    plat_unlock(&S.lock);
    return ok;
}

static bool arrival_source_ok(RuleSource source) {
    return source != RULE_SRC_LOCAL && source != RULE_SRC_CREATED && (unsigned)source <= RULE_SRC_PEER;
}

/* Asks for a reload now (under S.lock), so that the arrival marks the files at once. */
static void arrival_reload(void) {
    notice_add(RULE_NOTICE_FOLDER_CHANGED, NULL, NULL);
}

void rules_arrival_begin(RuleSource source) {
    if (!arrival_source_ok(source)) return;
    plat_lock(&S.lock);
    S.arriving++;
    S.arrived_src = source;
    plat_unlock(&S.lock);
}

void rules_arrival_end(void) {
    plat_lock(&S.lock);
    bool ok = S.arriving > 0;
    if (ok) {
        S.arriving--;
        S.arrived = true;   /* the next reload marks the last files too */
        S.arrived_tick = 0;
        arrival_reload();
    }
    plat_unlock(&S.lock);
    if (ok) call_wake();
}

void rules_arrived(RuleSource source) {
    if (!arrival_source_ok(source)) return;
    plat_lock(&S.lock);
    S.arrived = true;
    S.arrived_src = source;
    S.arrived_tick = plat_ticks_ms();
    S.arrived_until = S.arrived_tick + arrival_window();
    arrival_reload();
    plat_unlock(&S.lock);
    call_wake();
}

bool rules_in_folder(const wchar_t *path) {
    if (!path || !S.folder[0]) return false;
    wchar_t n[PATH_CAP];
    if (!path_normalize(n, PATH_CAP, path)) return false;
    int fl = (int)wcslen(S.folder), nl = (int)wcslen(n);
    if (nl < fl || !plat_path_equal(n, fl, S.folder, fl)) return false;
    return nl == fl || n[fl] == PLAT_SEP || (fl > 0 && S.folder[fl - 1] == PLAT_SEP);
}

char *rules_script_read(const char *name, size_t *len) {
    if (len) *len = 0;
    if (!S.running || !rules_script_name_ok(name)) return NULL;
    char want[65] = "";
    plat_lock(&S.lock);
    const FileState *f = file_find(name);
    if (f && f->script && f->present && !f->needs_review) snprintf(want, sizeof want, "%s", f->bytes_hash);
    plat_unlock(&S.lock);
    if (!want[0]) return NULL;   /* not in the folder, not read, or not reviewed */
    wchar_t w[PATH_CAP], full[PATH_CAP];
    w_from_u8(w, PATH_CAP, name, -1);
    char *b = NULL;
    size_t n = 0;
    uint64_t size = 0;
    if (path_join(full, PATH_CAP, S.folder, w)) b = read_bytes(full, RULES_MAX_FILE_BYTES + 1, &n, &size, NULL);
    char h[65] = "";
    if (b) sha_hex(b, n, h);
    if (b && !strcmp(h, want)) {
        if (len) *len = n;
        return b;
    }
    free(b);
    /* The file changed after the last reload, or Conqueror can't read it: read the folder again. */
    plat_lock(&S.lock);
    notice_add(RULE_NOTICE_FOLDER_CHANGED, NULL, NULL);
    plat_unlock(&S.lock);
    call_wake();
    return NULL;
}

int rules_files(RuleFileInfo *out, int cap) {
    plat_lock(&S.lock);
    int n = 0;
    for (int i = 0; i < S.nfiles && n < cap; i++) {
        const FileState *f = &S.files[i];
        RuleFileInfo *o = &out[n++];
        memset(o, 0, sizeof *o);
        snprintf(o->name, sizeof o->name, "%s", f->name);
        o->source = f->source;
        o->needs_review = f->needs_review;
        o->is_new = f->is_new;
        o->zone = f->zone;
        o->script = f->script;
        o->stale = f->stale;
    }
    plat_unlock(&S.lock);
    return n;
}

bool rules_file_info(const char *file, RuleFileInfo *out) {
    plat_lock(&S.lock);
    const FileState *f = file_find(file);
    if (f) {
        memset(out, 0, sizeof *out);
        snprintf(out->name, sizeof out->name, "%s", f->name);
        out->source = f->source;
        out->needs_review = f->needs_review;
        out->is_new = f->is_new;
        out->zone = f->zone;
        out->script = f->script;
        out->stale = f->stale;
    }
    plat_unlock(&S.lock);
    return f != NULL;
}

/* ---- the state of each rule ------------------------------------------------------------------------------------ */

RuleStatus rules_status(const RuleSet *set, int i, char *msg, int cap) {
    if (msg && cap > 0) msg[0] = 0;
    const EngSet *es = (const EngSet *)set;
    if (!es || i < 0 || i >= set->count) return RULE_STATUS_OFF;
    const Rule *r = &set->rules[i];
    plat_lock(&S.lock);
    const FileState *f = file_find(r->file);
    const RuleState *st = state_of(es, i);
    const char *script = NULL;
    ScriptsState ss = scripts_state(r, &script);
    char smsg[200] = "";
    RuleStatus s;
    if (!f || f->needs_review) s = RULE_STATUS_NEEDS_REVIEW;
    else if (!r->enabled) s = RULE_STATUS_OFF;
    else if (ss == SCRIPTS_MISSING) {
        s = RULE_STATUS_OFF;
        snprintf(smsg, sizeof smsg, "The script %s isn't in the rules folder.", script);
    } else if (ss == SCRIPTS_UNREAD) {
        s = RULE_STATUS_OFF;
        snprintf(smsg, sizeof smsg, "Couldn't read the script %s.", script);
    } else if (ss == SCRIPTS_REVIEW) s = RULE_STATUS_NEEDS_REVIEW;
    else if ((st && st->paused) || all_paused()) s = RULE_STATUS_PAUSED;
    else {
        bool fires = false;
        for (int j = 0; j < r->ntrig; j++)
            if (r->trig[j].kind != RULE_TRIG_TRANSFER && r->trig[j].kind != RULE_TRIG_PEER) fires = true;
        s = fires ? RULE_STATUS_ON : RULE_STATUS_WAITS;
    }
    if (msg && cap > 0) {
        if (smsg[0]) snprintf(msg, (size_t)cap, "%s", smsg);
        else if (st) snprintf(msg, (size_t)cap, "%s", st->msg);
    }
    plat_unlock(&S.lock);
    return s;
}

void rules_version(const RuleSet *set, int i, uint8_t out[32]) {
    const EngSet *es = (const EngSet *)set;
    if (!es || i < 0 || i >= set->count) { memset(out, 0, 32); return; }
    memcpy(out, version_of(es, i), 32);
}

bool rules_needs_dry_run(const RuleSet *set, int i) {
    const EngSet *es = (const EngSet *)set;
    if (!es || i < 0 || i >= set->count) return false;
    const Rule *r = &set->rules[i];
    if (!r->changes_files) return false;
    char h[65];
    hex_of(es, i, h);
    plat_lock(&S.lock);
    const RuleState *st = state_of(es, i);
    bool need = !st || strcmp(st->accepted, h) != 0;
    plat_unlock(&S.lock);
    return need;
}

bool rules_pause(const char *file, const char *name, bool paused) {
    plat_lock(&S.lock);
    RuleState *st = file && name ? state_find(file, name) : NULL;
    if (st) {
        st->paused = paused;
        if (!paused) st->nring = st->ring_pos = 0;   /* a new start for the rate limit */
        post_state_row(st);
    }
    plat_unlock(&S.lock);
    return st != NULL;
}

void rules_pause_all(bool paused) { db_set_bool("rules.paused", paused); }
bool rules_paused_all(void) { return all_paused(); }

bool rules_accept(const char *file, const char *name, const uint8_t version[32]) {
    if (!file || !name || !version) return false;
    plat_lock(&S.lock);
    int ri = rule_index(S.set, file, name);
    RuleState *st = ri >= 0 ? state_of(S.set, ri) : NULL;
    /* Only the version that the dry run showed: the rule or a script can change while the sheet is open. */
    if (st && memcmp(version_of(S.set, ri), version, 32) != 0) st = NULL;
    if (st) {
        hex_of(S.set, ri, st->accepted);
        post_state_row(st);
    }
    plat_unlock(&S.lock);
    return st != NULL;
}

/* ---- runs on request and the hooks ----------------------------------------------------------------------------- */

static void request_add(const char *file, const char *name, int trigger) {
    Request *q = calloc(1, sizeof *q);
    if (!q) return;
    q->file = sdup(file);
    q->name = sdup(name);
    q->trigger = trigger;
    if (!q->file || !q->name) { free(q->file); free(q->name); free(q); return; }
    plat_lock(&S.lock);
    if (!S.running) { plat_unlock(&S.lock); free(q->file); free(q->name); free(q); return; }
    Request **p = &S.reqs;
    while (*p) p = &(*p)->next;
    *p = q;
    if (S.wake_ev) plat_event_set(S.wake_ev);
    plat_unlock(&S.lock);
}

/* The items of `paths` that match the conditions of rule ri, with the peer and the link of the event. */
static int match_paths(const Rule *r, const char *const *paths, int n, const char *peer, const char *url, char ***out) {
    *out = n > 0 ? calloc((size_t)n, sizeof **out) : NULL;
    if (!*out) return 0;
    int k = 0;
    uint64_t now = clock_now();
    for (int i = 0; i < n; i++) {
        if (!paths[i]) continue;
        wchar_t w[PATH_CAP];
        w_from_u8(w, PATH_CAP, paths[i], -1);
        PlatFileInfo fi;
        bool have = info_of(w, &fi);
        RuleItem it;
        memset(&it, 0, sizeof it);
        it.path = paths[i];
        if (have) {
            it.is_dir = (fi.attrs & PLAT_ATTR_DIRECTORY) != 0;
            it.size = fi.size;
            it.modified = fi.written;
            it.created = fi.created;
        }
        it.peer = peer;
        it.url = url;
        if (rules_match(r, &it, now)) (*out)[k++] = (char *)paths[i];
    }
    return k;
}

bool rules_fire(const char *file, const char *name, int trigger, const char *const *paths, int n) {
    if (!file || !name) return false;
    EngSet *es = (EngSet *)rules_acquire();
    if (!es) return false;
    int ri = rule_index(es, file, name);
    bool ok = false;
    if (ri >= 0) {
        const Rule *r = &es->rs.rules[ri];
        if (paths && n > 0) {
            char **m;
            int k = match_paths(r, paths, n, NULL, NULL, &m);
            if (k) ok = push_run(es, ri, trigger, (const char *const *)m, k, 0, NULL, NULL);
            free(m);
        } else if (in_trigger(r, trigger)) {
            request_add(file, name, trigger);   /* the rules thread lists the folder */
            ok = true;
        } else {
            ok = push_run(es, ri, trigger, NULL, 0, 0, NULL, NULL);
        }
    }
    rules_release(&es->rs);
    return ok;
}

static bool peer_ok(const RuleTrigger *t, const char *peer) {
    return !t->peer || (peer && !_stricmp(t->peer, peer));
}

static void hook(RuleTriggerKind kind, const wchar_t *const *wpaths, int n, const char *peer, const char *url) {
    EngSet *es = (EngSet *)rules_acquire();
    if (!es) return;
    char **u8 = n > 0 ? calloc((size_t)n, sizeof *u8) : NULL;
    for (int i = 0; u8 && i < n; i++) u8[i] = wpaths[i] ? u8_dup_w(wpaths[i]) : NULL;
    for (int i = 0; i < es->rs.count; i++) {
        const Rule *r = &es->rs.rules[i];
        bool fires = false;
        for (int j = 0; j < r->ntrig && !fires; j++)
            fires = r->trig[j].kind == kind && (kind == RULE_TRIG_DOWNLOAD || peer_ok(&r->trig[j], peer));
        if (!fires) continue;
        if (kind == RULE_TRIG_PEER) { push_run(es, i, kind, NULL, 0, 0, peer, NULL); continue; }
        if (!u8) continue;
        char **m;
        int k = match_paths(r, (const char *const *)u8, n, peer, url, &m);
        if (k) push_run(es, i, kind, (const char *const *)m, k, 0, peer, url);
        free(m);
    }
    for (int i = 0; u8 && i < n; i++) free(u8[i]);
    free(u8);
    rules_release(&es->rs);
}

void rules_on_download_finished(const wchar_t *path, const char *url) {
    if (path) hook(RULE_TRIG_DOWNLOAD, &path, 1, NULL, url);
}
void rules_on_transfer_received(const wchar_t *const *paths, int n, const char *peer) {
    if (paths && n > 0) hook(RULE_TRIG_TRANSFER, paths, n, peer, NULL);
}
void rules_on_peer_online(const char *peer) {
    if (peer && *peer) hook(RULE_TRIG_PEER, NULL, 0, peer, NULL);
}

/* ---- the run log ----------------------------------------------------------------------------------------------- */

typedef struct ReadJob { RuleLogRow *rows; RuleLogItemRow *items; int cap, n; int64_t run_id; } ReadJob;

static void col_text(sqlite3_stmt *st, int c, char *out, size_t cap) {
    const unsigned char *t = sqlite3_column_text(st, c);
    snprintf(out, cap, "%s", t ? (const char *)t : "");
}

static bool read_runs_job(sqlite3 *db, void *ctx) {
    ReadJob *j = ctx;
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "SELECT id, file, name, trigger, outcome, items, done, failed, message, started_at, "
                               "finished_at FROM rule_runs ORDER BY id DESC LIMIT ?", -1, &st, NULL) != SQLITE_OK)
        return true;   /* a read: nothing to roll back */
    sqlite3_bind_int(st, 1, j->cap);
    while (j->n < j->cap && sqlite3_step(st) == SQLITE_ROW) {
        RuleLogRow *r = &j->rows[j->n++];
        memset(r, 0, sizeof *r);
        r->id = sqlite3_column_int64(st, 0);
        col_text(st, 1, r->file, sizeof r->file);
        col_text(st, 2, r->name, sizeof r->name);
        col_text(st, 3, r->trigger, sizeof r->trigger);
        col_text(st, 4, r->outcome, sizeof r->outcome);
        r->items = sqlite3_column_int(st, 5);
        r->done = sqlite3_column_int(st, 6);
        r->failed = sqlite3_column_int(st, 7);
        col_text(st, 8, r->message, sizeof r->message);
        r->started_at = sqlite3_column_int64(st, 9);
        r->finished_at = sqlite3_column_int64(st, 10);
    }
    sqlite3_finalize(st);
    return true;
}

int rules_log_read(RuleLogRow *out, int cap) {
    if (!out || cap <= 0) return 0;
    ReadJob j = { out, NULL, cap, 0, 0 };
    db_call(read_runs_job, &j);
    return j.n;
}

static bool read_items_job(sqlite3 *db, void *ctx) {
    ReadJob *j = ctx;
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "SELECT action, src_path, dst_path, outcome, error_code FROM rule_run_items "
                               "WHERE run_id = ? ORDER BY rowid LIMIT ?", -1, &st, NULL) != SQLITE_OK)
        return true;
    sqlite3_bind_int64(st, 1, j->run_id);
    sqlite3_bind_int(st, 2, j->cap);
    while (j->n < j->cap && sqlite3_step(st) == SQLITE_ROW) {
        RuleLogItemRow *r = &j->items[j->n++];
        memset(r, 0, sizeof *r);
        col_text(st, 0, r->action, sizeof r->action);
        col_text(st, 1, r->src, sizeof r->src);
        col_text(st, 2, r->dst, sizeof r->dst);
        col_text(st, 3, r->outcome, sizeof r->outcome);
        r->error = (uint32_t)sqlite3_column_int64(st, 4);
    }
    sqlite3_finalize(st);
    return true;
}

int rules_log_items(int64_t run_id, RuleLogItemRow *out, int cap) {
    if (!out || cap <= 0) return 0;
    ReadJob j = { NULL, out, cap, 0, run_id };
    db_call(read_items_job, &j);
    return j.n;
}
