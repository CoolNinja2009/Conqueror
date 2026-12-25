/* pc_start.c: the model of the start entries and of new start files (pc_start.h). */
#include "pc_start.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disk_images.h"

static bool is_true(const JsonNode *o, const char *k) { const JsonNode *x = json_get(o, k); return x && x->type == JSON_TRUE; }
static void copy_str(char *out, size_t cap, const JsonNode *o, const char *k) { const char *s = json_get_str(o, k); snprintf(out, cap, "%s", s ? s : ""); }

void start_row(StartList *l, const JsonNode *o) {
    if (l->n == START_ENTRIES || json_get_num(o, "number", -1) < 0) return;
    StartEntry *e = &l->e[l->n++];
    memset(e, 0, sizeof *e);
    e->number = (int)json_get_num(o, "number", 0);
    e->order = (int)json_get_num(o, "order", -1);
    e->active = is_true(o, "active");
    e->next = is_true(o, "next");
    e->current = is_true(o, "current");
    e->readable = is_true(o, "readable");
    copy_str(e->name, sizeof e->name, o, "name");
    copy_str(e->partition, sizeof e->partition, o, "partition");
    copy_str(e->file, sizeof e->file, o, "file");
    if (!e->name[0]) snprintf(e->name, sizeof e->name, e->readable ? "Entry %04X" : "Damaged entry %04X", (unsigned)e->number);
}
bool start_done(StartList *l, const JsonNode *done) {
    l->uefi = is_true(done, "uefi");
    l->timeout = (int)json_get_num(done, "timeout", -1);
    return done != NULL;
}

void start_ask_free(StartAsk *a) { disk_info_free(a->disk); memset(a, 0, sizeof *a); }

const DiskPartInfo *start_part(const DiskInfo *d) {
    if (d->style != DISK_GPT && d->style != DISK_MBR) return NULL;
    for (int i = 0; i < d->n_parts; i++) {
        const DiskPartInfo *p = &d->parts[i];
        if (d->style == DISK_GPT ? p->kind == DISK_PART_EFI : !p->logical && p->kind == DISK_PART_DATA && !p->encrypted) return p;
    }
    return NULL;
}
bool start_ask_files(StartAsk *a, const DiskInfo *d, const char *windows) {
    const DiskPartInfo *p = start_part(d);
    DiskInfo *copy = p ? disk_info_copy(d) : NULL;
    if (!copy) return false;
    disk_info_free(a->disk);
    a->disk = copy;
    a->what = START_FILES;
    a->part = p->number;
    a->place = p->start;
    snprintf(a->windows, sizeof a->windows, "%s", windows);
    return true;
}

/* The neighbor of e[sel] in the start order, or -1. */
static int neighbor(const StartList *l, int sel, int by) {
    if (l->e[sel].order < 0) return -1;
    for (int i = sel + by; i >= 0 && i < l->n; i += by) if (l->e[i].order >= 0) return i;
    return -1;
}
static int active_left(const StartList *l, int sel) {
    int n = 0;
    for (int i = 0; i < l->n; i++) n += i != sel && l->e[i].order >= 0 && l->e[i].active;
    return n;
}
const char *start_no(StartDo what, const StartList *l, int sel) {
    if (what == START_ADD || what == START_BACK || what == START_FILES) return NULL;
    if (sel < 0 || sel >= l->n) return "Select an entry first";
    const StartEntry *e = &l->e[sel];
    if (what == START_UP) return neighbor(l, sel, -1) < 0 ? "It's the first one" : NULL;
    if (what == START_DOWN) return neighbor(l, sel, 1) < 0 ? "It's the last one" : NULL;
    if (what == START_NOT_ONCE) return e->next ? NULL : "The next start is already the usual one";
    if (!e->readable && what != START_REMOVE) return "This entry is damaged";
    if (what == START_ONCE) return e->next ? "It's already the next start" : !e->active ? "Turn the entry on first" : NULL;
    if (what == START_ON) return e->active ? "It's already on" : NULL;
    if (what == START_OFF || what == START_REMOVE) {
        if (what == START_OFF && !e->active) return "It's already off";
        if (e->current) return "This PC started with it";
        if (e->active && e->order >= 0 && !active_left(l, sel)) return "It's the only entry that can start this PC";
    }
    return NULL;
}
static int find(const StartList *l, int number) { for (int i = 0; i < l->n; i++) if (l->e[i].number == number) return i; return -1; }

static bool blank(const char *s) { while (*s == ' ') s++; return !*s; }
bool start_wrong(const StartAsk *a, char *why, size_t cap) {
    const char *t = NULL;
    size_t n = strlen(a->file);
    if ((a->what == START_RENAME || a->what == START_ADD) && blank(a->name)) t = "Enter a name first.";
    else if (a->what == START_ADD && !a->partition[0]) t = "Choose a start partition first.";
    else if (a->what == START_ADD && (a->file[0] != 0x5C || n < 6 || (strcmp(a->file + n - 4, ".efi") && strcmp(a->file + n - 4, ".EFI")))) t = "The start file needs its full path on the partition, and its name ends with .efi.";
    else if (a->what == START_BACK && !a->saved[0]) t = "Choose the saved file first.";
    else if (a->what == START_FILES && (!a->disk || !a->part)) t = "Choose the Windows drive first.";
    else if (a->what != START_BACK && !a->undo[0]) t = "Conqueror can't save the old values. Check the free space of the Windows drive.";
    snprintf(why, cap, "%s", t ? t : "");
    return t != NULL;
}

typedef struct Buf { char *s; size_t n, cap; bool bad; } Buf;
static void add(Buf *b, const char *fmt, ...) {
    va_list v;
    va_start(v, fmt);
    int k = vsnprintf(NULL, 0, fmt, v);
    va_end(v);
    if (k < 0 || b->bad) { b->bad = true; return; }
    if (b->n + (size_t)k + 1 > b->cap) {
        size_t cap = (b->n + (size_t)k + 1) * 2;
        char *s = realloc(b->s, cap);
        if (!s) { b->bad = true; return; }
        b->s = s;
        b->cap = cap;
    }
    va_start(v, fmt);
    vsnprintf(b->s + b->n, (size_t)k + 1, fmt, v);
    va_end(v);
    b->n += (size_t)k;
}
static void add_str(Buf *b, const char *key, const char *s) {
    char *q = image_quote(s);
    if (q) add(b, "%s%s%s%s", key ? ",\"" : "", key ? key : "", key ? "\":" : "", q); else b->bad = true;
    free(q);
}

char *start_ask_json(const StartAsk *a, const StartList *l) {
    Buf b = { 0 };
    int at = find(l, a->number);
    if (a->what == START_FILES) {
        char *d = a->disk ? disk_ref_json(a->disk) : NULL;
        if (!d) return NULL;
        add(&b, "{\"op\":\"win_start\",\"targets\":[%s],\"number\":%d,\"start\":%llu,\"firmware\":\"%s\"", d, a->part, (unsigned long long)a->place, a->disk->style == DISK_GPT ? "UEFI" : "BIOS");
        free(d);
        add_str(&b, "windows", a->windows);
    } else if (a->what == START_BACK) {
        add(&b, "{\"op\":\"start_entries\"");
        add_str(&b, "restore", a->saved);
    } else {
        add(&b, "{\"op\":\"start_entries\",\"change\":{");
        switch (a->what) {
        case START_UP: case START_DOWN: {
            int to = at < 0 ? -1 : neighbor(l, at, a->what == START_UP ? -1 : 1);
            if (to < 0) { b.bad = true; break; }
            add(&b, "\"order\":[");
            for (int i = 0, n = 0; i < l->n; i++) if (l->e[i].order >= 0) add(&b, "%s%d", n++ ? "," : "", l->e[i == at ? to : i == to ? at : i].number);
            add(&b, "]");
            break;
        }
        case START_ONCE: add(&b, "\"next\":%d", a->number); break;
        case START_NOT_ONCE: add(&b, "\"next\":null"); break;
        case START_ON: case START_OFF: add(&b, "\"active\":[%d,%s]", a->number, a->what == START_ON ? "true" : "false"); break;
        case START_RENAME: add(&b, "\"rename\":[%d,", a->number); add_str(&b, NULL, a->name); add(&b, "]"); break;
        case START_REMOVE: add(&b, "\"remove\":%d", a->number); break;
        default:
            add(&b, "\"add\":{\"name\":");
            add_str(&b, NULL, a->name);
            add_str(&b, "partition", a->partition);
            add_str(&b, "file", a->file);
            add(&b, "}");
        }
        add(&b, "}");
    }
    if (a->undo[0]) add_str(&b, "undo", a->undo);
    add(&b, "}");
    if (b.bad) { free(b.s); return NULL; }
    return b.s;
}

void start_ask_text(const StartAsk *a, const StartList *l, char *out, size_t cap) {
    int at = find(l, a->number), to = -1;
    const char *name = at >= 0 ? l->e[at].name : "The entry";
    if (at >= 0 && (a->what == START_UP || a->what == START_DOWN)) to = neighbor(l, at, a->what == START_UP ? -1 : 1);
    switch (a->what) {
    case START_UP: case START_DOWN: snprintf(out, cap, "%s moves %s %s in the start order.", name, a->what == START_UP ? "before" : "after", to >= 0 ? l->e[to].name : "the next one"); break;
    case START_ONCE: snprintf(out, cap, "The next start uses %s. After that, the PC starts as usual.", name); break;
    case START_NOT_ONCE: snprintf(out, cap, "The next start is the usual one again."); break;
    case START_ON: snprintf(out, cap, "The PC can start with %s again.", name); break;
    case START_OFF: snprintf(out, cap, "The PC skips %s until you turn it on.", name); break;
    case START_RENAME: snprintf(out, cap, "%s gets the name %s.", name, a->name); break;
    case START_REMOVE: snprintf(out, cap, "%s goes away from the start menu of the PC. The files on the disk stay.", name); break;
    case START_ADD: snprintf(out, cap, "%s comes at the end of the start order. The PC still starts as before.", a->name); break;
    case START_BACK: snprintf(out, cap, "The start entries get their saved values back."); break;
    case START_FILES: snprintf(out, cap, "The Windows in %s gets new start files. Your files and apps stay as they are.", a->windows); break;
    }
}

static void line_add(char *out, size_t cap, const char *s) {
    size_t n = strlen(out);
    if (n < cap) snprintf(out + n, cap - n, "%s%s", n ? "\n" : "", s);
}
bool start_plan_text(const JsonNode *done, int *write, char *out, size_t cap) {
    static const struct { const char *id, *text; } t[] = {
        { "exists", "This entry is gone. Read the list again." },
        { "damaged", "This entry is damaged." },
        { "order", "The start order of this PC is damaged. Reset it in the UEFI settings of the PC." },
        { "current", "This PC started with this entry, so it stays." },
        { "active", "At least one entry must stay on." },
        { "partition", "The start partition isn't here." },
        { "full", "The PC has no room for another entry. Remove one that you don't need." },
        { "protected", "The PC doesn't permit this change." },
        { "same", "An entry for this start file is there already." },
        { "esp", "This partition isn't marked as a start partition. Some PCs don't start from it." },
        { "file", "Conqueror doesn't check if the start file is there." },
        { "windows", "This drive has no complete Windows." },
        { "arch", "This Windows is for another kind of processor." },
        { "disk", "The disk is read-only." },
        { "volume", "The start partition can't be opened." },
        { "format", "The start partition has the wrong file system. UEFI needs FAT32." },
        { "space", "The start partition is almost full." },
        { "copy", "Conqueror can't save the old start files." },
        { "system", "This is the Windows that runs now. If the PC loses power during the change, it can need a repair." },
        { "twin", "Two disks have the same ID. Disconnect one of them." },
    };
    const JsonNode *plan = json_get(done, "plan"), *checks = json_get(plan, "checks");
    char warn[1200] = "", bad[1200] = "";
    bool can = is_true(done, "can_apply");
    *write = (int)json_get_num(done, "write", 0);
    for (const JsonNode *x = checks ? checks->child : NULL; x; x = x->next) {
        const char *id = json_get_str(x, "id"), *s = json_get_str(x, "status"), *d = json_get_str(x, "detail");
        const char *say = id && !strcmp(id, "active") && done && json_get_str(plan, "op") && !strcmp(json_get_str(plan, "op"), "win_start") ? "The PC doesn't start from this partition. It isn't the active one." : NULL;
        if (!id || !s || !strcmp(s, "ok")) continue;
        for (size_t i = 0; !say && i < sizeof t / sizeof *t; i++) if (!strcmp(t[i].id, id)) say = t[i].text;
        line_add(!strcmp(s, "warn") ? warn : bad, sizeof warn, say ? say : d && d[0] ? d : "A check failed.");
    }
    can = can && *write && !bad[0];
    snprintf(out, cap, "%s", can ? warn : bad[0] ? bad : "This change isn't possible.");
    return can;
}

void start_end_text(const StartAsk *a, char *out, size_t cap) {
    static const char *const t[] = { "The new start order is saved.", "The new start order is saved.", "The next start uses this entry.", "The next start is the usual one.", "The entry is on.", "The entry is off.",
        "The entry has its new name.", "The entry is removed.", "The new entry is ready.", "The start entries are back.", "Windows has new start files." };
    snprintf(out, cap, "%s", t[a->what]);
}
const char *start_fail_text(const char *code, const char *message) {
    if (!strcmp(code, "unsupported")) return "This PC started in the old BIOS mode, so it has no start entries.";
    if (!strcmp(code, "denied") || !strcmp(code, "cancelled")) return "Conqueror needs administrator rights for this.";
    if (!strcmp(code, "changed")) return "Something changed since the check. Try again.";
    if (!strcmp(code, "verify")) return "The PC didn't keep the new value. Check the list, then try again.";
    if (!strcmp(code, "busy")) return "Another disk job is running. Wait until it finishes.";
    return message && message[0] ? message : "That didn't work.";
}
