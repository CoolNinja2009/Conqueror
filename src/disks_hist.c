/* disks_hist.c: see disks_hist.h. The jobs run on the db thread (db.h); the other functions are pure. */
#include "disks_hist.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "db.h"
#include "json.h"
#include "plat/plat_sync.h"

#define MINUTE_MS 60000ll
#define DAY_MS 86400000ll
#define KEEP_LAYOUTS 500
#define KEEP_HEALTH 2000
#define KEEP_SPEED 500
#define KEEP_JOBS 500

static size_t length_of(const char *s, size_t cap) {
    const char *end = memchr(s, 0, cap);
    return end ? (size_t)(end - s) : cap;
}

/* ---- the key ---- */

/* Without the spaces at the ends. */
static int trimmed(const char *s, size_t cap, const char **out) {
    int n = (int)length_of(s, cap);
    while (n && s[n - 1] == ' ') n--;
    while (n && *s == ' ') s++, n--;
    *out = s;
    return n;
}

static bool has_serial(const DiskInfo *d) {
    const char *s;
    int n = trimmed(d->serial, sizeof d->serial, &s);
    if (n < 4) return false;
    for (int i = 1; i < n; i++)
        if (s[i] != s[0]) return true;
    return false;
}

bool disk_key(const DiskInfo *d, char *out, size_t cap) {
    int n;
    if (has_serial(d)) {
        const char *model, *serial;
        int ml = trimmed(d->model, sizeof d->model, &model), sl = trimmed(d->serial, sizeof d->serial, &serial);
        n = snprintf(out, cap, "s:%.*s|%.*s|%llu", ml, model, sl, serial, (unsigned long long)d->size);
    } else if (d->guid[0]) {
        n = snprintf(out, cap, "g:%.*s|%llu", (int)length_of(d->guid, sizeof d->guid), d->guid, (unsigned long long)d->size);
    } else {
        n = -1;
    }
    if (n < 0 || (size_t)n >= cap) {
        if (cap) out[0] = 0;
        return false;
    }
    return true;
}

/* ---- the layout as JSON ---- */

typedef struct Text { char *s; size_t n, cap; bool failed; } Text;

static void add(Text *t, const char *s, size_t n) {
    if (t->failed) return;
    if (t->n + n + 1 > t->cap) {
        size_t cap = (t->cap + n + 1) * 2;
        char *p = realloc(t->s, cap);
        if (!p) { t->failed = true; return; }
        t->s = p;
        t->cap = cap;
    }
    memcpy(t->s + t->n, s, n);
    t->n += n;
    t->s[t->n] = 0;
}

static void addf(Text *t, const char *fmt, ...) {
    char b[256];
    va_list a;
    va_start(a, fmt);
    int n = vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    if (n > 0) add(t, b, (size_t)n < sizeof b ? (size_t)n : sizeof b - 1);
}

/* The bytes of the UTF-8 character at s, 0 when it is not one (a label that was cut, for example). */
static int utf8_len(const unsigned char *s, size_t n) {
    unsigned char c = s[0];
    int len = c < 0x80 ? 1 : c >= 0xc2 && c < 0xe0 ? 2 : c >= 0xe0 && c < 0xf0 ? 3 : c >= 0xf0 && c < 0xf5 ? 4 : 0;
    if (!len || (size_t)len > n) return 0;
    for (int i = 1; i < len; i++)
        if ((s[i] & 0xc0) != 0x80) return 0;
    if ((c == 0xe0 && s[1] < 0xa0) || (c == 0xed && s[1] > 0x9f) || (c == 0xf0 && s[1] < 0x90) || (c == 0xf4 && s[1] > 0x8f)) return 0;
    return len;
}

static void add_string(Text *t, const char *key, const char *s, size_t cap) {
    size_t n = length_of(s, cap);
    addf(t, "\"%s\":\"", key);
    for (size_t i = 0; i < n;) {
        unsigned char c = (unsigned char)s[i];
        int len = utf8_len((const unsigned char *)s + i, n - i);
        if (!len) { add(t, "\xef\xbf\xbd", 3); i++; continue; }
        if (c == '"' || c == '\\') { add(t, "\\", 1); add(t, s + i, 1); }
        else if (c < 0x20) addf(t, "\\u%04x", c);
        else add(t, s + i, (size_t)len);
        i += (size_t)len;
    }
    add(t, "\"", 1);
}

static const char *style_word(DiskStyle s) {
    return s == DISK_GPT ? "gpt" : s == DISK_MBR ? "mbr" : s == DISK_BLANK ? "blank" : "other";
}

static const char *kind_word(DiskPartKind k) {
    static const char *const w[] = { "data", "efi", "msr", "recovery", "swap", "moving", "other" };
    return (unsigned)k < sizeof w / sizeof *w ? w[k] : "other";
}

char *disk_layout_json(const DiskInfo *d) {
    Text t = { 0 };
    addf(&t, "{\"style\":\"%s\",\"size\":%llu,\"sector\":%u,", style_word(d->style), (unsigned long long)d->size, (unsigned)d->sector);
    add_string(&t, "guid", d->guid, sizeof d->guid);
    addf(&t, ",\"partitions\":[");
    for (int i = 0; i < d->n_parts; i++) {
        const DiskPartInfo *p = &d->parts[i];
        addf(&t, "%s{\"number\":%d,\"start\":%llu,\"length\":%llu,\"kind\":\"%s\",", i ? "," : "", p->number,
             (unsigned long long)p->start, (unsigned long long)p->length, kind_word(p->kind));
        add_string(&t, "type", p->type, sizeof p->type);
        add(&t, ",", 1);
        add_string(&t, "guid", p->guid, sizeof p->guid);
        add(&t, ",", 1);
        add_string(&t, "name", p->name, sizeof p->name);
        add(&t, ",", 1);
        add_string(&t, "label", p->label, sizeof p->label);
        add(&t, ",", 1);
        add_string(&t, "fs", p->fs, sizeof p->fs);
        add(&t, "}", 1);
    }
    add(&t, "]}", 2);
    if (t.failed) { free(t.s); return NULL; }
    return t.s;
}

/* ---- the difference ---- */

/* The JSON reader keeps numbers as double, which is not exact above 2^53. So each number becomes a string first. */
static JsonNode *parse_exact(const char *s) {
    Text t = { 0 };
    bool in = false;
    while (*s) {
        if (!in && (*s == '-' || (*s >= '0' && *s <= '9'))) {
            size_t n = strspn(s, "-+.eE0123456789");
            add(&t, "\"", 1);
            add(&t, s, n);
            add(&t, "\"", 1);
            s += n;
            continue;
        }
        if (*s == '"') in = !in;
        if (in && *s == '\\' && s[1]) add(&t, s++, 1);
        add(&t, s++, 1);
    }
    JsonNode *root = t.failed || !t.s ? NULL : json_parse(t.s, t.n);
    free(t.s);
    return root;
}

static uint64_t number_of(const JsonNode *o, const char *key) {
    const char *s = json_get_str(o, key);
    return s ? strtoull(s, NULL, 10) : 0;
}

static const char *string_of(const JsonNode *o, const char *key) {
    const char *s = json_get_str(o, key);
    return s ? s : "";
}

static DiskLayoutChange *change_add(DiskLayoutChange *out, int cap, int *n, DiskLayoutKind kind, const JsonNode *a, const JsonNode *b) {
    if (*n >= cap) return NULL;
    DiskLayoutChange *c = &out[(*n)++];
    *c = (DiskLayoutChange){ .kind = kind, .number = (int)number_of(b ? b : a, "number") };
    c->old_start = number_of(a, "start");
    c->new_start = number_of(b, "start");
    c->old_length = number_of(a, "length");
    c->new_length = number_of(b, "length");
    snprintf(c->old_label, sizeof c->old_label, "%s", string_of(a, "label"));
    snprintf(c->new_label, sizeof c->new_label, "%s", string_of(b, "label"));
    snprintf(c->old_fs, sizeof c->old_fs, "%s", string_of(a, "fs"));
    snprintf(c->new_fs, sizeof c->new_fs, "%s", string_of(b, "fs"));
    return c;
}

static void compare_part(const JsonNode *a, const JsonNode *b, DiskLayoutChange *out, int cap, int *n) {
    if (number_of(a, "start") != number_of(b, "start")) change_add(out, cap, n, DISK_LAYOUT_MOVED, a, b);
    if (number_of(b, "length") > number_of(a, "length")) change_add(out, cap, n, DISK_LAYOUT_LARGER, a, b);
    if (number_of(b, "length") < number_of(a, "length")) change_add(out, cap, n, DISK_LAYOUT_SMALLER, a, b);
    bool label = strcmp(string_of(a, "label"), string_of(b, "label")) != 0;
    if (label || strcmp(string_of(a, "name"), string_of(b, "name")) != 0) {
        DiskLayoutChange *c = change_add(out, cap, n, DISK_LAYOUT_RENAMED, a, b);
        if (c && !label) {
            snprintf(c->old_label, sizeof c->old_label, "%s", string_of(a, "name"));
            snprintf(c->new_label, sizeof c->new_label, "%s", string_of(b, "name"));
        }
    }
    if (strcmp(string_of(a, "fs"), string_of(b, "fs")) != 0) change_add(out, cap, n, DISK_LAYOUT_OTHER_FS, a, b);
    if (strcmp(string_of(a, "type"), string_of(b, "type")) != 0) change_add(out, cap, n, DISK_LAYOUT_OTHER_TYPE, a, b);
}

int disks_layout_diff(const char *old_json, const char *new_json, DiskLayoutChange *out, int cap) {
    JsonNode *ra = parse_exact(old_json), *rb = parse_exact(new_json);
    const JsonNode *pa = json_get(ra, "partitions"), *pb = json_get(rb, "partitions");
    int n = -1;
    if (!pa || pa->type != JSON_ARRAY || !pb || pb->type != JSON_ARRAY) goto end;
    n = 0;
    if (strcmp(string_of(ra, "style"), string_of(rb, "style")) != 0) {
        if (cap > 0) {
            out[n] = (DiskLayoutChange){ .kind = DISK_LAYOUT_NEW_STYLE };
            snprintf(out[n].old_fs, sizeof out[n].old_fs, "%s", string_of(ra, "style"));
            snprintf(out[n].new_fs, sizeof out[n].new_fs, "%s", string_of(rb, "style"));
            n++;
        }
        goto end;
    }
    int na = pa->count, nb = pb->count;
    const JsonNode **a = calloc((size_t)na + nb + 1, sizeof *a), **mate = calloc((size_t)nb + 1, sizeof *mate);
    if (!a || !mate) { free(a); free(mate); n = -1; goto end; }
    const JsonNode **b = a + na;
    int i = 0;
    for (const JsonNode *x = pa->child; x; x = x->next) a[i++] = x;
    for (const JsonNode *x = pb->child; x; x = x->next) a[i++] = x;
    /* First by GUID, then by start for a pair in which one has no GUID. A matched old partition is set to NULL. */
    for (int by_start = 0; by_start < 2; by_start++) {
        for (int j = 0; j < nb; j++) {
            const char *g = string_of(b[j], "guid");
            for (i = 0; i < na && !mate[j]; i++) {
                if (!a[i]) continue;
                const char *h = string_of(a[i], "guid");
                bool same = by_start ? (!*g || !*h) && number_of(a[i], "start") == number_of(b[j], "start") : *g && !strcmp(g, h);
                if (same) { mate[j] = a[i]; a[i] = NULL; }
            }
        }
    }
    for (i = 0; i < na; i++)
        if (a[i]) change_add(out, cap, &n, DISK_LAYOUT_REMOVED, a[i], NULL);
    for (int j = 0; j < nb; j++) {
        if (mate[j]) compare_part(mate[j], b[j], out, cap, &n);
        else change_add(out, cap, &n, DISK_LAYOUT_ADDED, NULL, b[j]);
    }
    free(a);
    free(mate);
end:
    json_free(ra);
    json_free(rb);
    return n;
}

/* ---- save ---- */

static sqlite3_stmt *prepare(sqlite3 *db, const char *sql, const char *key) {
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK) return NULL;
    if (key) sqlite3_bind_text(st, 1, key, -1, SQLITE_STATIC);
    return st;
}

static bool finish(sqlite3_stmt *st) {
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc == SQLITE_DONE;
}

typedef struct SeenDisk { char key[DISK_KEY_CAP]; char *json; } SeenDisk;
typedef struct Seen { int n; SeenDisk *disk; } Seen;

static void seen_free(void *ctx) {
    Seen *s = ctx;
    for (int i = 0; i < s->n; i++) free(s->disk[i].json);
    free(s->disk);
    free(s);
}

static bool seen_job(sqlite3 *db, void *ctx) {
    Seen *s = ctx;
    for (int i = 0; i < s->n; i++) {
        const char *key = s->disk[i].key, *json = s->disk[i].json;
        sqlite3_stmt *st = prepare(db, "SELECT json, at FROM disk_layouts WHERE disk = ?1 ORDER BY at DESC LIMIT 1", key);
        if (!st) return false;
        int64_t at = db_now();
        bool same = false;
        if (sqlite3_step(st) == SQLITE_ROW) {
            const char *old = (const char *)sqlite3_column_text(st, 0);
            same = old && !strcmp(old, json);
            int64_t last = sqlite3_column_int64(st, 1);
            if (at <= last) at = last + 1;         /* two changes in one millisecond, or a clock that went back */
        }
        sqlite3_finalize(st);
        if (same) continue;
        st = prepare(db, "INSERT INTO disk_layouts (disk, at, json) VALUES (?1, ?2, ?3)", key);
        if (!st) return false;
        sqlite3_bind_int64(st, 2, at);
        sqlite3_bind_text(st, 3, json, -1, SQLITE_STATIC);
        if (!finish(st)) return false;
        st = prepare(db, "DELETE FROM disk_layouts WHERE disk = ?1 AND at NOT IN "
                         "(SELECT at FROM disk_layouts WHERE disk = ?1 ORDER BY at DESC LIMIT ?2)", key);
        if (!st) return false;
        sqlite3_bind_int(st, 2, KEEP_LAYOUTS);
        if (!finish(st)) return false;
    }
    return true;
}

void disks_hist_seen(const DiskList *l) {
    if (!l || l->count <= 0) return;
    Seen *s = calloc(1, sizeof *s);
    if (!s || !(s->disk = calloc((size_t)l->count, sizeof *s->disk))) { free(s); return; }
    for (int i = 0; i < l->count; i++) {
        const DiskInfo *d = &l->disks[i];
        /* A disk that cannot be read or is offline shows no labels: that is not a change. */
        if (d->error || d->offline || !d->size || !disk_key(d, s->disk[s->n].key, DISK_KEY_CAP)) continue;
        if ((s->disk[s->n].json = disk_layout_json(d)) != NULL) s->n++;
    }
    if (s->n) db_post(seen_job, s, seen_free);
    else seen_free(s);
}

#define HEALTH_COLUMNS "at, level, celsius, wear_percent, life_left_percent, hours, starts, bad_sectors, media_errors, " \
                       "cable_errors, unsafe_stops, bytes_written, bytes_read"

static void health_row(sqlite3_stmt *st, DiskHealthPoint *p) {
    p->time = sqlite3_column_int64(st, 0);
    p->level = (DiskLevel)sqlite3_column_int(st, 1);
    p->celsius = sqlite3_column_int(st, 2);
    p->wear_percent = sqlite3_column_int(st, 3);
    p->life_left_percent = sqlite3_column_int(st, 4);
    int64_t *v[] = { &p->hours, &p->starts, &p->bad_sectors, &p->media_errors, &p->cable_errors, &p->unsafe_stops,
                     &p->bytes_written, &p->bytes_read };
    for (int i = 0; i < 8; i++) *v[i] = sqlite3_column_int64(st, 5 + i);
}

typedef struct SaveHealth { char key[DISK_KEY_CAP]; DiskHealthPoint p; } SaveHealth;

/* A newer point of the same 10 minutes keeps the values that only the older one knows. */
static void keep_known(DiskHealthPoint *p, const DiskHealthPoint *old) {
    if (p->level == DISK_HEALTH_NONE) p->level = old->level;
#define KEEP(m) if (p->m < 0) p->m = old->m
    KEEP(celsius); KEEP(wear_percent); KEEP(life_left_percent); KEEP(hours); KEEP(starts); KEEP(bad_sectors);
    KEEP(media_errors); KEEP(cable_errors); KEEP(unsafe_stops); KEEP(bytes_written); KEEP(bytes_read);
#undef KEEP
}

/* One row for each bucket before the time `before`: the newest one stays. */
static bool thin(sqlite3 *db, const char *key, int64_t before, int64_t bucket) {
    sqlite3_stmt *st = prepare(db, "DELETE FROM disk_health WHERE disk = ?1 AND at < ?2 AND at NOT IN "
                                   "(SELECT max(at) FROM disk_health WHERE disk = ?1 GROUP BY at / ?3)", key);
    if (!st) return false;
    sqlite3_bind_int64(st, 2, before);
    sqlite3_bind_int64(st, 3, bucket);
    return finish(st);
}

static int rows_of(sqlite3 *db, const char *key) {
    sqlite3_stmt *st = prepare(db, "SELECT count(*) FROM disk_health WHERE disk = ?1", key);
    if (!st) return 0;
    int n = sqlite3_step(st) == SQLITE_ROW ? sqlite3_column_int(st, 0) : 0;
    sqlite3_finalize(st);
    return n;
}

static bool health_job(sqlite3 *db, void *ctx) {
    SaveHealth *s = ctx;
    DiskHealthPoint p = s->p;
    sqlite3_stmt *st = prepare(db, "SELECT " HEALTH_COLUMNS " FROM disk_health WHERE disk = ?1 ORDER BY at DESC LIMIT 1", s->key);
    if (!st) return false;
    DiskHealthPoint last = { 0 };
    bool have = sqlite3_step(st) == SQLITE_ROW;
    if (have) health_row(st, &last);
    sqlite3_finalize(st);
    DiskWorse w[DISK_WORSE_KINDS];
    /* A change in one of the two directions keeps both rows: a worse value must stay in the history. */
    if (have && p.time >= last.time && p.time / (10 * MINUTE_MS) == last.time / (10 * MINUTE_MS)
        && !disk_health_worse(&last, &p, w, DISK_WORSE_KINDS) && !disk_health_worse(&p, &last, w, DISK_WORSE_KINDS)) {
        keep_known(&p, &last);
        st = prepare(db, "DELETE FROM disk_health WHERE disk = ?1 AND at = ?2", s->key);
        if (!st) return false;
        sqlite3_bind_int64(st, 2, last.time);
        if (!finish(st)) return false;
    }
    st = prepare(db, "INSERT OR REPLACE INTO disk_health (disk, " HEALTH_COLUMNS ") "
                     "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14)", s->key);
    if (!st) return false;
    int64_t v[] = { p.time, p.level, p.celsius, p.wear_percent, p.life_left_percent, p.hours, p.starts, p.bad_sectors,
                    p.media_errors, p.cable_errors, p.unsafe_stops, p.bytes_written, p.bytes_read };
    for (int i = 0; i < 13; i++) sqlite3_bind_int64(st, 2 + i, v[i]);
    if (!finish(st)) return false;

    int64_t now = db_now();
    st = prepare(db, "DELETE FROM disk_health WHERE disk = ?1 AND at < ?2", s->key);
    if (!st) return false;
    sqlite3_bind_int64(st, 2, now - 1096 * DAY_MS);        /* 3 years */
    if (!finish(st)) return false;
    if (rows_of(db, s->key) <= KEEP_HEALTH) return true;
    if (!thin(db, s->key, now - 30 * DAY_MS, DAY_MS)) return false;
    /* The last 30 days can hold 4,320 rows: then they get one for each hour. */
    if (rows_of(db, s->key) > KEEP_HEALTH && !thin(db, s->key, now - DAY_MS, 60 * MINUTE_MS)) return false;
    st = prepare(db, "DELETE FROM disk_health WHERE disk = ?1 AND at NOT IN "
                     "(SELECT at FROM disk_health WHERE disk = ?1 ORDER BY at DESC LIMIT ?2)", s->key);
    if (!st) return false;
    sqlite3_bind_int(st, 2, KEEP_HEALTH);
    return finish(st);
}

void disks_hist_health(const DiskInfo *d, const DiskHealthPoint *p) {
    SaveHealth *s = calloc(1, sizeof *s);
    if (!s) return;
    if (!disk_key(d, s->key, sizeof s->key)) { free(s); return; }
    s->p = *p;
    if (!s->p.time) s->p.time = db_now();
    db_post(health_job, s, free);
}

typedef struct SaveSpeed { char key[DISK_KEY_CAP]; DiskSpeedPoint p; } SaveSpeed;

static bool speed_job(sqlite3 *db, void *ctx) {
    SaveSpeed *s = ctx;
    const DiskSpeedPoint *p = &s->p;
    sqlite3_stmt *st = prepare(db, "INSERT INTO disk_speed (disk, at, model, kind, block, depth, rate, iops, us_avg, us_99) "
                                   "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10)", s->key);
    if (!st) return false;
    sqlite3_bind_int64(st, 2, p->time);
    sqlite3_bind_text(st, 3, p->model, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 4, p->kind, -1, SQLITE_STATIC);
    int64_t v[] = { p->block, p->depth, (int64_t)p->rate, (int64_t)p->iops, p->us_avg, p->us_99 };
    for (int i = 0; i < 6; i++) sqlite3_bind_int64(st, 5 + i, v[i]);
    if (!finish(st)) return false;
    st = prepare(db, "DELETE FROM disk_speed WHERE id NOT IN (SELECT id FROM disk_speed ORDER BY at DESC, id DESC LIMIT ?1)", NULL);
    if (!st) return false;
    sqlite3_bind_int(st, 1, KEEP_SPEED);
    return finish(st);
}

void disks_hist_speed(const DiskInfo *d, const DiskSpeedPoint *p) {
    SaveSpeed *s = calloc(1, sizeof *s);
    if (!s) return;
    if (!disk_key(d, s->key, sizeof s->key)) { free(s); return; }
    s->p = *p;
    s->p.kind[sizeof s->p.kind - 1] = 0;
    snprintf(s->p.model, sizeof s->p.model, "%.*s", (int)length_of(d->model, sizeof d->model), d->model);
    if (!s->p.time) s->p.time = db_now();
    db_post(speed_job, s, free);
}

/* ---- the log of the jobs ---- */

typedef struct SaveJob { int64_t at; bool end; char *text[3]; } SaveJob;

static void job_drop(void *ctx) {
    SaveJob *s = ctx;
    for (int i = 0; i < 3; i++) free(s->text[i]);
    free(s);
}
static bool job_job(sqlite3 *db, void *ctx) {
    SaveJob *s = ctx;
    sqlite3_stmt *st;
    if (s->end) {
        if (!(st = prepare(db, "UPDATE disk_jobs SET ended = ?1, result = ?2, detail = ?3 WHERE at = ?4 AND ended = 0", NULL))) return false;
        sqlite3_bind_int64(st, 1, db_now());
        sqlite3_bind_int64(st, 4, s->at);
        for (int i = 0; i < 2; i++) sqlite3_bind_text(st, 2 + i, s->text[i], -1, SQLITE_STATIC);
        return finish(st);
    }
    if (!(st = prepare(db, "INSERT INTO disk_jobs (at, disk, title, steps) VALUES (?1, ?2, ?3, ?4)", NULL))) return false;
    sqlite3_bind_int64(st, 1, s->at);
    for (int i = 0; i < 3; i++) sqlite3_bind_text(st, 2 + i, s->text[i], -1, SQLITE_STATIC);
    if (!finish(st)) return false;
    if (!(st = prepare(db, "DELETE FROM disk_jobs WHERE id NOT IN (SELECT id FROM disk_jobs ORDER BY id DESC LIMIT ?1)", NULL))) return false;
    sqlite3_bind_int(st, 1, KEEP_JOBS);
    return finish(st);
}
static char *copy_text(const char *s) {
    size_t n = s ? strlen(s) : 0;
    char *c = malloc(n + 1);
    if (c) { memcpy(c, s ? s : "", n); c[n] = 0; }
    return c;
}
static void job_post(int64_t at, bool end, const char *a, const char *b, const char *c) {
    SaveJob *s = calloc(1, sizeof *s);
    if (!s) return;
    s->at = at;
    s->end = end;
    s->text[0] = copy_text(a);
    s->text[1] = copy_text(b);
    s->text[2] = copy_text(c);
    if (s->text[0] && s->text[1] && s->text[2]) db_post(job_job, s, job_drop); else job_drop(s);
}
int64_t disks_hist_job_begin(const char *disk, const char *title, const char *steps) {
    static int64_t last;                           /* the time is the name of the row: two jobs never have the same one */
    int64_t at = db_now();
    if (at <= last) at = last + 1;
    last = at;
    job_post(at, false, disk, title, steps);
    return at;
}
void disks_hist_job_end(int64_t at, const char *result, const char *detail) { if (at) job_post(at, true, result, detail, NULL); }

/* ---- read ---- */

struct DiskHist {
    PlatAtomic refs, ready;            /* refs: the caller and the job */
    void (*wake)(void);
    char key[DISK_KEY_CAP];
    DiskHistData data;
};

static void hist_unref(DiskHist *h) {
    if (plat_atomic_dec(&h->refs)) return;
    for (int i = 0; i < h->data.n_layouts; i++) free(h->data.layouts[i].json);
    free(h->data.layouts);
    free(h->data.health);
    free(h->data.speed);
    for (int i = 0; i < h->data.n_jobs; i++) {
        DiskHistJob *j = &h->data.jobs[i];
        free(j->disk); free(j->title); free(j->steps); free(j->result); free(j->detail);
    }
    free(h->data.jobs);
    free(h);
}

/* Room for one more item. */
static bool grow(void **list, int n, size_t size) {
    if (n & (n - 1)) return true;                  /* full only at 0 and at each power of two */
    void *p = realloc(*list, (size_t)(n ? n * 2 : 1) * size);
    if (p) *list = p;
    return p != NULL;
}

static bool hist_job(sqlite3 *db, void *ctx) {
    DiskHist *h = ctx;
    DiskHistData *d = &h->data;
    if (plat_atomic_get(&h->refs) < 2) return true;    /* the caller freed it */
    sqlite3_stmt *st;
    if (h->key[0]) {
        if (!(st = prepare(db, "SELECT at, json FROM disk_layouts WHERE disk = ?1 ORDER BY at DESC", h->key))) return false;
        while (sqlite3_step(st) == SQLITE_ROW && grow((void **)&d->layouts, d->n_layouts, sizeof *d->layouts)) {
            const char *json = (const char *)sqlite3_column_text(st, 1);
            size_t n = json ? strlen(json) + 1 : 0;
            char *copy = n ? malloc(n) : NULL;
            if (!copy) continue;
            memcpy(copy, json, n);
            d->layouts[d->n_layouts++] = (DiskHistLayout){ sqlite3_column_int64(st, 0), copy };
        }
        sqlite3_finalize(st);
        if (!(st = prepare(db, "SELECT " HEALTH_COLUMNS " FROM disk_health WHERE disk = ?1 ORDER BY at", h->key))) return false;
        while (sqlite3_step(st) == SQLITE_ROW && grow((void **)&d->health, d->n_health, sizeof *d->health))
            health_row(st, &d->health[d->n_health++]);
        sqlite3_finalize(st);
    }
    st = prepare(db, "SELECT at, kind, block, depth, rate, iops, us_avg, us_99, model FROM disk_speed "
                     "ORDER BY at DESC, id DESC LIMIT ?1", NULL);
    if (!st) return false;
    sqlite3_bind_int(st, 1, KEEP_SPEED);
    while (sqlite3_step(st) == SQLITE_ROW && grow((void **)&d->speed, d->n_speed, sizeof *d->speed)) {
        DiskSpeedPoint *p = &d->speed[d->n_speed++];
        const char *kind = (const char *)sqlite3_column_text(st, 1), *model = (const char *)sqlite3_column_text(st, 8);
        *p = (DiskSpeedPoint){ .time = sqlite3_column_int64(st, 0), .block = (uint32_t)sqlite3_column_int64(st, 2),
                               .depth = (uint32_t)sqlite3_column_int64(st, 3), .rate = (uint64_t)sqlite3_column_int64(st, 4),
                               .iops = (uint64_t)sqlite3_column_int64(st, 5), .us_avg = (uint32_t)sqlite3_column_int64(st, 6),
                               .us_99 = (uint32_t)sqlite3_column_int64(st, 7) };
        snprintf(p->kind, sizeof p->kind, "%s", kind ? kind : "");
        snprintf(p->model, sizeof p->model, "%s", model ? model : "");
    }
    sqlite3_finalize(st);
    if (!(st = prepare(db, "SELECT at, ended, disk, title, steps, result, detail FROM disk_jobs ORDER BY id DESC", NULL))) return false;
    while (sqlite3_step(st) == SQLITE_ROW && grow((void **)&d->jobs, d->n_jobs, sizeof *d->jobs)) {
        DiskHistJob j = { .at = sqlite3_column_int64(st, 0), .ended = sqlite3_column_int64(st, 1) };
        char **v[] = { &j.disk, &j.title, &j.steps, &j.result, &j.detail };
        for (int i = 0; i < 5; i++) *v[i] = copy_text((const char *)sqlite3_column_text(st, 2 + i));
        d->jobs[d->n_jobs++] = j;
        if (!j.disk || !j.title || !j.steps || !j.result || !j.detail) { sqlite3_finalize(st); d->n_jobs--; for (int i = 0; i < 5; i++) free(*v[i]); return false; }
    }
    sqlite3_finalize(st);
    return true;
}

/* Also runs when the database is closed: the data is then empty. */
static void hist_done(void *ctx) {
    DiskHist *h = ctx;
    plat_atomic_set(&h->ready, 1);
    if (h->wake && plat_atomic_get(&h->refs) > 1) h->wake();
    hist_unref(h);
}

DiskHist *disks_hist_ask(const char *key, void (*wake)(void)) {
    DiskHist *h = calloc(1, sizeof *h);
    if (!h) return NULL;
    h->refs = 2;
    h->wake = wake;
    if (key) snprintf(h->key, sizeof h->key, "%s", key);
    db_post(hist_job, h, hist_done);
    return h;
}

const DiskHistData *disks_hist_take(DiskHist *h) { return h && plat_atomic_get(&h->ready) ? &h->data : NULL; }

void disks_hist_free(DiskHist *h) {
    if (h) hist_unref(h);
}

/* ---- decisions ---- */

static void worse_add(DiskWorse *out, int cap, int *n, DiskWorseKind kind, int64_t a, int64_t b) {
    if (*n < cap) out[(*n)++] = (DiskWorse){ kind, a, b };
}

static int wear_step(int wear) { return wear >= 100 ? 3 : wear >= 90 ? 2 : wear >= 80 ? 1 : 0; }

int disk_health_worse(const DiskHealthPoint *old, const DiskHealthPoint *now, DiskWorse *out, int cap) {
    int n = 0;
    if (old->level != DISK_HEALTH_NONE && now->level > old->level) worse_add(out, cap, &n, DISK_WORSE_LEVEL, old->level, now->level);
#define MORE(m, kind) if (old->m >= 0 && now->m > old->m) worse_add(out, cap, &n, kind, old->m, now->m)
    MORE(bad_sectors, DISK_WORSE_BAD_SECTORS);
    MORE(media_errors, DISK_WORSE_MEDIA_ERRORS);
    MORE(cable_errors, DISK_WORSE_CABLE_ERRORS);
#undef MORE
    if (old->wear_percent >= 0 && wear_step(now->wear_percent) > wear_step(old->wear_percent))
        worse_add(out, cap, &n, DISK_WORSE_WEAR, old->wear_percent, now->wear_percent);
    if (old->life_left_percent > 10 && now->life_left_percent >= 0 && now->life_left_percent <= 10)
        worse_add(out, cap, &n, DISK_WORSE_LIFE_LOW, old->life_left_percent, now->life_left_percent);
    if (old->celsius >= 0 && old->celsius < 70 && now->celsius >= 70) worse_add(out, cap, &n, DISK_WORSE_HOT, old->celsius, now->celsius);
    return n;
}

static int wear_of(const DiskHealthPoint *p) {
    return p->wear_percent >= 0 ? p->wear_percent : p->life_left_percent >= 0 && p->life_left_percent <= 100 ? 100 - p->life_left_percent : -1;
}

static int capped(double days) { return days >= DISK_LIFE_MAX_DAYS ? DISK_LIFE_MAX_DAYS : days > 0 ? (int)(days + 0.5) : 0; }

bool disk_life(const DiskHealthPoint *p, int n, DiskLife *out) {
    int first = -1, last = -1;
    int64_t hours = -1;
    for (int i = 0; i < n; i++) {
        if (p[i].hours >= 0) hours = p[i].hours;
        if (wear_of(&p[i]) < 0) continue;
        if (first < 0) first = i;
        last = i;
    }
    if (last < 0) return false;
    int wear = wear_of(&p[last]);
    if (wear == 0) return false;
    int change = wear - wear_of(&p[first]);
    double span = (double)(p[last].time - p[first].time) / DAY_MS;
    double left = wear < 100 ? 100 - wear : 0, days, low, high;
    bool history = change >= 2 && span >= 30;
    /* Each percent is a whole number: each reading can be wrong by 1. */
    if (history) {
        days = left * span / change;
        low = (left - 1) * span / (change + 2);
        high = change > 2 ? (left + 1) * span / (change - 2) : DISK_LIFE_MAX_DAYS;
    } else {
        if (wear < 3 || hours < 500) return false;
        double per = (double)hours / 24;
        days = left * per / wear;
        low = (left - 1) * per / (wear + 1);
        high = (left + 1) * per / (wear - 1);
    }
    if (!left) days = low = high = 0;
    *out = (DiskLife){ capped(low), capped(days), capped(high), high >= DISK_LIFE_MAX_DAYS, history };
    return true;
}

/* ---- what changed ---- */

/* The disk of list that is d and is not yet taken, or -1. */
static int find_disk(const DiskList *list, const DiskInfo *d, const bool *taken) {
    char key[DISK_KEY_CAP], other[DISK_KEY_CAP];
    bool has = disk_key(d, key, sizeof key);
    int best = -1;
    for (int i = 0; has && i < list->count; i++) {
        if (taken[i] || !list->disks[i].size || !disk_key(&list->disks[i], other, sizeof other) || strcmp(key, other)) continue;
        if (!strcmp(list->disks[i].path, d->path)) return i;   /* two sticks can have the same false serial number */
        if (best < 0) best = i;
    }
    if (best >= 0) return best;
    /* Without a serial number the key is absent, or it is the GUID, which a new partition table changes. */
    for (int i = 0; i < list->count; i++) {
        const DiskInfo *e = &list->disks[i];
        if (!taken[i] && e->size == d->size && !strcmp(e->path, d->path) && (!has_serial(d) || !has_serial(e))) return i;
    }
    return -1;
}

static bool can_fill(const DiskInfo *d, const DiskPartInfo *p) {
    static const char *const read_only[] = { "iso9660", "udf", "cdfs", "squashfs", "erofs", "cramfs" };
    if (d->read_only || !p->mount[0] || !p->has_space) return false;
    if (p->kind == DISK_PART_EFI || p->kind == DISK_PART_MSR || p->kind == DISK_PART_RECOVERY) return false;
    for (size_t i = 0; i < sizeof read_only / sizeof *read_only; i++) {
        const char *a = p->fs, *b = read_only[i];
        while (*a && (*a | 0x20) == (*b | 0x20)) a++, b++;
        if (!*a && !*b) return false;
    }
    return true;
}

static bool is_full(const DiskPartInfo *p) {
    double free_bytes = (double)p->free, total = (double)p->used + free_bytes;
    return total > 0 && ((free_bytes < total * 0.05 && p->free < 20ull << 30) || free_bytes < total * 0.01);
}

static const DiskPartInfo *find_part(const DiskInfo *d, const DiskPartInfo *like) {
    for (int i = 0; i < d->n_parts; i++) {
        const DiskPartInfo *p = &d->parts[i];
        if (like->guid[0] && p->guid[0] ? !strcmp(like->guid, p->guid) : like->start == p->start) return p;
    }
    return NULL;
}

int disks_changes(const DiskList *before, const DiskList *now, DiskChange *out, int cap) {
    if (!before || !now) return 0;
    bool *taken = calloc((size_t)before->count + 1, sizeof *taken);
    if (!taken) return 0;
    int n = 0;
    for (int i = 0; i < now->count && n < cap; i++) {
        const DiskInfo *d = &now->disks[i];
        if (!d->size) continue;                    /* a card reader without a card */
        int at = find_disk(before, d, taken);
        if (at < 0) { out[n++] = (DiskChange){ DISK_CHANGE_ARRIVED, d, NULL }; continue; }
        taken[at] = true;
        for (int k = 0; k < d->n_parts && n < cap; k++) {
            const DiskPartInfo *p = &d->parts[k], *was = find_part(&before->disks[at], p);
            if (was && can_fill(d, p) && can_fill(&before->disks[at], was) && is_full(p) && !is_full(was))
                out[n++] = (DiskChange){ DISK_CHANGE_FULL, d, p };
        }
    }
    for (int i = 0; i < before->count && n < cap; i++)
        if (!taken[i] && before->disks[i].size) out[n++] = (DiskChange){ DISK_CHANGE_GONE, &before->disks[i], NULL };
    free(taken);
    return n;
}
