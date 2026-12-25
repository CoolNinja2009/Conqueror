/* explorerkeep.c: the rules of the memory keeper of File Explorer (explorerkeep.h). No system calls. */
#include "explorerkeep.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DAY 86400
#define MB  (1024 * 1024)

static const int limits[] = { 150, 250, 400, 600 };

int keep_limit(int i) { return i >= 0 && i < (int)(sizeof limits / sizeof *limits) ? limits[i] : 0; }

int keep_limit_of(uint32_t saved) {
    for (int i = 0; keep_limit(i); i++) if ((uint32_t)limits[i] == saved) return limits[i];
    return KEEP_LIMIT_DEFAULT;
}

KeepWhy keep_safe(const KeepFacts *f, bool by_user) {
    if (!f->screen_free) return KEEP_WHY_SCREEN;
    if (f->copy_window) return KEEP_WHY_COPY;
    if (f->folder_window) return KEEP_WHY_FOLDER;
    if (f->io >= MB) return KEEP_WHY_IO;                       /* a copy shows its window late */
    if (by_user) return KEEP_SAFE;
    if (!f->away) return KEEP_WHY_HERE;
    if (f->age < 3600 || (f->since_restart >= 0 && f->since_restart < 6 * 3600)) return KEEP_WHY_SOON;
    return KEEP_SAFE;
}

const char *keep_why_text(KeepWhy why) {
    switch (why) {
    case KEEP_WHY_SCREEN: return "A program uses the whole screen. Close it, then try again.";
    case KEEP_WHY_COPY: return "File Explorer is copying or moving files. Wait until it ends, then try again.";
    case KEEP_WHY_FOLDER: return "A File Explorer window is open. Close it, then try again.";
    case KEEP_WHY_IO: return "File Explorer is reading or writing files. Try again in a moment.";
    default: return "";
    }
}

bool keep_may_ask(int64_t now, int64_t asked) { return asked <= 0 || now < asked || now - asked >= DAY; }

bool keep_worth(uint64_t before, uint64_t after) { return after < before && (before - after) * 5 >= before; }

void keep_question(char *out, size_t cap, uint64_t uses, uint64_t free_bytes) {
    if (free_bytes >= 10 * MB)
        snprintf(out, cap, "File Explorer uses %d MB of memory. Restart it to free about %d MB?", (int)(uses / MB), (int)(free_bytes / MB));
    else snprintf(out, cap, "File Explorer uses %d MB of memory. Restart it to free some of it?", (int)(uses / MB));
}

int keep_line(char *out, size_t cap, const KeepSample *s) {
    return snprintf(out, cap, "%" PRId64 ",%" PRIu64 ",%" PRIu64 ",%u,%u,%" PRIu64 ",%d\n", s->time, s->ram, s->bytes, (unsigned)s->threads,
                    (unsigned)s->handles, s->cpu_ms, s->restart ? 1 : 0);
}

bool keep_read_line(const char *line, KeepSample *s) {
    unsigned threads, handles;
    int restart, end = 0;
    memset(s, 0, sizeof *s);
    if (*line < '0' || *line > '9') return false;
    if (sscanf(line, "%" SCNd64 ",%" SCNu64 ",%" SCNu64 ",%u,%u,%" SCNu64 ",%d%n", &s->time, &s->ram, &s->bytes, &threads, &handles, &s->cpu_ms,
               &restart, &end) != 7) return false;
    if (line[end] && line[end] != '\n' && line[end] != '\r') return false;
    s->threads = threads;
    s->handles = handles;
    s->restart = restart != 0;
    return true;
}

static const char *next_line(const char *p) {
    const char *e = strchr(p, '\n');
    return e ? e + 1 : p + strlen(p);
}

char *keep_log_add(const char *log, const KeepSample *s) {
    size_t cap = strlen(KEEP_LOG_HEAD) + (log ? strlen(log) : 0) + 200;
    char *out = malloc(cap);
    if (!out) return NULL;
    size_t n = (size_t)snprintf(out, cap, "%s", KEEP_LOG_HEAD);
    for (const char *p = log ? log : ""; *p; ) {
        const char *next = next_line(p);
        KeepSample old;
        if (next[-1] == '\n' && keep_read_line(p, &old) && old.time <= s->time && s->time - old.time <= (int64_t)KEEP_LOG_DAYS * DAY) {
            memcpy(out + n, p, (size_t)(next - p));
            n += (size_t)(next - p);
        }
        p = next;
    }
    keep_line(out + n, cap - n, s);
    return out;
}

uint64_t keep_settled(const char *log) {
    uint64_t found = 0;
    int64_t restart = 0;
    for (const char *p = log ? log : ""; *p; p = next_line(p)) {
        KeepSample s;
        if (!keep_read_line(p, &s)) continue;
        if (s.restart) { restart = s.time; continue; }
        if (restart && s.time - restart >= 600 && s.time - restart <= 2400) { found = s.ram; restart = 0; }
    }
    return found;
}
