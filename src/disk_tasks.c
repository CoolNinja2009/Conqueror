/* disk_tasks.c: see disk_tasks.h. */
#include "disk_tasks.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disk_images.h"
#include "disks_doc.h"
#include "plat/plat_time.h"

#define FT_1970 116444736000000000ull
#define DAY_MS 86400000ll

typedef struct Buf { char *s; size_t n, cap; bool bad; } Buf;
static void put(Buf *b, const char *s) {
    size_t n = strlen(s);
    if (b->bad) return;
    if (b->n + n + 1 > b->cap) {
        size_t cap = (b->n + n + 1) * 2;
        char *v = realloc(b->s, cap);
        if (!v) { b->bad = true; return; }
        b->s = v;
        b->cap = cap;
    }
    memcpy(b->s + b->n, s, n + 1);
    b->n += n;
}
static void say(Buf *b, const char *fmt, ...) {
    char t[400];
    va_list a;
    va_start(a, fmt);
    int n = vsnprintf(t, sizeof t, fmt, a);
    va_end(a);
    if (n < 0 || n >= (int)sizeof t) b->bad = true; else put(b, t);
}
static void quoted(Buf *b, const char *s) {
    char *q = image_quote(s);
    if (q) put(b, q); else b->bad = true;
    if (q) memset(q, 0, strlen(q));
    free(q);
}
static void member(Buf *b, const char *k, const char *s) { if (s[0]) { say(b, ",\"%s\":", k); quoted(b, s); } }
static char *end(Buf *b) {
    if (!b->bad) return b->s;
    if (b->s) memset(b->s, 0, b->n);
    free(b->s);
    return NULL;
}
static char *copy(const char *s) {
    size_t n = strlen(s) + 1;
    char *c = malloc(n);
    if (c) memcpy(c, s, n);
    return c;
}
static bool same_text(const char *a, const char *b) {
    while (*a && *b && tolower((unsigned char)*a) == tolower((unsigned char)*b)) { a++; b++; }
    return *a == *b;
}
static int in(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* ---- a job ---------------------------------------------------------------------------------------------------------------- */

void task_init(DiskTask *t, TaskKind kind, const char *id, int64_t now) {
    memset(t, 0, sizeof *t);
    snprintf(t->id, sizeof t->id, "%s", id);
    t->kind = kind;
    t->made = now;
    t->days = 1u << 1;
    t->day = 1;
    t->hour = 20;
    t->keep = kind == TASK_FILES ? (TaskKeep){ 5, 14, 8, 12, 0 } : (TaskKeep){ 3, 0, 4, 3, 0 };
    t->full_every = 8;
}
void task_free(DiskTask *t) {
    for (int i = 0; i < t->n_sources; i++) free(t->source[i]);
    free(t->source);
    memset(t, 0, sizeof *t);
}
bool task_copy(DiskTask *to, const DiskTask *from) {
    *to = *from;
    to->source = NULL;
    to->n_sources = 0;
    for (int i = 0; i < from->n_sources; i++) if (!task_source(to, from->source[i])) { task_free(to); return false; }
    return true;
}
bool task_source(DiskTask *t, const char *path) {
    if (!path[0] || t->n_sources == TASK_SOURCES) return false;
    for (int i = 0; i < t->n_sources; i++) if (!strcmp(t->source[i], path)) return false;
    char **v = realloc(t->source, (size_t)(t->n_sources + 1) * sizeof *v), *s = copy(path);
    if (v) t->source = v;
    if (!v || !s) { free(s); return false; }
    v[t->n_sources++] = s;
    return true;
}
void task_no_source(DiskTask *t, int i) {
    if (i < 0 || i >= t->n_sources) return;
    free(t->source[i]);
    memmove(&t->source[i], &t->source[i + 1], (size_t)(--t->n_sources - i) * sizeof *t->source);
}
void task_disk(DiskTask *t, const DiskInfo *d, const DiskPartInfo *p) {
    memset(&t->disk, 0, sizeof t->disk);
    snprintf(t->disk.name, sizeof t->disk.name, "%.127s", d->model);
    snprintf(t->disk.serial, sizeof t->disk.serial, "%.79s", d->serial);
    snprintf(t->disk.guid, sizeof t->disk.guid, "%.47s", d->guid);
    t->disk.size = d->size;
    if (p) { t->disk.start[0] = p->start; t->disk.n = 1; }
}
int task_find(const DiskTask *t, const DiskList *l, bool part[TASK_PARTS * 4]) {
    DiskInfo like = { 0 };
    memset(part, 0, TASK_PARTS * 4 * sizeof *part);
    if (!l || !t->disk.size) return -1;
    snprintf(like.model, sizeof like.model, "%s", t->disk.name);
    snprintf(like.serial, sizeof like.serial, "%s", t->disk.serial);
    snprintf(like.guid, sizeof like.guid, "%s", t->disk.guid);
    like.size = t->disk.size;
    /* A disk without a serial number needs its place in disk_find. The place can change, so only one such disk is sure. */
    int at = -1;
    if (like.serial[0] || like.guid[0]) at = disk_find(l, &like);
    else for (int i = 0; i < l->count; i++) if (!strcmp(l->disks[i].model, like.model) && l->disks[i].size == like.size) { if (at >= 0) return -1; at = i; }
    if (at < 0) return -1;
    const DiskInfo *d = &l->disks[at];
    for (int k = 0; k < t->disk.n; k++) {
        bool found = false;
        for (int i = 0; i < d->n_parts && i < TASK_PARTS * 4; i++) if (d->parts[i].start == t->disk.start[k]) part[i] = found = true;
        if (!found) return -2;
    }
    return at;
}

static bool name_ok(const char *s) {       /* the name is also a folder */
    size_t n = strlen(s);
    if (!n || s[0] == ' ' || s[n - 1] == ' ' || s[n - 1] == '.') return false;
    for (; *s; s++) if ((unsigned char)*s < 32 || strchr("\\/:*?\"<>|", *s)) return false;
    return true;
}
bool task_folder(const DiskTask *t, char *out, size_t cap) {
    size_t n = strlen(t->to);
    char sep = strchr(t->to, 0x5C) || (n > 1 && t->to[1] == ':') ? 0x5C : '/';
    char mid[2] = { n && (t->to[n - 1] == 0x5C || t->to[n - 1] == '/') ? 0 : sep, 0 };
    int k = n && t->name[0] ? snprintf(out, cap, "%s%s%s", t->to, mid, t->name) : -1;
    if (k < 0 || k >= (int)cap) { if (cap) out[0] = 0; return false; }
    return true;
}
static bool inside(const char *path, const char *folder) {      /* also when they are the same */
    size_t n = strlen(folder);
    while (n > 1 && (folder[n - 1] == 0x5C || folder[n - 1] == '/')) n--;
    for (size_t i = 0; i < n; i++) if (tolower((unsigned char)path[i]) != tolower((unsigned char)folder[i])) return false;
    return !path[n] || path[n] == 0x5C || path[n] == '/';
}
bool task_wrong(const DiskTask *t, const DiskTasks *all, char *out, size_t cap) {
    const char *why = NULL;
    char folder[2300];
    if (t->kind == TASK_FILES && !t->n_sources) why = "Choose what to back up.";
    else if (t->kind == TASK_IMAGE && !t->disk.size) why = "Choose a disk.";
    else if (!t->name[0]) why = "Enter a name.";
    else if (!name_ok(t->name)) why = "The name can't have these characters: \\ / : * ? \" < > |";
    else if (!t->to[0]) why = "Choose where to save the backup.";
    else if (!task_folder(t, folder, sizeof folder)) why = "The path of the folder is too long.";
    else if (t->when == TASK_WEEKLY && !(t->days & 127)) why = "Choose a day.";
    else if (t->web[0] && strncmp(t->web, "https://", 8)) why = "The web address needs to start with https://.";
    for (int i = 0; !why && i < t->n_sources; i++) if (inside(t->source[i], folder)) why = "The backup can't be in the same place as its files.";
    for (int i = 0; !why && all && i < all->n; i++) if (strcmp(all->v[i].id, t->id) && same_text(all->v[i].name, t->name)) why = "Another job has this name.";
    if (cap) snprintf(out, cap, "%s", why ? why : "");
    return why != NULL;
}

/* ---- the time ---------------------------------------------------------------------------------------------------------------- */

static bool local_of(int64_t ms, PlatDate *d) { return plat_time_to_local((uint64_t)ms * 10000 + FT_1970, d); }
int64_t task_next(const DiskTask *t) {
    int64_t from = t->last > t->made ? t->last : t->made;
    PlatDate d;
    if (t->when == TASK_BY_HAND || t->when == TASK_SHUTDOWN) return 0;
    /* each day at noon has its own date, also when the clock changes */
    if (!local_of(from, &d)) return 0;
    int64_t noon = from + ((12 - d.hour) * 60 - d.minute) * 60000ll;
    for (int i = 0; i < 64; i++, noon += DAY_MS) {
        uint64_t ft;
        if (!local_of(noon, &d)) return 0;
        if (t->when == TASK_WEEKLY && !(t->days >> d.weekday & 1)) continue;
        if (t->when == TASK_MONTHLY && d.day != t->day) continue;
        PlatDate at = { d.year, d.month, d.day, d.weekday, t->hour, t->minute, 0, 0 };
        if (!plat_time_from_local(&at, &ft)) continue;
        int64_t ms = (int64_t)((ft - FT_1970) / 10000);
        if (ms > from) return ms;
    }
    return 0;
}
bool task_due(const DiskTask *t, int64_t now) {
    if (t->last > now + DAY_MS) return false;          /* the clock of the PC is wrong */
    int64_t n = task_next(t);
    return n && n <= now;
}
bool task_due_off(const DiskTask *t, int64_t now) {
    if (t->when != TASK_SHUTDOWN) return false;
    return t->result != TASK_GOOD || now - t->last >= 3600000 || t->last > now + DAY_MS;
}
bool task_due_connect(const DiskTask *t, int64_t now) {
    PlatDate a, b;
    if (!t->connect) return false;
    if (!t->last) return true;
    return local_of(t->last, &a) && local_of(now, &b) && (a.year != b.year || a.month != b.month || a.day != b.day);
}

/* ---- the requests -------------------------------------------------------------------------------------------------------------- */

static void masks(Buf *b, const char *k, const char *s, bool *any) {
    bool some = false;
    while (*s) {
        size_t n = strcspn(s, ";,");
        const char *e = s + n, *f = s;
        while (f < e && *f == ' ') f++;
        while (e > f && e[-1] == ' ') e--;
        if (e > f) {
            char one[200];
            snprintf(one, sizeof one, "%.*s", (int)(e - f), f);
            if (some) put(b, ","); else say(b, "%s\"%s\":[", *any ? "," : "", k);
            quoted(b, one);
            some = *any = true;
        }
        s += n;
        if (*s) s++;
    }
    if (some) put(b, "]");
}
char *task_args(const DiskTask *t, const char *password, bool planned) {
    Buf b = { 0 };
    char store[2300];
    bool any = false;
    if (t->kind != TASK_FILES || !t->n_sources || !task_folder(t, store, sizeof store)) return NULL;
    put(&b, "{\"store\":");
    quoted(&b, store);
    if (planned) member(&b, "store_id", t->store);
    member(&b, "name", t->name);
    put(&b, ",\"sources\":[");
    for (int i = 0; i < t->n_sources; i++) { if (i) put(&b, ","); quoted(&b, t->source[i]); }
    put(&b, "],\"filters\":{");
    masks(&b, "include", t->only, &any);
    masks(&b, "exclude", t->leave, &any);
    put(&b, "}");
    if (password) member(&b, "password", password);
    put(&b, "}");
    return end(&b);
}
char *task_prune_args(const DiskTask *t, const char *password, const char *plan, int offset) {
    const TaskKeep *k = &t->keep;
    const struct { const char *name; int n; } v[] = { { "last", k->last }, { "days", k->days }, { "weeks", k->weeks }, { "months", k->months }, { "years", t->kind == TASK_FILES ? k->years : 0 } };
    Buf b = { 0 };
    char folder[2300];
    bool any = false;
    for (int i = 0; i < 5; i++) any |= v[i].n > 0;
    if (!any || !task_folder(t, folder, sizeof folder)) return NULL;
    say(&b, "{\"%s\":", t->kind == TASK_FILES ? "store" : "folder");
    quoted(&b, folder);
    if (t->kind == TASK_FILES) { member(&b, "store_id", t->store); member(&b, "name", t->name); }
    if (password) member(&b, "password", password);
    put(&b, ",\"keep\":{");
    any = false;
    for (int i = 0; i < 5; i++) if (v[i].n > 0) { say(&b, "%s\"%s\":%d", any ? "," : "", v[i].name, v[i].n); any = true; }
    put(&b, "}");
    if (t->kind == TASK_IMAGE) {
        say(&b, ",\"utc_offset\":%d,\"one_source\":true,\"joins\":true,\"verified\":[", offset);
        for (int i = 0; i < t->n_checked; i++) { if (i) put(&b, ","); quoted(&b, t->checked[i]); }
        put(&b, "]");
        if (plan) member(&b, "plan", plan);
    }
    put(&b, "}");
    return end(&b);
}
void task_checked(DiskTask *t, const char *uuid) {
    int at = 0;
    if (!uuid || !uuid[0] || strlen(uuid) > 36) return;
    while (at < t->n_checked && strcmp(t->checked[at], uuid)) at++;
    if (at == TASK_CHECKED) at--;
    if (at == t->n_checked) t->n_checked++;
    memmove(t->checked[1], t->checked[0], (size_t)at * sizeof *t->checked);
    snprintf(t->checked[0], sizeof t->checked[0], "%s", uuid);
}
bool task_image_name(const DiskTask *t, int64_t now, char *out, size_t cap) {
    PlatDate d;
    int n = local_of(now, &d) ? snprintf(out, cap, "%s %04d-%02d-%02d %02d%02d%02d", t->name, d.year, d.month, d.day, d.hour, d.minute, d.second) : -1;
    return n > 0 && n < (int)cap;
}
bool task_image_full(const DiskTask *t) { return !t->full_every || !t->base[0] || t->small >= t->full_every; }

static bool yes(const JsonNode *o, const char *k) { const JsonNode *n = json_get(o, k); return n && n->type == JSON_TRUE; }
static uint64_t num(const JsonNode *o, const char *k) { double v = json_get_num(o, k, 0); return v > 0 ? (uint64_t)v : 0; }
void task_end(DiskTask *t, const JsonNode *done, int64_t now) {
    char files[40], bytes[40], bad[40];
    uint64_t failed = num(done, "failed");
    bool all = yes(done, "complete") && !failed;
    const char *id = json_get_str(done, "store_id");
    if (id && strlen(id) < sizeof t->store) snprintf(t->store, sizeof t->store, "%s", id);
    t->last = now;
    t->result = all ? TASK_GOOD : TASK_PART;
    disk_number_text(files, sizeof files, num(done, "files"));
    disk_number_text(bad, sizeof bad, failed);
    disk_size_text(num(done, "new_bytes"), bytes, sizeof bytes);
    if (all) snprintf(t->note, sizeof t->note, "%s files are backed up. %s were new.", files, bytes);
    else snprintf(t->note, sizeof t->note, "%s files are backed up, but %s couldn't be read.", files, bad);
}
void task_failed(DiskTask *t, const char *why, int64_t now) {
    t->last = now;
    t->result = TASK_FAILED;
    snprintf(t->note, sizeof t->note, "%s", why);
}

/* ---- the list ------------------------------------------------------------------------------------------------------------------- */

static const char *const kind_word[TASK_KINDS] = { "files", "image" };
static const char *const when_word[TASK_WHENS] = { "hand", "daily", "weekly", "monthly", "shutdown" };

char *tasks_write(const DiskTasks *l, bool share) {
    Buf b = { 0 };
    put(&b, "{\"conqueror_jobs\":1,\"jobs\":[");
    for (int i = 0; i < l->n; i++) {
        const DiskTask *t = &l->v[i];
        say(&b, "%s\n{\"kind\":\"%s\"", i ? "," : "", kind_word[t->kind]);
        member(&b, "name", t->name);
        if (t->kind == TASK_FILES) {
            put(&b, ",\"sources\":[");
            for (int k = 0; k < t->n_sources; k++) { if (k) put(&b, ","); quoted(&b, t->source[k]); }
            put(&b, "]");
        } else {
            say(&b, ",\"size\":\"%llu\",\"full_every\":%d,\"parts\":[", (unsigned long long)t->disk.size, t->full_every);
            for (int k = 0; k < t->disk.n; k++) say(&b, "%s\"%llu\"", k ? "," : "", (unsigned long long)t->disk.start[k]);
            put(&b, "]");
            member(&b, "disk", t->disk.name);
            member(&b, "serial", t->disk.serial);
            member(&b, "guid", t->disk.guid);
        }
        member(&b, "only", t->only);
        member(&b, "leave", t->leave);
        member(&b, "to", t->to);
        say(&b, ",\"keep\":[%d,%d,%d,%d,%d]", t->keep.last, t->keep.days, t->keep.weeks, t->keep.months, t->keep.years);
        say(&b, ",\"when\":\"%s\",\"days\":%u,\"day\":%d,\"hour\":%d,\"minute\":%d,\"connect\":%s,\"off\":%s,\"locked\":%s", when_word[t->when], t->days & 127, t->day, t->hour, t->minute,
            t->connect ? "true" : "false", t->off ? "true" : "false", t->locked ? "true" : "false");
        member(&b, "program", t->program);
        member(&b, "web", t->web);
        if (!share) {
            member(&b, "id", t->id);
            member(&b, "mark", t->program_mark);
            member(&b, "note", t->note);
            member(&b, "base", t->base);
            member(&b, "store", t->store);
            if (t->n_checked) {
                put(&b, ",\"checked\":[");
                for (int k = 0; k < t->n_checked; k++) { if (k) put(&b, ","); quoted(&b, t->checked[k]); }
                put(&b, "]");
            }
            say(&b, ",\"small\":%d,\"made\":%lld,\"last\":%lld,\"result\":%d", t->small, (long long)t->made, (long long)t->last, (int)t->result);
        }
        put(&b, "}");
    }
    put(&b, "]}");
    return end(&b);
}

static void text_of(const JsonNode *o, const char *k, char *out, size_t cap) {
    const char *s = json_get_str(o, k);
    snprintf(out, cap, "%s", s && strlen(s) < cap ? s : "");
}
static int word_of(const JsonNode *o, const char *k, const char *const *v, int n) {
    const char *s = json_get_str(o, k);
    for (int i = 0; s && i < n; i++) if (!strcmp(s, v[i])) return i;
    return -1;
}
static uint64_t big(const char *s) {        /* a JSON number loses digits above 2^53, so these are texts */
    uint64_t v = 0;
    if (!s || !*s || strlen(s) > 19) return 0;
    for (; *s; s++) { if (*s < '0' || *s > '9') return 0; v = v * 10 + (uint64_t)(*s - '0'); }
    return v;
}
static bool id_ok(const char *s) {
    size_t n = 0;
    for (; s && s[n]; n++) if (!((s[n] >= '0' && s[n] <= '9') || (s[n] >= 'a' && s[n] <= 'f'))) return false;
    return n == 16;
}
static bool task_read(DiskTask *t, const JsonNode *o, bool share) {
    const JsonNode *x = json_get(o, "sources");
    int kind = word_of(o, "kind", kind_word, TASK_KINDS), when = word_of(o, "when", when_word, TASK_WHENS);
    memset(t, 0, sizeof *t);
    if (kind < 0) return false;
    t->kind = (TaskKind)kind;
    t->when = when < 0 ? TASK_BY_HAND : (TaskWhen)when;
    text_of(o, "name", t->name, sizeof t->name);
    text_of(o, "only", t->only, sizeof t->only);
    text_of(o, "leave", t->leave, sizeof t->leave);
    text_of(o, "to", t->to, sizeof t->to);
    text_of(o, "program", t->program, sizeof t->program);
    text_of(o, "web", t->web, sizeof t->web);
    text_of(o, "disk", t->disk.name, sizeof t->disk.name);
    text_of(o, "serial", t->disk.serial, sizeof t->disk.serial);
    text_of(o, "guid", t->disk.guid, sizeof t->disk.guid);
    t->disk.size = big(json_get_str(o, "size"));
    for (x = x && x->type == JSON_ARRAY ? x->child : NULL; x; x = x->next) if (json_str(x)) task_source(t, json_str(x));
    x = json_get(o, "parts");
    bool lost = x && x->count > TASK_PARTS;
    for (x = x && x->type == JSON_ARRAY ? x->child : NULL; x && t->disk.n < TASK_PARTS; x = x->next) if (big(json_str(x))) t->disk.start[t->disk.n++] = big(json_str(x)); else lost = true;
    int *k[] = { &t->keep.last, &t->keep.days, &t->keep.weeks, &t->keep.months, &t->keep.years };
    for (int i = 0; i < 5; i++) { x = json_get(o, "keep"); *k[i] = in((int)json_num(x && x->type == JSON_ARRAY ? json_at(x, i) : NULL, 0), 0, 9999); }
    t->full_every = in((int)json_get_num(o, "full_every", 0), 0, 100);
    t->days = (unsigned)in((int)json_get_num(o, "days", 0), 0, 127);
    t->day = in((int)json_get_num(o, "day", 1), 1, 28);
    t->hour = in((int)json_get_num(o, "hour", 0), 0, 23);
    t->minute = in((int)json_get_num(o, "minute", 0), 0, 59);
    t->connect = yes(o, "connect");
    t->off = yes(o, "off");
    t->locked = yes(o, "locked");
    if (!share) {
        text_of(o, "id", t->id, sizeof t->id);
        text_of(o, "mark", t->program_mark, sizeof t->program_mark);
        text_of(o, "note", t->note, sizeof t->note);
        text_of(o, "base", t->base, sizeof t->base);
        text_of(o, "store", t->store, sizeof t->store);
        x = json_get(o, "checked");
        for (int c = x && x->type == JSON_ARRAY ? x->count : 0; c-- > 0;) task_checked(t, json_str(json_at(x, c)));
        t->small = in((int)json_get_num(o, "small", 0), 0, 1000);
        t->made = (int64_t)json_get_num(o, "made", 0);
        t->last = (int64_t)json_get_num(o, "last", 0);
        t->result = (TaskResult)in((int)json_get_num(o, "result", 0), 0, TASK_RESULTS - 1);
    }
    /* A job that lost a part of its choice must not run as if it had all of it. */
    if (lost || !name_ok(t->name) || (!share && !id_ok(t->id))) { task_free(t); return false; }
    return true;
}
static int add_all(DiskTasks *l, const char *text, bool share, void (*id)(char out[17]), int64_t now) {
    JsonNode *o = text ? json_parse(text, strlen(text)) : NULL;
    const JsonNode *x = json_get(o, "jobs");
    int added = 0;
    if (!o || !json_get(o, "conqueror_jobs") || !x || x->type != JSON_ARRAY) { json_free(o); return -1; }
    for (x = x->child; x && l->n < TASK_MOST; x = x->next) {
        DiskTask t;
        if (!task_read(&t, x, share)) continue;
        if (share) {
            char name[100];
            snprintf(name, sizeof name, "%s", t.name);
            for (int i = 2; tasks_of(l, t.name) && i < 100; i++) snprintf(t.name, sizeof t.name, "%.90s %d", name, i);
            id(t.id);
            t.made = now;
            t.when = TASK_BY_HAND;             /* the paths of another PC: nothing starts before the user looks at the job */
            t.connect = false;
        }
        DiskTask *v = realloc(l->v, (size_t)(l->n + 1) * sizeof *v);
        if (!v) { task_free(&t); break; }
        l->v = v;
        v[l->n++] = t;
        added++;
    }
    json_free(o);
    return added;
}
bool tasks_read(DiskTasks *l, const char *text) { tasks_free(l); return add_all(l, text, false, NULL, 0) >= 0; }
int tasks_import(DiskTasks *l, const char *text, void (*id)(char out[17]), int64_t now) { return add_all(l, text, true, id, now); }
void tasks_free(DiskTasks *l) {
    for (int i = 0; i < l->n; i++) task_free(&l->v[i]);
    free(l->v);
    memset(l, 0, sizeof *l);
}
void tasks_drop(DiskTasks *l, int i) {
    if (i < 0 || i >= l->n) return;
    task_free(&l->v[i]);
    memmove(&l->v[i], &l->v[i + 1], (size_t)(--l->n - i) * sizeof *l->v);
}
DiskTask *tasks_of(DiskTasks *l, const char *name) {
    for (int i = 0; i < l->n; i++) if (!strcmp(l->v[i].id, name) || same_text(l->v[i].name, name)) return &l->v[i];
    return NULL;
}

/* ---- the texts ------------------------------------------------------------------------------------------------------------------- */

void task_what_text(const DiskTask *t, char *out, size_t cap) {
    if (t->kind == TASK_IMAGE) {
        const char *d = t->disk.name[0] ? t->disk.name : "Disk";
        if (t->disk.n) snprintf(out, cap, t->disk.n == 1 ? "%s, 1 partition" : "%s, %d partitions", d, t->disk.n); else snprintf(out, cap, "%s", d);
        return;
    }
    const char *s = t->n_sources ? t->source[0] : "";
    if (t->n_sources > 1) snprintf(out, cap, "%s and %d more", s, t->n_sources - 1); else snprintf(out, cap, "%s", s);
}
static void more(char *out, size_t cap, const char *fmt, ...) {
    size_t n = strlen(out);
    va_list a;
    va_start(a, fmt);
    if (n < cap) vsnprintf(out + n, cap - n, fmt, a);
    va_end(a);
}
void task_when_text(const DiskTask *t, char *out, size_t cap) {
    static const char *const day[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
    PlatDate d = { 2026, 1, 1, 4, t->hour, t->minute, 0, 0 };
    char at[40] = "";
    plat_format_time(at, sizeof at, &d, false);
    out[0] = 0;
    if (t->when == TASK_DAILY || (t->when == TASK_WEEKLY && (t->days & 127) == 127)) snprintf(out, cap, "Every day at %s", at);
    else if (t->when == TASK_WEEKLY && (t->days & 127) == 62) snprintf(out, cap, "Monday to Friday at %s", at);
    else if (t->when == TASK_WEEKLY) {
        int n = 0, all = 0;
        for (int i = 0; i < 7; i++) all += t->days >> i & 1;
        for (int k = 1; k <= 7; k++) if (t->days >> (k % 7) & 1) { more(out, cap, "%s%s", !n ? "Every " : n == all - 1 ? " and " : ", ", day[k % 7]); n++; }
        more(out, cap, " at %s", at);
    } else if (t->when == TASK_MONTHLY) snprintf(out, cap, "Day %d of each month at %s", t->day, at);
    else if (t->when == TASK_SHUTDOWN) snprintf(out, cap, "Before you turn off the PC");
    if (t->connect) more(out, cap, out[0] ? ", and when its drive connects" : "When its drive connects");
    if (!out[0]) snprintf(out, cap, "Only when you start it");
}
void task_keep_text(const DiskTask *t, char *out, size_t cap) {
    const struct { int n; const char *one, *many; } v[] = { { t->keep.days, "day", "days" }, { t->keep.weeks, "week", "weeks" }, { t->keep.months, "month", "months" }, { t->keep.years, "year", "years" } };
    bool any = t->keep.last > 0;
    out[0] = 0;
    if (any) snprintf(out, cap, t->keep.last == 1 ? "Keeps the last one" : "Keeps the last %d", t->keep.last);
    int left = 0;
    bool first = true;
    for (int i = 0; i < 4; i++) left += v[i].n > 0;
    for (int i = 0; i < 4; i++) if (v[i].n > 0) {
        more(out, cap, "%s%d %s", !first ? --left > 1 ? ", " : " and " : any ? ", and one for each of " : "Keeps one for each of ", v[i].n, v[i].n == 1 ? v[i].one : v[i].many);
        first = false;
    }
    any |= !first;
    if (!any) snprintf(out, cap, "Keeps all backups");
}
char *task_web_text(const DiskTask *t, const char *machine) {
    static const char *const word[TASK_RESULTS] = { "never", "good", "incomplete", "failed" };
    Buf b = { 0 };
    char text[600];
    snprintf(text, sizeof text, "%s: %s", t->name, t->note);
    put(&b, "{\"text\":");                    /* the member that chat services show */
    quoted(&b, text);
    member(&b, "job", t->name);
    member(&b, "computer", machine);
    say(&b, ",\"result\":\"%s\",\"time\":%lld", word[t->result], (long long)t->last);
    member(&b, "message", t->note);
    put(&b, "}");
    return end(&b);
}

/* The bytes of a character that a message can't have: a control character, a line separator or a mark that changes the
 * direction of text (the same list as good_notice in remote/src/net/wire.rs). 0: the message can have it. */
static int not_plain(const unsigned char *p) {
    if (p[0] < 0x20 || p[0] == 0x7F) return 1;
    if (p[0] == 0xC2 && p[1] >= 0x80 && p[1] <= 0x9F) return 2;
    if (p[0] == 0xE2 && p[1] == 0x80 && p[2] >= 0xA8 && p[2] <= 0xAE) return 3;
    if (p[0] == 0xE2 && p[1] == 0x81 && p[2] >= 0xA6 && p[2] <= 0xA9) return 3;
    return 0;
}
bool task_notice_text(TaskNotice kind, const char *name, TaskResult result, char *out, size_t cap) {
    static const char *const what[NOTICE_KINDS] = { "Backup", "The clone", "The restore", "The erase" };
    static const char *const how[TASK_RESULTS] = { NULL, "is done", "isn't complete", "didn't finish" };
    char plain[sizeof ((DiskTask *)0)->name];
    size_t n = 0;
    if (cap) out[0] = 0;
    if ((unsigned)kind >= NOTICE_KINDS || (unsigned)result >= TASK_RESULTS || !how[result]) return false;
    if (kind != NOTICE_BACKUP) { snprintf(out, cap, "%s %s", what[kind], how[result]); return true; }
    for (const unsigned char *p = (const unsigned char *)(name ? name : ""); *p && n + 1 < sizeof plain;) {
        int skip = not_plain(p);
        if (skip) p += skip; else plain[n++] = (char)*p++;
    }
    plain[n] = 0;
    if (!n) return false;
    snprintf(out, cap, "%s \"%s\" %s", what[kind], plain, how[result]);
    return true;
}
