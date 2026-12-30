/* seeds.c: the catalogue of the seeds in SQLite. See seeds.h. */
#include "seeds.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#include "plat/plat_instant.h"
#include "plat/plat_text.h"
#include "plat/plat_time.h"
#include "sqlite3.h"
#include "util.h"

#define SCHEMA 1

struct SeedsDb {
    PlatLock lock;
    sqlite3 *db;
    wchar_t file[SEEDS_PATH], backup[SEEDS_PATH];
};

static const char *const schema =
    "CREATE TABLE seeds(id INTEGER PRIMARY KEY AUTOINCREMENT, state INTEGER NOT NULL, path TEXT NOT NULL, key TEXT NOT NULL,"
    " size INTEGER NOT NULL, written INTEGER NOT NULL, mode INTEGER NOT NULL, sha BLOB NOT NULL, blocks BLOB NOT NULL,"
    " volume INTEGER, fid BLOB, fwritten INTEGER, fsize INTEGER, made INTEGER, back INTEGER, asked INTEGER, opens INTEGER DEFAULT 0, program TEXT);"
    "CREATE INDEX seeds_key ON seeds(key);"
    "CREATE TABLE sources(id INTEGER PRIMARY KEY, seed INTEGER, job INTEGER, rank INTEGER NOT NULL, kind INTEGER NOT NULL, state INTEGER NOT NULL,"
    " place TEXT NOT NULL, item TEXT, etag TEXT, size INTEGER, written INTEGER, volume INTEGER, fid BLOB, checked INTEGER);"
    "CREATE INDEX sources_seed ON sources(seed);"
    "CREATE INDEX sources_job ON sources(job);"
    "CREATE TABLE roots(path TEXT PRIMARY KEY);"
    "CREATE TABLE jobs(id INTEGER PRIMARY KEY AUTOINCREMENT, kind INTEGER NOT NULL, state INTEGER NOT NULL, seed INTEGER, grp INTEGER, path TEXT, dest TEXT,"
    " fault INTEGER DEFAULT 0, error INTEGER DEFAULT 0, done INTEGER DEFAULT 0, total INTEGER DEFAULT 0, gained INTEGER DEFAULT 0, stop INTEGER DEFAULT 0,"
    " ended INTEGER DEFAULT 0);"
    "CREATE TABLE events(id INTEGER PRIMARY KEY, at INTEGER, what INTEGER, seed INTEGER, path TEXT, text TEXT, bytes INTEGER);"
    "CREATE TABLE settings(name TEXT PRIMARY KEY, value INTEGER);";

/* ---- small helpers -------------------------------------------------------------------------------------------------------------- */

bool seeds_same_path(const wchar_t *a, const wchar_t *b) {
#ifdef _WIN32
    return !plat_path_cmp(a, b);
#else
    return !wcscmp(a, b);
#endif
}

static char *key_of(const wchar_t *path) {
#ifdef _WIN32
    wchar_t *low = w_dup(path);
    if (!low) return NULL;
    for (wchar_t *c = low; *c; c++) *c = *c == L'/' ? PLAT_SEP : (wchar_t)towlower(*c);
    char *k = u8_dup_w(low);
    free(low);
    return k;
#else
    return u8_dup_w(path);
#endif
}

bool seeds_dir(wchar_t *out, int cap, const wchar_t *state_dir, const wchar_t *name) {
    wchar_t d[SEEDS_PATH];
    if (!path_join(d, countof(d), state_dir, L"seeds")) return false;
    if (name) return path_join(out, cap, d, name);
    if ((int)wcslen(d) >= cap) return false;
    wcscpy(out, d);
    return true;
}

void seeds_wake(const wchar_t *state_dir) {
    wchar_t p[SEEDS_PATH], f[SEEDS_PATH];
    if (!seeds_dir(p, countof(p), state_dir, L"wake") || !path_join(f, countof(f), p, L"now")) return;
    plat_make_dirs(p);
    PlatFile *w = plat_file_open(f, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS | PLAT_SHARE_ALL);
    const uint64_t now = plat_time_now();
    if (w) { plat_file_write_all(w, &now, sizeof now); plat_file_close(w); }
}

void seedsrc_clear(SeedSrc *s, int n) {
    for (int i = 0; s && i < n; i++) { free(s[i].place); free(s[i].item); free(s[i].etag); s[i].place = s[i].item = NULL; s[i].etag = NULL; }
}
bool seedsrc_copy(SeedSrc *to, const SeedSrc *from) {
    *to = *from;
    to->place = w_dup(from->place);
    to->item = from->item ? w_dup(from->item) : NULL;
    to->etag = NULL;
    if (from->etag) { const size_t n = strlen(from->etag) + 1; to->etag = malloc(n); if (to->etag) memcpy(to->etag, from->etag, n); }
    if (to->place && (!from->item || to->item) && (!from->etag || to->etag)) return true;
    seedsrc_clear(to, 1);
    return false;
}
void seeds_free(Seed *s, int n) {
    for (int i = 0; s && i < n; i++) { free(s[i].path); free(s[i].program); seedsrc_clear(s[i].src, s[i].nsrc); free(s[i].src); }
    free(s);
}
void seedjobs_free(SeedJob *j, int n) {
    for (int i = 0; j && i < n; i++) { free(j[i].path); free(j[i].to); seedsrc_clear(j[i].src, j[i].nsrc); free(j[i].src); }
    free(j);
}
void seedevents_free(SeedEvent *e, int n) { for (int i = 0; e && i < n; i++) { free(e[i].path); free(e[i].text); } free(e); }

SeedHealth seed_health(const Seed *s) {
    int good = 0;
    for (int i = 0; i < s->nsrc; i++) good += s->src[i].state == SRC_OK;
    return good > 1 ? SEED_SAFE : good ? SEED_ONE : SEED_RISK;
}

/* A statement with its values: %i int64_t, %d int, %s UTF-8 or NULL, %w wide text or NULL, %k the key of a path, %b bytes and their number. */
static sqlite3_stmt *query(SeedsDb *d, const char *sql, const char *types, va_list v) {
    sqlite3_stmt *s = NULL;
    if (sqlite3_prepare_v2(d->db, sql, -1, &s, NULL) != SQLITE_OK) return NULL;
    bool ok = true;
    for (int i = 1; *types; types++, i++) {
        switch (*types) {
        case 'i': ok &= sqlite3_bind_int64(s, i, va_arg(v, int64_t)) == SQLITE_OK; break;
        case 'd': ok &= sqlite3_bind_int64(s, i, va_arg(v, int)) == SQLITE_OK; break;
        case 's': ok &= sqlite3_bind_text(s, i, va_arg(v, const char *), -1, SQLITE_TRANSIENT) == SQLITE_OK; break;
        case 'w': case 'k': {
            const wchar_t *w = va_arg(v, const wchar_t *);
            char *u = w ? *types == 'k' ? key_of(w) : u8_dup_w(w) : NULL;
            ok &= (!w || u) && sqlite3_bind_text(s, i, u, -1, free) == SQLITE_OK;
            break;
        }
        case 'b': { const void *p = va_arg(v, const void *); ok &= sqlite3_bind_blob(s, i, p, va_arg(v, int), SQLITE_TRANSIENT) == SQLITE_OK; break; }
        default: ok = false;
        }
    }
    if (ok) return s;
    sqlite3_finalize(s);
    return NULL;
}
static sqlite3_stmt *ask(SeedsDb *d, const char *sql, const char *types, ...) {
    va_list v;
    va_start(v, types);
    sqlite3_stmt *s = query(d, sql, types, v);
    va_end(v);
    return s;
}
static bool run(SeedsDb *d, const char *sql, const char *types, ...) {
    va_list v;
    va_start(v, types);
    sqlite3_stmt *s = query(d, sql, types, v);
    va_end(v);
    const bool ok = s && sqlite3_step(s) == SQLITE_DONE;
    sqlite3_finalize(s);
    return ok;
}
static bool begin(SeedsDb *d) { return sqlite3_exec(d->db, "BEGIN IMMEDIATE", NULL, NULL, NULL) == SQLITE_OK; }
static bool end(SeedsDb *d, bool ok) {
    if (ok && sqlite3_exec(d->db, "COMMIT", NULL, NULL, NULL) == SQLITE_OK) return true;
    sqlite3_exec(d->db, "ROLLBACK", NULL, NULL, NULL);
    return false;
}
static wchar_t *wide_at(sqlite3_stmt *s, int c) { const char *t = (const char *)sqlite3_column_text(s, c); return t ? w_dup_u8(t) : NULL; }
static char *text_at(sqlite3_stmt *s, int c) {
    const char *t = (const char *)sqlite3_column_text(s, c);
    char *out = t ? malloc(strlen(t) + 1) : NULL;
    if (out) strcpy(out, t);
    return out;
}
static void bytes_at(sqlite3_stmt *s, int c, void *out, int n) {
    memset(out, 0, (size_t)n);
    if (sqlite3_column_bytes(s, c) == n) memcpy(out, sqlite3_column_blob(s, c), (size_t)n);
}
static void *grown(void *list, int n, size_t each) {     /* room for one more item, zeroed */
    if (n & (n - 1)) return list;
    char *more = realloc(list, (size_t)(n ? n * 2 : 1) * each);
    if (more) memset(more + (size_t)n * each, 0, (size_t)(n ? n : 1) * each);
    return more;
}

/* ---- open -------------------------------------------------------------------------------------------------------------------------- */

static bool good_file(sqlite3 *db) {
    sqlite3_stmt *s = NULL;
    const bool ok = sqlite3_prepare_v2(db, "PRAGMA quick_check(1)", -1, &s, NULL) == SQLITE_OK && sqlite3_step(s) == SQLITE_ROW &&
                    !strcmp((const char *)sqlite3_column_text(s, 0), "ok");
    sqlite3_finalize(s);
    return ok;
}
static int version_of(sqlite3 *db) {
    sqlite3_stmt *s = NULL;
    const int v = sqlite3_prepare_v2(db, "PRAGMA user_version", -1, &s, NULL) == SQLITE_OK && sqlite3_step(s) == SQLITE_ROW ? sqlite3_column_int(s, 0) : -1;
    sqlite3_finalize(s);
    return v;
}
/* 1: open. 0: it cannot be opened now. -1: damaged. */
static int open_file(const wchar_t *file, bool create, sqlite3 **db) {
    char *u = u8_dup_w(file);
    *db = NULL;
    int rc = u ? sqlite3_open_v2(u, db, SQLITE_OPEN_READWRITE | (create ? SQLITE_OPEN_CREATE : 0), NULL) : SQLITE_NOMEM;
    free(u);
    if (rc == SQLITE_OK) {
        sqlite3_busy_timeout(*db, 10000);
        /* the change to WAL does not wait for another process that opens the file now */
        for (int i = 0; i < 100; i++) {
            rc = sqlite3_exec(*db, "PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL", NULL, NULL, NULL);
            if ((rc & 0xFF) != SQLITE_BUSY && (rc & 0xFF) != SQLITE_LOCKED) break;
            plat_sleep(20);
        }
    }
    int v = rc == SQLITE_OK ? version_of(*db) : -1;
    if (rc == SQLITE_OK && !v) {                          /* new, or another process makes it now */
        rc = sqlite3_exec(*db, "BEGIN IMMEDIATE", NULL, NULL, NULL);
        if (rc == SQLITE_OK && !version_of(*db)) rc = sqlite3_exec(*db, schema, NULL, NULL, NULL);
        if (rc == SQLITE_OK) rc = sqlite3_exec(*db, "PRAGMA user_version=1; COMMIT", NULL, NULL, NULL);
        v = SCHEMA;
    }
    if (rc == SQLITE_OK && v == SCHEMA && good_file(*db)) return 1;
    const bool damaged = (rc & 0xFF) == SQLITE_CORRUPT || (rc & 0xFF) == SQLITE_NOTADB || (rc == SQLITE_OK && v == SCHEMA);
    sqlite3_close_v2(*db);
    *db = NULL;
    return damaged ? -1 : 0;
}

bool seedsdb_exists(const wchar_t *state_dir) {
    wchar_t p[SEEDS_PATH];
    /* the copy alone is a catalogue too: seedsdb_open makes the file from it */
    return (seeds_dir(p, countof(p), state_dir, L"seeds.db") && plat_attrs(p) != PLAT_ATTR_INVALID) ||
           (seeds_dir(p, countof(p), state_dir, L"seeds-copy.db") && plat_attrs(p) != PLAT_ATTR_INVALID);
}

static void add_suffix(wchar_t *out, int cap, const wchar_t *file, const wchar_t *suffix) { _snwprintf(out, (size_t)cap, L"%ls%ls", file, suffix); out[cap - 1] = 0; }

/* All of from in a new file at to. False: there is no file at to. */
static bool copy_db(sqlite3 *from, const wchar_t *to) {
    plat_delete_file(to);
    char *u = u8_dup_w(to);
    sqlite3 *db = NULL;
    bool ok = false;
    if (u && sqlite3_open_v2(u, &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL) == SQLITE_OK) {
        sqlite3_backup *c = sqlite3_backup_init(db, "main", from, "main");
        if (c) { ok = sqlite3_backup_step(c, -1) == SQLITE_DONE; ok &= sqlite3_backup_finish(c) == SQLITE_OK; }
        ok = ok && sqlite3_exec(db, "PRAGMA journal_mode=DELETE", NULL, NULL, NULL) == SQLITE_OK;      /* one file, that a read-only open can read */
        ok = ok && version_of(db) == SCHEMA && good_file(db);
    }
    if (sqlite3_close(db) != SQLITE_OK) ok = false;
    free(u);
    if (!ok) plat_delete_file(to);
    return ok;
}

/* The catalogue is damaged or lost, and the copy is there. The copy goes to a new file first: a stop in the middle must not leave an
 * empty catalogue, because the next backup would replace the good copy with it. The lock: the app and the helper can both see the damage.
 * 1: the catalogue is open. 0: not now. -1: the copy is damaged too, and it has a new name. */
static int restore(SeedsDb *d, const wchar_t *state_dir) {
    static const wchar_t *const part[] = { L"", L"-wal", L"-shm" };
    wchar_t p[SEEDS_PATH + 32], q[SEEDS_PATH + 32], fresh[SEEDS_PATH + 32], lock_path[SEEDS_PATH];
    void *lock = NULL;
    if (!seeds_dir(lock_path, countof(lock_path), state_dir, L"restore-lock")) return 0;
    for (int i = 0; i < 200 && !lock; i++) { lock = plat_instant_lock(lock_path); if (!lock) plat_sleep(50); }
    if (!lock) return 0;
    int r = plat_attrs(d->file) == PLAT_ATTR_INVALID ? -1 : open_file(d->file, false, &d->db);      /* another process was first */
    if (r < 0) {
        char *u = u8_dup_w(d->backup);
        sqlite3 *from = NULL;
        add_suffix(fresh, countof(fresh), d->file, L".new");
        bool bad = false, copied = false;
        if (u && sqlite3_open_v2(u, &from, SQLITE_OPEN_READONLY, NULL) == SQLITE_OK) {
            if (good_file(from)) copied = copy_db(from, fresh);
            else {
                const int e = sqlite3_errcode(from) & 0xFF;      /* OK: the check itself found the damage. An other error can go away */
                bad = e == SQLITE_CORRUPT || e == SQLITE_NOTADB || e == SQLITE_OK || e == SQLITE_DONE || e == SQLITE_ROW;
            }
        }
        sqlite3_close_v2(from);
        free(u);
        r = 0;
        if (bad) {
            add_suffix(q, countof(q), d->backup, L".damaged");
            r = plat_move(d->backup, q, PLAT_MOVE_REPLACE) ? -1 : 0;
        } else if (copied) {
            for (int i = 0; i < 3; i++) {                  /* an old log must not go into the new file */
                add_suffix(p, countof(p), d->file, part[i]);
                add_suffix(q, countof(q), d->file, L".damaged");
                wcscat(q, part[i]);
                if (plat_attrs(p) != PLAT_ATTR_INVALID && !plat_move(p, q, PLAT_MOVE_REPLACE)) plat_delete_file(p);
            }
            if (plat_move(fresh, d->file, PLAT_MOVE_WRITE_THROUGH)) r = open_file(d->file, false, &d->db) > 0;
            else plat_delete_file(fresh);
        }
    }
    plat_instant_unlock(lock);
    return r;
}

SeedsDb *seedsdb_open(const wchar_t *state_dir, bool create, bool *restored) {
    SeedsDb *d = calloc(1, sizeof *d);
    wchar_t dir[SEEDS_PATH];
    if (restored) *restored = false;
    if (!d || !seeds_dir(dir, countof(dir), state_dir, NULL) || !seeds_dir(d->file, countof(d->file), state_dir, L"seeds.db") ||
        !seeds_dir(d->backup, countof(d->backup), state_dir, L"seeds-copy.db")) { free(d); return NULL; }
    if (create) plat_make_dirs(dir);
    /* the copy has all seeds: with a copy, a catalogue that is not there is lost and not new */
    const bool copy = plat_attrs(d->backup) != PLAT_ATTR_INVALID, lost = copy && plat_attrs(d->file) == PLAT_ATTR_INVALID;
    int r = lost ? -1 : open_file(d->file, create, &d->db);
    if (r < 0 && copy) {
        r = restore(d, state_dir);
        if (r > 0 && restored) *restored = true;
        if (r < 0 && create) r = open_file(d->file, true, &d->db);
    }
    if (r > 0) return d;
    free(d);
    return NULL;
}

void seedsdb_close(SeedsDb *d) { if (d) { sqlite3_close_v2(d->db); free(d); } }

int seedsdb_version(SeedsDb *d) {
    plat_lock(&d->lock);
    sqlite3_stmt *s = ask(d, "PRAGMA data_version", "");
    const int v = s && sqlite3_step(s) == SQLITE_ROW ? sqlite3_column_int(s, 0) : 0;
    sqlite3_finalize(s);
    plat_unlock(&d->lock);
    return v;
}

bool seedsdb_backup(SeedsDb *d) {
    wchar_t tmp[SEEDS_PATH + 32];
    add_suffix(tmp, countof(tmp), d->backup, L".new");
    plat_lock(&d->lock);
    const bool ok = copy_db(d->db, tmp) && plat_move(tmp, d->backup, PLAT_MOVE_REPLACE | PLAT_MOVE_WRITE_THROUGH);
    plat_unlock(&d->lock);
    return ok;
}

/* ---- seeds ------------------------------------------------------------------------------------------------------------------------- */

#define SEED_COLS "id,state,path,size,written,mode,sha,volume,fid,fwritten,fsize,made,back,asked,opens,program"
#define SRC_COLS "id,kind,state,place,item,etag,size,written,volume,fid,checked"

static bool read_sources(SeedsDb *d, const char *by, int64_t id, SeedSrc **out, int *n) {
    char sql[160];
    snprintf(sql, sizeof sql, "SELECT " SRC_COLS " FROM sources WHERE %s=? ORDER BY rank,id", by);
    sqlite3_stmt *s = ask(d, sql, "i", id);
    *out = NULL;
    *n = 0;
    while (s && sqlite3_step(s) == SQLITE_ROW) {
        SeedSrc *g = grown(*out, *n, sizeof **out);
        if (!g) break;
        *out = g;
        SeedSrc *r = &g[*n];
        r->id = sqlite3_column_int64(s, 0);
        r->kind = (SeedKind)sqlite3_column_int(s, 1);
        r->state = (SeedSrcState)sqlite3_column_int(s, 2);
        r->place = wide_at(s, 3);
        r->item = wide_at(s, 4);
        r->etag = text_at(s, 5);
        r->file.size = (uint64_t)sqlite3_column_int64(s, 6);
        r->file.written = (uint64_t)sqlite3_column_int64(s, 7);
        r->file.volume = (uint64_t)sqlite3_column_int64(s, 8);
        bytes_at(s, 9, r->file.id, 16);
        r->checked = (uint64_t)sqlite3_column_int64(s, 10);
        if (!r->place) break;
        ++*n;
    }
    return s && sqlite3_finalize(s) == SQLITE_OK;
}
static bool write_sources(SeedsDb *d, const char *by, int64_t id, const SeedSrc *src, int n) {
    char sql[256];
    snprintf(sql, sizeof sql, "INSERT INTO sources(%s,rank,kind,state,place,item,etag,size,written,volume,fid,checked) VALUES(?,?,?,?,?,?,?,?,?,?,?,?)", by);
    bool ok = true;
    for (int i = 0; ok && i < n; i++)
        ok = run(d, sql, "idddwwsiiibi", id, i, (int)src[i].kind, (int)src[i].state, src[i].place, src[i].item, src[i].etag, (int64_t)src[i].file.size,
                 (int64_t)src[i].file.written, (int64_t)src[i].file.volume, src[i].file.id, 16, (int64_t)src[i].checked);
    return ok;
}

static bool read_seeds(SeedsDb *d, sqlite3_stmt *s, Seed **out, int *n) {
    *out = NULL;
    *n = 0;
    while (s && sqlite3_step(s) == SQLITE_ROW) {
        Seed *g = grown(*out, *n, sizeof **out);
        if (!g) break;
        *out = g;
        Seed *r = &g[(*n)++];
        r->id.seed = (uint64_t)sqlite3_column_int64(s, 0);
        r->state = (SeedState)sqlite3_column_int(s, 1);
        r->path = wide_at(s, 2);
        if (!r->path) r->path = w_dup(L"");
        r->id.size = (uint64_t)sqlite3_column_int64(s, 3);
        r->id.written = (uint64_t)sqlite3_column_int64(s, 4);
        r->id.mode = (uint32_t)sqlite3_column_int(s, 5);
        bytes_at(s, 6, r->id.sha, 32);
        r->file.volume = (uint64_t)sqlite3_column_int64(s, 7);
        bytes_at(s, 8, r->file.id, 16);
        r->file.written = (uint64_t)sqlite3_column_int64(s, 9);
        r->file.size = (uint64_t)sqlite3_column_int64(s, 10);
        r->made = (uint64_t)sqlite3_column_int64(s, 11);
        r->back = (uint64_t)sqlite3_column_int64(s, 12);
        r->asked = (uint64_t)sqlite3_column_int64(s, 13);
        r->opens = (uint32_t)sqlite3_column_int(s, 14);
        r->program = text_at(s, 15);
    }
    bool ok = s && sqlite3_finalize(s) == SQLITE_OK;
    for (int i = 0; ok && i < *n; i++) ok = read_sources(d, "seed", (int64_t)(*out)[i].id.seed, &(*out)[i].src, &(*out)[i].nsrc);
    if (!ok) { seeds_free(*out, *n); *out = NULL; *n = 0; }
    return ok;
}

bool seedsdb_all(SeedsDb *d, Seed **out, int *n) {
    plat_lock(&d->lock);
    const bool ok = read_seeds(d, ask(d, "SELECT " SEED_COLS " FROM seeds ORDER BY id", ""), out, n);
    plat_unlock(&d->lock);
    return ok;
}
Seed *seedsdb_get(SeedsDb *d, int64_t id) {
    Seed *s;
    int n;
    plat_lock(&d->lock);
    read_seeds(d, ask(d, "SELECT " SEED_COLS " FROM seeds WHERE id=?", "i", id), &s, &n);
    plat_unlock(&d->lock);
    return s;
}
Seed *seedsdb_at(SeedsDb *d, const wchar_t *path, bool any_state) {
    Seed *s;
    int n;
    plat_lock(&d->lock);
    read_seeds(d, ask(d, any_state ? "SELECT " SEED_COLS " FROM seeds WHERE key=? ORDER BY state IN (1,2) DESC, id DESC LIMIT 1"
                                   : "SELECT " SEED_COLS " FROM seeds WHERE key=? AND state IN (1,2) ORDER BY id DESC LIMIT 1", "k", path), &s, &n);
    plat_unlock(&d->lock);
    return s;
}
uint8_t *seedsdb_blocks(SeedsDb *d, int64_t id, uint32_t *count) {
    uint8_t *out = NULL;
    plat_lock(&d->lock);
    sqlite3_stmt *s = ask(d, "SELECT blocks FROM seeds WHERE id=?", "i", id);
    *count = 0;
    if (s && sqlite3_step(s) == SQLITE_ROW) {
        const int n = sqlite3_column_bytes(s, 0);
        out = malloc((size_t)n + 1);
        if (out && n) memcpy(out, sqlite3_column_blob(s, 0), (size_t)n);
        if (out) *count = (uint32_t)n / 32;
    }
    sqlite3_finalize(s);
    plat_unlock(&d->lock);
    return out;
}

bool seedsdb_add(SeedsDb *d, Seed *s, const uint8_t *blocks, uint32_t count) {
    plat_lock(&d->lock);
    bool ok = begin(d);
    if (ok) {
        /* an older record of an ordinary file at this path has no use any more */
        ok = run(d, "DELETE FROM sources WHERE seed IN (SELECT id FROM seeds WHERE key=? AND state NOT IN (1,2))", "k", s->path) &&
             run(d, "DELETE FROM seeds WHERE key=? AND state NOT IN (1,2)", "k", s->path) &&
             run(d, "INSERT INTO seeds(state,path,key,size,written,mode,sha,blocks,volume,fid,fwritten,fsize,made) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?)", "dwkiidbbibiii",
                 (int)s->state, s->path, s->path, (int64_t)s->id.size, (int64_t)s->id.written, (int)s->id.mode, s->id.sha, 32, blocks, (int)count * 32,
                 (int64_t)s->file.volume, s->file.id, 16, (int64_t)s->file.written, (int64_t)s->file.size, (int64_t)s->made);
        if (ok) s->id.seed = (uint64_t)sqlite3_last_insert_rowid(d->db);
        ok = ok && write_sources(d, "seed", (int64_t)s->id.seed, s->src, s->nsrc);
        ok = end(d, ok);
    }
    plat_unlock(&d->lock);
    return ok;
}

#define ONE(name, args, ...)                                                                                          \
    bool name args {                                                                                                  \
        plat_lock(&d->lock);                                                                                          \
        const bool ok = __VA_ARGS__;                                                                                  \
        plat_unlock(&d->lock);                                                                                        \
        return ok;                                                                                                    \
    }

ONE(seedsdb_set_state, (SeedsDb *d, int64_t id, SeedState st),
    st == SEED_BACK ? run(d, "UPDATE seeds SET state=?, back=? WHERE id=?", "dii", (int)st, (int64_t)plat_time_now(), id)
    : st == SEED_ON ? run(d, "UPDATE seeds SET state=?, back=0 WHERE id=?", "di", (int)st, id)
                    : run(d, "UPDATE seeds SET state=?, made=CASE WHEN ?=2 THEN ? ELSE made END WHERE id=?", "ddii", (int)st, (int)st, (int64_t)plat_time_now(), id))
ONE(seedsdb_came_back, (SeedsDb *d, int64_t id),
    run(d, "UPDATE seeds SET state=3, back=? WHERE id=? AND state IN (1,2)", "ii", (int64_t)plat_time_now(), id) && sqlite3_changes(d->db) > 0)
ONE(seedsdb_set_lost, (SeedsDb *d, int64_t id, uint64_t since), run(d, "UPDATE seeds SET back=? WHERE id=? AND state=2", "ii", (int64_t)since, id))
ONE(seedsdb_set_file, (SeedsDb *d, int64_t id, const wchar_t *path, const PlatFileInfo *file),
    run(d, "UPDATE seeds SET path=?, key=? WHERE id=?", "wki", path, path, id) &&
    (!file || run(d, "UPDATE seeds SET volume=?, fid=?, fwritten=?, fsize=? WHERE id=?", "ibiii", (int64_t)file->volume, file->id, 16, (int64_t)file->written, (int64_t)file->size, id)))
ONE(seedsdb_set_src, (SeedsDb *d, const SeedSrc *s),
    run(d, "UPDATE sources SET state=?, place=?, item=?, etag=?, size=?, written=?, volume=?, fid=?, checked=? WHERE id=?", "dwwsiiibii", (int)s->state, s->place, s->item, s->etag,
        (int64_t)s->file.size, (int64_t)s->file.written, (int64_t)s->file.volume, s->file.id, 16, (int64_t)s->checked, s->id))
ONE(seedsdb_asked, (SeedsDb *d, int64_t id, const char *program),
    run(d, "UPDATE seeds SET asked=?, opens=opens+1, program=? WHERE id=?", "isi", (int64_t)plat_time_now(), program, id))
ONE(seedsdb_root, (SeedsDb *d, const wchar_t *root, bool on),
    on ? run(d, "INSERT OR IGNORE INTO roots(path) VALUES(?)", "w", root) : run(d, "DELETE FROM roots WHERE path=?", "w", root))
ONE(seedsdb_forget, (SeedsDb *d, int64_t id),
    run(d, "DELETE FROM sources WHERE seed=? AND seed NOT IN (SELECT id FROM seeds WHERE state IN (1,2))", "i", id) &&
    run(d, "DELETE FROM seeds WHERE id=? AND state NOT IN (1,2)", "i", id))

static int64_t number(SeedsDb *d, const char *sql) {
    sqlite3_stmt *s = ask(d, sql, "");
    const int64_t v = s && sqlite3_step(s) == SQLITE_ROW ? sqlite3_column_int64(s, 0) : 0;
    sqlite3_finalize(s);
    return v;
}
int seedsdb_count(SeedsDb *d, bool on_disk_only) {
    plat_lock(&d->lock);
    const int n = (int)number(d, on_disk_only ? "SELECT count(*) FROM seeds WHERE state IN (1,2)" : "SELECT count(*) FROM seeds");
    plat_unlock(&d->lock);
    return n;
}

bool seedsdb_roots(SeedsDb *d, wchar_t ***out, int *n) {
    *out = NULL;
    *n = 0;
    plat_lock(&d->lock);
    sqlite3_stmt *s = ask(d, "SELECT path FROM roots ORDER BY path", "");
    while (s && sqlite3_step(s) == SQLITE_ROW) {
        wchar_t **g = grown(*out, *n, sizeof **out);
        if (!g) break;
        *out = g;
        if ((g[*n] = wide_at(s, 0)) != NULL) ++*n;
    }
    const bool ok = s && sqlite3_finalize(s) == SQLITE_OK;
    plat_unlock(&d->lock);
    return ok;
}

/* ---- jobs -------------------------------------------------------------------------------------------------------------------------- */

#define JOB_COLS "id,kind,state,seed,grp,path,dest,fault,error,done,total,gained"

int64_t seedsdb_group(SeedsDb *d) {
    plat_lock(&d->lock);
    const int64_t v = number(d, "SELECT 1+max(coalesce((SELECT max(grp) FROM jobs),0), coalesce((SELECT seq FROM sqlite_sequence WHERE name='jobs'),0))");
    plat_unlock(&d->lock);
    return v;
}
bool seedsdb_job_add(SeedsDb *d, SeedJob *j) {
    plat_lock(&d->lock);
    bool ok = begin(d);
    if (ok) {
        ok = run(d, "INSERT INTO jobs(kind,state,seed,grp,path,dest,total) VALUES(?,?,?,?,?,?,?)", "ddiiwwi", (int)j->kind, (int)JOB_WAITS, j->seed, j->group, j->path, j->to, (int64_t)j->total);
        if (ok) j->id = sqlite3_last_insert_rowid(d->db);
        ok = ok && write_sources(d, "job", j->id, j->src, j->nsrc);
        ok = end(d, ok);
    }
    plat_unlock(&d->lock);
    return ok;
}
static bool read_jobs(SeedsDb *d, sqlite3_stmt *s, SeedJob **out, int *n, bool sources) {
    *out = NULL;
    *n = 0;
    while (s && sqlite3_step(s) == SQLITE_ROW) {
        SeedJob *g = grown(*out, *n, sizeof **out);
        if (!g) break;
        *out = g;
        SeedJob *j = &g[(*n)++];
        j->id = sqlite3_column_int64(s, 0);
        j->kind = (SeedJobKind)sqlite3_column_int(s, 1);
        j->state = (SeedJobState)sqlite3_column_int(s, 2);
        j->seed = sqlite3_column_int64(s, 3);
        j->group = sqlite3_column_int64(s, 4);
        j->path = wide_at(s, 5);
        j->to = wide_at(s, 6);
        j->fault = (SeedFault)sqlite3_column_int(s, 7);
        j->error = (uint32_t)sqlite3_column_int64(s, 8);
        j->done = (uint64_t)sqlite3_column_int64(s, 9);
        j->total = (uint64_t)sqlite3_column_int64(s, 10);
        j->gained = (uint64_t)sqlite3_column_int64(s, 11);
    }
    bool ok = s && sqlite3_finalize(s) == SQLITE_OK;
    for (int i = 0; ok && sources && i < *n; i++) ok = read_sources(d, "job", (*out)[i].id, &(*out)[i].src, &(*out)[i].nsrc);
    return ok;
}
SeedJob *seedsdb_job_next(SeedsDb *d, bool large) {
    SeedJob *j;
    int n;
    plat_lock(&d->lock);
    /* the answers to the user come before the work with files */
    read_jobs(d, large ? ask(d, "SELECT " JOB_COLS " FROM jobs WHERE state=0 AND kind IN (1,2,5) ORDER BY kind=2, id LIMIT 1", "")
                       : ask(d, "SELECT " JOB_COLS " FROM jobs WHERE state=0 AND kind NOT IN (1,2,5) ORDER BY kind IN (4,7), kind=3, id LIMIT 1", ""), &j, &n, true);
    plat_unlock(&d->lock);
    return j;
}
ONE(seedsdb_jobs_restart, (SeedsDb *d), run(d, "UPDATE jobs SET state=0, done=0 WHERE state=1", ""))
ONE(seedsdb_drop_src, (SeedsDb *d, int64_t src), run(d, "DELETE FROM sources WHERE id=?", "i", src))
ONE(seedsdb_job_set, (SeedsDb *d, const SeedJob *j),
    run(d, "UPDATE jobs SET state=?, fault=?, error=?, done=?, total=?, gained=?, seed=?, ended=? WHERE id=?", "ddiiiiiii", (int)j->state, (int)j->fault, (int64_t)j->error, (int64_t)j->done,
        (int64_t)j->total, (int64_t)j->gained, j->seed, j->state >= JOB_DONE ? (int64_t)plat_time_now() : (int64_t)0, j->id) &&
    (j->state < JOB_DONE || run(d, "DELETE FROM sources WHERE job=?", "i", j->id)))
ONE(seedsdb_job_cancel, (SeedsDb *d, int64_t group), run(d, "UPDATE jobs SET stop=1 WHERE state IN (0,1) AND (?=0 OR grp=?)", "ii", group, group))
bool seedsdb_jobs_stop(SeedsDb *d, const int64_t *id, int n) {
    plat_lock(&d->lock);
    bool ok = begin(d);
    if (ok) {
        /* a helper that took the job a moment ago writes its state again, but it looks at stop before it starts the work */
        for (int i = 0; ok && i < n; i++)
            ok = run(d, "DELETE FROM sources WHERE job IN (SELECT id FROM jobs WHERE id=? AND state=0)", "i", id[i]) &&
                 run(d, "UPDATE jobs SET stop=1, ended=CASE state WHEN 0 THEN ? ELSE ended END, state=CASE state WHEN 0 THEN 4 ELSE state END WHERE id=? AND state IN (0,1)", "ii",
                     (int64_t)plat_time_now(), id[i]);
        ok = end(d, ok);
    }
    plat_unlock(&d->lock);
    return ok;
}
bool seedsdb_job_cancelled(SeedsDb *d, int64_t id) {
    plat_lock(&d->lock);
    sqlite3_stmt *s = ask(d, "SELECT stop FROM jobs WHERE id=?", "i", id);
    const bool stop = s && sqlite3_step(s) == SQLITE_ROW && sqlite3_column_int(s, 0);
    sqlite3_finalize(s);
    plat_unlock(&d->lock);
    return stop;
}
bool seedsdb_jobs(SeedsDb *d, SeedJob **out, int *n) {
    plat_lock(&d->lock);
    const bool ok = read_jobs(d, ask(d, "SELECT " JOB_COLS " FROM jobs ORDER BY id", ""), out, n, false);
    plat_unlock(&d->lock);
    return ok;
}
void seedsdb_jobs_clear(SeedsDb *d) {
    const int64_t before = (int64_t)(plat_time_now() - 86400ull * PLAT_FILETIME_PER_SECOND);
    plat_lock(&d->lock);
    run(d, "DELETE FROM sources WHERE job IN (SELECT id FROM jobs WHERE state>1 AND ended<?)", "i", before);
    run(d, "DELETE FROM jobs WHERE state>1 AND ended<?", "i", before);
    run(d, "DELETE FROM events WHERE id<=(SELECT max(id) FROM events)-2000", "");
    plat_unlock(&d->lock);
}

/* ---- log and settings --------------------------------------------------------------------------------------------------------------- */

void seedsdb_log(SeedsDb *d, int what, int64_t seed, const wchar_t *path, const char *text, uint64_t bytes) {
    plat_lock(&d->lock);
    run(d, "INSERT INTO events(at,what,seed,path,text,bytes) VALUES(?,?,?,?,?,?)", "idiwsi", (int64_t)plat_time_now(), what, seed, path, text, (int64_t)bytes);
    plat_unlock(&d->lock);
}
bool seedsdb_events(SeedsDb *d, int max, SeedEvent **out, int *n) {
    *out = NULL;
    *n = 0;
    plat_lock(&d->lock);
    sqlite3_stmt *s = ask(d, "SELECT id,at,what,seed,path,text,bytes FROM events ORDER BY id DESC LIMIT ?", "d", max);
    while (s && sqlite3_step(s) == SQLITE_ROW) {
        SeedEvent *g = grown(*out, *n, sizeof **out);
        if (!g) break;
        *out = g;
        SeedEvent *e = &g[(*n)++];
        e->id = sqlite3_column_int64(s, 0);
        e->when = (uint64_t)sqlite3_column_int64(s, 1);
        e->what = sqlite3_column_int(s, 2);
        e->seed = sqlite3_column_int64(s, 3);
        e->path = wide_at(s, 4);
        e->text = text_at(s, 5);
        e->bytes = (uint64_t)sqlite3_column_int64(s, 6);
    }
    const bool ok = s && sqlite3_finalize(s) == SQLITE_OK;
    plat_unlock(&d->lock);
    return ok;
}

SeedOptions seedsdb_options(SeedsDb *d) {
    SeedOptions o = { .again_days = 0, .guard = true };
    plat_lock(&d->lock);
    sqlite3_stmt *s = ask(d, "SELECT name,value FROM settings", "");
    while (s && sqlite3_step(s) == SQLITE_ROW) {
        const char *name = (const char *)sqlite3_column_text(s, 0);
        const int v = sqlite3_column_int(s, 1);
        if (!strcmp(name, "again")) o.again_days = v;
        else if (!strcmp(name, "guard")) o.guard = v != 0;
    }
    sqlite3_finalize(s);
    plat_unlock(&d->lock);
    return o;
}
ONE(seedsdb_set_options, (SeedsDb *d, const SeedOptions *o),
    run(d, "INSERT OR REPLACE INTO settings VALUES('again',?),('guard',?)", "dd", o->again_days, (int)o->guard))
