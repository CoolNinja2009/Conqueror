/* wipe.c: see wipe.h. */
#include "wipe.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disks.h"

/* ---- the request ---- */

typedef struct Text { char *s; size_t n, cap; bool bad; } Text;
static void put(Text *t, const char *s, size_t n) {
    if (t->bad) return;
    if (t->n + n + 1 > t->cap) {
        size_t cap = (t->cap ? t->cap * 2 : 512) + n;
        char *v = realloc(t->s, cap);
        if (!v) { t->bad = true; return; }
        t->s = v;
        t->cap = cap;
    }
    memcpy(t->s + t->n, s, n);
    t->s[t->n += n] = 0;
}
static void puts_(Text *t, const char *s) { put(t, s, strlen(s)); }
static void quoted(Text *t, const char *s) {
    puts_(t, "\"");
    for (; *s; s++) {
        char b[8];
        if ((uint8_t)*s < 32) { snprintf(b, sizeof b, "\\u%04x", (unsigned)(uint8_t)*s); puts_(t, b); continue; }
        if (*s == '"' || *s == 0x5C) put(t, "\\", 1);
        put(t, s, 1);
    }
    puts_(t, "\"");
}
static char *finish(Text *t) {
    if (t->bad) { free(t->s); return NULL; }
    return t->s;
}

bool wipe_add(WipeAsk *a, const char *path) {
    if (!path || !path[0] || a->n >= WIPE_MOST) return false;
    for (int i = 0; i < a->n; i++) if (!strcmp(a->path[i], path)) return false;
    if (a->n == a->cap) {
        int cap = a->cap ? a->cap * 2 : 16;
        char **v = realloc(a->path, (size_t)cap * sizeof *v);
        if (!v) return false;
        a->path = v;
        a->cap = cap;
    }
    size_t n = strlen(path) + 1;
    char *s = malloc(n);
    if (!s) return false;
    memcpy(s, path, n);
    a->path[a->n++] = s;
    return true;
}
void wipe_drop(WipeAsk *a, int i) {
    if (i < 0 || i >= a->n) return;
    free(a->path[i]);
    memmove(a->path + i, a->path + i + 1, (size_t)(a->n - i - 1) * sizeof *a->path);
    a->n--;
}
void wipe_free(WipeAsk *a) {
    for (int i = 0; i < a->n; i++) free(a->path[i]);
    free(a->path);
    memset(a, 0, sizeof *a);
}

char *wipe_files_args(const WipeAsk *a, const char *plan) {
    Text t = { 0 };
    char b[160];
    if (!a->n) return NULL;
    puts_(&t, "{\"paths\":[");
    for (int i = 0; i < a->n; i++) { if (i) puts_(&t, ","); quoted(&t, a->path[i]); }
    snprintf(b, sizeof b, "],\"method\":\"%s\",\"passes\":%d,\"links\":\"%s\",\"delete_anyway\":%s", a->random ? "random" : "zeros",
             a->passes == 3 || a->passes == 7 ? a->passes : 1, a->links ? "all" : "skip", a->anyway ? "true" : "false");
    puts_(&t, b);
    if (plan) { puts_(&t, ",\"plan\":"); quoted(&t, plan); }
    puts_(&t, "}");
    return finish(&t);
}
char *wipe_space_args(const WipeAsk *a) {
    Text t = { 0 };
    if (!a->root[0]) return NULL;
    puts_(&t, "{\"root\":");
    quoted(&t, a->root);
    puts_(&t, a->random ? ",\"method\":\"random\"}" : ",\"method\":\"zeros\"}");
    return finish(&t);
}

/* ---- the answers ---- */

static uint64_t num(const JsonNode *o, const char *k) {
    double v = json_get_num(o, k, 0);
    return v > 0 ? (uint64_t)v : 0;
}
static bool yes(const JsonNode *o, const char *k) {
    const JsonNode *v = json_get(o, k);
    return v && v->type == JSON_TRUE;
}
static void copy(char *out, size_t cap, const JsonNode *o, const char *k) {
    const char *s = json_get_str(o, k);
    snprintf(out, cap, "%s", s ? s : "");
}
static void add(char *out, size_t cap, const char *fmt, ...) {
    size_t n = strlen(out);
    va_list v;
    va_start(v, fmt);
    if (n < cap) vsnprintf(out + n, cap - n, fmt, v);
    va_end(v);
}
static void amount(char *out, size_t cap, uint64_t n, const char *one, const char *more) {
    if (n < 1000) snprintf(out, cap, "%llu %s", (unsigned long long)n, n == 1 ? one : more);
    else if (n < 1000000) snprintf(out, cap, "%llu,%03llu %s", (unsigned long long)(n / 1000), (unsigned long long)(n % 1000), more);
    else snprintf(out, cap, "%llu,%03llu,%03llu %s", (unsigned long long)(n / 1000000), (unsigned long long)(n / 1000 % 1000), (unsigned long long)(n % 1000), more);
}

bool wipe_plan_read(WipePlan *p, const JsonNode *done) {
    memset(p, 0, sizeof *p);
    copy(p->plan, sizeof p->plan, done, "plan");
    if (!p->plan[0]) return false;
    p->files = num(done, "files");
    p->folders = num(done, "folders");
    p->links = num(done, "links");
    p->bytes = num(done, "bytes");
    p->only = num(done, "delete_only");
    p->skipped = num(done, "skipped");
    p->refused = num(done, "refused");
    p->hard = num(done, "hard_links");
    p->moved = num(done, "not_in_place");
    p->errors = num(done, "errors");
    p->can_run = yes(done, "can_run") && !p->refused;
    return true;
}
void wipe_plan_text(const WipePlan *p, char *out, size_t cap) {
    char f[48], d[48], z[32];
    disk_size_text(p->bytes, z, sizeof z);
    amount(f, sizeof f, p->files, "file", "files");
    amount(d, sizeof d, p->folders, "folder", "folders");
    if (!p->files && !p->only && !p->folders && !p->links) { snprintf(out, cap, "There is nothing to erase here."); return; }
    if (p->folders) snprintf(out, cap, "%s and %s, %s.", f, d, z);
    else snprintf(out, cap, "%s, %s.", f, z);
}

bool wipe_end_read(WipeEnd *e, const JsonNode *done, bool space) {
    memset(e, 0, sizeof *e);
    e->space = space;
    copy(e->result, sizeof e->result, done, "result");
    if (strcmp(e->result, "complete") && strcmp(e->result, "not_complete") && strcmp(e->result, "stopped")) return false;
    e->files = num(done, "files");
    e->folders = num(done, "folders");
    e->only = num(done, "delete_only");
    e->skipped = num(done, "skipped");
    e->left = num(done, "folders_left");
    e->errors = num(done, "errors");
    e->written = num(done, "written");
    e->seconds = num(done, "seconds");
    e->removed = !space || yes(done, "removed");
    copy(e->folder, sizeof e->folder, done, "folder");
    const JsonNode *f = json_get(done, "failed");
    if (f && f->type == JSON_OBJECT) { copy(e->code, sizeof e->code, f, "code"); copy(e->message, sizeof e->message, f, "message"); }
    return true;
}
bool wipe_end_text(const WipeEnd *e, char *out, size_t cap) {
    bool all = !strcmp(e->result, "complete"), stopped = !strcmp(e->result, "stopped");
    char n[48], z[32];
    disk_size_text(e->written, z, sizeof z);
    if (e->space) {
        if (all) snprintf(out, cap, "The free space is overwritten: %s. The files of the drive are as they were.", z);
        else if (stopped) snprintf(out, cap, "Stopped. Only %s of the free space is overwritten.", z);
        else snprintf(out, cap, "The free space isn't overwritten completely. %s", e->message[0] ? e->message : "Old data can still be there.");
        if (!e->removed) add(out, cap, " Delete this folder yourself, because it still fills the drive: %s", e->folder);
        return all && e->removed;
    }
    amount(n, sizeof n, e->files, "file is overwritten and deleted.", "files are overwritten and deleted.");
    snprintf(out, cap, "%s%s", stopped ? "Stopped. " : "", n);
    if (e->only) { amount(n, sizeof n, e->only, "file is only deleted.", "files are only deleted."); add(out, cap, " %s", n); }
    if (e->skipped + e->errors) { amount(n, sizeof n, e->skipped + e->errors, "file stays.", "files stay."); add(out, cap, " %s", n); }
    return all && !e->only;                          /* a file that is only deleted is not erased */
}

void wipe_row_text(const JsonNode *row, char *out, size_t cap) {
    const char *p = json_get_str(row, "problem"), *why = json_get_str(row, "why"), *t = json_get_str(row, "text");
    if (!p) p = "";
    if (!strcmp(p, "refused")) snprintf(out, cap, "%s", why && !strcmp(why, "root") ? "A full drive. Use Erase a disk" : "The system needs it");
    else if (!strcmp(p, "hard_link")) snprintf(out, cap, "Has more than one name");
    else if (!strcmp(p, "not_in_place")) snprintf(out, cap, "Can't be overwritten at its place");
    else if (!strcmp(p, "changed")) snprintf(out, cap, "Changed after the check, so it stays");
    else if (!strcmp(p, "in_use")) snprintf(out, cap, "Another app has it open");
    else if (!strcmp(p, "denied")) snprintf(out, cap, "No permission");
    else if (!strcmp(p, "stopped")) snprintf(out, cap, "Only a part is overwritten");
    else snprintf(out, cap, "%s", t && t[0] ? t : "Couldn't erase it");
    if (yes(row, "partial") && strcmp(p, "stopped")) add(out, cap, ". A part of it is overwritten");
}
