/* copy_jobs.c: see copy_jobs.h. The words are in docs/notes/m24-disks-wording.md. */
#include "copy_jobs.h"

#include <ctype.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disks_doc.h"
#include "util.h"
#include "words.h"
#include "plat/plat_time.h"

#define UNIX_FT 116444736000000000ull      /* 1 January 1970 as a file time */

const char *const copy_mode_word[COPY_MODES] = { "copy", "move", "changes", "mirror", "card" };
const char *const copy_check_word[COPY_CHECKS] = { "read_back", "write", "none" };
const char *const copy_clash_word[CLASHES] = { "skip", "newer", "different", "replace", "keep_both" };
const char *const copy_hash_word[HASHES] = { "sha256", "xxh64", "sha1", "md5" };

/* ---- what the user chose -------------------------------------------------------------------------------------------- */

static char *dup(const char *s) {
    size_t n = strlen(s) + 1;
    char *r = malloc(n);
    if (r) memcpy(r, s, n);
    return r;
}

void copy_ask_init(CopyAsk *a) {
    memset(a, 0, sizeof *a);
    snprintf(a->folders, sizeof a->folders, "{yyyy}-{mm}-{dd}");
}
void copy_ask_free(CopyAsk *a) {
    for (int i = 0; i < a->n_sources; i++) free(a->source[i]);
    free(a->source);
    for (int i = 0; i < a->n_targets; i++) free(a->target[i]);
    copy_ask_init(a);
}

/* Windows names are the same in both cases. A difference in case only is then no new source. */
static bool same_path(const char *a, const char *b) {
#ifdef _WIN32
    return strlen(a) == strlen(b) && u8_starts_with_ci(a, b);
#else
    return !strcmp(a, b);
#endif
}

bool copy_ask_source(CopyAsk *a, const char *path) {
    if (!path || !*path || a->n_sources >= COPY_SOURCES) return false;
    for (int i = 0; i < a->n_sources; i++) if (same_path(a->source[i], path)) return false;
    if (a->n_sources == a->cap) {
        int cap = a->cap ? a->cap * 2 : 16;
        char **v = realloc(a->source, (size_t)cap * sizeof *v);
        if (!v) return false;
        a->source = v;
        a->cap = cap;
    }
    char *s = dup(path);
    if (!s) return false;
    a->source[a->n_sources++] = s;
    return true;
}
void copy_ask_no_source(CopyAsk *a, int i) {
    if (i < 0 || i >= a->n_sources) return;
    free(a->source[i]);
    memmove(a->source + i, a->source + i + 1, (size_t)(--a->n_sources - i) * sizeof *a->source);
}
bool copy_ask_target(CopyAsk *a, const char *path) {
    if (!path || !*path || a->n_targets >= COPY_TARGETS) return false;
    for (int i = 0; i < a->n_targets; i++) if (same_path(a->target[i], path)) return false;
    char *s = dup(path);
    if (!s) return false;
    a->target[a->n_targets++] = s;
    return true;
}
void copy_ask_no_target(CopyAsk *a, int i) {
    if (i < 0 || i >= a->n_targets) return;
    free(a->target[i]);
    memmove(a->target + i, a->target + i + 1, (size_t)(--a->n_targets - i) * sizeof *a->target);
}

bool copy_size(const char *s, uint64_t *out) {
    char *end;
    while (*s == ' ') s++;
    if (!isdigit((unsigned char)*s) && *s != '.') return false;       /* strtod also reads "inf" and "nan" */
    double v = strtod(s, &end), k = 1e6;
    if (end == s || !isfinite(v)) return false;
    while (*end == ' ') end++;
    if (*end) {
        switch (tolower((unsigned char)*end++)) {
        case 'b': k = 1; break;
        case 'k': k = 1e3; break;
        case 'm': k = 1e6; break;
        case 'g': k = 1e9; break;
        case 't': k = 1e12; break;
        default: return false;
        }
        if (k > 1 && tolower((unsigned char)*end) == 'b') end++;
        while (*end == ' ') end++;
        if (*end) return false;
    }
    if (v * k > 9e18) return false;
    *out = (uint64_t)(v * k);
    return true;
}

bool copy_date(const char *s, bool end, int64_t *out) {
    int y, m, d, n = 0;
    if (sscanf(s, " %4d-%2d-%2d %n", &y, &m, &d, &n) != 3 || !n || s[n] || y < 1970 || y > 9000 || m < 1 || m > 12 || d < 1) return false;
    static const int days[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    int last = days[m - 1] + (m == 2 && (y % 4 == 0 && (y % 100 || y % 400 == 0)));
    if (d > last) return false;
    PlatDate l = { .year = y, .month = m, .day = d };
    if (end) { l.hour = 23; l.minute = 59; l.second = 59; }
    uint64_t ft;
    if (!plat_time_from_local(&l, &ft)) return false;
    *out = ((int64_t)ft - (int64_t)UNIX_FT) / 10000 + (end ? 999 : 0);
    return true;
}

bool copy_ask_wrong(const CopyAsk *a, char *out, size_t cap) {
    uint64_t lo = 0, hi = 0;
    int64_t from = 0, to = 0;
    const char *t = NULL;
    if (!a->n_sources) t = a->mode == COPY_CARD ? "Add the camera card." : "Add the files or folders to copy.";
    else if (!a->n_targets) t = "Add the folder that gets the copy.";
    else if (a->least[0] && !copy_size(a->least, &lo)) t = "Enter a size like 10 MB.";
    else if (a->most[0] && !copy_size(a->most, &hi)) t = "Enter a size like 10 MB.";
    else if (a->least[0] && a->most[0] && lo > hi) t = "The smallest size is larger than the largest one.";
    else if (a->after[0] && !copy_date(a->after, false, &from)) t = "Enter a date like 2026-12-31.";
    else if (a->before[0] && !copy_date(a->before, true, &to)) t = "Enter a date like 2026-12-31.";
    else if (a->after[0] && a->before[0] && from > to) t = "The first date is after the last one.";
    else if (a->limit[0] && (!copy_size(a->limit, &lo) || lo < 100000)) t = "Enter a speed like 80 MB.";
    else if (a->mode == COPY_CARD && (!a->folders[0] || strstr(a->folders, "..") || strpbrk(a->folders, ":*?\"<>|"))) t = "The folder name can't have these characters: : * ? \" < > |";
    if (out && cap) snprintf(out, cap, "%s", t ? t : "");
    return t != NULL;
}

static const char *leaf(const char *p) {
    const char *r = p;
    for (const char *s = p; *s; s++) if (plat_is_sep((uint8_t)*s) && s[1]) r = s + 1;
    return r;
}
void copy_ask_title(const CopyAsk *a, char *out, size_t cap) {
    if (!a->n_sources) { snprintf(out, cap, "%s", "Copy"); return; }
    char n[160];
    snprintf(n, sizeof n, "%.150s", leaf(a->source[0]));
    size_t k = strlen(n);
    while (k > 1 && plat_is_sep((uint8_t)n[k - 1])) n[--k] = 0;
    /* no half of a character at the end of a long name */
    if (strlen(leaf(a->source[0])) > 150) { while (k && ((uint8_t)n[k - 1] & 0xC0) == 0x80) k--; if (k) k--; n[k] = 0; }
    if (a->n_sources == 1) snprintf(out, cap, "%s", n); else snprintf(out, cap, "%s and %d more", n, a->n_sources - 1);
}

typedef struct Buf { char *s; size_t n, cap; bool bad; } Buf;
static void put(Buf *b, const char *s, size_t n) {
    if (b->bad) return;
    if (b->n + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 1024;
        while (cap < b->n + n + 1) cap *= 2;
        char *v = realloc(b->s, cap);
        if (!v) { b->bad = true; return; }
        b->s = v;
        b->cap = cap;
    }
    memcpy(b->s + b->n, s, n);
    b->n += n;
    b->s[b->n] = 0;
}
static void puts_(Buf *b, const char *s) { put(b, s, strlen(s)); }
static void quoted(Buf *b, const char *s) {
    puts_(b, "\"");
    for (; *s; s++) {
        char e[8];
        if (*s == '"' || *s == '\\') { e[0] = '\\'; e[1] = *s; put(b, e, 2); }
        else if ((uint8_t)*s < 32) { snprintf(e, sizeof e, "\\u%04x", (uint8_t)*s); puts_(b, e); }
        else put(b, s, 1);
    }
    puts_(b, "\"");
}
static void member(Buf *b, const char *k, const char *v) { puts_(b, ",\""); puts_(b, k); puts_(b, "\":"); quoted(b, v); }
static void raw(Buf *b, const char *k, const char *v) { puts_(b, ",\""); puts_(b, k); puts_(b, "\":"); puts_(b, v); }
static void list(Buf *b, const char *k, char *const *v, int n) {
    puts_(b, ",\"");
    puts_(b, k);
    puts_(b, "\":[");
    for (int i = 0; i < n; i++) { if (i) puts_(b, ","); quoted(b, v[i]); }
    puts_(b, "]");
}
static void masks(Buf *b, const char *k, const char *s) {
    bool some = false;
    while (*s) {
        size_t n = strcspn(s, ";,");
        const char *e = s + n, *f = s;
        while (f < e && *f == ' ') f++;
        while (e > f && e[-1] == ' ') e--;
        if (e > f) {
            char one[200];
            snprintf(one, sizeof one, "%.*s", (int)(e - f), f);
            if (!some) { puts_(b, ",\""); puts_(b, k); puts_(b, "\":["); } else puts_(b, ",");
            quoted(b, one);
            some = true;
        }
        s += n;
        if (*s) s++;
    }
    if (some) puts_(b, "]");
}
static void number(Buf *b, const char *k, int64_t v) {
    char t[32];
    snprintf(t, sizeof t, "%" PRId64, v);
    raw(b, k, t);
}

CopyClash copy_ask_clash(const CopyAsk *a) {
    /* two cards have the same names for different pictures */
    return a->mode == COPY_CARD && !a->clash_chosen ? CLASH_BOTH : a->clash;
}

char *copy_ask_json(const CopyAsk *a) {
    if (copy_ask_wrong(a, NULL, 0)) return NULL;
    Buf b = { 0 };
    char t[240];
    uint64_t v;
    int64_t d;
    copy_ask_title(a, t, sizeof t);
    puts_(&b, "{\"title\":");
    quoted(&b, t);
    list(&b, "sources", a->source, a->n_sources);
    list(&b, "targets", (char *const *)a->target, a->n_targets);
    member(&b, "mode", copy_mode_word[a->mode]);
    member(&b, "check", copy_check_word[a->mode == COPY_MOVE ? COPY_READ_BACK : a->check]);      /* a source goes only after the full check */
    member(&b, "algorithm", copy_hash_word[a->hash]);
    /* a mirror and "Only changes" have no choice here: without the member, ConquerorDisk replaces a changed file */
    if (a->mode != COPY_MIRROR && a->mode != COPY_CHANGES) member(&b, "conflict", copy_clash_word[copy_ask_clash(a)]);
    if (a->hash_file && (a->check != COPY_NONE || a->mode == COPY_MOVE)) raw(&b, "hash_file", "true");
    if (a->fill && a->mode != COPY_MOVE) member(&b, "damaged", "fill");
    if (a->rights) raw(&b, "permissions", "true");
    if (a->eject) raw(&b, "eject", "true");
    masks(&b, "include", a->only);
    masks(&b, "exclude", a->leave);
    if (a->least[0] && copy_size(a->least, &v)) number(&b, "min_size", (int64_t)v);
    if (a->most[0] && copy_size(a->most, &v)) number(&b, "max_size", (int64_t)v);
    if (a->after[0] && copy_date(a->after, false, &d)) number(&b, "after", d);
    if (a->before[0] && copy_date(a->before, true, &d)) number(&b, "before", d);
    if (a->mode == COPY_CARD) member(&b, "card_folders", a->folders);
    puts_(&b, "}");
    if (b.bad) { free(b.s); return NULL; }
    return b.s;
}

/* ---- the jobs --------------------------------------------------------------------------------------------------------- */

static uint64_t whole(const JsonNode *o, const char *k) {
    double v = json_get_num(o, k, 0);
    return v > 0 && v < 1.8e19 ? (uint64_t)v : 0;
}
static int word_at(const char *s, const char *const *v, int n) {
    for (int i = 0; s && i < n; i++) if (!strcmp(s, v[i])) return i;
    return -1;
}

bool copy_id_ok(const char *id) { return id && strlen(id) == 16 && strspn(id, "0123456789abcdef") == 16; }

/* Adds the texts of `a` to the list. */
static void paths(char ***v, int *n, const JsonNode *a) {
    char **more = realloc(*v, (size_t)(*n + (a ? a->count : 0) + 1) * sizeof *more);
    if (!more) return;
    *v = more;
    for (const JsonNode *x = a ? a->child : NULL; x; x = x->next) if (json_str(x) && (more[*n] = dup(json_str(x))) != NULL) ++*n;
}
/* Adds masks to a field of the form. */
static void mask_field(char *out, size_t cap, const JsonNode *a) {
    for (const JsonNode *x = a ? a->child : NULL; x; x = x->next) {
        const char *s = json_str(x);
        size_t n = strlen(out);
        if (s && n + strlen(s) + 2 <= cap) snprintf(out + n, cap - n, "%s%s", n ? ";" : "", s);
    }
}
static void size_field(char *out, size_t cap, const JsonNode *o, const char *k) {
    static const struct { uint64_t k; const char *unit; } u[] = { { 1000000000000ull, "TB" }, { 1000000000, "GB" }, { 1000000, "MB" }, { 1000, "KB" } };
    if (!json_get(o, k)) return;
    double d = json_get_num(o, k, 0);
    uint64_t v = d > 0 && d < 9e18 ? (uint64_t)d : 0;
    for (int i = 0; i < countof(u); i++)
        if (v >= u[i].k && !(v % u[i].k)) { snprintf(out, cap, "%" PRIu64 " %s", v / u[i].k, u[i].unit); return; }
    snprintf(out, cap, "%" PRIu64 " b", v);
}
static void date_field(char *out, size_t cap, const JsonNode *o, const char *k, bool end) {
    if (!json_get(o, k)) return;
    /* the value is the start or the end of a day: noon of that day, so a change of the clock does not move the date */
    int64_t ms = (int64_t)json_get_num(o, k, 0) + (end ? -43200000 : 43200000);
    PlatDate d;
    if (ms > 0 && plat_time_to_local(UNIX_FT + (uint64_t)ms * 10000, &d)) snprintf(out, cap, "%04d-%02d-%02d", d.year, d.month, d.day);
}
static bool flag(const JsonNode *o, const char *k) {
    const JsonNode *v = json_get(o, k);
    return v && v->type == JSON_TRUE;
}
/* The request of a job, as the choices of the form. */
static void ask_from(CopyAsk *a, const JsonNode *r, CopyMode mode) {
    copy_ask_init(a);
    a->mode = mode;
    int i = word_at(json_get_str(r, "check"), copy_check_word, COPY_CHECKS);
    if (i >= 0) a->check = (CopyCheck)i;
    i = word_at(json_get_str(r, "conflict"), copy_clash_word, CLASHES);
    if (i >= 0) { a->clash = (CopyClash)i; a->clash_chosen = true; }
    i = word_at(json_get_str(r, "algorithm"), copy_hash_word, HASHES);
    if (i >= 0) a->hash = (CopyHash)i;
    a->hash_file = flag(r, "hash_file");
    a->rights = flag(r, "permissions");
    a->eject = flag(r, "eject");
    const char *s = json_get_str(r, "damaged");
    a->fill = s && !strcmp(s, "fill");
    mask_field(a->only, sizeof a->only, json_get(r, "include"));
    mask_field(a->leave, sizeof a->leave, json_get(r, "exclude"));
    size_field(a->least, sizeof a->least, r, "min_size");
    size_field(a->most, sizeof a->most, r, "max_size");
    date_field(a->after, sizeof a->after, r, "after", false);
    date_field(a->before, sizeof a->before, r, "before", true);
    if ((s = json_get_str(r, "card_folders")) != NULL) snprintf(a->folders, sizeof a->folders, "%s", s);
}
static void job_free(CopyJob *j) {
    for (int i = 0; i < j->sources; i++) free(j->source[i]);
    for (int i = 0; i < j->targets; i++) free(j->target[i]);
    free(j->source);
    free(j->target);
    free(j->to);
    copy_ask_free(&j->ask);
}

/* A row with the next part of a long list of the job. */
static bool list_row(CopyJobs *l, const char *id, const char *name, const JsonNode *values) {
    for (int i = l->n - 1; id && i >= 0; i--) {
        CopyJob *j = &l->v[i];
        if (strcmp(j->id, id)) continue;
        if (!strcmp(name, "sources")) paths(&j->source, &j->sources, values);
        else if (!strcmp(name, "include")) mask_field(j->ask.only, sizeof j->ask.only, values);
        else if (!strcmp(name, "exclude")) mask_field(j->ask.leave, sizeof j->ask.leave, values);
        else return false;
        return true;
    }
    return false;
}

bool copy_job_row(CopyJobs *l, const JsonNode *row) {
    static const char *const states[CJ_STATES] = { "planned", "waiting", "running", "paused", "interrupted", "stopped", "done" };
    const char *id = json_get_str(row, "job"), *s = json_get_str(row, "title"), *list_name = json_get_str(row, "list");
    if (list_name) return list_row(l, id, list_name, json_get(row, "values"));
    int st = word_at(json_get_str(row, "state"), states, CJ_STATES), m = word_at(json_get_str(row, "mode"), copy_mode_word, COPY_MODES);
    if (!copy_id_ok(id) || st < 0 || m < 0) return false;
    CopyJob *v = realloc(l->v, (size_t)(l->n + 1) * sizeof *v);
    if (!v) return false;
    l->v = v;
    CopyJob *j = &v[l->n];
    memset(j, 0, sizeof *j);
    snprintf(j->id, sizeof j->id, "%s", id);
    snprintf(j->title, sizeof j->title, "%.190s", s && *s ? s : "Copy");
    j->state = (CopyState)st;
    j->mode = (CopyMode)m;
    ask_from(&j->ask, json_get(row, "request"), j->mode);
    paths(&j->source, &j->sources, json_get(row, "sources"));
    paths(&j->target, &j->targets, json_get(row, "targets"));
    Buf t = { 0 };
    for (int i = 0; i < j->targets; i++) {
        if (t.n) puts_(&t, ", ");
        puts_(&t, j->target[i]);
    }
    j->to = t.s ? t.s : dup("");
    if (!j->to || !j->sources || !j->targets) { job_free(j); return false; }
    j->files = whole(row, "files");
    j->bytes = whole(row, "bytes");
    j->done_files = whole(row, "done_files");
    j->done_bytes = whole(row, "done_bytes");
    j->failed = whole(row, "failed");
    j->in_use = whole(row, "in_use");
    j->deletes = whole(row, "deletes");
    j->made = (int64_t)json_get_num(row, "made", 0);
    j->ended = (int64_t)json_get_num(row, "ended", 0);
    const JsonNode *e = json_get(row, "eject");
    j->eject = e && e->type == JSON_TRUE;
    l->n++;
    return true;
}
void copy_job_drop(CopyJobs *l, int i) {
    job_free(&l->v[i]);
    memmove(l->v + i, l->v + i + 1, (size_t)(--l->n - i) * sizeof *l->v);
}
void copy_jobs_free(CopyJobs *l) {
    for (int i = 0; i < l->n; i++) job_free(&l->v[i]);
    free(l->v);
    memset(l, 0, sizeof *l);
}

bool copy_plan_read(CopyPlan *p, const JsonNode *o) {
    memset(p, 0, sizeof *p);
    const char *id = json_get_str(o, "job");
    if (!copy_id_ok(id)) return false;
    snprintf(p->job, sizeof p->job, "%s", id);
    p->files = whole(o, "files");
    p->folders = whole(o, "folders");
    p->bytes = whole(o, "bytes");
    p->same = whole(o, "same");
    p->clashes = whole(o, "conflicts");
    p->deletes = whole(o, "deletes");
    p->delete_folders = whole(o, "delete_folders");
    p->delete_bytes = whole(o, "delete_bytes");
    p->errors = whole(o, "errors");
    const JsonNode *a = json_get(o, "targets");
    for (int i = 0; a && i < a->count && p->n_targets < COPY_TARGETS; i++) {
        const JsonNode *t = json_at(a, i);
        const char *path = json_get_str(t, "path"), *fs = json_get_str(t, "fs"), *d = json_get_str(t, "disk");
        if (!path) continue;
        p->target[p->n_targets].path = dup(path);
        p->target[p->n_targets].fs = dup(fs ? fs : "");
        snprintf(p->target[p->n_targets].disk, sizeof p->target[0].disk, "%s", d ? d : "");
        p->target[p->n_targets].space = whole(t, "free");
        p->target[p->n_targets].needs = whole(t, "needs");
        const JsonNode *r = json_get(t, "removable");
        p->target[p->n_targets++].removable = r && r->type == JSON_TRUE;
    }
    return true;
}
void copy_plan_free(CopyPlan *p) {
    for (int i = 0; i < p->n_targets; i++) { free(p->target[i].path); free(p->target[i].fs); }
    memset(p, 0, sizeof *p);
}

void copy_end_read(CopyEnd *e, const JsonNode *o) {
    memset(e, 0, sizeof *e);
    e->copied = whole(o, "copied");
    e->checked = whole(o, "checked");
    e->bytes = whole(o, "bytes");
    e->skipped = whole(o, "skipped");
    e->same = whole(o, "same");
    e->failed = whole(o, "failed");
    e->in_use = whole(o, "in_use");
    e->deletes = whole(o, "deletes");
    e->kept = whole(o, "kept");
    e->seconds = json_get_num(o, "seconds", 0);
}

/* ---- texts ------------------------------------------------------------------------------------------------------------ */

static void add(char *out, size_t cap, const char *more) {
    size_t n = strlen(out);
    if (n + 1 < cap) snprintf(out + n, cap - n, "%s%s", n ? " " : "", more);
}
static void files(char *out, size_t cap, uint64_t n) {
    char g[32];
    disk_number_text(g, sizeof g, n);
    snprintf(out, cap, n == 1 ? "%s file" : "%s files", g);
}
static void items(char *out, size_t cap, uint64_t n) {     /* files and folders */
    char g[32];
    disk_number_text(g, sizeof g, n);
    snprintf(out, cap, n == 1 ? "%s item" : "%s items", g);
}

void copy_plan_text(const CopyPlan *p, CopyMode m, char *out, size_t cap) {
    char n[48], z[32], t[200];
    out[0] = 0;
    files(n, sizeof n, p->files);
    fmt_size(z, sizeof z, p->bytes);
    if (p->files) { snprintf(t, sizeof t, m == COPY_MOVE ? "%s to move (%s)." : "%s to copy (%s).", n, z); add(out, cap, t); }
    else add(out, cap, p->deletes || p->delete_folders ? "No files to copy." : "Everything is already there.");
    if (p->same && p->files) { files(n, sizeof n, p->same); snprintf(t, sizeof t, p->same == 1 ? "%s is already there." : "%s are already there.", n); add(out, cap, t); }
    if (p->clashes) { files(n, sizeof n, p->clashes); snprintf(t, sizeof t, p->clashes == 1 ? "%s has the same name as another file there." : "%s have the same name as other files there.", n); add(out, cap, t); }
    if (p->deletes) {
        files(n, sizeof n, p->deletes);
        fmt_size(z, sizeof z, p->delete_bytes);
        snprintf(t, sizeof t, p->deletes == 1 ? "%s (%s) isn't in the source any more." : "%s (%s) aren't in the source any more.", n, z);
        add(out, cap, t);
    } else if (p->delete_folders) {
        disk_number_text(n, sizeof n, p->delete_folders);
        snprintf(t, sizeof t, p->delete_folders == 1 ? "%s empty folder isn't in the source any more." : "%s empty folders aren't in the source any more.", n);
        add(out, cap, t);
    }
}

void copy_job_text(const CopyJob *j, char *out, size_t cap) {
    char a[32], b[48], z[32], t[160];
    out[0] = 0;
    disk_number_text(a, sizeof a, j->done_files);
    files(b, sizeof b, j->files);
    fmt_size(z, sizeof z, j->bytes);
    switch (j->state) {
    case CJ_PLANNED: snprintf(out, cap, "Not started. %s, %s.", b, z); break;
    case CJ_DONE: snprintf(out, cap, j->failed ? "%s of %s finished." : "%s of %s finished.", a, b); break;
    case CJ_INTERRUPTED: case CJ_STOPPED: snprintf(out, cap, "Not finished: %s of %s.", a, b); break;
    default: snprintf(out, cap, "%s of %s.", a, b); break;
    }
    if (j->failed) {
        items(b, sizeof b, j->failed);
        snprintf(t, sizeof t, "%s failed.", b);
        add(out, cap, t);
    }
}

void copy_end_text(const CopyEnd *e, CopyMode m, CopyCheck c, char *out, size_t cap) {
    char n[48], t[160];
    out[0] = 0;
    files(n, sizeof n, e->copied);
    if (e->copied) {
        bool all = (m == COPY_MOVE || c == COPY_READ_BACK) && e->checked >= e->copied;
        snprintf(t, sizeof t, m == COPY_MOVE ? "%s moved and checked." : all ? "%s copied and checked." : "%s copied.", n);
        add(out, cap, t);
        if (!all && c == COPY_READ_BACK && m != COPY_MOVE) { files(n, sizeof n, e->checked); snprintf(t, sizeof t, "%s checked.", n); add(out, cap, t); }
    } else if (!e->failed) add(out, cap, !e->skipped ? "No files to copy." : e->skipped == e->same ? "Everything was already there." : "No files copied.");
    if (e->skipped) { files(n, sizeof n, e->skipped); snprintf(t, sizeof t, "%s skipped.", n); add(out, cap, t); }
    if (e->failed) { items(n, sizeof n, e->failed); snprintf(t, sizeof t, "%s failed.", n); add(out, cap, t); }
}

void copy_bin_text(uint64_t binned, uint64_t removed, uint64_t stayed, char *out, size_t cap) {
    char n[48], t[200];
    out[0] = 0;
    if (binned) { items(n, sizeof n, binned); snprintf(t, sizeof t, "%s moved to the " W_BIN ".", n); add(out, cap, t); }
    if (removed) {
        items(n, sizeof n, removed);
        snprintf(t, sizeof t, "%s deleted permanently, because the drive has no " W_BIN ".", n);
        add(out, cap, t);
    }
    if (stayed) { items(n, sizeof n, stayed); snprintf(t, sizeof t, "%s stayed in the mirror.", n); add(out, cap, t); }
}

void copy_left_text(uint64_t ms, char *out, size_t cap) {
    uint64_t s = (ms + 999) / 1000;
    if (!ms) snprintf(out, cap, "%s", "");
    else if (s < 60) snprintf(out, cap, "%s", "less than 1 min left");
    else if (s < 3600) snprintf(out, cap, "about %" PRIu64 " min left", (s + 30) / 60);
    else snprintf(out, cap, "about %" PRIu64 " h %" PRIu64 " min left", s / 3600, s % 3600 / 60);
}

const char *copy_code_text(const char *code) {
    static const struct { const char *code, *text; } v[] = {
        { "in_use", "Another program uses this file." },
        { "denied", "You don't have permission for this file." },
        { "damaged", "A part of this file can't be read." },
        { "different", "The copy wasn't the same as the original, so Conqueror removed it." },
        { "full", "The target is full." },
        { "changed", "This file changed during the copy." },
        { "name", "The target doesn't allow this name." },
        { "taken", "The target has a file in the place of a folder, or a folder in the place of a file." },
        { "too_large", "This file is too large for the target. FAT32 allows 4 GB at most." },
        { "gone", "This file isn't there any more." },
    };
    for (int i = 0; code && i < countof(v); i++) if (!strcmp(code, v[i].code)) return v[i].text;
    return "This file couldn't be copied.";
}

bool copy_is_hash_file(const wchar_t *path) {
    static const wchar_t *const end[] = { L".sha256", L".sha1", L".md5", L".xxh64" };
    const wchar_t *dot = path ? wcsrchr(path, L'.') : NULL;
    if (!dot) return false;
    for (int i = 0; i < 4; i++) if (!_wcsicmp(dot, end[i])) return true;
    return false;
}
