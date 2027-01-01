/* db.c: saved state in SQLite. See db.h for the rules callers rely on. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "db.h"
#include "util.h"

#include "plat/plat.h"
#include "plat/plat_fileop.h"
#include "plat/plat_paths.h"

/* Forward-only. Append; never edit a migration that has shipped. */
typedef struct Migration { int version; const char *name; const char *sql; } Migration;
static const Migration migrations[] = {
    { 1, "settings",
      "CREATE TABLE settings ("
      "  key        TEXT    PRIMARY KEY,"
      "  value      TEXT    NOT NULL,"
      "  updated_at INTEGER NOT NULL"
      ") WITHOUT ROWID;" },
    { 2, "favorites",
      /* pinned folders now, pinned searches later (kind 'search' with query_json) */
      "CREATE TABLE favorites ("
      "  id           INTEGER PRIMARY KEY,"
      "  kind         TEXT    NOT NULL CHECK (kind IN ('folder', 'search')),"
      "  label        TEXT    NOT NULL,"
      "  norm_path    TEXT,"
      "  display_path TEXT,"
      "  query_json   TEXT,"
      "  position     INTEGER NOT NULL,"
      "  created_at   INTEGER NOT NULL"
      ");"
      "CREATE INDEX idx_favorites_kind_pos ON favorites(kind, position);" },
    { 3, "session",
      /* the open tabs (list 'open', one 'active') and the closed ones (list 'closed', newest last), each with
       * its history. sort, view_mode and search_sort hold FsSort and ViewMode values: keep those append-only. */
      "CREATE TABLE session_tabs ("
      "  id         INTEGER PRIMARY KEY,"
      "  list       TEXT    NOT NULL CHECK (list IN ('open', 'closed')),"
      "  position   INTEGER NOT NULL,"
      "  active     INTEGER NOT NULL DEFAULT 0,"
      "  hist_pos   INTEGER NOT NULL,"
      "  sort       INTEGER NOT NULL,"
      "  sort_desc  INTEGER NOT NULL,"
      "  view_mode  INTEGER NOT NULL"
      ");"
      "CREATE TABLE session_visits ("
      "  tab_id      INTEGER NOT NULL REFERENCES session_tabs(id) ON DELETE CASCADE,"
      "  seq         INTEGER NOT NULL,"
      "  kind        TEXT    NOT NULL CHECK (kind IN ('home', 'thispc', 'dir')),"
      "  path        TEXT,"
      "  focus       TEXT    NOT NULL DEFAULT '',"
      "  scroll      REAL    NOT NULL DEFAULT -1,"
      "  search      TEXT    NOT NULL DEFAULT '',"
      "  content     INTEGER NOT NULL DEFAULT 0,"
      "  search_sort INTEGER NOT NULL DEFAULT 0,"
      "  search_desc INTEGER NOT NULL DEFAULT 0,"
      "  PRIMARY KEY (tab_id, seq)"
      ") WITHOUT ROWID;" },
    { 4, "saved_views",
      /* norm_path: the folder, normalised and lower-cased ('' for all folders). sort and view_mode hold FsSort
       * and ViewMode values. group_by and density are kept for when the app has them. */
      "CREATE TABLE saved_views ("
      "  id           INTEGER PRIMARY KEY,"
      "  scope        TEXT    NOT NULL CHECK (scope IN ('folder', 'subtree', 'global')),"
      "  norm_path    TEXT    NOT NULL DEFAULT '',"
      "  display_path TEXT    NOT NULL DEFAULT '',"
      "  view_mode    INTEGER NOT NULL,"

      "  sort         INTEGER NOT NULL,"
      "  sort_desc    INTEGER NOT NULL,"
      "  group_by     TEXT    NOT NULL DEFAULT 'none',"
      "  density      TEXT    NOT NULL DEFAULT 'standard',"
      "  columns_json TEXT    NOT NULL,"
      "  updated_at   INTEGER NOT NULL,"
      "  UNIQUE (scope, norm_path)"
      ");" },
    { 5, "history",
      /* Recent locations, searches and commands, newest by used_at (Unix ms). norm is what makes two entries the
       * same: the lower-cased path or search, the command as typed. Each kind keeps its newest 100. */
      "CREATE TABLE history ("
      "  kind    TEXT    NOT NULL CHECK (kind IN ('location', 'search', 'command')),"
      "  norm    TEXT    NOT NULL,"
      "  value   TEXT    NOT NULL,"
      "  used_at INTEGER NOT NULL,"
      "  uses    INTEGER NOT NULL DEFAULT 1,"
      "  PRIMARY KEY (kind, norm)"
      ") WITHOUT ROWID;"
      "CREATE INDEX history_recent ON history (kind, used_at DESC);" },
    { 6, "watch_history",
      /* How far each video was played (watch.c). volume_id is the volume serial in hex, file_id its 64-bit file
       * ID; both NULL where there's no ID and norm_path (lower-cased) is the identity. file_size and mtime_utc
       * (FILETIME) tell a replaced file from the one watched. A write carries session_seq and loses to a row
       * with a newer one, so an old player closing late can't overwrite a newer session. */
      "CREATE TABLE watch_history ("
      "  id              INTEGER PRIMARY KEY,"
      "  volume_id       TEXT,"
      "  file_id         INTEGER,"
      "  norm_path       TEXT    NOT NULL,"
      "  file_size       INTEGER NOT NULL,"
      "  mtime_utc       INTEGER NOT NULL,"
      "  position_ms     INTEGER NOT NULL DEFAULT 0,"
      "  duration_ms     INTEGER,"
      "  completed       INTEGER NOT NULL DEFAULT 0,"
      "  last_player     TEXT    CHECK (last_player IN ('mpv', 'vlc')),"
      "  session_seq     INTEGER NOT NULL DEFAULT 0,"
      "  last_watched_at INTEGER NOT NULL,"
      "  created_at      INTEGER NOT NULL"
      ");"
      "CREATE INDEX idx_watch_vol_file ON watch_history (volume_id, file_id);"
      "CREATE INDEX idx_watch_norm_path ON watch_history (norm_path);"
      "CREATE INDEX idx_watch_recent ON watch_history (last_watched_at DESC);" },
    { 7, "media_cache",
      /* Video durations read from the property system (media.c): a disposable cache, separate from watch_history,
       * emptied by Clear thumbnails. A row is used only while file_size and mtime_utc still match; duration_ms
       * NULL means the file had none to give, so it isn't asked again until it changes. */
      "CREATE TABLE media_cache ("
      "  norm_path   TEXT    PRIMARY KEY,"
      "  file_size   INTEGER NOT NULL,"
      "  mtime_utc   INTEGER NOT NULL,"
      "  duration_ms INTEGER,"
      "  read_at     INTEGER NOT NULL"
      ") WITHOUT ROWID;"
      "CREATE INDEX idx_media_read ON media_cache (read_at);" },
    { 8, "global search folders",
      "CREATE TABLE search_roots ("
      "  norm_path TEXT PRIMARY KEY,"
      "  display_path TEXT NOT NULL"
      ") WITHOUT ROWID;" },
    { 9, "session view state",
      "ALTER TABLE session_tabs ADD COLUMN view_widths TEXT;"
      "ALTER TABLE session_visits ADD COLUMN continue_watching INTEGER NOT NULL DEFAULT 0;"
      "ALTER TABLE session_visits ADD COLUMN last_watched INTEGER NOT NULL DEFAULT 0;" },
    { 10, "tabs in transit",
      "ALTER TABLE session_tabs ADD COLUMN move_token TEXT;"
      "ALTER TABLE session_tabs ADD COLUMN move_started INTEGER;"
      "CREATE UNIQUE INDEX idx_session_move ON session_tabs(move_token) WHERE move_token IS NOT NULL;" },
    { 11, "folder sizes",
      /* Folder totals (sizes.c): a disposable cache. The key is the volume serial number and the file ID of
       * the folder. Only complete and partial totals are written. */
      "CREATE TABLE folder_sizes ("
      "  volume INTEGER NOT NULL, folder_id INTEGER NOT NULL, path TEXT NOT NULL,"
      "  bytes INTEGER NOT NULL, files INTEGER NOT NULL, folders INTEGER NOT NULL, skipped INTEGER NOT NULL,"
      "  duration_ms INTEGER NOT NULL, calculated_at INTEGER NOT NULL, stale INTEGER NOT NULL DEFAULT 0,"
      "  PRIMARY KEY (volume, folder_id)) WITHOUT ROWID;"
      "CREATE INDEX idx_folder_sizes_when ON folder_sizes (calculated_at);" },
    { 12, "rules",
      /* The rules engine (rules_engine.c). rule_files: where each rules file came from and the SHA-256 of its
       * bytes when the user turned it on (NULL: it needs review). rule_state: pause and the accepted hash of
       * each rule. rule_runs and rule_run_items: the run log, the newest 1000 runs and 200 items of each run. */
      "CREATE TABLE rule_files ("
      "  file TEXT PRIMARY KEY,"
      "  source TEXT NOT NULL CHECK (source IN ('local','created','internet','download','archive','peer')),"
      "  reviewed_hash TEXT,"
      "  added_at INTEGER NOT NULL);"
      "CREATE TABLE rule_state ("
      "  file TEXT NOT NULL, name TEXT NOT NULL,"
      "  paused INTEGER NOT NULL DEFAULT 0,"
      "  accepted_hash TEXT,"
      "  updated_at INTEGER NOT NULL,"
      "  PRIMARY KEY (file, name));"
      "CREATE TABLE rule_runs ("
      "  id INTEGER PRIMARY KEY, file TEXT NOT NULL, name TEXT NOT NULL,"
      "  trigger TEXT NOT NULL,"
      "  outcome TEXT NOT NULL CHECK (outcome IN ('done','partial','failed','declined','paused','missed','nothing')),"
      "  items INTEGER NOT NULL DEFAULT 0, done INTEGER NOT NULL DEFAULT 0, failed INTEGER NOT NULL DEFAULT 0,"
      "  message TEXT, started_at INTEGER NOT NULL, finished_at INTEGER);"
      "CREATE INDEX idx_rule_runs_started ON rule_runs(started_at DESC);"
      "CREATE TABLE rule_run_items ("
      "  run_id INTEGER NOT NULL REFERENCES rule_runs(id) ON DELETE CASCADE,"
      "  action TEXT NOT NULL, src_path TEXT, dst_path TEXT,"
      "  outcome TEXT NOT NULL CHECK (outcome IN ('done','skipped','failed')), error_code INTEGER);"
      "CREATE INDEX idx_rule_run_items_run ON rule_run_items(run_id);" },
    { 13, "folder icons",
      /* The icon a person gave a folder in Conqueror (icons.c): "lib:<colour>/<emblem>", "win:<library>/<number>", or "file:<path>" of a
       * picture copied into the state folder. path: the normalised full path. */
      "CREATE TABLE folder_icons ("
      "  path       TEXT    PRIMARY KEY COLLATE NOCASE,"
      "  spec       TEXT    NOT NULL,"
      "  updated_at INTEGER NOT NULL"
      ") WITHOUT ROWID;" },
    { 14, "tags and smart folders",
      /* Tags and color labels (tags.c). volume_id is the volume serial in hex and file_id the 64-bit file ID; both
       * NULL where there is no ID. norm_path is the lower-case full path ('' when a different item has it now).
       * label: 0 none, 1 red, 2 orange, 3 yellow, 4 green, 5 blue, 6 purple, 7 gray. tags: "Work;Urgent".
       * smart_folders: a saved search shown in the sidebar; folder '' is all the search folders (Home). */
      "CREATE TABLE file_tags ("
      "  id         INTEGER PRIMARY KEY,"
      "  volume_id  TEXT,"
      "  file_id    INTEGER,"
      "  norm_path  TEXT    NOT NULL,"
      "  label      INTEGER NOT NULL DEFAULT 0,"
      "  tags       TEXT    NOT NULL DEFAULT '',"
      "  updated_at INTEGER NOT NULL"
      ");"
      "CREATE INDEX idx_tags_vol_file ON file_tags (volume_id, file_id);"
      "CREATE INDEX idx_tags_norm_path ON file_tags (norm_path);"
      "CREATE TABLE smart_folders ("
      "  name       TEXT    PRIMARY KEY COLLATE NOCASE,"
      "  folder     TEXT    NOT NULL DEFAULT '',"
      "  query      TEXT    NOT NULL,"
      "  created_at INTEGER NOT NULL"
      ") WITHOUT ROWID;" },
    { 15, "workspaces and plugins",
      /* Workspaces (workspace.c): a named set of tabs, the split view and the panes. workspace_tabs.position -1 is the
       * second pane. kind: 'home', 'thispc' or 'dir'. view_widths: the column widths, "320,170,...".
       * Plugins (plugins.c): plugin_trust.how is 'version', 'publisher', 'created' or 'off', for the digest of the
       * files. plugin_publishers: the signing keys that the user trusts (base64 of X|Y). plugin_accepted: the digest
       * that the dry run of a plugin command showed and the user ran. */
      "CREATE TABLE workspaces ("
      "  name       TEXT    PRIMARY KEY COLLATE NOCASE,"
      "  active     INTEGER NOT NULL DEFAULT 0,"
      "  split      INTEGER NOT NULL DEFAULT 0,"
      "  pane       INTEGER NOT NULL DEFAULT 0,"
      "  sidebar    INTEGER NOT NULL DEFAULT 1,"
      "  preview    INTEGER NOT NULL DEFAULT 0,"
      "  sidebar_w  REAL    NOT NULL DEFAULT 0,"
      "  preview_w  REAL    NOT NULL DEFAULT 0,"
      "  created_at INTEGER NOT NULL,"
      "  updated_at INTEGER NOT NULL"
      ") WITHOUT ROWID;"
      "CREATE TABLE workspace_tabs ("
      "  workspace   TEXT    NOT NULL COLLATE NOCASE,"
      "  position    INTEGER NOT NULL,"
      "  kind        TEXT    NOT NULL,"
      "  path        TEXT,"
      "  sort        INTEGER NOT NULL DEFAULT 0,"
      "  sort_desc   INTEGER NOT NULL DEFAULT 0,"
      "  view_mode   INTEGER NOT NULL DEFAULT 0,"
      "  view_widths TEXT    NOT NULL DEFAULT '',"
      "  PRIMARY KEY (workspace, position)"
      ") WITHOUT ROWID;"
      "CREATE TABLE plugin_trust ("
      "  plugin     TEXT    PRIMARY KEY,"
      "  digest     TEXT    NOT NULL,"
      "  how        TEXT    NOT NULL,"
      "  updated_at INTEGER NOT NULL"
      ") WITHOUT ROWID;"
      "CREATE TABLE plugin_publishers ("
      "  key        TEXT    PRIMARY KEY,"
      "  name       TEXT    NOT NULL,"
      "  added_at   INTEGER NOT NULL"
      ") WITHOUT ROWID;"
      "CREATE TABLE plugin_accepted ("
      "  plugin     TEXT    NOT NULL,"
      "  command    TEXT    NOT NULL,"
      "  digest     TEXT    NOT NULL,"
      "  PRIMARY KEY (plugin, command)"
      ") WITHOUT ROWID;" },
    { 16, "repositories",
      /* The Git repositories that a tab opened, for Home (repos.c). norm: the root in lower case. Times are ms since
       * 1970. removed_at: the user removed it from the list; a later used_at brings it back. */
      "CREATE TABLE repositories ("
      "  norm       TEXT    PRIMARY KEY,"
      "  root       TEXT    NOT NULL,"
      "  used_at    INTEGER NOT NULL DEFAULT 0,"
      "  removed_at INTEGER NOT NULL DEFAULT 0"
      ") WITHOUT ROWID;" },
    { 17, "photo_cache"   /* 16: the table of repositories */,
      /* Ratings, picture sizes and photo dates (photo.c): a disposable cache, emptied by Clear thumbnails. A row is used
       * only while file_size and mtime_utc still match. 0: the file had no value. taken_utc: a file time. */
      "CREATE TABLE photo_cache ("
      "  volume    INTEGER NOT NULL,"
      "  file_id   INTEGER NOT NULL,"
      "  file_size INTEGER NOT NULL,"
      "  mtime_utc INTEGER NOT NULL,"
      "  stars     INTEGER NOT NULL DEFAULT 0,"
      "  width     INTEGER NOT NULL DEFAULT 0,"
      "  height    INTEGER NOT NULL DEFAULT 0,"
      "  taken_utc INTEGER NOT NULL DEFAULT 0,"
      "  read_at   INTEGER NOT NULL,"
      "  PRIMARY KEY (volume, file_id)"
      ") WITHOUT ROWID;" },
    { 18, "storage_graph",
      /* The storage graph (storescan.c). key: "vol:<volume>", "dir:<volume>:<file id>" or "pc". Times are unix seconds.
       * source: 0 an estimate from the file dates, 1 a recorded value. storage_parts: the size of a subfolder each time
       * that it changed (name '': the files directly in the folder). */
      "CREATE TABLE storage_points ("
      "  key    TEXT    NOT NULL,"
      "  at     INTEGER NOT NULL,"
      "  used   INTEGER NOT NULL,"
      "  total  INTEGER NOT NULL DEFAULT 0,"
      "  files  INTEGER NOT NULL DEFAULT 0,"
      "  source INTEGER NOT NULL DEFAULT 1,"
      "  PRIMARY KEY (key, at)"
      ") WITHOUT ROWID;"
      "CREATE TABLE storage_parts ("
      "  key   TEXT    NOT NULL,"
      "  at    INTEGER NOT NULL,"
      "  name  TEXT    NOT NULL,"
      "  bytes INTEGER NOT NULL,"
      "  delta INTEGER NOT NULL,"
      "  PRIMARY KEY (key, at, name)"
      ") WITHOUT ROWID;"
      "CREATE TABLE storage_places ("
      "  key        TEXT    PRIMARY KEY,"
      "  path       TEXT    NOT NULL,"
      "  tracked    INTEGER NOT NULL DEFAULT 0,"
      "  size_limit INTEGER NOT NULL DEFAULT 0,"
      "  scanned_at INTEGER NOT NULL DEFAULT 0,"
      "  seen_at    INTEGER NOT NULL DEFAULT 0"
      ") WITHOUT ROWID;"
      "CREATE TABLE storage_notes ("
      "  key  TEXT    NOT NULL,"
      "  at   INTEGER NOT NULL,"
      "  text TEXT    NOT NULL,"
      "  PRIMARY KEY (key, at)"
      ") WITHOUT ROWID;" },
    { 19, "disk_history",
      /* The history of the disks (disks_hist.c). disk: the key of disk_key. at: milliseconds. -1: not known. */
      "CREATE TABLE disk_layouts ("
      "  disk TEXT    NOT NULL,"
      "  at   INTEGER NOT NULL,"
      "  json TEXT    NOT NULL,"
      "  PRIMARY KEY (disk, at)"
      ") WITHOUT ROWID;"
      "CREATE TABLE disk_health ("
      "  disk              TEXT    NOT NULL,"
      "  at                INTEGER NOT NULL,"
      "  level             INTEGER NOT NULL,"
      "  celsius           INTEGER NOT NULL,"
      "  wear_percent      INTEGER NOT NULL,"
      "  life_left_percent INTEGER NOT NULL,"
      "  hours             INTEGER NOT NULL,"
      "  starts            INTEGER NOT NULL,"
      "  bad_sectors       INTEGER NOT NULL,"
      "  media_errors      INTEGER NOT NULL,"
      "  cable_errors      INTEGER NOT NULL,"
      "  unsafe_stops      INTEGER NOT NULL,"
      "  bytes_written     INTEGER NOT NULL,"
      "  bytes_read        INTEGER NOT NULL,"
      "  PRIMARY KEY (disk, at)"
      ") WITHOUT ROWID;"
      "CREATE TABLE disk_speed ("
      "  id     INTEGER PRIMARY KEY,"
      "  disk   TEXT    NOT NULL,"
      "  at     INTEGER NOT NULL,"
      "  model  TEXT    NOT NULL,"
      "  kind   TEXT    NOT NULL,"
      "  block  INTEGER NOT NULL,"
      "  depth  INTEGER NOT NULL,"
      "  rate   INTEGER NOT NULL,"
      "  iops   INTEGER NOT NULL,"
      "  us_avg INTEGER NOT NULL,"
      "  us_99  INTEGER NOT NULL"
      ");" },
    { 20, "disk_jobs",
      /* The log of the disk jobs (disks_hist.c). ended 0 and result '': the job has no end yet, or Conqueror closed during it. */
      "CREATE TABLE disk_jobs ("
      "  id     INTEGER PRIMARY KEY,"
      "  at     INTEGER NOT NULL,"
      "  ended  INTEGER NOT NULL DEFAULT 0,"
      "  disk   TEXT    NOT NULL,"
      "  title  TEXT    NOT NULL,"
      "  steps  TEXT    NOT NULL,"
      "  result TEXT    NOT NULL DEFAULT '',"
      "  detail TEXT    NOT NULL DEFAULT ''"
      ");" },
    { 21, "panes",
      /* The panes of the file area (panes.c). pane: the number of the pane of a tab. session_tabs.active is 1 for the tab on the
       * screen of a pane, and 2 for that of the pane with the focus. session_layout has one row: the layout as text. In a workspace,
       * panes is the layout ('': one pane) and is_open the tab on the screen of its pane. An older workspace has split = 1 and the
       * second pane at position -1. */
      "ALTER TABLE session_tabs ADD COLUMN pane INTEGER NOT NULL DEFAULT 0;"
      "CREATE TABLE session_layout ("
      "  id    INTEGER PRIMARY KEY CHECK (id = 1),"
      "  panes TEXT    NOT NULL"
      ");"
      "ALTER TABLE workspaces ADD COLUMN panes TEXT NOT NULL DEFAULT '';"
      "ALTER TABLE workspace_tabs ADD COLUMN pane INTEGER NOT NULL DEFAULT 0;"
      "ALTER TABLE workspace_tabs ADD COLUMN is_open INTEGER NOT NULL DEFAULT 0;" },
};


#define LATEST (migrations[countof(migrations) - 1].version)

typedef struct Job {
    struct Job *next;
    DbJob fn;
    void *ctx;
    void (*done)(void *ctx);
    bool ok;
    bool *result, *finished;        /* db_call's, NULL for db_post */
} Job;

typedef struct Setting { char *key, *val; bool dirty, sent; } Setting;   /* val NULL: unset, to be deleted. sent: written, but not committed */

static struct {
    DbStatus status;
    sqlite3 *db;
    wchar_t file[1024];
    char problem[512];
    int version;
    bool is_new;                    /* the file had no version: this run made it */

    PlatThread *thread;
    PlatLock lock;                  /* the queue, quit and finished flags */
    PlatCond wake;                  /* work queued, or quit */
    PlatCond idle;                  /* a batch finished */
    Job *head, *tail;
    bool quit;

    PlatLock slock;                 /* the settings cache */
    Setting *set;
    int set_count, set_cap;
    bool settings_queued;           /* a settings job is waiting to run */
} D = { .lock = PLAT_LOCK_INIT, .slock = PLAT_LOCK_INIT, .wake = PLAT_COND_INIT, .idle = PLAT_COND_INIT };

int64_t db_now(void) {
    uint64_t t = plat_time_now();
    return (int64_t)((t - PLAT_FILETIME_UNIX_EPOCH) / PLAT_FILETIME_PER_MS);
}

DbStatus       db_status(void) { return D.status; }
const char    *db_problem(void) { return D.problem; }
const wchar_t *db_file(void) { return D.file; }
int            db_schema_version(void) { return D.version; }
int            db_schema_latest(void) { return LATEST; }

/* ---- opening ---- */

static bool is_damage(int rc) { rc &= 0xff; return rc == SQLITE_CORRUPT || rc == SQLITE_NOTADB; }

/* The first column of the first row, as text. */
static int query_text(sqlite3 *db, const char *sql, char *out, size_t cap) {
    sqlite3_stmt *st;
    out[0] = 0;
    int rc = sqlite3_prepare_v2(db, sql, -1, &st, NULL);
    if (rc != SQLITE_OK) return rc;
    rc = sqlite3_step(st);
    if (rc == SQLITE_ROW) {
        const unsigned char *t = sqlite3_column_text(st, 0);
        if (t) snprintf(out, cap, "%s", (const char *)t);
        rc = SQLITE_OK;
    } else if (rc == SQLITE_DONE) {
        rc = SQLITE_OK;
    }
    sqlite3_finalize(st);
    return rc;
}

static int read_version(sqlite3 *db, int *version) {
    *version = 0;
    int rc = sqlite3_exec(db, "CREATE TABLE IF NOT EXISTS schema_migrations ("
                              "  version INTEGER PRIMARY KEY, name TEXT NOT NULL, applied_at INTEGER NOT NULL)",
                          NULL, NULL, NULL);
    if (rc != SQLITE_OK && sqlite3_db_readonly(db, "main") != 1) return rc;
    char v[32];
    rc = query_text(db, "SELECT max(version) FROM schema_migrations", v, sizeof v);
    if (rc != SQLITE_OK) return sqlite3_db_readonly(db, "main") == 1 ? SQLITE_OK : rc;   /* read-only, no table yet */
    *version = atoi(v);
    return SQLITE_OK;
}

/* Applies what's missing, all or nothing. A newer file than this build knows is left as it is. */
static int migrate(sqlite3 *db, int *version) {
    if (*version >= LATEST) return SQLITE_OK;
    int rc = sqlite3_exec(db, "BEGIN IMMEDIATE", NULL, NULL, NULL);
    if (rc != SQLITE_OK) return rc;
    /* A second process that started at the same moment can have done it while this one waited. */
    char now[32];
    if (query_text(db, "SELECT max(version) FROM schema_migrations", now, sizeof now) == SQLITE_OK && atoi(now) > *version)
        *version = atoi(now);
    if (*version >= LATEST) return sqlite3_exec(db, "COMMIT", NULL, NULL, NULL);
    for (int i = 0; i < countof(migrations) && rc == SQLITE_OK; i++) {
        const Migration *m = &migrations[i];
        if (m->version <= *version) continue;
        rc = sqlite3_exec(db, m->sql, NULL, NULL, NULL);
        if (rc != SQLITE_OK) break;
        sqlite3_stmt *st;
        rc = sqlite3_prepare_v2(db, "INSERT INTO schema_migrations (version, name, applied_at) VALUES (?, ?, ?)",
                                -1, &st, NULL);
        if (rc != SQLITE_OK) break;
        sqlite3_bind_int(st, 1, m->version);
        sqlite3_bind_text(st, 2, m->name, -1, SQLITE_STATIC);
        sqlite3_bind_int64(st, 3, db_now());
        rc = sqlite3_step(st) == SQLITE_DONE ? SQLITE_OK : sqlite3_errcode(db);
        sqlite3_finalize(st);
    }
    if (rc == SQLITE_OK) rc = sqlite3_exec(db, "COMMIT", NULL, NULL, NULL);
    if (rc != SQLITE_OK) { sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL); return rc; }
    *version = LATEST;
    return SQLITE_OK;
}

/* A share has one form now, "\\server\share" (path_normalize), and the key of a remote folder is its address. Older versions also saved
 * "\\server\share\" and keys with the current folder before the address: those rows get the new form, once for each file. */
#define OLD_SHARE(c) c " LIKE '\\\\_%\\' AND " c " NOT LIKE '\\\\?\\%' AND " c " NOT LIKE '\\\\.\\%'"
#define CUT(c) c " = rtrim(" c ", char(92))"   /* the backslash */
static void one_path_form(sqlite3 *db) {
    char done[8];
    if (query_text(db, "SELECT value FROM settings WHERE key = 'paths.form'", done, sizeof done) != SQLITE_OK || done[0]) return;
    if (sqlite3_exec(db, "BEGIN IMMEDIATE", NULL, NULL, NULL) != SQLITE_OK) return;
    int rc = sqlite3_exec(db,
        "UPDATE OR REPLACE saved_views SET " CUT("norm_path") ", " CUT("display_path") " WHERE " OLD_SHARE("norm_path") ";"
        "UPDATE OR REPLACE history SET " CUT("norm") ", " CUT("value") " WHERE kind = 'location' AND " OLD_SHARE("norm") ";"
        "UPDATE favorites SET " CUT("norm_path") ", " CUT("display_path") " WHERE kind = 'folder' AND " OLD_SHARE("display_path") ";"
        "UPDATE session_visits SET " CUT("path") " WHERE " OLD_SHARE("path") ";"
        "UPDATE workspace_tabs SET " CUT("path") " WHERE " OLD_SHARE("path") ";"
        "UPDATE smart_folders SET " CUT("folder") " WHERE " OLD_SHARE("folder") ";"
        "UPDATE OR REPLACE saved_views SET norm_path = display_path WHERE display_path LIKE '%_://%' AND norm_path NOT LIKE '%://%';"
        "UPDATE OR REPLACE history SET norm = value WHERE kind = 'location' AND value LIKE '%_://%' AND norm <> value;"
        "INSERT OR REPLACE INTO settings (key, value, updated_at) VALUES ('paths.form', '1', 0)", NULL, NULL, NULL);
    if (rc != SQLITE_OK || sqlite3_exec(db, "COMMIT", NULL, NULL, NULL) != SQLITE_OK) sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL);
}

static bool on_network(const wchar_t *file) {
    if (path_is_unc(file)) return true;
    wchar_t root[PLAT_PATH_MAX];
    return plat_drive_root(file, root, PLAT_PATH_MAX) && plat_drive_type(root) == PLAT_DRIVE_REMOTE;
}

typedef enum Opened { OPENED, DAMAGED, READ_ONLY, NEWER, FAILED } Opened;

/* Opens and checks the file. *db is set whenever there is a connection, so READ_ONLY and NEWER can still
 * be copied from, and every outcome but OPENED leaves the caller to close it. */
static Opened open_file(const wchar_t *file, sqlite3 **db, int *rc_out) {
    char u8[sizeof D.file * 3 / sizeof(wchar_t)];
    u8_from_w(u8, sizeof u8, file, -1);
    *db = NULL;
    int rc = sqlite3_open_v2(u8, db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_EXRESCODE, NULL);
    *rc_out = rc;
    if (rc != SQLITE_OK) return is_damage(rc) ? DAMAGED : FAILED;
    sqlite3_busy_timeout(*db, 5000);      /* a second Conqueror window writing at the same moment */
    bool ro = sqlite3_db_readonly(*db, "main") == 1;

    char out[64];
    if (!ro) {
        /* WAL shares memory through a -shm file, which a network folder can't do safely (sqlite.org/wal.html):
         * a redirected %LOCALAPPDATA% or a state folder on a share gets an ordinary rollback journal. */
        const char *mode = on_network(file) ? "PRAGMA journal_mode=DELETE" : "PRAGMA journal_mode=WAL";
        rc = query_text(*db, mode, out, sizeof out);   /* also the first read of the file */
        if (rc != SQLITE_OK) { *rc_out = rc; return is_damage(rc) ? DAMAGED : FAILED; }
    }
    rc = query_text(*db, "PRAGMA quick_check", out, sizeof out);
    if (rc != SQLITE_OK) { *rc_out = rc; return is_damage(rc) ? DAMAGED : FAILED; }
    if (strcmp(out, "ok") != 0) { *rc_out = SQLITE_CORRUPT; return DAMAGED; }
    sqlite3_exec(*db, "PRAGMA synchronous=NORMAL; PRAGMA foreign_keys=ON", NULL, NULL, NULL);

    int version;
    rc = read_version(*db, &version);
    if (rc != SQLITE_OK) { *rc_out = rc; return is_damage(rc) ? DAMAGED : FAILED; }
    D.version = version;
    if (version > LATEST) return NEWER;
    if (ro) return READ_ONLY;
    D.is_new = version == 0;
    rc = migrate(*db, &version);
    D.version = version;
    *rc_out = rc;
    if (rc != SQLITE_OK) return is_damage(rc) ? DAMAGED : (sqlite3_db_readonly(*db, "main") == 1 ? READ_ONLY : FAILED);
    one_path_form(*db);
    return OPENED;
}

/* state.db -> state.db.damaged-20261205-142233, with its WAL; the shared-memory index is only a cache. */
static bool set_aside(const wchar_t *file, wchar_t *moved, int cap) {
    PlatDate st;
    plat_date_now(&st);
    _snwprintf(moved, cap, L"%ls.damaged-%04d%02d%02d-%02d%02d%02d", file, st.year, st.month, st.day, st.hour,
               st.minute, st.second);
    moved[cap - 1] = 0;
    if (!plat_move(file, moved, 0)) return false;
    wchar_t a[1100], b[1100];
    _snwprintf(a, countof(a), L"%ls-wal", file);
    _snwprintf(b, countof(b), L"%ls-wal", moved);
    plat_move(a, b, 0);
    _snwprintf(a, countof(a), L"%ls-shm", file);
    plat_delete_file(a);
    return true;
}

/* A database in memory, with a copy of src's contents when there is one. */
static sqlite3 *open_memory(sqlite3 *src) {
    sqlite3 *mem = NULL;
    if (sqlite3_open_v2(":memory:", &mem, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL) != SQLITE_OK) {
        sqlite3_close(mem);
        return NULL;
    }
    if (src) {
        sqlite3_backup *b = sqlite3_backup_init(mem, "main", src, "main");
        if (b) { sqlite3_backup_step(b, -1); sqlite3_backup_finish(b); }
    }
    sqlite3_exec(mem, "PRAGMA foreign_keys=ON", NULL, NULL, NULL);
    int version;
    if (read_version(mem, &version) == SQLITE_OK) {
        migrate(mem, &version);
        D.version = version;
    }
    return mem;
}

static void state_dir(wchar_t *out, int cap) {
    out[0] = 0;
    if (plat_env_get(L"CONQUEROR_STATE_DIR", out, cap)) return;
    out[0] = 0;
    wchar_t *local = plat_known_folder(PLAT_FOLDER_LOCAL_APPDATA, 0);
    if (local) {
        _snwprintf(out, cap, L"%ls" PLAT_SEPW PLAT_APP_FOLDER, local);
        /* the app was called BareSplorer: its folder moves over once, while there's no Conqueror folder yet */
        wchar_t old[PLAT_PATH_MAX];
        _snwprintf(old, PLAT_PATH_MAX, L"%ls" PLAT_SEPW L"BareSplorer", local);
        old[PLAT_PATH_MAX - 1] = 0;
        if (plat_attrs(out) == PLAT_ATTR_INVALID && plat_attrs(old) != PLAT_ATTR_INVALID)
            plat_move(old, out, PLAT_MOVE_COPY_ALLOWED);   /* as MoveFileW */
        free(local);
    }
    out[cap - 1] = 0;
}

void db_state_dir(wchar_t *out, int cap) {
    if (out && cap > 0) state_dir(out, cap);
}

void db_cache_dir(wchar_t *out, int cap) {
    if (!out || cap <= 0) return;
    if (plat_env_get(L"CONQUEROR_STATE_DIR", out, cap)) return;   /* a short buffer gives 0, as if it is not set */
    state_dir(out, cap);
    wchar_t *base = plat_known_folder(PLAT_FOLDER_CACHE, 0);
    if (base) _snwprintf(out, cap, L"%ls" PLAT_SEPW PLAT_APP_FOLDER, base);
    out[cap - 1] = 0;
    free(base);
}

/* ---- settings cache ---- */

static Setting *find(const char *key) {
    for (int i = 0; i < D.set_count; i++)
        if (!strcmp(D.set[i].key, key)) return &D.set[i];
    return NULL;
}

static Setting *add(const char *key) {
    if (D.set_count == D.set_cap) {
        int cap = D.set_cap ? D.set_cap * 2 : 32;
        Setting *s = realloc(D.set, sizeof *s * (size_t)cap);
        if (!s) return NULL;
        D.set = s;
        D.set_cap = cap;
    }
    Setting *s = &D.set[D.set_count];
    s->key = _strdup(key);
    if (!s->key) return NULL;
    s->val = NULL;
    s->dirty = s->sent = false;
    D.set_count++;
    return s;
}

static void load_settings(sqlite3 *db) {
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "SELECT key, value FROM settings", -1, &st, NULL) != SQLITE_OK) return;
    plat_lock(&D.slock);
    while (sqlite3_step(st) == SQLITE_ROW) {
        const char *k = (const char *)sqlite3_column_text(st, 0), *v = (const char *)sqlite3_column_text(st, 1);
        if (!k || !v) continue;
        Setting *s = find(k);
        if (!s) s = add(k);
        if (s) { free(s->val); s->val = _strdup(v); }
    }
    plat_unlock(&D.slock);
    sqlite3_finalize(st);
}

/* On the writer thread: everything set since the last run of this job. */
static bool settings_job(sqlite3 *db, void *ctx) {
    (void)ctx;
    typedef struct { char *key, *val; } Pending;
    Pending *p = NULL;
    int n = 0;
    plat_lock(&D.slock);
    D.settings_queued = false;
    for (int i = 0; i < D.set_count; i++) if (D.set[i].dirty) n++;
    if (n) p = calloc((size_t)n, sizeof *p);
    n = 0;
    for (int i = 0; p && i < D.set_count; i++) {
        Setting *s = &D.set[i];
        if (!s->dirty) continue;
        p[n].key = _strdup(s->key);
        p[n].val = s->val ? _strdup(s->val) : NULL;
        s->dirty = false;
        s->sent = true;
        n++;
    }
    plat_unlock(&D.slock);

    bool ok = true;
    sqlite3_stmt *up = NULL, *del = NULL;
    sqlite3_prepare_v2(db, "INSERT INTO settings (key, value, updated_at) VALUES (?, ?, ?) "
                           "ON CONFLICT(key) DO UPDATE SET value = excluded.value, updated_at = excluded.updated_at",
                       -1, &up, NULL);
    sqlite3_prepare_v2(db, "DELETE FROM settings WHERE key = ?", -1, &del, NULL);
    for (int i = 0; i < n; i++) {
        sqlite3_stmt *st = p[i].val ? up : del;
        if (!st || !p[i].key) { ok = false; continue; }
        sqlite3_reset(st);
        sqlite3_bind_text(st, 1, p[i].key, -1, SQLITE_TRANSIENT);
        if (p[i].val) {
            sqlite3_bind_text(st, 2, p[i].val, -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(st, 3, db_now());
        }
        if (sqlite3_step(st) != SQLITE_DONE) ok = false;
    }
    sqlite3_finalize(up);
    sqlite3_finalize(del);
    /* One failure takes back the whole job (run_batch): all its keys are dirty again, so that the next job writes them. */
    if (!ok && p) {
        plat_lock(&D.slock);
        for (int i = 0; i < n; i++) {
            Setting *s = p[i].key ? find(p[i].key) : NULL;
            if (s) s->dirty = true;
        }
        plat_unlock(&D.slock);
    }
    for (int i = 0; i < n; i++) { free(p[i].key); free(p[i].val); }
    free(p);
    return ok;
}

static void put(const char *key, const char *val) {
    if (!key || !key[0]) return;
    bool post = false;
    plat_lock(&D.slock);
    Setting *s = find(key);
    if (!s && val) s = add(key);
    if (s && !((s->val == NULL && val == NULL) || (s->val && val && !strcmp(s->val, val)))) {
        free(s->val);
        s->val = val ? _strdup(val) : NULL;
        s->dirty = true;
        if (!D.settings_queued) { D.settings_queued = post = true; }
    }
    plat_unlock(&D.slock);
    if (post && !db_post(settings_job, NULL, NULL)) {
        plat_lock(&D.slock);
        D.settings_queued = false;        /* closed: the cache still answers for this run */
        plat_unlock(&D.slock);
    }
}

/* The stored text for key into out; false when unset. */
static bool get(const char *key, char *out, size_t cap) {
    bool found = false;
    plat_lock_shared(&D.slock);
    Setting *s = key ? find(key) : NULL;
    if (s && s->val) { snprintf(out, cap, "%s", s->val); found = true; }
    plat_unlock_shared(&D.slock);
    return found;
}

bool db_has(const char *key) { char v[2]; return get(key, v, sizeof v); }

bool db_peek_text(const char *key, char *out, size_t cap) {
    wchar_t dir[1024], file[1100];
    char u8[sizeof file * 3 / sizeof(wchar_t)];
    db_state_dir(dir, countof(dir));
    if (!dir[0] || !path_join(file, countof(file), dir, L"state.db")) return false;
    u8_from_w(u8, sizeof u8, file, -1);
    sqlite3 *db = NULL;
    sqlite3_stmt *s = NULL;
    bool ok = sqlite3_open_v2(u8, &db, SQLITE_OPEN_READONLY, NULL) == SQLITE_OK &&
              sqlite3_prepare_v2(db, "SELECT value FROM settings WHERE key = ?1", -1, &s, NULL) == SQLITE_OK &&
              sqlite3_bind_text(s, 1, key, -1, SQLITE_STATIC) == SQLITE_OK && sqlite3_step(s) == SQLITE_ROW && sqlite3_column_text(s, 0);
    if (ok) snprintf(out, cap, "%s", (const char *)sqlite3_column_text(s, 0));
    sqlite3_finalize(s);
    sqlite3_close(db);
    return ok;
}

bool db_get_text(const char *key, char *out, size_t cap) {
    if (!out || !cap) return false;
    plat_lock_shared(&D.slock);
    Setting *s = key ? find(key) : NULL;
    bool found = s && s->val;
    if (found) snprintf(out, cap, "%s", s->val);
    plat_unlock_shared(&D.slock);
    return found;
}

bool db_get_bool(const char *key, bool def) {
    char v[16];
    if (!get(key, v, sizeof v)) return def;
    if (!strcmp(v, "1") || !_stricmp(v, "true")) return true;
    if (!strcmp(v, "0") || !_stricmp(v, "false")) return false;
    return def;
}

int64_t db_get_int(const char *key, int64_t def) {
    char v[32], *end;
    if (!get(key, v, sizeof v)) return def;
    long long n = strtoll(v, &end, 10);
    return end != v && !*end ? (int64_t)n : def;
}

double db_get_float(const char *key, double def) {
    char v[64], *end;
    if (!get(key, v, sizeof v)) return def;
    double d = strtod(v, &end);
    return end != v && !*end ? d : def;
}

void db_set_text(const char *key, const char *v) { put(key, v ? v : ""); }
void db_set_bool(const char *key, bool v) { put(key, v ? "1" : "0"); }
void db_set_int(const char *key, int64_t v) { char b[32]; snprintf(b, sizeof b, "%lld", (long long)v); put(key, b); }
void db_set_float(const char *key, double v) { char b[64]; snprintf(b, sizeof b, "%.17g", v); put(key, b); }
void db_unset(const char *key) { put(key, NULL); }

/* ---- the writer ---- */

/* The end of a batch: settings of a transaction that failed (a full disk) are dirty again, and the next job writes them. */
static void settle_settings(bool committed) {
    plat_lock(&D.slock);
    for (int i = 0; i < D.set_count; i++) {
        if (D.set[i].sent && !committed) D.set[i].dirty = true;
        D.set[i].sent = false;
    }
    plat_unlock(&D.slock);
}

static void run_batch(Job *list) {
    bool tx = sqlite3_exec(D.db, "BEGIN IMMEDIATE", NULL, NULL, NULL) == SQLITE_OK;
    for (Job *j = list; j; j = j->next) {
        if (tx) sqlite3_exec(D.db, "SAVEPOINT job", NULL, NULL, NULL);
        j->ok = j->fn ? j->fn(D.db, j->ctx) : true;
        if (tx) {
            if (!j->ok) sqlite3_exec(D.db, "ROLLBACK TO job", NULL, NULL, NULL);
            sqlite3_exec(D.db, "RELEASE job", NULL, NULL, NULL);
        }
    }
    bool committed = !tx || sqlite3_exec(D.db, "COMMIT", NULL, NULL, NULL) == SQLITE_OK;
    if (!committed) {
        sqlite3_exec(D.db, "ROLLBACK", NULL, NULL, NULL);
        for (Job *j = list; j; j = j->next) j->ok = false;
    }
    settle_settings(committed);
    if (!tx) for (Job *j = list; j; j = j->next) j->ok = false;   /* ran outside a transaction: not trusted */
}

static unsigned writer(void *arg) {
    (void)arg;
    for (;;) {
        plat_lock(&D.lock);
        while (!D.head && !D.quit) plat_cond_wait(&D.wake, &D.lock, PLAT_FOREVER);
        Job *list = D.head;
        D.head = D.tail = NULL;
        bool quit = D.quit;
        plat_unlock(&D.lock);
        if (!list) {
            if (!quit) continue;
            Job last = { .fn = settings_job };   /* the last try for settings that a batch before could not write */
            run_batch(&last);
            break;
        }

        run_batch(list);

        for (Job *j = list; j; j = j->next)
            if (j->done) j->done(j->ctx);

        plat_lock(&D.lock);
        for (Job *j = list; j; j = j->next) {
            if (j->result) *j->result = j->ok;
            if (j->finished) *j->finished = true;
        }
        plat_unlock(&D.lock);
        plat_cond_wake_all(&D.idle);
        for (Job *j = list, *next; j; j = next) {
            next = j->next;
            free(j);
        }
    }
    return 0;
}

static bool enqueue(DbJob fn, void *ctx, void (*done)(void *), bool *result, bool *finished) {
    Job *j = calloc(1, sizeof *j);
    if (!j) return false;
    j->fn = fn; j->ctx = ctx; j->done = done; j->result = result; j->finished = finished;
    plat_lock(&D.lock);
    bool open = D.thread && !D.quit;
    if (open) {
        if (D.tail) D.tail->next = j; else D.head = j;
        D.tail = j;
    }
    plat_unlock(&D.lock);
    if (!open) { free(j); return false; }
    plat_cond_wake(&D.wake);
    return true;
}

bool db_post(DbJob job, void *ctx, void (*done)(void *ctx)) {
    if (enqueue(job, ctx, done, NULL, NULL)) return true;
    if (done) done(ctx);
    return false;
}

bool db_call(DbJob job, void *ctx) {
    bool result = false, finished = false;
    if (!enqueue(job, ctx, NULL, &result, &finished)) return false;
    plat_lock(&D.lock);
    while (!finished) plat_cond_wait(&D.idle, &D.lock, PLAT_FOREVER);
    plat_unlock(&D.lock);
    return result;
}

void db_flush(void) { db_call(NULL, NULL); }

/* ---- open and close ---- */

DbStatus db_open(void) {
    if (D.status != DB_CLOSED) return D.status;
    D.problem[0] = 0;
    D.version = 0;
    D.is_new = false;
    wchar_t dir[900];
    state_dir(dir, countof(dir));
    _snwprintf(D.file, countof(D.file), L"%ls" PLAT_SEPW L"state.db", dir);
    D.file[countof(D.file) - 1] = 0;

    sqlite3 *db = NULL;
    int rc = SQLITE_CANTOPEN;
    Opened how = FAILED;
    if (dir[0]) {
        uint32_t e = plat_make_dirs(dir);
        if (e == PLAT_ERR_SUCCESS || e == PLAT_ERR_ALREADY_EXISTS || e == PLAT_ERR_FILE_EXISTS)
            how = open_file(D.file, &db, &rc);
    }

    if (how == DAMAGED) {
        sqlite3_close_v2(db);
        db = NULL;
        wchar_t moved[1100];
        if (set_aside(D.file, moved, countof(moved))) {
            how = open_file(D.file, &db, &rc);
            if (how == OPENED) {
                char leaf[600];
                u8_from_w(leaf, sizeof leaf, path_leaf(moved), -1);
                snprintf(D.problem, sizeof D.problem,
                         "Couldn't read your saved settings, so Conqueror started new ones. Your files weren't "
                         "changed, and the old settings file is kept as %s.", leaf);
                D.status = DB_FRESH;
            }
        } else {
            how = FAILED;
            rc = SQLITE_CORRUPT;
        }
    }

    if (how == OPENED) {
        if (D.status == DB_CLOSED) D.status = DB_OK;
    } else {
        /* Keep going in memory, with whatever could be read. */
        switch (how) {
        case READ_ONLY:
            snprintf(D.problem, sizeof D.problem,
                     "Your settings file is read-only, so changes you make now won't be saved.");
            break;
        case NEWER:
            snprintf(D.problem, sizeof D.problem,
                     "Your settings were saved by a newer Conqueror, so changes you make now won't be saved.");
            break;
        default:
            snprintf(D.problem, sizeof D.problem,
                     "Couldn't open the settings file (%s), so changes you make now won't be saved.",
                     sqlite3_errstr(rc));
            break;
        }
        sqlite3 *mem = open_memory(how == READ_ONLY || how == NEWER ? db : NULL);
        sqlite3_close_v2(db);
        db = mem;
        D.status = DB_NOT_SAVED;
        if (!db) { D.status = DB_CLOSED; return DB_NOT_SAVED; }   /* no memory: settings stay as defaults */
    }

    D.db = db;
    load_settings(db);
    D.quit = false;
    D.thread = plat_thread_start(writer, NULL);
    if (!D.thread) {
        sqlite3_close_v2(D.db);
        D.db = NULL;
        D.status = DB_NOT_SAVED;
        snprintf(D.problem, sizeof D.problem, "Couldn't start saving settings, so changes you make now "
                                              "won't be saved.");
    }
    return D.status;
}

bool db_is_new(void) { return D.is_new && D.status == DB_OK; }

void db_close(void) {
    if (D.thread) {
        plat_lock(&D.lock);
        D.quit = true;
        plat_unlock(&D.lock);
        plat_cond_wake(&D.wake);
        plat_thread_join(D.thread, PLAT_FOREVER);   /* the writer drains the queue before it leaves */
        plat_thread_free(D.thread);
        D.thread = NULL;
    }
    if (D.db) { sqlite3_close_v2(D.db); D.db = NULL; }
    plat_lock(&D.slock);
    for (int i = 0; i < D.set_count; i++) { free(D.set[i].key); free(D.set[i].val); }
    free(D.set);
    D.set = NULL;
    D.set_count = D.set_cap = 0;
    D.settings_queued = false;
    plat_unlock(&D.slock);
    D.status = DB_CLOSED;
    D.problem[0] = 0;
    D.version = 0;
}
