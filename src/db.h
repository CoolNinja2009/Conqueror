/* db.h: saved state in SQLite, per Windows user.
 *
 * The database is %LOCALAPPDATA%\Conqueror\state.db, or state.db in the folder CONQUEROR_STATE_DIR names
 * (tests and fixtures set it). One writer thread owns the connection. The UI thread never waits on the disk
 * except through db_call, which is meant for loading at startup.
 *
 * Settings are cached in memory: db_get_* never touch the disk, and db_set_* update the cache at once and
 * reach the disk on the writer thread, batched, so a column drag that sets a width every frame costs one
 * write per batch.
 *
 * Other state (pins, tabs, views, history) uses db_post for writes and db_call for loads, with plain SQL in
 * the job. A job runs inside the writer's transaction, under its own savepoint. Returning false rolls back
 * that job only.
 *
 * If the file can't be used, Conqueror still runs, on a database in memory:
 * - damaged: the file is renamed to state.db.damaged-<time> and a fresh one is started (DB_FRESH);
 * - read-only, made by a newer Conqueror, or the folder can't be written: the file is left alone, its
 *   settings are read if possible, and nothing is saved this run (DB_NOT_SAVED).
 * db_problem() then gives a sentence to show the user once. */
#ifndef SPLORER_DB_H
#define SPLORER_DB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>
#include "sqlite3.h"

typedef enum DbStatus {
    DB_CLOSED,
    DB_OK,
    DB_FRESH,           /* the old file was damaged, set aside, and a new one started */
    DB_NOT_SAVED,       /* running in memory: changes this run are not saved */
} DbStatus;

DbStatus       db_open(void);
void           db_close(void);         /* runs everything still queued, then closes */
DbStatus       db_status(void);
bool           db_is_new(void);        /* this db_open made the file: a first start (not after a damaged file) */
const char    *db_problem(void);       /* UTF-8, "" when DB_OK */
const wchar_t *db_file(void);          /* the state.db path ("" before db_open) */
/* The state folder: CONQUEROR_STATE_DIR (portable mode sets it), else %LOCALAPPDATA%\Conqueror. Any thread; it does
 * not make the folder. */
void           db_state_dir(wchar_t *out, int cap);
/* The folder for data that Conqueror can make again (posters, the Tree cache). It is the state folder, except on Linux. */
void           db_cache_dir(wchar_t *out, int cap);
int            db_schema_version(void);
int            db_schema_latest(void);

/* Settings. A missing key gives the default (or false from db_get_text). */
bool    db_get_bool(const char *key, bool def);
int64_t db_get_int(const char *key, int64_t def);
double  db_get_float(const char *key, double def);
bool    db_get_text(const char *key, char *out, size_t cap);
/* One setting without db_open: it opens the file only to read, and closes it. For a process that waits for its start. */
bool    db_peek_text(const char *key, char *out, size_t cap);
bool    db_has(const char *key);
void    db_set_bool(const char *key, bool v);
void    db_set_int(const char *key, int64_t v);
void    db_set_float(const char *key, double v);
void    db_set_text(const char *key, const char *v);
void    db_unset(const char *key);

/* A job on the writer thread. done (may be NULL) runs after the batch, on the writer thread, to free ctx;
 * it also runs if the job is refused because the database is closed. */
typedef bool (*DbJob)(sqlite3 *db, void *ctx);
bool db_post(DbJob job, void *ctx, void (*done)(void *ctx));
/* Runs a job and waits for it (and everything queued before it) to be committed. Returns the job's result. */
bool db_call(DbJob job, void *ctx);
/* Waits for pending writes to commit and their cleanup callbacks to finish. */
void db_flush(void);

/* Milliseconds since 1970 (UTC), for updated_at columns. */
int64_t db_now(void);

#endif
