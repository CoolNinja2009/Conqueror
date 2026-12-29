/* store.c: see store.h. */
#include "store.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "opts.h"
#include "../plat/plat_file.h"
#include "../plat/plat_paths.h"
#include "../plat/plat_sync.h"
#include "../plat/plat_time.h"

#define MAX_PREFS 128
#define MAX_PLAYS 20000        /* the oldest go first */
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

/* ---- the choices ---- */

static struct { char key[40], value[256]; } prefs[MAX_PREFS];
static int nprefs = -1;

static void prefs_read(void) {
    if (nprefs >= 0) return;
    nprefs = 0;
    wchar_t file[PLAT_PATH_MAX];
    char *all = opts_state_file(L"player-prefs.conf", file) ? store_read(file, 1 << 16, NULL) : NULL;
    for (char *s = all ? strtok(all, "\r\n") : NULL; s && nprefs < MAX_PREFS; s = strtok(NULL, "\r\n")) {
        char *eq = strchr(s, '=');
        if (!eq || *s == '#') continue;
        *eq = 0;
        snprintf(prefs[nprefs].key, sizeof prefs[0].key, "%s", s);
        snprintf(prefs[nprefs++].value, sizeof prefs[0].value, "%s", eq + 1);
    }
    free(all);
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
    if (i < 0) {
        if (nprefs == MAX_PREFS) return;
        i = nprefs++;
        snprintf(prefs[i].key, sizeof prefs[0].key, "%s", key);
    }
    snprintf(prefs[i].value, sizeof prefs[0].value, "%s", value);
    for (char *c = prefs[i].value; *c; c++)
        if (*c == '\r' || *c == '\n') *c = ' ';
    wchar_t file[PLAT_PATH_MAX];
    if (!opts_state_file(L"player-prefs.conf", file)) return;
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

typedef struct Row { uint64_t song, last; int plays, skips, part; } Row;
static Row *rows;          /* sorted by song */
static int nrows = -1, rows_cap;
static bool dirty;

static uint64_t path_hash(const char *path) {
    uint64_t h = 0xCBF29CE484222325ull;
    for (const unsigned char *c = (const unsigned char *)path; *c; c++) {
        unsigned b = *c >= 'A' && *c <= 'Z' && PLAT_SEPC != '/' ? *c + 32u : *c;
        h = (h ^ b) * 0x100000001B3ull;
    }
    return h;
}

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

static void plays_read(void) {
    if (nrows >= 0) return;
    nrows = 0;
    wchar_t file[PLAT_PATH_MAX];
    char *all = opts_state_file(L"player-plays.txt", file) ? store_read(file, 4 << 20, NULL) : NULL;
    for (char *s = all ? strtok(all, "\r\n") : NULL; s; s = strtok(NULL, "\r\n")) {
        Row r = { 0 };
        unsigned long long song, last;
        if (sscanf(s, "%llx %d %d %llu %d", &song, &r.plays, &r.skips, &last, &r.part) < 4 || !room()) continue;
        r.song = song;
        r.last = last;
        rows[nrows++] = r;
    }
    free(all);
    if (nrows) qsort(rows, (size_t)nrows, sizeof *rows, by_song);
}

Plays plays_of(const char *path) {
    plays_read();
    Row key = { .song = path_hash(path) };
    const Row *r = nrows ? bsearch(&key, rows, (size_t)nrows, sizeof *rows, by_song) : NULL;
    if (!r) return (Plays){ 0, 0, -1, 0 };
    uint64_t now = plat_time_now();
    return (Plays){ r->plays, r->skips, now > r->last ? (double)(now - r->last) / (double)HOUR : 0, r->part / 1000.0 };
}

static Row *row_for(const char *path) {
    if (secret) return NULL;
    plays_read();
    Row key = { .song = path_hash(path) };
    Row *r = nrows ? bsearch(&key, rows, (size_t)nrows, sizeof *rows, by_song) : NULL;
    if (!r) {
        if (!room()) return NULL;
        int at = nrows++;
        while (at > 0 && rows[at - 1].song > key.song) { rows[at] = rows[at - 1]; at--; }
        rows[at] = key;
        r = &rows[at];
    }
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
    r->part = 0;
}

void plays_clear(void) {
    plays_read();
    nrows = 0;
    dirty = true;
    store_close();
}

void store_close(void) {
    wchar_t file[PLAT_PATH_MAX];
    if (!dirty || nrows < 0 || !opts_state_file(L"player-plays.txt", file)) return;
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
