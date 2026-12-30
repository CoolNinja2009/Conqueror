/* watch.c: watch history (watch.h). The rows live in memory, found by volume and file ID or by path through two
 * small hash maps rebuilt whenever a row is added or moves; every change is written as the whole row on the
 * database's writer thread, guarded by session_seq so a late write from an older session loses. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "db.h"
#include "util.h"
#include "watch.h"
#include "plat/plat.h"
#include "plat/plat_fsinfo.h"

typedef struct Row {
    int64_t id;
    uint32_t volume;
    uint64_t file_id;
    bool has_id;
    char *norm;                 /* lower-cased path, UTF-8 */
    uint64_t size, mtime;
    int64_t position, duration; /* ms; duration -1 unknown */
    bool completed;
    char player[4];             /* "mpv", "vlc" or "" */
    int64_t seq, watched_at, created_at;
    int64_t hidden;             /* the session at which the user removed it from Home; valid while it is seq */
    uint64_t kept_ms;           /* memory only: the time of the last look at the saved path (keeps_path), 0: none */
} Row;

static struct {
    PlatLock lock;
    Row *rows;
    int count, cap;
    int *by_id, *by_path;       /* open addressing, -1 empty; size map_cap */
    int map_cap;
    int64_t next_id, seq, floor;   /* floor: sessions up to it began before Clear playback history */
    uint64_t revision;
    bool private_;
} W = { .lock = PLAT_LOCK_INIT };

/* ---- keys ---- */

bool watch_is_video(const char *ext, int len) {
    static const char *const exts[] = { "mp4", "m4v", "mkv", "webm", "avi", "mov", "wmv", "mpg", "mpeg", "ts",
                                        "m2ts", "mts", "flv", "3gp", "ogv", "vob", "divx", "asf", "rm", "rmvb" };
    if (!ext || len <= 0 || len > 5) return false;
    char e[8];
    for (int i = 0; i < len; i++) e[i] = (char)(ext[i] >= 'A' && ext[i] <= 'Z' ? ext[i] + 32 : ext[i]);
    e[len] = 0;
    for (size_t i = 0; i < sizeof exts / sizeof *exts; i++)
        if (!strcmp(e, exts[i])) return true;
    return false;
}

bool watch_identify(const wchar_t *path, WatchKey *k) {
    memset(k, 0, sizeof *k);
    if (wcslen(path) >= WATCH_PATH) return false;
    wcscpy(k->path, path);
    wchar_t api[WATCH_PATH + 16];
    path_for_api(api, (int)(sizeof api / sizeof *api), path);
    PlatFile *h = plat_file_open(api, PLAT_OPEN_ATTRS | PLAT_SHARE_ALL | PLAT_OPEN_DIR);
    if (!h) return false;
    PlatFileIndex fi;
    bool ok = plat_file_index(h, &fi);
    plat_file_close(h);
    if (!ok || (fi.attrs & PLAT_ATTR_DIRECTORY)) return false;
    k->volume = fi.volume;
    k->file_id = fi.index;
    k->has_id = k->file_id != 0;
    k->size = fi.size;
    k->mtime = fi.written;
    return true;
}

/* The path as a lookup key: backslashes, no trailing one, lower case. No disk access: the file list asks every
 * frame, and its paths are already full. */
static char *norm_path(const wchar_t *p) {
    size_t n = wcslen(p);
    if (n >= WATCH_PATH) return NULL;
    wchar_t w[WATCH_PATH];
    for (size_t i = 0; i < n; i++) w[i] = p[i] == L'/' ? PLAT_SEP : p[i];
    while (n > PLAT_ROOT_LEN && w[n - 1] == PLAT_SEP) n--;
    w[n] = 0;
    plat_path_fold(w, (int)n);
    return u8_dup_w(w);
}

static uint64_t hash_str(const char *s) {
    uint64_t h = 1469598103934665603ull;
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 1099511628211ull;
    return h;
}

static uint64_t hash_id(uint32_t v, uint64_t id) { return (id ^ ((uint64_t)v << 32 | v)) * 0x9E3779B97F4A7C15ull; }

/* ---- the maps ---- */

static void map_put(int *map, uint64_t h, int i) {
    int m = W.map_cap - 1;
    for (int at = (int)(h & (uint64_t)m);; at = (at + 1) & m)
        if (map[at] < 0) { map[at] = i; return; }
}

static void rebuild(void) {
    int cap = 64;
    while (cap < W.count * 2 + 2) cap *= 2;
    if (cap != W.map_cap) {
        int *a = realloc(W.by_id, sizeof(int) * (size_t)cap), *b = a ? realloc(W.by_path, sizeof(int) * (size_t)cap) : NULL;
        if (a) W.by_id = a;
        if (!a || !b) { W.map_cap = 0; return; }
        W.by_path = b;
        W.map_cap = cap;
    }
    memset(W.by_id, 0xff, sizeof(int) * (size_t)cap);
    memset(W.by_path, 0xff, sizeof(int) * (size_t)cap);
    for (int i = 0; i < W.count; i++) {
        if (W.rows[i].has_id) map_put(W.by_id, hash_id(W.rows[i].volume, W.rows[i].file_id), i);
        map_put(W.by_path, hash_str(W.rows[i].norm), i);
    }
}

static int lookup_id(uint32_t v, uint64_t id) {
    if (!W.map_cap) return -1;
    int m = W.map_cap - 1;
    for (int at = (int)(hash_id(v, id) & (uint64_t)m); W.by_id[at] >= 0; at = (at + 1) & m) {
        Row *r = &W.rows[W.by_id[at]];
        if (r->has_id && r->volume == v && r->file_id == id) return W.by_id[at];
    }
    return -1;
}

static int lookup_path(const char *norm) {
    if (!W.map_cap) return -1;
    int m = W.map_cap - 1;
    for (int at = (int)(hash_str(norm) & (uint64_t)m); W.by_path[at] >= 0; at = (at + 1) & m)
        if (!strcmp(W.rows[W.by_path[at]].norm, norm)) return W.by_path[at];
    return -1;
}

/* ---- writing ---- */

typedef struct Put { Row r; bool del_all; } Put;

static bool put_job(sqlite3 *db, void *ctx) {
    Put *p = ctx;
    if (p->del_all) return sqlite3_exec(db, "DELETE FROM watch_history", NULL, NULL, NULL) == SQLITE_OK;
    const Row *r = &p->r;
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db,
            "INSERT INTO watch_history (id, volume_id, file_id, norm_path, file_size, mtime_utc, position_ms, "
            "duration_ms, completed, last_player, session_seq, last_watched_at, created_at) "
            "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13) "
            "ON CONFLICT (id) DO UPDATE SET volume_id = ?2, file_id = ?3, norm_path = ?4, file_size = ?5, "
            "mtime_utc = ?6, position_ms = ?7, duration_ms = ?8, completed = ?9, last_player = ?10, "
            "session_seq = ?11, last_watched_at = ?12 WHERE session_seq <= ?11", -1, &st, NULL) != SQLITE_OK)
        return false;
    char vol[16];
    snprintf(vol, sizeof vol, "%08X", r->volume);
    sqlite3_bind_int64(st, 1, r->id);
    if (r->has_id) {
        sqlite3_bind_text(st, 2, vol, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 3, (int64_t)r->file_id);
    }
    sqlite3_bind_text(st, 4, r->norm, -1, SQLITE_STATIC);
    sqlite3_bind_int64(st, 5, (int64_t)r->size);
    sqlite3_bind_int64(st, 6, (int64_t)r->mtime);
    sqlite3_bind_int64(st, 7, r->position);
    if (r->duration >= 0) sqlite3_bind_int64(st, 8, r->duration);
    sqlite3_bind_int(st, 9, r->completed);
    if (r->player[0]) sqlite3_bind_text(st, 10, r->player, -1, SQLITE_STATIC);
    sqlite3_bind_int64(st, 11, r->seq);
    sqlite3_bind_int64(st, 12, r->watched_at);
    sqlite3_bind_int64(st, 13, r->created_at);
    bool ok = sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok;
}

static void put_done(void *ctx) {
    Put *p = ctx;
    free(p->r.norm);
    free(p);
}

static void save(const Row *r) {
    Put *p = calloc(1, sizeof *p);
    if (!p) return;
    p->r = *r;
    p->r.norm = _strdup(r->norm);
    if (!p->r.norm) { free(p); return; }
    db_post(put_job, p, put_done);
}

/* ---- finding ---- */

static bool same_print(const Row *r, const WatchKey *k) { return r->size == k->size && r->mtime == k->mtime; }

/* True when the row must keep its path for a key with its ID and a different path: the saved name is still there (a hard link). Else
 * the views of two names move the row at each frame, and each move is a write. The disk is asked at most each 2 seconds for a row.
 * A saved path on a different drive or share is not asked, because it can be away and block. */
static bool keeps_path(Row *r, const wchar_t *path) {
    uint64_t now = plat_ticks_ms();
    if (r->kept_ms && now - r->kept_ms < 2000) return true;
    r->kept_ms = 0;
    wchar_t saved[WATCH_PATH];
    w_from_u8(saved, WATCH_PATH, r->norm, -1);
    bool near = path_same_root(saved, path);
    WatchKey k;
    bool keep = near && watch_identify(saved, &k) && k.has_id && k.volume == r->volume && k.file_id == r->file_id;
    if (keep || !near) r->kept_ms = now;
    return keep;
}

/* The row for the key, or -1. *stale: it's there but the file was replaced. Follows a rename (same ID, new
 * path) and fills in an ID the row didn't have. Under the exclusive lock. */
static int find_row(const WatchKey *k, bool *stale) {
    *stale = false;
    char *norm = norm_path(k->path);
    if (!norm) return -1;
    int i = k->has_id ? lookup_id(k->volume, k->file_id) : -1;
    bool by_path = false;
    if (i < 0) { i = lookup_path(norm); by_path = true; }
    if (i < 0) { free(norm); return -1; }
    Row *r = &W.rows[i];
    if (!same_print(r, k) || (by_path && r->has_id && k->has_id &&
                              (r->volume != k->volume || r->file_id != k->file_id))) {
        *stale = true;
        free(norm);
        return i;
    }
    bool changed = false;
    if (!by_path && strcmp(r->norm, norm) != 0 && !keeps_path(r, k->path)) {   /* renamed or moved on its volume */
        int other = lookup_path(norm);
        if (other >= 0 && other != i) {   /* an older row for this path: the moved video now owns it */
            char *none = _strdup("");
            if (none) {
                free(W.rows[other].norm);
                W.rows[other].norm = none;
                save(&W.rows[other]);   /* else the next run has two videos at this path */
            }
        }
        free(r->norm);
        r->norm = norm;
        norm = NULL;
        changed = true;
    }
    if (k->has_id && (!r->has_id || r->volume != k->volume || r->file_id != k->file_id)) {
        r->has_id = true;
        r->volume = k->volume;
        r->file_id = k->file_id;
        changed = true;
    }
    free(norm);
    if (changed) {
        rebuild();
        save(r);
    }
    return i;
}

/* The row for the key, made if missing, started again if the file was replaced. */
static Row *row_for(const WatchKey *k) {
    bool stale;
    int i = find_row(k, &stale);
    int64_t now = db_now();
    if (i >= 0) {
        Row *r = &W.rows[i];
        if (stale) {
            char *norm = norm_path(k->path);
            if (norm) { free(r->norm); r->norm = norm; }
            r->has_id = k->has_id;
            r->volume = k->volume;
            r->file_id = k->file_id;
            r->size = k->size;
            r->mtime = k->mtime;
            r->position = 0;
            r->duration = -1;
            r->completed = false;
            rebuild();
        }
        return r;
    }
    if (W.count == W.cap) {
        int cap = W.cap ? W.cap * 2 : 64;
        Row *a = realloc(W.rows, sizeof *a * (size_t)cap);
        if (!a) return NULL;
        W.rows = a;
        W.cap = cap;
    }
    char *norm = norm_path(k->path);
    if (!norm) return NULL;
    Row *r = &W.rows[W.count++];
    memset(r, 0, sizeof *r);
    r->id = ++W.next_id;
    r->volume = k->volume;
    r->file_id = k->file_id;
    r->has_id = k->has_id;
    r->norm = norm;
    r->size = k->size;
    r->mtime = k->mtime;
    r->duration = -1;
    r->watched_at = r->created_at = now;
    rebuild();
    return r;
}

static void info_of(const Row *r, WatchInfo *out) {
    out->position_ms = r->position;
    out->duration_ms = r->duration;
    out->completed = r->completed;
    out->watched_at = r->watched_at;
}

bool watch_find(const WatchKey *k, WatchInfo *out) {
    plat_lock(&W.lock);   /* exclusive: finding may note a rename */
    bool stale;
    int i = find_row(k, &stale);
    bool ok = i >= 0 && !stale;
    if (ok && out) info_of(&W.rows[i], out);
    plat_unlock(&W.lock);
    return ok;
}

uint64_t watch_revision(void) {
    plat_lock_shared(&W.lock);
    uint64_t value = W.revision;
    plat_unlock_shared(&W.lock);
    return value;
}

bool watch_has_progress(const WatchInfo *w) { return w->completed || w->position_ms > 0; }

int64_t watch_resume_ms(const WatchInfo *w) { return w->completed ? 0 : w->position_ms; }

float watch_fraction(const WatchInfo *w) {
    if (w->completed) return 1;
    if (w->duration_ms <= 0) return -1;
    float f = (float)w->position_ms / (float)w->duration_ms;
    return f < 0 ? 0 : f > 1 ? 1 : f;
}

static void minutes(char *out, int cap, int64_t ms) {
    int64_t s = ms / 1000;
    if (s < 60) snprintf(out, (size_t)cap, s == 1 ? "1 second" : "%lld seconds", (long long)s);
    else snprintf(out, (size_t)cap, s / 60 == 1 ? "1 minute" : "%lld minutes", (long long)(s / 60));
}

void watch_label(const WatchInfo *w, char *out, int cap) {
    char a[32];
    if (w->completed) { snprintf(out, (size_t)cap, "Watched"); return; }
    if (w->duration_ms <= 0) {
        minutes(a, sizeof a, w->position_ms);
        snprintf(out, (size_t)cap, "%s in", a);
        return;
    }
    int64_t ps = w->position_ms / 1000, ds = w->duration_ms / 1000;
    if (ds < 60) snprintf(out, (size_t)cap, ds == 1 ? "%lld of %lld second" : "%lld of %lld seconds", (long long)ps, (long long)ds);
    else snprintf(out, (size_t)cap, ds / 60 == 1 ? "%lld of %lld minute" : "%lld of %lld minutes", (long long)(ps / 60),
                  (long long)(ds / 60));
}

/* ---- sessions and changes ---- */

int64_t watch_begin(const WatchKey *k, const char *player) {
    plat_lock(&W.lock);
    int64_t s = 0;
    Row *r = W.private_ ? NULL : row_for(k);
    if (r) {
        s = ++W.seq;
        r->seq = s;
        snprintf(r->player, sizeof r->player, "%s", player && (!strcmp(player, "mpv") || !strcmp(player, "vlc")) ? player : "");
        r->watched_at = db_now();
        W.revision++;
        save(r);
    }
    plat_unlock(&W.lock);
    return s;
}

void watch_checkpoint(int64_t session, const WatchKey *k, int64_t position_ms, int64_t duration_ms, WatchEvent ev) {
    if (session <= 0) return;   /* private */
    plat_lock(&W.lock);
    if (session > W.floor) {
        bool stale;
        int i = find_row(k, &stale);
        Row *r = i >= 0 && !stale ? &W.rows[i] : NULL;
        if (r && r->seq <= session) {
            if (duration_ms > 0) r->duration = duration_ms;
            if (position_ms < 0) position_ms = 0;
            if (r->duration > 0 && position_ms > r->duration) position_ms = r->duration;
            r->position = ev == WATCH_ENDED && r->duration > 0 ? r->duration : position_ms;
            r->completed = ev == WATCH_ENDED;
            r->seq = session;
            r->watched_at = db_now();
            W.revision++;
            save(r);
        }
    }
    plat_unlock(&W.lock);
}

void watch_mark(const WatchKey *k) {
    plat_lock(&W.lock);
    Row *r = row_for(k);
    if (r) {
        r->seq = ++W.seq;
        r->completed = true;
        if (r->duration > 0) r->position = r->duration;
        r->watched_at = db_now();
        W.revision++;
        save(r);
    }
    plat_unlock(&W.lock);
}

void watch_clear(const WatchKey *k) {
    plat_lock(&W.lock);
    bool stale;
    int i = find_row(k, &stale);
    if (i >= 0 && !stale) {
        Row *r = &W.rows[i];
        r->seq = ++W.seq;   /* a player still running can't bring it back */
        r->position = 0;
        r->completed = false;
        W.revision++;
        save(r);
    }
    plat_unlock(&W.lock);
}

/* ---- Continue watching on Home ---- */

#define HIDDEN_KEY "watch.hidden"      /* "id:session id:session ...": no session can have the same number again */
#define HIDDEN_CAP 8192

static bool is_hidden(const Row *r) { return r->hidden && r->hidden == r->seq; }

/* Under the lock. */
static void hidden_save(void) {
    char *text = calloc(1, HIDDEN_CAP);
    if (!text) return;
    size_t n = 0;
    for (int i = W.count - 1; i >= 0 && n + 48 < HIDDEN_CAP; i--)   /* the newest rows, when not all of them fit */
        if (is_hidden(&W.rows[i]))
            n += (size_t)snprintf(text + n, HIDDEN_CAP - n, "%s%lld:%lld", n ? " " : "", (long long)W.rows[i].id,
                                  (long long)W.rows[i].hidden);
    if (n) db_set_text(HIDDEN_KEY, text);
    else db_unset(HIDDEN_KEY);
    free(text);
}

static void hidden_load(void) {
    char *text = calloc(1, HIDDEN_CAP);
    if (text && db_get_text(HIDDEN_KEY, text, HIDDEN_CAP)) {
        for (char *p = text; *p;) {
            char *end;
            long long id = strtoll(p, &end, 10), seq = *end == ':' ? strtoll(end + 1, &end, 10) : 0;
            if (end == p) break;
            for (int i = 0; seq && i < W.count; i++)
                if (W.rows[i].id == id) W.rows[i].hidden = seq;
            for (p = end; *p == ' ';) p++;
        }
    }
    free(text);
}

bool watch_worth_resuming(const WatchInfo *w) {
    if (w->completed || w->position_ms <= 0) return false;
    float f = watch_fraction(w);   /* -1 when the length is not known */
    return f < 0.95f && (w->position_ms >= 30000 || f >= 0.05f);
}

int watch_unfinished(WatchItem *out, int max) {
    int n = 0;
    plat_lock_shared(&W.lock);
    for (int i = 0; i < W.count && max > 0; i++) {
        const Row *r = &W.rows[i];
        WatchInfo w;
        info_of(r, &w);
        if (!r->norm[0] || is_hidden(r) || !watch_worth_resuming(&w)) continue;
        int at = n;   /* the place in the order of the times */
        while (at > 0 && out[at - 1].info.watched_at < w.watched_at) at--;
        if (at >= max) continue;
        if (n < max) n++;
        memmove(out + at + 1, out + at, sizeof *out * (size_t)(n - 1 - at));
        WatchItem *it = &out[at];
        memset(it, 0, sizeof *it);
        it->id = r->id;
        it->info = w;
        w_from_u8(it->key.path, WATCH_PATH, r->norm, -1);
        it->key.volume = r->volume;
        it->key.file_id = r->file_id;
        it->key.has_id = r->has_id;
        it->key.size = r->size;
        it->key.mtime = r->mtime;
    }
    plat_unlock_shared(&W.lock);
    return n;
}

void watch_hide(int64_t id) {
    plat_lock(&W.lock);
    for (int i = 0; i < W.count; i++) {
        if (W.rows[i].id != id) continue;
        W.rows[i].hidden = W.rows[i].seq;
        W.revision++;
        hidden_save();
        break;
    }
    plat_unlock(&W.lock);
}

void watch_clear_all(void) {
    plat_lock(&W.lock);
    for (int i = 0; i < W.count; i++) free(W.rows[i].norm);
    W.count = 0;
    W.floor = W.seq;
    db_unset(HIDDEN_KEY);
    W.revision++;
    rebuild();
    Put *p = calloc(1, sizeof *p);
    if (p) {
        p->del_all = true;
        db_post(put_job, p, put_done);
    }
    plat_unlock(&W.lock);
}

int watch_count(void) {
    plat_lock_shared(&W.lock);
    int n = 0;
    for (int i = 0; i < W.count; i++)
        if (W.rows[i].completed || W.rows[i].position > 0) n++;
    plat_unlock_shared(&W.lock);
    return n;
}

void watch_stats(int *videos, int *completed) {
    plat_lock_shared(&W.lock);
    int n = 0, done = 0;
    for (int i = 0; i < W.count; i++) {
        if (W.rows[i].completed || W.rows[i].position > 0) n++;
        if (W.rows[i].completed) done++;
    }
    plat_unlock_shared(&W.lock);
    if (videos) *videos = n;
    if (completed) *completed = done;
}

void watch_set_private(bool on) {
    plat_lock(&W.lock);
    W.private_ = on;
    db_set_bool("playback.private", on);
    plat_unlock(&W.lock);
}

bool watch_private(void) {
    plat_lock_shared(&W.lock);
    bool value = W.private_;
    plat_unlock_shared(&W.lock);
    return value;
}

/* ---- loading ---- */

static bool load_job(sqlite3 *db, void *ctx) {
    (void)ctx;
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "SELECT id, volume_id, file_id, norm_path, file_size, mtime_utc, position_ms, "
                               "duration_ms, completed, last_player, session_seq, last_watched_at, created_at "
                               "FROM watch_history", -1, &st, NULL) != SQLITE_OK)
        return false;
    while (sqlite3_step(st) == SQLITE_ROW) {
        const char *norm = (const char *)sqlite3_column_text(st, 3);
        if (!norm) continue;
        if (W.count == W.cap) {
            int cap = W.cap ? W.cap * 2 : 64;
            Row *a = realloc(W.rows, sizeof *a * (size_t)cap);
            if (!a) break;
            W.rows = a;
            W.cap = cap;
        }
        Row *r = &W.rows[W.count];
        memset(r, 0, sizeof *r);
        r->norm = _strdup(norm);
        if (!r->norm) break;
        r->id = sqlite3_column_int64(st, 0);
        const char *vol = (const char *)sqlite3_column_text(st, 1);
        r->has_id = vol && sqlite3_column_type(st, 2) != SQLITE_NULL;
        if (r->has_id) {
            r->volume = (uint32_t)strtoul(vol, NULL, 16);
            r->file_id = (uint64_t)sqlite3_column_int64(st, 2);
        }
        r->size = (uint64_t)sqlite3_column_int64(st, 4);
        r->mtime = (uint64_t)sqlite3_column_int64(st, 5);
        r->position = sqlite3_column_int64(st, 6);
        r->duration = sqlite3_column_type(st, 7) == SQLITE_NULL ? -1 : sqlite3_column_int64(st, 7);
        r->completed = sqlite3_column_int(st, 8) != 0;
        const char *pl = (const char *)sqlite3_column_text(st, 9);
        if (pl) snprintf(r->player, sizeof r->player, "%s", pl);
        r->seq = sqlite3_column_int64(st, 10);
        r->watched_at = sqlite3_column_int64(st, 11);
        r->created_at = sqlite3_column_int64(st, 12);
        if (r->id > W.next_id) W.next_id = r->id;
        if (r->seq > W.seq) W.seq = r->seq;
        W.count++;
    }
    sqlite3_finalize(st);
    return true;
}

void watch_load(void) {
    plat_lock(&W.lock);
    for (int i = 0; i < W.count; i++) free(W.rows[i].norm);
    W.count = 0;
    W.next_id = W.seq = W.floor = 0;
    plat_unlock(&W.lock);
    W.private_ = db_get_bool("playback.private", false);
    db_call(load_job, NULL);   /* the writer thread fills the rows; nothing else touches them yet */
    plat_lock(&W.lock);
    rebuild();
    hidden_load();
    plat_unlock(&W.lock);
}

void watch_free(void) {
    plat_lock(&W.lock);
    for (int i = 0; i < W.count; i++) free(W.rows[i].norm);
    free(W.rows);
    free(W.by_id);
    free(W.by_path);
    W.rows = NULL;
    W.by_id = W.by_path = NULL;
    W.count = W.cap = W.map_cap = 0;
    plat_unlock(&W.lock);
}
