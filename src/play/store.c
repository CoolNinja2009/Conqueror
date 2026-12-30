/* store.c: see store.h. */
#include "store.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "opts.h"
#include "../plat/plat_file.h"
#include "../plat/plat_fsinfo.h"
#include "../plat/plat_paths.h"
#include "../plat/plat_sync.h"
#include "../plat/plat_time.h"

#define MAX_PREFS 128
#define MAX_SHIFTS 60           /* choices for one song ("words-..."): the oldest go first */
#define MAX_PLAYS 20000        /* the oldest go first */
#define MAX_LOG 50000          /* lines of the log: then only the newest KEEP_LOG stay */
#define KEEP_LOG 40000
#define HOUR 36000000000ull    /* in file time */

static bool secret;

void store_private(bool on) { secret = on; }
bool store_is_private(void) { return secret; }

char *store_read(const wchar_t *path, size_t max, size_t *len) {
    PlatFile *f = plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    uint64_t size = 0;
    if (!f) return NULL;
    char *d = plat_file_size(f, &size) && size <= max ? malloc((size_t)size + 1) : NULL;
    if (d && size && !plat_file_read_all(f, d, (size_t)size)) { free(d); d = NULL; }
    plat_file_close(f);
    if (!d) return NULL;
    d[size] = 0;
    if (len) *len = (size_t)size;
    return d;
}

bool store_write(const wchar_t *path, const void *data, size_t len) {
    size_t n = wcslen(path) + 32;
    wchar_t *tmp = malloc(n * sizeof *tmp);
    if (!tmp) return false;
    swprintf(tmp, n, L"%ls.%lu.tmp", path, (unsigned long)plat_process_id());
    PlatFile *f = plat_file_open(tmp, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
    bool ok = f != NULL;
    if (ok) {
        ok = (!len || plat_file_write_all(f, data, len)) && plat_file_flush(f);
        plat_file_close(f);
        ok = ok && plat_move(tmp, path, PLAT_MOVE_REPLACE);
        if (!ok) plat_delete_file(tmp);
    }
    free(tmp);
    return ok;
}

bool store_write_queue(const wchar_t *path, const char *text, size_t len, bool emptied) {
    if (text) return store_write(path, text, len);
    return emptied && plat_delete_file(path);
}

/* ---- the choices ---- */

static struct { char key[40], value[256]; } prefs[MAX_PREFS];
static int nprefs = -1;

static bool there(const wchar_t *file) { return plat_attrs(file) != PLAT_ATTR_INVALID; }

/* Reads the file again, so that the choices of another window stay. False: the file is there, but it cannot be read now. */
static bool prefs_load(void) {
    if (nprefs < 0) nprefs = 0;
    wchar_t file[PLAT_PATH_MAX] = L"";
    char *all = opts_state_file(L"player-prefs.conf", file) ? store_read(file, 1 << 17, NULL) : NULL;
    if (!all) return !file[0] || !there(file);
    nprefs = 0;
    for (char *s = all ? strtok(all, "\r\n") : NULL; s && nprefs < MAX_PREFS; s = strtok(NULL, "\r\n")) {
        char *eq = strchr(s, '=');
        if (!eq || *s == '#') continue;
        *eq = 0;
        snprintf(prefs[nprefs].key, sizeof prefs[0].key, "%s", s);
        snprintf(prefs[nprefs++].value, sizeof prefs[0].value, "%s", eq + 1);
    }
    free(all);
    return true;
}

static void prefs_read(void) { if (nprefs < 0) prefs_load(); }

static void pref_drop(int i) {
    memmove(prefs + i, prefs + i + 1, sizeof prefs[0] * (size_t)(nprefs - i - 1));
    nprefs--;
}

/* Room for one more: the oldest choice for one song goes. */
static void prefs_room(bool song) {
    int songs = 0, first = -1;
    for (int i = 0; i < nprefs; i++)
        if (!strncmp(prefs[i].key, "words-", 6)) { songs++; if (first < 0) first = i; }
    if (first >= 0 && ((song && songs >= MAX_SHIFTS) || nprefs == MAX_PREFS)) pref_drop(first);
}

static int pref_index(const char *key) {
    prefs_read();
    for (int i = 0; i < nprefs; i++)
        if (!strcmp(prefs[i].key, key)) return i;
    return -1;
}

const char *pref_text(const char *key, const char *def) {
    int i = pref_index(key);
    return i < 0 ? def : prefs[i].value;
}

int pref_int(const char *key, int def) {
    int i = pref_index(key);
    return i < 0 ? def : atoi(prefs[i].value);
}

void pref_set_text(const char *key, const char *value) {
    int i = pref_index(key);
    if (i >= 0 && !strcmp(prefs[i].value, value)) return;
    char now[sizeof prefs[0].value];
    snprintf(now, sizeof now, "%s", value);   /* value can be a part of the table */
    value = now;
    bool can = prefs_load();
    i = pref_index(key);
    if (i < 0) {
        prefs_room(!strncmp(key, "words-", 6));
        if (nprefs == MAX_PREFS) return;
        i = nprefs++;
        snprintf(prefs[i].key, sizeof prefs[0].key, "%s", key);
    }
    snprintf(prefs[i].value, sizeof prefs[0].value, "%s", value);
    for (char *c = prefs[i].value; *c; c++)
        if (*c == '\r' || *c == '\n') *c = ' ';
    wchar_t file[PLAT_PATH_MAX];
    if (!can || !opts_state_file(L"player-prefs.conf", file)) return;
    size_t cap = (size_t)nprefs * sizeof prefs[0] + 64, n = 0;
    char *out = malloc(cap);
    if (!out) return;
    for (int k = 0; k < nprefs; k++) n += (size_t)snprintf(out + n, cap - n, "%s=%s\n", prefs[k].key, prefs[k].value);
    store_write(file, out, n);
    free(out);
}

void pref_set_int(const char *key, int value) {
    char s[24];
    snprintf(s, sizeof s, "%d", value);
    pref_set_text(key, s);
}

/* ---- the plays ---- */

/* plays0, skips0: what the file had. mine: this window changed the row, set: the user marked it. */
typedef struct Row { uint64_t song, last; int plays, skips, part, plays0, skips0; bool mine, set; } Row;
static Row *rows;          /* sorted by song */
static int nrows = -1, rows_cap;
static bool dirty;
static uint64_t began;     /* file time of the first read */

static uint64_t path_hash(const char *path) {
    uint64_t h = 0xCBF29CE484222325ull;
    for (const unsigned char *c = (const unsigned char *)path; *c; c++) {
        unsigned b = *c >= 'A' && *c <= 'Z' && PLAT_SEPC != '/' ? *c + 32u : *c;
        h = (h ^ b) * 0x100000001B3ull;
    }
    return h;
}

uint64_t plays_hash(const char *path) { return path_hash(path); }

static int by_song(const void *a, const void *b) {
    uint64_t x = ((const Row *)a)->song, y = ((const Row *)b)->song;
    return x < y ? -1 : x > y;
}
static int by_last(const void *a, const void *b) {
    uint64_t x = ((const Row *)a)->last, y = ((const Row *)b)->last;
    return x > y ? -1 : x < y;
}

static bool room(void) {
    if (nrows < rows_cap) return true;
    int cap = rows_cap ? rows_cap * 2 : 256;
    Row *r = realloc(rows, sizeof *r * (size_t)cap);
    if (!r) return false;
    rows = r;
    rows_cap = cap;
    return true;
}

/* False: the file is there, but it cannot be read now. */
static bool plays_load(void) {
    nrows = 0;
    wchar_t file[PLAT_PATH_MAX] = L"";
    char *all = opts_state_file(L"player-plays.txt", file) ? store_read(file, 4 << 20, NULL) : NULL;
    bool ok = all || !file[0] || !there(file);
    for (char *s = all ? strtok(all, "\r\n") : NULL; s; s = strtok(NULL, "\r\n")) {
        Row r = { 0 };
        unsigned long long song, last;
        if (sscanf(s, "%llx %d %d %llu %d", &song, &r.plays, &r.skips, &last, &r.part) < 4 || !room()) continue;
        r.song = song;
        r.last = last;
        r.plays0 = r.plays;
        r.skips0 = r.skips;
        rows[nrows++] = r;
    }
    free(all);
    if (nrows) qsort(rows, (size_t)nrows, sizeof *rows, by_song);
    return ok;
}

static void plays_read(void) {
    if (nrows >= 0) return;
    began = plat_time_now();
    plays_load();
}

/* The row of a song, new when there is none. */
static Row *row_of(uint64_t song) {
    Row key = { .song = song };
    Row *r = nrows ? bsearch(&key, rows, (size_t)nrows, sizeof *rows, by_song) : NULL;
    if (r) return r;
    if (!room()) return NULL;
    int at = nrows++;
    while (at > 0 && rows[at - 1].song > song) { rows[at] = rows[at - 1]; at--; }
    rows[at] = key;
    return &rows[at];
}

/* Conqueror writes this file when the user clears the playback history: what a player knows from before does not come back. */
static uint64_t cleared_at(void) {
    wchar_t file[PLAT_PATH_MAX];
    PlatStat st;
    return opts_state_file(L"player-cleared", file) && plat_stat(file, &st) ? st.written : 0;
}
bool store_cleared_after(uint64_t t) {
    uint64_t c = cleared_at();
    return c > t;
}

Plays plays_of(const char *path) {
    plays_read();
    Row key = { .song = path_hash(path) };
    const Row *r = nrows ? bsearch(&key, rows, (size_t)nrows, sizeof *rows, by_song) : NULL;
    if (!r) return (Plays){ 0, 0, -1, 0 };
    uint64_t now = plat_time_now();
    return (Plays){ r->plays, r->skips, now > r->last ? (double)(now - r->last) / (double)HOUR : 0, r->part / 1000.0 };
}

/* ---- the log ---- */

typedef struct Events { PlayEvent *v; int n, cap; } Events;
static Events all, own;        /* all: the file and own. own: what this window did not write yet */
static bool log_known;
static unsigned log_changes;

static bool event_add(Events *l, const PlayEvent *e) {
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 256;
        PlayEvent *v = realloc(l->v, sizeof *v * (size_t)cap);
        if (!v) return false;
        l->v = v;
        l->cap = cap;
    }
    l->v[l->n++] = *e;
    return true;
}

static int by_start(const void *a, const void *b) {
    uint64_t x = ((const PlayEvent *)a)->start, y = ((const PlayEvent *)b)->start;
    return x < y ? -1 : x > y;
}

/* False: the file is there, but it cannot be read now. */
static bool log_load(void) {
    all.n = 0;
    log_changes++;
    wchar_t file[PLAT_PATH_MAX] = L"";
    char *text = opts_state_file(L"player-log.txt", file) ? store_read(file, 16 << 20, NULL) : NULL;
    bool ok = text || !file[0] || !there(file);
    for (char *s = text ? strtok(text, "\r\n") : NULL; s; s = strtok(NULL, "\r\n")) {
        PlayEvent e = { 0 };
        unsigned long long start, song, before;
        if (sscanf(s, "%llx %llx %c %d %d %c %d %llx", &start, &song, &e.how, &e.heard, &e.length, &e.end, &e.hour, &before) != 8 ||
            !strchr("hso", e.how) || !strchr("enpqx", e.end) || e.heard < 0 || e.length <= 0 || e.hour < 0 || e.hour > 23) continue;
        e.start = start;
        e.song = song;
        e.before = before;
        event_add(&all, &e);
    }
    free(text);
    for (int i = 0; i < own.n; i++) event_add(&all, &own.v[i]);
    if (all.n) qsort(all.v, (size_t)all.n, sizeof *all.v, by_start);   /* two windows can write */
    return ok;
}

const PlayEvent *plays_log_read(int *n) {
    if (!log_known) { log_known = true; log_load(); }
    *n = all.n;
    return all.v;
}
unsigned plays_log_changes(void) { return log_changes; }

void plays_log(const PlayEvent *e) {
    int n;
    if (secret || !e->song || e->length <= 0) return;
    if (!began) began = plat_time_now();
    plays_log_read(&n);
    if (event_add(&own, e)) event_add(&all, e);
    log_changes++;
}

static void log_close(void) {
    wchar_t file[PLAT_PATH_MAX];
    if (!own.n || !opts_state_file(L"player-log.txt", file)) return;
    uint64_t cleared = cleared_at();
    int n = 0;
    for (int i = 0; i < own.n; i++) if (own.v[i].start > cleared) own.v[n++] = own.v[i];
    own.n = n;
    if (!log_load()) return;
    int from = all.n > MAX_LOG ? all.n - KEEP_LOG : 0;
    size_t cap = (size_t)(all.n - from) * 100 + 1, len = 0;
    char *out = malloc(cap);
    if (!out) return;
    for (int i = from; i < all.n; i++) {
        const PlayEvent *e = &all.v[i];
        len += (size_t)snprintf(out + len, cap - len, "%llx %016llx %c %d %d %c %d %llx\n", (unsigned long long)e->start, (unsigned long long)e->song,
                                e->how, e->heard, e->length, e->end, e->hour, (unsigned long long)e->before);
    }
    if (store_write(file, out, len)) own.n = 0;
    free(out);
}

static void log_clear(void) {
    all.n = own.n = 0;
    log_known = true;
    log_changes++;
    wchar_t file[PLAT_PATH_MAX];
    if (!secret && opts_state_file(L"player-log.txt", file)) store_write(file, "", 0);
}

/* ---- the changes ---- */

static Row *row_for(const char *path) {
    if (secret) return NULL;
    plays_read();
    Row *r = row_of(path_hash(path));
    if (!r) return NULL;
    r->mine = true;
    r->last = plat_time_now();
    dirty = true;
    return r;
}

void plays_note(const char *path, bool skipped) {
    Row *r = row_for(path);
    if (!r) return;
    if (skipped) r->skips++;
    else r->plays++;
}

void plays_part(const char *path, double part) {
    Row *r = part > 0.01 ? row_for(path) : NULL;
    if (!r) return;
    if (part >= 0.9) { r->plays++; r->part = 0; }
    else r->part = (int)(part * 1000);
}

void plays_watched(const char *path, bool on) {
    Row *r = row_for(path);
    if (!r) return;
    r->plays = on ? 1 : 0;
    r->set = true;
    r->part = 0;
}

void plays_clear(void) {
    log_clear();
    plays_read();
    nrows = 0;
    dirty = false;
    wchar_t file[PLAT_PATH_MAX];
    if (!secret && opts_state_file(L"player-plays.txt", file)) store_write(file, "", 0);
}

/* Another window can have written the file since the first read: only the changes of this one go on top. */
static bool plays_merge(void) {
    int n = 0;
    Row *mine = malloc(sizeof *mine * (size_t)(nrows + 1));
    if (!mine) return false;
    uint64_t cleared = cleared_at();
    for (int i = 0; i < nrows; i++) if (rows[i].mine && rows[i].last > cleared) mine[n++] = rows[i];
    if (!plays_load()) { free(mine); return false; }
    for (int i = 0; i < n; i++) {
        const Row *m = &mine[i];
        Row *r = row_of(m->song);
        if (!r) continue;
        r->plays = m->set ? m->plays : r->plays + (m->plays > m->plays0 ? m->plays - m->plays0 : 0);
        r->skips += m->skips > m->skips0 ? m->skips - m->skips0 : 0;
        if (m->last >= r->last) { r->last = m->last; r->part = m->part; }
        r->plays0 = r->plays;
        r->skips0 = r->skips;
    }
    free(mine);
    return true;
}

void store_close(void) {
    log_close();
    wchar_t file[PLAT_PATH_MAX];
    if (!dirty || nrows < 0 || !opts_state_file(L"player-plays.txt", file) || !plays_merge()) return;
    dirty = false;
    if (nrows > MAX_PLAYS) {
        qsort(rows, (size_t)nrows, sizeof *rows, by_last);
        nrows = MAX_PLAYS;
        qsort(rows, (size_t)nrows, sizeof *rows, by_song);
    }
    size_t cap = (size_t)nrows * 80 + 1, n = 0;
    char *out = malloc(cap);
    if (!out) return;
    for (int i = 0; i < nrows; i++)
        n += (size_t)snprintf(out + n, cap - n, "%016llx %d %d %llu %d\n", (unsigned long long)rows[i].song, rows[i].plays, rows[i].skips,
                              (unsigned long long)rows[i].last, rows[i].part);
    store_write(file, out, n);
    free(out);
}
