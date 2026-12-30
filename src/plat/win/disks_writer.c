/* disks_writer.c: the clones and restores of an elevated session (docs/notes/disks-write-protocol.md, "The session"). ConquerorAdmin.exe only.
 *
 * Conqueror asks with `write_plan` and `write_apply`, as reads with a number. This file finds the disks of the request again, applies the rules
 * of disks_admin.c to them, and makes the request for ConquerorDiskWrite.exe itself: no path of a disk comes from Conqueror. The program
 * starts only after a comparison of its SHA-256. It has its own fence and examines the disks again.
 *
 * One plan at a time, and one job at a time on the PC (the lock of disks_admin.c). A job never gets a kill: a stop closes its input. */
#include "win.h"
#include <winioctl.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../plat_file.h"
#include "../plat_launch.h"
#include "../plat_proc.h"
#include "../plat_safety.h"
#include "../plat_sync.h"
#include "../plat_text.h"
#include "../plat_time.h"
#include "disks_engine.h"

enum { TARGETS = 8, LINE = 1 << 20, PARTS = 128, PLACES = 128, ITEMS = 8 };

/* The members of an `expect`, from the program, after a comparison with the identity that this process read. */
typedef struct Seen { WdId id; char serial[128], layout[80]; } Seen;

typedef struct Plan {
    int number;                   /* 0: none, or used */
    bool can_apply;
    bool image, one_part;         /* the source is a file (an image or a saved table); the rest of the target stays */
    bool change;                  /* it has no source at all */
    bool start_files;             /* `win_start`, `newpc`: it writes only files, so the target can be the disk of Windows */
    bool rest, dynamic;           /* the disk can be offline: `undo` and `to_basic`. dynamic: only a dynamic disk */
    bool volume;                  /* a change of the file system in a partition, not only of the table */
    struct { uint32_t number; uint64_t start; } places[PLACES]; int n_places;      /* the partitions that a change is for */
    bool compare;                 /* it writes nothing, so the target needs no lock */
    bool snapshots, source_system;
    Seen source, target[TARGETS];
    WdDiskRef source_ref, target_ref[TARGETS];
    int n;
    char *body;                   /* the request without `do` and `plan` */
    char hash[80];
} Plan;

typedef struct Job { int id, plan; bool apply; char *line; } Job;

static struct {
    PlatLock lock;
    void (*emit)(WdBuf *);
    bool (*forget)(int);
    uint8_t hash[32];
    PlatThread *thread;
    int id;                       /* the request in work, 0: none */
    bool stop, writes;
    PlatFile *in;                 /* the input of the program */
    PlatProc *dry;
    Plan *plan;
    int plans;
} W;

/* ---- the program ---------------------------------------------------------------------------------------------------------- */

/* One run. fn gets each line. keep: the lock of the job, which stays with the program. False and *e: it did not start. */
typedef bool (*LineFn)(void *user, char *line, const JsonNode *o);
static bool run(const char *request, bool apply, HANDLE keep, LineFn fn, void *user, uint32_t *code, WdErr *e) {
    static const uint8_t none[32] = { 0 };
    wchar_t exe[1100], path[1200], cmd[1300], dir[MAX_PATH];
    DWORD k = GetModuleFileNameW(NULL, exe, 1024);
    wchar_t *slash = k && k < 1000 ? wcsrchr(exe, L'\\') : NULL;
    if (!slash || !memcmp(W.hash, none, 32)) return wd_fail(e, "unsupported", "ConquerorDiskWrite.exe isn't a part of this build.");
    wcscpy(slash + 1, L"ConquerorDiskWrite.exe");
    HANDLE proved = wd_engine_open(exe, W.hash, path, 1200, e);
    if (!proved) return false;
    swprintf(cmd, 1300, L"\"%ls\"", path);
    PlatFile *out_r = NULL, *out_w = NULL, *in_r = NULL, *in_w = NULL, held = { .h = keep };
    PlatFile *nul = plat_file_open(L"NUL", PLAT_OPEN_WRITE | PLAT_SHARE_READ | PLAT_SHARE_WRITE | PLAT_OPEN_INHERIT);
    wchar_t *env = wd_engine_env();
    PlatProc *p = NULL;
    if (nul && env && GetSystemDirectoryW(dir, MAX_PATH) && plat_pipe(&out_r, &out_w, 1 << 16, false, true) && plat_pipe(&in_r, &in_w, 1 << 16, true, false)) {
        PlatProcSpec spec = { .exe = path, .cmdline = cmd, .cwd = dir, .env = env, .std_in = in_r, .std_out = out_w, .std_err = nul, .keep = keep ? &held : NULL,
                              .flags = PLAT_PROC_NO_WINDOW | PLAT_PROC_INHERIT | PLAT_PROC_UNICODE_ENV | (apply ? 0u : PLAT_PROC_KILL_ON_CLOSE) };
        bool create_failed = false;
        p = plat_launch_helper(&spec, &create_failed);
    }
    DWORD err = GetLastError();
    if (out_w) plat_file_close(out_w);
    if (in_r) plat_file_close(in_r);
    if (nul) plat_file_close(nul);
    free(env);
    bool ok = p != NULL;
    if (!ok) wd_fail(e, "engine", "The disk writer didn't start (Win32 error %lu).", err);
    size_t len = strlen(request), at = 0;
    while (ok && at < len) {
        uint32_t done = 0;
        if (!plat_file_write(in_w, request + at, (uint32_t)(len - at), &done) || !done) break;      /* its end tells the reason */
        at += done;
    }
    if (ok) {
        plat_lock(&W.lock);
        W.in = in_w;
        in_w = NULL;
        if (!apply) W.dry = p;
        if (W.stop) { plat_file_close(W.in); W.in = NULL; if (!apply) plat_proc_kill(p, 1); }
        plat_unlock(&W.lock);
        char *b = malloc(LINE), rest[4096];
        size_t n = 0;
        uint32_t got = 0;
        bool skip = false;
        while (b && plat_file_read(out_r, b + n, (uint32_t)(LINE - 1 - n), &got) && got) {
            n += got;
            char *from = b, *end;
            while ((end = memchr(from, '\n', n - (size_t)(from - b))) != NULL) {
                *end = 0;
                if (end > from && end[-1] == '\r') end[-1] = 0;
                JsonNode *o = skip ? NULL : json_parse(from, strlen(from));
                if (o && json_get_str(o, "event")) fn(user, from, o);
                json_free(o);
                skip = false;
                from = end + 1;
            }
            n -= (size_t)(from - b);
            memmove(b, from, n);
            if (n >= LINE - 1) { n = 0; skip = true; }
        }
        while (!b && plat_file_read(out_r, rest, sizeof rest, &got) && got) {}      /* without memory: the program must not wait */
        free(b);
        plat_wait(p, PLAT_FOREVER);
        plat_lock(&W.lock);
        W.dry = NULL;
        if (W.in) { plat_file_close(W.in); W.in = NULL; }
        plat_unlock(&W.lock);
        if (!plat_proc_exit_code(p, code)) *code = 1;
    }
    if (p) plat_proc_free(p);
    if (in_w) plat_file_close(in_w);
    if (out_r) plat_file_close(out_r);
    CloseHandle(proved);
    return ok;
}

static const char *known_code(const char *c) {
    static const char *const all[] = { "protocol", "identity", "denied", "locked", "busy", "check", "io", "unsupported", "engine", "format", "password", "damaged", "space",
                                       "changed", "read", "verify" };
    for (size_t i = 0; c && i < sizeof all / sizeof *all; i++) if (!strcmp(c, all[i])) return all[i];
    return "engine";
}
static const char *style_word(DiskStyle s) { return s == DISK_GPT ? "gpt" : s == DISK_MBR ? "mbr" : s == DISK_BLANK ? "blank" : "other"; }

/* The answer of a run that has one last line. */
typedef struct Last { char *line; WdErr error; bool good; } Last;
static bool keep_last(void *user, char *line, const JsonNode *o) {
    Last *l = user;
    const char *ev = json_get_str(o, "event"), *c = json_get_str(o, "code"), *m = json_get_str(o, "message");
    if (!strcmp(ev, "error")) wd_fail(&l->error, known_code(c), "%s", m ? m : "");
    else if (!strcmp(ev, "done") || !strcmp(ev, "plan")) {
        size_t n = strlen(line) + 1;
        free(l->line);
        l->line = malloc(n);
        if (l->line) memcpy(l->line, line, n);
        l->good = l->line != NULL;
    }
    return true;
}
static bool run_last(const char *request, Last *l, WdErr *e) {
    uint32_t code = 1;
    if (!run(request, false, NULL, keep_last, l, &code, e)) return false;
    if (l->error.code) { *e = l->error; return false; }
    return l->good || wd_fail(e, "engine", "The disk writer ended with the code %u and gave no answer.", code);
}

/* ---- the disks of the request ---------------------------------------------------------------------------------------------- */

/* What the program sees behind the path must be what this process saw. */
static bool identify(Seen *s, WdErr *e) {
    WdBuf b = { 0 };
    Last l = { 0 };
    wd_put(&b, "{\"v\":1,\"do\":\"identify\",\"path\":\"\\\\\\\\.\\\\PhysicalDrive%d\"}\n", s->id.number);
    bool ok = b.s && !b.bad && run_last(b.s, &l, e);
    wd_buf_free(&b);
    if (ok) {
        JsonNode *o = json_parse(l.line, strlen(l.line));
        const char *model = json_get_str(o, "model"), *guid = json_get_str(o, "guid"), *style = json_get_str(o, "style"), *layout = json_get_str(o, "layout"), *why = NULL;
        const JsonNode *all = json_get(o, "serials");
        char sign[16];
        snprintf(sign, sizeof sign, "%08x", s->id.signature);
        const char *mine = s->id.table == DISK_GPT ? s->id.guid : s->id.table == DISK_MBR ? sign : "";
        bool serial = !s->id.serial[0] && (!all || !all->count);
        for (const JsonNode *x = all ? all->child : NULL; x; x = x->next) if (json_str(x) && !strcmp(json_str(x), s->id.serial)) serial = true;
        if (!serial) why = "serial number";
        else if ((uint64_t)json_get_num(o, "size", 0) != s->id.size) why = "size";
        else if ((uint32_t)json_get_num(o, "sector", 0) != s->id.sector) why = "sector size";
        else if (!model || (s->id.model[0] && strcmp(model, s->id.model))) why = "model";
        else if (!style || strcmp(style, style_word(s->id.table))) why = "partition style";
        else if (_stricmp(guid ? guid : "", mine)) why = "disk GUID";
        else if (!layout || strlen(layout) != 64) why = "layout";
        if (why) ok = wd_fail(e, "identity", "The disk writer sees another disk: the %s is different.", why);
        else {
            strcpy(s->layout, layout);
            snprintf(s->id.model, sizeof s->id.model, "%s", model);
        }
        json_free(o);
    }
    free(l.line);
    return ok;
}
static void expect(WdBuf *b, const Seen *s) {
    wd_put(b, "\"path\":\"\\\\\\\\.\\\\PhysicalDrive%d\",\"expect\":{\"serial\":", s->id.number);
    wd_str(b, s->id.serial, sizeof s->id.serial);
    wd_put(b, ",\"model\":");
    wd_str(b, s->id.model, sizeof s->id.model);
    wd_put(b, ",\"size\":%llu,\"sector\":%u,\"guid\":", (unsigned long long)s->id.size, s->id.sector);
    if (s->id.table == DISK_GPT) wd_str(b, s->id.guid, sizeof s->id.guid);
    else if (s->id.table == DISK_MBR) wd_put(b, "\"%08x\"", s->id.signature);
    else wd_put(b, "null");
    wd_put(b, ",\"style\":\"%s\",\"layout\":\"%s\"}", style_word(s->id.table), s->layout);
}

/* Where Windows has each partition. It counts them without the empty entries of the table, so the program can have another number. */
static void numbers(WdBuf *b, const WdId *id) {
    int n = 0;
    wd_put(b, ",\"numbers\":[");
    for (int i = 0; i < id->n; i++)
        if (id->e[i].number) wd_put(b, "%s{\"number\":%u,\"start\":%llu}", n++ ? "," : "", id->e[i].number, (unsigned long long)id->e[i].start);
    wd_put(b, "]");
}

static bool ref_ok(const JsonNode *o, WdDiskRef *r, WdErr *e) {
    WdErr why = { 0 };
    if (o && o->type == JSON_OBJECT && wd_ref_read(o, r, &why)) return true;
    return wd_fail(e, "protocol", "%s", why.code ? why.text : "A disk of the request isn't valid.");
}

/* The rules for a disk that gets a new table. For `undo` and `to_basic`, it can be offline: then no program uses its volumes. */
static bool can_write(const DiskInfo *d, const Plan *p, WdErr *e) {
    DiskInfo now = *d;
    if (p->rest) now.offline = false;
    if (p->rest && disk_is_dynamic(d)) now.style = DISK_MBR;      /* `undo` too: a `to_basic` that stopped can leave a dynamic disk */
    return wd_can(disk_can(&now, NULL, DISK_OP_SETUP), e);
}

/* The rules for all disks of a plan, on what Windows says now. A plan and its apply both start with it. */
static bool examine(Plan *p, WdErr *e) {
    uint32_t err = 0;
    const WdErr *store = wd_store_error();
    if (store) { *e = *store; return false; }
    DiskList *l = wd_list(&err);
    if (!l) return wd_fail(e, "engine", "The disks can't be read (Win32 error %u).", err);
    const DiskInfo *d = NULL;
    bool ok = p->image || wd_same_disk(l, &p->source_ref, &d, &p->source.id, e);
    if (ok && !p->image) p->source_system = d->system;
    if (ok && !p->image && d->style == DISK_OTHER) ok = wd_fail(e, "unsupported", "Conqueror can't read the layout of this kind of disk.");
    for (int i = 0; ok && i < p->n; i++) {
        if (!wd_same_disk(l, &p->target_ref[i], &d, &p->target[i].id, e)) { ok = false; break; }
        if (d->system && !p->compare && !p->start_files) ok = wd_fail(e, "check", "The target has the running Windows.");
        else if (!p->target[i].id.serial[0] && !p->target[i].id.guid[0]) ok = wd_fail(e, "identity", "The target has no serial number and no GUID, so another disk can look the same.");
        else if (!p->image && p->target_ref[i].number == p->source_ref.number) ok = wd_fail(e, "check", "The target is the source.");
        else if (d->style == DISK_OTHER && (p->compare || p->start_files)) ok = wd_fail(e, "unsupported", "Conqueror can't read the layout of this kind of disk.");
        else if (p->dynamic && !disk_is_dynamic(d)) ok = wd_fail(e, "unsupported", "This isn't a dynamic disk.");
        else if (p->dynamic && !d->offline) ok = wd_fail(e, "check", "Take the disk offline first. Windows still uses its volumes.");
        else ok = (p->compare || p->start_files || can_write(d, p, e)) && wd_no_twin(l, d, e) && wd_no_journal(&p->target[i].id, e);
        for (int k = 0; ok && k < p->n_places; k++) {          /* what the user saw is what Windows has now */
            bool same = false;
            for (int j = 0; j < p->target[i].id.n; j++) same = same || (p->target[i].id.e[j].number == p->places[k].number && p->target[i].id.e[j].start == p->places[k].start);
            if (!same) ok = wd_fail(e, "identity", "The partition isn't at its place anymore.");
            for (int j = 0; ok && p->volume && j < d->n_parts; j++)       /* an EFI, reserved or recovery partition keeps its file system */
                if (d->parts[j].start == p->places[k].start && d->parts[j].kind != DISK_PART_DATA) ok = wd_can(DISK_NOT_KIND, e);
        }
        for (int k = 0; ok && k < i; k++) if (p->target_ref[k].number == p->target_ref[i].number) ok = wd_fail(e, "protocol", "Two targets are one disk.");
    }
    if (ok && !p->image) ok = wd_no_journal(&p->source.id, e);
    plat_disks_free(l);
    return ok;
}

/* ---- the request ------------------------------------------------------------------------------------------------------------- */

static bool only(const JsonNode *o, const char *const *names, int n, WdErr *e) {
    if (!o || o->type != JSON_OBJECT) return wd_fail(e, "protocol", "The request isn't valid.");
    for (const JsonNode *x = o->child; x; x = x->next) {
        bool known = false;
        for (int i = 0; i < n; i++) known = known || (x->key && !strcmp(x->key, names[i]));
        if (!known) return wd_fail(e, "protocol", "The request has an unknown member.");
    }
    return true;
}
static bool whole(const JsonNode *o, const char *key, uint64_t *out) {
    const JsonNode *x = json_get(o, key);
    double v = x && x->type == JSON_NUMBER ? json_get_num(o, key, -1) : -1;
    if (v < 0 || v > 9007199254740992.0 || v != (double)(uint64_t)v) return false;
    *out = (uint64_t)v;
    return true;
}
/* A file, never a device. */
static bool full_path(const char *f) {
    return f && ((f[0] && f[1] == ':' && f[2] == '\\') || (f[0] == '\\' && f[1] == '\\' && f[2] && f[2] != '.' && f[2] != '?' && f[2] != '\\'));
}
/* A snapshot of this PC, and nothing else: "\\?\GLOBALROOT\Device\HarddiskVolumeShadowCopy12". */
bool wd_shadow_path(const char *s) {
    static const char head[] = "\\\\?\\GLOBALROOT\\Device\\HarddiskVolumeShadowCopy";
    size_t n = sizeof head - 1;
    if (!s || strncmp(s, head, n) || !s[n] || strlen(s + n) > 9) return false;
    return strspn(s + n, "0123456789") == strlen(s + n);
}

/* The text of a saved table, one JSON value in one line. The program examines it. */
static bool table_text(const char *file, WdBuf *out, WdErr *e) {
    enum { MOST = 4 << 20 };
    wchar_t w[1024];
    if (!full_path(file) || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, file, -1, w, 1024)) return wd_fail(e, "protocol", "The saved table needs a full path.");
    HANDLE h = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    char *b = malloc(MOST + 1);
    DWORD n = 0;
    bool ok = b && h != INVALID_HANDLE_VALUE && GetFileType(h) == FILE_TYPE_DISK && ReadFile(h, b, MOST + 1, &n, NULL) && n && n <= MOST;
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    JsonNode *o = ok ? json_parse(b, n) : NULL;
    ok = o && o->type == JSON_OBJECT && !memchr(b, 0, n);
    for (DWORD i = 0; ok && i < n; i++) if ((unsigned char)b[i] < 32) b[i] = ' ';
    if (ok) wd_put(out, "%.*s", (int)n, b);
    json_free(o);
    free(b);
    return ok || wd_fail(e, "format", "The file has no saved partition table.");
}

static const char *const ops[] = { "clone", "clone_part", "restore", "restore_part", "compare", "table_write" };

/* Fills the plan, but not its identities. rest: the members after the disks. */
/* The members of a change go to the program as they are: it permits only what it knows. */
static bool copy_json(WdBuf *b, const JsonNode *o, int depth) {
    if (depth > 6) return false;
    switch (o->type) {
    case JSON_NULL: wd_put(b, "null"); return true;
    case JSON_TRUE: case JSON_FALSE: wd_put(b, o->type == JSON_TRUE ? "true" : "false"); return true;
    case JSON_NUMBER:
        if (o->number < 0 || o->number > 9007199254740992.0 || o->number != (double)(uint64_t)o->number) return false;
        wd_put(b, "%llu", (unsigned long long)o->number);
        return true;
    case JSON_STRING: { const char *t = json_str(o); if (!t) return false; wd_str(b, t, 1024); return true; }
    default: break;
    }
    wd_put(b, o->type == JSON_ARRAY ? "[" : "{");
    for (const JsonNode *x = o->child; x; x = x->next) {
        if (x != o->child) wd_put(b, ",");
        if (o->type == JSON_OBJECT) { if (!x->key) return false; wd_str(b, x->key, 64); wd_put(b, ":"); }
        if (!copy_json(b, x, depth + 1)) return false;
    }
    wd_put(b, o->type == JSON_ARRAY ? "]" : "}");
    return true;
}

/* The partition that a change is for. The start is necessary, because the number of Windows is not always the one of the table. */
static bool place(const JsonNode *o, Plan *p, WdErr *e) {
    uint64_t number = 0, start = 0;
    if (o->type != JSON_OBJECT || !whole(o, "number", &number) || !whole(o, "start", &start) || number > UINT32_MAX || p->n_places == PLACES) return wd_fail(e, "protocol", "The request has no partition, or too many.");
    p->places[p->n_places].number = (uint32_t)number;
    p->places[p->n_places++].start = start;
    return true;
}

/* The ISO files of a stick with several systems. Each path is full, and no path is cut. */
static bool items_json(const JsonNode *l, WdBuf *b, WdErr *e) {
    static const char *const known[] = { "file", "sha256", "persist" };
    if (!l || l->type != JSON_ARRAY || l->count < 1 || l->count > ITEMS) return wd_fail(e, "protocol", "The request has no ISO files, or too many.");
    wd_put(b, "[");
    for (const JsonNode *x = l->child; x; x = x->next) {
        if (x->type != JSON_OBJECT || !only(x, known, 3, e)) return wd_fail(e, "protocol", "The request isn't valid.");
        if (!full_path(json_get_str(x, "file"))) return wd_fail(e, "protocol", "The file needs a full path.");
        wd_put(b, x == l->child ? "{\"file\":" : ",{\"file\":");
        wd_str(b, json_get_str(x, "file"), 32768);
        for (int i = 1; i < 3; i++) {
            const JsonNode *v = json_get(x, known[i]);
            if (!v) continue;
            wd_put(b, ",\"%s\":", known[i]);
            if ((i == 1 ? v->type != JSON_STRING && v->type != JSON_NULL : v->type != JSON_NUMBER) || !copy_json(b, v, 0)) return wd_fail(e, "protocol", "The request isn't valid.");
        }
        wd_put(b, "}");
    }
    wd_put(b, "]");
    return true;
}

/* A change without a source: `edit`, `serial`, `logical`, `clear`, `layout`, `format_fat32`, the erases, the start media and the repairs. 0: another operation. -1: *e. */
static int parse_change(const JsonNode *a, Plan *p, WdBuf *rest, WdErr *e) {
    static const struct { const char *op; bool part; const char *known[12]; int n; } all[] = {
        { "edit", true, { "op", "targets", "edits" }, 3 }, { "serial", true, { "op", "targets", "number", "start", "serial" }, 5 }, { "clear", false, { "op", "targets", "style" }, 3 },
        { "layout", false, { "op", "targets", "style", "parts", "from_table" }, 5 }, { "format_fat32", true, { "op", "targets", "number", "start", "label", "cluster", "full" }, 7 },
        { "erase", false, { "op", "targets", "what", "method", "passes", "verify", "number", "start" }, 8 }, { "purge", false, { "op", "targets", "method", "passes", "number", "start" }, 6 },
        { "media_raw", false, { "op", "targets", "file", "sha256" }, 4 }, { "media_files", false, { "op", "targets", "file", "sha256", "label" }, 5 },
        { "media_windows", false, { "op", "targets", "file", "sha256", "label", "scheme", "unattend" }, 7 }, { "media_linux", false, { "op", "targets", "file", "sha256", "persist", "kind" }, 6 },
        { "media_pi", false, { "op", "targets", "file", "sha256", "host", "user", "password", "ssid", "psk", "country", "ssh" }, 11 },
        { "table_add", false, { "op", "targets", "start", "length", "type", "undo" }, 6 }, { "gpt_repair", false, { "op", "targets", "keep", "undo" }, 4 }, { "mbr_code", false, { "op", "targets", "undo" }, 3 },
        { "boot_repair", true, { "op", "targets", "number", "start", "from", "undo" }, 6 }, { "mft_mirror", true, { "op", "targets", "number", "start", "undo" }, 5 },
        { "fat_repair", true, { "op", "targets", "number", "start", "undo" }, 5 }, { "ext4_super", true, { "op", "targets", "number", "start", "undo" }, 5 },
        { "undo", false, { "op", "targets", "file" }, 3 }, { "logical", true, { "op", "targets", "number", "start", "to" }, 5 },
        { "to_basic", false, { "op", "targets", "style", "undo" }, 4 },
        { "media_multi", false, { "op", "targets", "items" }, 3 }, { "win_usb", false, { "op", "targets", "file", "index" }, 4 },
    };
    const char *op = json_get_str(a, "op");
    const JsonNode *t = json_get(a, "targets");
    const int count = (int)(sizeof all / sizeof *all), fixes = 12, back = 19, basic = 21, multi = 22, usb = 23;      /* from `fixes` to `back`: repairs of a disk */
    int k = 0;
    while (k < count && (!op || strcmp(op, all[k].op))) k++;
    if (k == count) return 0;
    if (!only(a, all[k].known, all[k].n, e)) return -1;
    const char *what = json_get_str(a, "what"), *method = json_get_str(a, "method");
    bool erase = k == 5 || k == 6, key = k == 6 && method && (!strcmp(method, "bitlocker_key") || !strcmp(method, "luks_key"));
    const bool fix = (k >= fixes && k < back) || k == basic;
    p->rest = k == back || k == basic;
    p->dynamic = k == basic;
    bool part = all[k].part || key || (erase && what && !strcmp(what, "partition"));
    if (!t || t->type != JSON_ARRAY || t->count < 1 || t->count > (part || (k >= fixes && k != multi) || (erase && what && strcmp(what, "disk")) ? 1 : TARGETS)) { wd_fail(e, "protocol", "The request has no targets, or too many."); return -1; }
    for (const JsonNode *x = t->child; x; x = x->next) if (!ref_ok(x, &p->target_ref[p->n++], e)) return -1;
    p->image = p->change = true;
    p->one_part = part || (erase && what && !strcmp(what, "gaps")) || fix;      /* the disk keeps its other partitions */
    if (erase && !part && (json_get(a, "number") || json_get(a, "start"))) { wd_fail(e, "protocol", "Only the erase of a partition has a number."); return -1; }
    if (fix && !full_path(json_get_str(a, "undo"))) { wd_fail(e, "protocol", "The file for the old sectors needs a full path."); return -1; }
    if (((k > 6 && k < fixes) || k == back || k == usb) && !full_path(json_get_str(a, "file"))) { wd_fail(e, "protocol", "The file needs a full path."); return -1; }
    if (k == multi && !json_get(a, "items")) { wd_fail(e, "protocol", "The request has no ISO files, or too many."); return -1; }
    p->volume = part && k != 0 && !erase && k < fixes;            /* an erase removes the data of any partition, but not on the disk of Windows */
    if (k == 0) {
        const JsonNode *l = json_get(a, "edits");
        for (const JsonNode *x = l && l->type == JSON_ARRAY ? l->child : NULL; x; x = x->next) if (!place(x, p, e)) return -1;
        if (!p->n_places) { wd_fail(e, "protocol", "The request has no partition."); return -1; }
    } else if (part && !place(a, p, e)) return -1;
    for (int i = 2; i < all[k].n; i++) {
        const JsonNode *x = json_get(a, all[k].known[i]);
        if (!x) continue;
        wd_put(rest, ",\"%s\":", all[k].known[i]);
        if (!strcmp(all[k].known[i], "from_table")) { if (!table_text(json_str(x), rest, e)) return -1; }
        else if (k == multi) { if (!items_json(x, rest, e)) return -1; }
        else if (!strcmp(all[k].known[i], "file") || !strcmp(all[k].known[i], "undo")) wd_str(rest, json_str(x), 32768);
        else if (!strcmp(all[k].known[i], "unattend") && json_str(x)) wd_str(rest, json_str(x), 49152);
        else if (!copy_json(rest, x, 0)) { wd_fail(e, "protocol", "The request isn't valid."); return -1; }
    }
    return 1;
}

/* A number of a start entry. */
static bool entry_number(const JsonNode *x) { return x && x->type == JSON_NUMBER && x->number >= 0 && x->number <= 0xFFFF && x->number == (double)(uint32_t)x->number; }
static bool short_text(const JsonNode *x) { const char *t = x ? json_str(x) : NULL; return t && *t && strlen(t) < 1024; }

/* The one member of `change`, with the values that the writer knows (disk/src/write/start_entries.rs). */
static bool entry_change(const JsonNode *c) {
    static const char *const add[] = { "name", "partition", "file" };
    const JsonNode *x = c && c->type == JSON_OBJECT && c->count == 1 ? c->child : NULL;
    if (!x || !x->key) return false;
    if (!strcmp(x->key, "order")) {
        if (x->type != JSON_ARRAY || x->count > 256) return false;
        for (const JsonNode *n = x->child; n; n = n->next) if (!entry_number(n)) return false;
        return true;
    }
    if (!strcmp(x->key, "next")) return x->type == JSON_NULL || entry_number(x);
    if (!strcmp(x->key, "remove")) return entry_number(x);
    if (!strcmp(x->key, "active") || !strcmp(x->key, "rename")) {
        const JsonNode *n = x->type == JSON_ARRAY && x->count == 2 ? x->child : NULL, *v = n ? n->next : NULL;
        if (!entry_number(n)) return false;
        return x->key[0] == 'a' ? v->type == JSON_TRUE || v->type == JSON_FALSE : short_text(v);
    }
    WdErr why = { 0 };
    if (strcmp(x->key, "add") || !only(x, add, 3, &why)) return false;
    for (int i = 0; i < 3; i++) if (!short_text(json_get(x, add[i]))) return false;
    return true;
}

/* `rescue_menu` (disk/src/write/rescue_menu.rs): the rescue system on this PC. No target disk: the writer finds the partitions. */
static int parse_rescue(const JsonNode *a, Plan *p, WdBuf *rest, WdErr *e) {
    static const char *const known[] = { "op", "action", "source", "once", "undo" };
    const char *action = json_get_str(a, "action"), *source = json_get_str(a, "source"), *undo = json_get_str(a, "undo");
    const JsonNode *once = json_get(a, "once");
    bool add = action && !strcmp(action, "add");
    p->image = p->change = true;
    if (!only(a, known, 5, e)) return -1;
    if (!add && (!action || strcmp(action, "remove") || json_get(a, "source") || once)) { wd_fail(e, "protocol", "The request for the rescue system isn't valid."); return -1; }
    if (!undo || !full_path(undo) || (add && (!source || !full_path(source))) || (once && once->type != JSON_TRUE && once->type != JSON_FALSE)) { wd_fail(e, "protocol", "The request for the rescue system isn't valid."); return -1; }
    wd_put(rest, ",\"action\":\"%s\",\"undo\":", add ? "add" : "remove");
    wd_str(rest, undo, 32768);
    if (add) {
        wd_put(rest, ",\"source\":");
        wd_str(rest, source, 32768);
        wd_put(rest, ",\"once\":%s", once && once->type == JSON_TRUE ? "true" : "false");
    }
    return 1;
}

/* `newpc` (disk/src/write/newpc.rs): files of the Windows on one partition change, and no sector is written. The program refuses the disk of
 * the running system too. 1: good. -1: *e. */
static int parse_newpc(const JsonNode *a, Plan *p, WdBuf *rest, WdErr *e) {
    static const char *const names[] = { "op", "targets", "number", "start", "drivers", "undo", "restore" };
    const char *undo = json_get_str(a, "undo"), *drivers = json_get_str(a, "drivers");
    const JsonNode *t = json_get(a, "targets");
    p->image = p->change = p->one_part = p->start_files = true;      /* files only: no volume is released */
    if (!only(a, names, 7, e)) return -1;
    if (!t || t->type != JSON_ARRAY || t->count != 1) { wd_fail(e, "protocol", "The request has no targets, or too many."); return -1; }
    if (!ref_ok(t->child, &p->target_ref[p->n++], e) || !place(a, p, e)) return -1;
    if (!full_path(undo)) { wd_fail(e, "protocol", "The file for the old values needs a full path."); return -1; }
    if (json_get(a, "drivers") && (!drivers || drivers[0] == 0x5C || !full_path(drivers) || strchr(drivers, '"') || strlen(drivers) >= 1024)) { wd_fail(e, "protocol", "The folder with drivers needs a full path."); return -1; }
    wd_put(rest, ",\"number\":%u,\"start\":%llu,\"undo\":", p->places[0].number, (unsigned long long)p->places[0].start);
    wd_str(rest, undo, 32768);
    if (drivers) { wd_put(rest, ",\"drivers\":"); wd_str(rest, drivers, 4096); }
    const JsonNode *restore = json_get(a, "restore");
    if (restore && restore->type == JSON_TRUE) wd_put(rest, ",\"restore\":true");
    /* the program replays the logs of a registry on a copy in the job folder, where only administrators write */
    char work[4096];
    int len = plat_utf16_to_utf8(wd_job_folder(), -1, work, sizeof work - 1);
    if (len > 0) { work[len] = 0; wd_put(rest, ",\"work\":"); wd_str(rest, work, 4096); }
    return 1;
}

/* `start_entries` and `win_start` (disk/src/write/pc_start.rs): no partition changes, so there is no source. 0: another operation. -1: *e. */
static int parse_start(const JsonNode *a, Plan *p, WdBuf *rest, WdErr *e) {
    static const char *const entries[] = { "op", "change", "restore", "undo" }, *const files[] = { "op", "targets", "number", "start", "windows", "firmware", "undo" };
    const char *op = json_get_str(a, "op"), *undo = json_get_str(a, "undo");
    bool win = op && !strcmp(op, "win_start");
    if (op && !strcmp(op, "rescue_menu")) return parse_rescue(a, p, rest, e);
    if (op && !strcmp(op, "newpc")) return parse_newpc(a, p, rest, e);
    if (!op || (!win && strcmp(op, "start_entries"))) return 0;
    p->image = p->change = true;
    if (!only(a, win ? files : entries, win ? 7 : 4, e)) return -1;
    if (json_get(a, "undo") && !full_path(undo)) { wd_fail(e, "protocol", "The file for the old values needs a full path."); return -1; }
    if (win) {
        const JsonNode *t = json_get(a, "targets");
        const char *folder = json_get_str(a, "windows"), *firmware = json_get_str(a, "firmware");
        p->start_files = p->one_part = true;
        if (!t || t->type != JSON_ARRAY || t->count != 1) { wd_fail(e, "protocol", "The request has no targets, or too many."); return -1; }
        if (!ref_ok(t->child, &p->target_ref[p->n++], e) || !place(a, p, e)) return -1;
        if (!undo) { wd_fail(e, "protocol", "The request has no folder for the old files."); return -1; }
        if (!folder || !folder[0] || folder[1] != ':' || folder[2] != '\\' || !folder[3] || strlen(folder) >= 1024) { wd_fail(e, "protocol", "The Windows folder needs a full path."); return -1; }
        if (!firmware || (strcmp(firmware, "UEFI") && strcmp(firmware, "BIOS") && strcmp(firmware, "ALL"))) { wd_fail(e, "protocol", "The firmware of the request isn't valid."); return -1; }
        wd_put(rest, ",\"number\":%u,\"start\":%llu,\"windows\":", p->places[0].number, (unsigned long long)p->places[0].start);
        wd_str(rest, folder, 1024);
        wd_put(rest, ",\"firmware\":\"%s\",\"undo\":", firmware);
        wd_str(rest, undo, 32768);
        return 1;
    }
    const JsonNode *c = json_get(a, "change");
    const char *restore = json_get_str(a, "restore");
    if ((c != NULL) == (json_get(a, "restore") != NULL) || (c && (!undo || !entry_change(c))) || (!c && !full_path(restore))) { wd_fail(e, "protocol", "The change of the start entries isn't valid."); return -1; }
    if (c) {
        wd_put(rest, ",\"change\":");
        if (!copy_json(rest, c, 0)) { wd_fail(e, "protocol", "The request isn't valid."); return -1; }
    } else {
        wd_put(rest, ",\"restore\":");
        wd_str(rest, restore, 32768);
    }
    if (undo) { wd_put(rest, ",\"undo\":"); wd_str(rest, undo, 32768); }
    return 1;
}

static bool parse(const JsonNode *a, Plan *p, WdBuf *image, WdBuf *volumes, WdBuf *rest, WdErr *e) {
    static const char *const top[] = { "op", "source", "volumes", "targets", "parts", "grow", "options" };
    static const char *const flags[] = { "new_ids", "check", "delta", "skip_bad", "clean" };
    static const char *const opt[] = { "mode", "new_ids", "check", "delta", "skip_bad", "clean", "style", "efi" };
    static const char *const src[] = { "disk", "image", "table" }, *const img[] = { "path", "format", "password" }, *const part[] = { "from", "start", "length" }, *const vol[] = { "number", "path" };
    const char *op = json_get_str(a, "op");
    const JsonNode *s = json_get(a, "source"), *t = json_get(a, "targets"), *v = json_get(a, "volumes"), *q = json_get(a, "parts"), *o = json_get(a, "options"), *i = json_get(s, "image"), *table = json_get(s, "table");
    int k = parse_start(a, p, rest, e);
    if (!k) k = parse_change(a, p, rest, e);
    if (k) return k > 0;
    uint64_t n = 0, m = 0, len = 0;
    if (!only(a, top, 7, e) || !only(s, src, 3, e)) return false;
    while (k < 6 && (!op || strcmp(op, ops[k]))) k++;
    if (k == 6) return wd_fail(e, "protocol", "The operation isn't known.");
    p->image = i || table;
    p->one_part = strstr(op, "_part") != NULL;
    p->compare = !strcmp(op, "compare");
    if ((k == 5) != (table != NULL) || ((k == 2 || k == 3) != (i != NULL) && k != 4)) return wd_fail(e, "protocol", "The source doesn't agree with the operation.");
    if (table) {
        wd_put(image, "\"table\":");
        if (s->count != 1 || !json_str(table)) return wd_fail(e, "protocol", "The saved table needs a full path.");
        if (!table_text(json_str(table), image, e)) return false;
    } else if (p->image) {
        if (s->count != 1 || !only(i, img, 3, e)) return wd_fail(e, "protocol", "The image of the request isn't valid.");
        const char *f = json_get_str(i, "path");
        if (!full_path(f)) return wd_fail(e, "protocol", "The image needs a full path.");
        wd_put(image, "\"image\":{");
        for (int c = 0; c < 3; c++) if (json_get_str(i, img[c])) { wd_put(image, "%s\"%s\":", c ? "," : "", img[c]); wd_str(image, json_get_str(i, img[c]), 32768); }
        wd_put(image, "}");
    } else if (!ref_ok(json_get(s, "disk"), &p->source_ref, e)) return false;
    if (!t || t->type != JSON_ARRAY || t->count < 1 || t->count > TARGETS) return wd_fail(e, "protocol", "The request has no targets, or too many.");
    for (const JsonNode *x = t->child; x; x = x->next) if (!ref_ok(x, &p->target_ref[p->n++], e)) return false;
    if (v && (p->image || v->type != JSON_ARRAY || v->count > 64)) return wd_fail(e, "protocol", "The snapshots of the request aren't valid.");
    for (const JsonNode *x = v ? v->child : NULL; x; x = x->next) {
        if (!only(x, vol, 2, e) || !whole(x, "number", &n) || n < 1 || n > PARTS || !wd_shadow_path(json_get_str(x, "path"))) return wd_fail(e, "protocol", "A snapshot of the request isn't valid.");
        wd_put(volumes, "%s{\"number\":%llu,\"path\":", volumes->n ? "," : "", (unsigned long long)n);
        wd_str(volumes, json_get_str(x, "path"), 200);
        wd_put(volumes, "}");
    }
    if (q) {
        if (q->type != JSON_ARRAY || q->count < 1 || q->count > PARTS) return wd_fail(e, "protocol", "The partitions of the request aren't valid.");
        wd_put(rest, ",\"parts\":[");
        for (const JsonNode *x = q->child; x; x = x->next) {
            if (!only(x, part, 3, e) || !whole(x, "from", &n) || !whole(x, "start", &m) || !whole(x, "length", &len)) return wd_fail(e, "protocol", "A partition of the request isn't valid.");
            wd_put(rest, "%s{\"from\":%llu,\"start\":%llu,\"length\":%llu}", x == q->child ? "" : ",", (unsigned long long)n, (unsigned long long)m, (unsigned long long)len);
        }
        wd_put(rest, "]");
    }
    if (json_get(a, "grow")) { if (!whole(a, "grow", &n)) return wd_fail(e, "protocol", "The partition that grows isn't valid."); wd_put(rest, ",\"grow\":%llu", (unsigned long long)n); }
    if (!only(o, opt, 8, e)) return false;
    const char *mode = json_get_str(o, "mode");
    if (!mode || (strcmp(mode, "used") && strcmp(mode, "all"))) return wd_fail(e, "protocol", "The mode of the request isn't valid.");
    wd_put(rest, ",\"options\":{\"mode\":\"%s\"", mode);
    for (int c = 0; c < 5; c++) {
        const JsonNode *x = json_get(o, flags[c]);
        if (x && x->type != JSON_TRUE && x->type != JSON_FALSE) return wd_fail(e, "protocol", "An option of the request isn't valid.");
        if (x) wd_put(rest, ",\"%s\":%s", flags[c], x->type == JSON_TRUE ? "true" : "false");
    }
    const JsonNode *style = json_get(o, "style"), *efi = json_get(o, "efi");           /* an MBR disk becomes a GPT disk */
    if (style && (!json_str(style) || strcmp(json_str(style), "gpt"))) return wd_fail(e, "protocol", "The kind of the new table isn't valid.");
    if (efi && (!style || !whole(o, "efi", &n))) return wd_fail(e, "protocol", "The size of the EFI partition isn't valid.");
    if (style) wd_put(rest, ",\"style\":\"gpt\"");
    if (efi) wd_put(rest, ",\"efi\":%llu", (unsigned long long)n);
    wd_put(rest, "}");
    return true;
}

static void plan_free(Plan *p) {
    if (!p) return;
    if (p->body) { SecureZeroMemory(p->body, strlen(p->body)); free(p->body); }      /* it can have the password of an image */
    free(p);
}

/* A program that only watches a volume (a search program) loses it. A program with open files stops the job before the first write. */
typedef struct Free { int disk; bool snapshots; WdErr e; } Free;
static void release_one(void *user, const wchar_t *name) {
    Free *f = user;
    if (f->e.code) return;
    wchar_t fs[32] = L"";
    if (f->snapshots && (!GetVolumeInformationW(name, NULL, 0, NULL, NULL, NULL, fs, 32) || !wcscmp(fs, L"NTFS") || !wcscmp(fs, L"ReFS"))) return;      /* its snapshot must stay */
    wchar_t v[80];
    wcsncpy(v, name, 79);
    v[79] = 0;
    size_t n = wcslen(v);
    if (n && v[n - 1] == L'\\') v[n - 1] = 0;
    HANDLE h = CreateFileW(v, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    DWORD got = 0;
    bool locked = h != INVALID_HANDLE_VALUE && DeviceIoControl(h, FSCTL_LOCK_VOLUME, NULL, 0, NULL, 0, &got, NULL);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);          /* the program takes the lock again */
    if (!locked) { WdErr e = { 0 }; if (!wd_release_volume(wd_volume_number(name), f->disk, &e)) f->e = e; }
}

static void release_source_one(void *user, const wchar_t *name) {
    release_one(user, name);
    ((Free *)user)->e = (WdErr) { 0 };                       /* the other volumes can still be free */
}
/* The source of a copy is locked too. The writer tells about a volume that stays in use, and a snapshot needs no lock. */
static void release_source(const Plan *p) {
    if (wd_fixture() || p->image || p->change || p->source_system) return;
    const WdId *d = &p->source.id;
    if (wd_reader_uses(d->number)) return;
    Free f = { d->number, p->snapshots, { 0 } };
    wd_each_volume(f.disk, release_source_one, &f);
}

/* ---- plan --------------------------------------------------------------------------------------------------------------------- */

static bool make_plan(const Job *j, WdBuf *out, WdErr *e) {
    Plan *p = calloc(1, sizeof *p);
    WdBuf image = { 0 }, volumes = { 0 }, rest = { 0 }, body = { 0 }, line = { 0 };
    Last l = { 0 };
    JsonNode *all_of = json_parse(j->line, strlen(j->line)), *o = NULL;
    const JsonNode *a = json_get(all_of, "args");
    bool ok = p && parse(a, p, &image, &volumes, &rest, e) && examine(p, e);
    if (!p) wd_fail(e, "engine", "Not enough memory.");
    if (ok && !p->image) ok = identify(&p->source, e);
    for (int i = 0; ok && i < p->n; i++) ok = identify(&p->target[i], e);
    if (ok) {
        wd_put(&body, p->change ? "\"op\":\"%s\"" : "\"op\":\"%s\",\"source\":{", json_get_str(a, "op"));
        if (p->change) ;
        else if (p->image) wd_put(&body, "%s", image.s);
        else { expect(&body, &p->source); numbers(&body, &p->source.id); }
        if (volumes.n) wd_put(&body, ",\"volumes\":[%s]", volumes.s);
        if (p->n) {                                             /* `start_entries` has no disk */
            wd_put(&body, p->change ? ",\"targets\":[" : "},\"targets\":[");
            for (int i = 0; i < p->n; i++) { wd_put(&body, "%s{", i ? "," : ""); expect(&body, &p->target[i]); wd_put(&body, "}"); }
            wd_put(&body, "]");
        }
        wd_put(&body, "%s", rest.s ? rest.s : "");
        wd_put(&line, "{\"v\":1,\"do\":\"plan\",%s}\n", body.s ? body.s : "");
        if (image.bad || volumes.bad || rest.bad || body.bad || line.bad) ok = wd_fail(e, "engine", "Not enough memory.");
    }
    if (ok) {
        p->snapshots = volumes.n != 0;
        release_source(p);
        ok = run_last(line.s, &l, e);
    }
    if (ok) {
        o = json_parse(l.line, strlen(l.line));
        const char *h = json_get_str(o, "plan");
        const JsonNode *can = json_get(o, "can_apply"), *checks = json_get(o, "checks");
        if (!o || !h || strlen(h) != 64 || strspn(h, "0123456789abcdef") != 64 || !checks || checks->type != JSON_ARRAY) ok = wd_fail(e, "engine", "The disk writer gave a plan that isn't complete.");
        else {
            int percent = 0;
            bool low = wd_battery_low(&percent);
            p->can_apply = can && can->type == JSON_TRUE && !low;
            for (const JsonNode *x = checks->child; x; x = x->next) if (json_get_str(x, "status") && !strcmp(json_get_str(x, "status"), "fail")) p->can_apply = false;
            strcpy(p->hash, h);
            p->body = body.s;
            body.s = NULL;
            p->number = ++W.plans;
            wd_put(out, "{\"event\":\"done\",\"id\":%d,\"write\":%d,\"can_apply\":%s,\"battery\":%d,\"plan\":%s}", j->id, p->number, p->can_apply ? "true" : "false", low ? percent : -1, l.line);
            if (!wd_buf_ok(out)) ok = wd_fail(e, "engine", "The plan is too long.");
        }
    }
    json_free(o);
    json_free(all_of);
    free(l.line);
    WdBuf *all[] = { &image, &rest, &body, &line, &volumes };
    for (int i = 0; i < 5; i++) { if (all[i]->s) SecureZeroMemory(all[i]->s, all[i]->n); wd_buf_free(all[i]); }
    if (ok) W.plan = p; else plan_free(p);
    return ok;
}

/* ---- apply -------------------------------------------------------------------------------------------------------------------- */

typedef struct Relay { int id; Last last; bool stopped; } Relay;

static bool relay(void *user, char *line, const JsonNode *o) {
    Relay *r = user;
    const char *ev = json_get_str(o, "event");
    WdBuf b = { 0 };
    if (!strcmp(ev, "stopped")) r->stopped = true;
    else if (!strcmp(ev, "progress") && line[0] == '{') wd_put(&b, "{\"id\":%d,%s", r->id, line + 1);
    else if (!strcmp(ev, "warning")) {
        const char *m = json_get_str(o, "message");
        wd_put(&b, "{\"event\":\"row\",\"id\":%d,\"warning\":", r->id);
        wd_str(&b, m ? m : "", 600);
        wd_put(&b, "}");
    } else return keep_last(&r->last, line, o);
    if (b.s) W.emit(&b);
    return true;
}

/* An NTFS that came to a larger partition gets all of it. The copy is complete without this, so a failure is only a warning. */
static void grow_all(const Plan *p, const Relay *r) {
    JsonNode *o = r->last.line ? json_parse(r->last.line, strlen(r->last.line)) : NULL;
    const JsonNode *t = json_get(o, "targets");
    int i = 0;
    for (t = t ? t->child : NULL; t && i < p->n; t = t->next, i++) {
        const JsonNode *q = json_get(t, "parts");
        for (q = q ? q->child : NULL; q; q = q->next) {
            const char *fs = json_get_str(q, "fs");
            uint64_t start = 0, length = 0, size = 0;
            WdErr e = { 0 };
            if (!fs || _stricmp(fs, "ntfs") || !whole(q, "start", &start) || !whole(q, "length", &length) || !whole(q, "fs_size", &size)) continue;
            if (!start || size + 1048576 > length || wd_grow_ntfs(p->target[i].id.number, start, length, p->target[i].id.sector, &e)) continue;
            WdBuf b = { 0 };
            char m[600];
            snprintf(m, sizeof m, "The copy is complete, but a partition doesn't use all of its space yet. Use Resize to give it the space. %s", e.text);
            wd_put(&b, "{\"event\":\"row\",\"id\":%d,\"warning\":", r->id);
            wd_str(&b, m, 600);
            wd_put(&b, "}");
            W.emit(&b);
        }
    }
    json_free(o);
}

static bool run_apply(const Job *j, WdBuf *out, WdErr *e) {
    Plan *p = W.plan;
    if (!p || !p->number || p->number != j->plan) return wd_fail(e, "protocol", "The plan isn't the newest plan, or it was used.");
    p->number = 0;                                          /* one time, also when it fails */
    if (!p->can_apply) return wd_fail(e, "check", "The plan has a failed check.");
    Plan *now = malloc(sizeof *now);
    WdDisk *held[TARGETS + 1] = { 0 };
    WdBuf line = { 0 };
    Relay r = { .id = j->id };
    HANDLE lock = now ? wd_job_lock(e) : INVALID_HANDLE_VALUE;
    bool ok = lock != INVALID_HANDLE_VALUE;
    int percent = 0;
    if (ok && wd_battery_low(&percent)) ok = wd_fail(e, "check", "The battery has %d%%. Connect the power supply.", percent);
    if (ok) {
        *now = *p;
        now->body = NULL;
        ok = examine(now, e);
        const char *diff = ok && !p->image ? wd_id_diff(&p->source.id, &now->source.id) : NULL;
        for (int i = 0; ok && !diff && i < p->n; i++) diff = wd_id_diff(&p->target[i].id, &now->target[i].id);
        if (diff) ok = wd_fail(e, "identity", "The disk changed after the plan: the %s is different. Nothing was written.", diff);
    }
    if (ok && !p->image && wd_reader_uses(p->source.id.number)) ok = wd_fail(e, "busy", "A read of this disk is in work.");
    for (int i = 0; ok && i < p->n; i++) {
        if (wd_reader_uses(p->target[i].id.number)) ok = wd_fail(e, "busy", "A read of this disk is in work.");
        else if (!wd_fixture() && !p->one_part && !p->compare) {
            wd_wake_volumes(p->target[i].id.number);         /* a disk without a table can have an offline volume that stops each write */
            Free f = { p->target[i].id.number, false, { 0 } };
            wd_each_volume(f.disk, release_one, &f);
            if (f.e.code) { *e = f.e; ok = false; }
        }
    }
    if (ok) release_source(now);
    /* open until the end of the program: the number of each disk stays with it */
    for (int i = 0; ok && i < p->n; i++) { held[i] = wd_open(p->target[i].id.number, false, e); ok = held[i] != NULL; }
    if (ok && !p->image) { held[TARGETS] = wd_open(p->source.id.number, false, e); ok = held[TARGETS] != NULL; }
    if (ok) {
        wd_put(&line, "{\"v\":1,\"do\":\"apply\",\"plan\":\"%s\",%s}\n", p->hash, p->body);
        if (line.bad) ok = wd_fail(e, "engine", "Not enough memory.");
    }
    if (ok) {
        uint32_t code = 1;
        uint64_t t0 = plat_ticks_ms();
        SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);
        ok = run(line.s, true, lock, relay, &r, &code, e);
        SetThreadExecutionState(ES_CONTINUOUS);
        for (int i = 0; ok && i < p->n; i++) wd_wake_volumes(p->target[i].id.number);
        if (ok && r.last.good && !code && !r.last.error.code && !p->change) grow_all(p, &r);
        if (ok && r.last.error.code) { *e = r.last.error; ok = false; }
        else if (ok && r.stopped) wd_put(out, "{\"id\":%d,\"event\":\"stopped\"}", j->id);
        else if (ok && r.last.good && !code) wd_put(out, "{\"event\":\"done\",\"id\":%d,\"seconds\":%llu,\"result\":%s}", j->id, (unsigned long long)((plat_ticks_ms() - t0) / 1000), r.last.line);
        else if (ok) ok = wd_fail(e, "engine", "The disk writer ended with the code %u before the end of the job.", code);
    }
    for (int i = 0; i <= TARGETS; i++) wd_close(held[i]);
    if (line.s) SecureZeroMemory(line.s, line.n);
    wd_buf_free(&line);
    free(r.last.line);
    free(now);
    if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
    return ok;
}

/* ---- the requests ---------------------------------------------------------------------------------------------------------------- */

static unsigned work(void *arg) {
    Job *j = arg;
    WdErr e = { 0 };
    WdBuf b = { 0 };
    bool com = plat_thread_os_begin(PLAT_APARTMENT_MULTI);
    if (!j->apply) { plan_free(W.plan); W.plan = NULL; }         /* also when this plan fails, the one before is not the newest */
    bool ok = j->apply ? run_apply(j, &b, &e) : make_plan(j, &b, &e);
    plat_lock(&W.lock);
    bool stop = W.stop;
    plat_unlock(&W.lock);
    if (!ok) {
        wd_buf_free(&b);
        memset(&b, 0, sizeof b);
        if (stop && !j->apply) wd_put(&b, "{\"id\":%d,\"event\":\"stopped\"}", j->id);
        else wd_error_line(&b, j->id, &e);
    }
    if (com) plat_thread_os_end();
    int id = j->id;
    if (j->line) { SecureZeroMemory(j->line, strlen(j->line)); free(j->line); }
    free(j);
    plat_lock(&W.lock);
    W.id = 0;
    W.writes = false;
    plat_unlock(&W.lock);
    if (W.forget(id)) W.emit(&b); else wd_buf_free(&b);
    return 0;
}

void wd_writer_init(const uint8_t hash[32], void (*emit)(WdBuf *), bool (*forget)(int)) {
    memset(&W, 0, sizeof W);
    plat_lock_init(&W.lock);
    memcpy(W.hash, hash, sizeof W.hash);
    W.emit = emit;
    W.forget = forget;
}

bool wd_writer_start(int id, bool apply, const char *line, WdErr *e) {
    plat_lock(&W.lock);
    bool busy = W.id != 0;
    plat_unlock(&W.lock);
    if (busy) return wd_fail(e, "busy", "Another clone or restore is in work.");
    if (W.thread) { plat_thread_join(W.thread, PLAT_FOREVER); plat_thread_free(W.thread); W.thread = NULL; }      /* it is at its end */
    double plan = 0;
    if (apply) {
        JsonNode *o = json_parse(line, strlen(line));
        plan = json_get_num(json_get(o, "args"), "write", 0);
        json_free(o);
    }
    size_t n = strlen(line) + 1;
    if (apply && !(plan >= 1 && plan < 1e9)) return wd_fail(e, "protocol", "The request has no plan.");
    Job *j = calloc(1, sizeof *j);
    if (j && !apply && (j->line = malloc(n)) != NULL) memcpy(j->line, line, n);
    if (!j || (!apply && !j->line)) { free(j); return wd_fail(e, "engine", "Not enough memory."); }
    j->id = id;
    j->apply = apply;
    j->plan = (int)plan;
    plat_lock(&W.lock);
    W.id = id;
    W.stop = false;
    W.writes = apply;
    plat_unlock(&W.lock);
    W.thread = plat_thread_start(work, j);
    if (W.thread) return true;
    W.id = 0;
    free(j->line);
    free(j);
    return wd_fail(e, "engine", "The work didn't start.");
}

bool wd_writer_stop(int id) {
    plat_lock(&W.lock);
    bool mine = W.id && (id == W.id || id < 0);
    if (mine) {
        W.stop = true;
        if (W.in) { plat_file_close(W.in); W.in = NULL; }
        if (W.dry) plat_proc_kill(W.dry, 1);             /* a plan writes nothing */
    }
    plat_unlock(&W.lock);
    return mine;
}
bool wd_writer_say(int id, const char *word) {
    plat_lock(&W.lock);
    bool mine = W.id && id == W.id;
    if (mine && W.in && W.writes && (!strcmp(word, "pause") || !strcmp(word, "resume"))) {
        char line[40];
        uint32_t done = 0;
        int n = snprintf(line, sizeof line, "%s\n", word);
        plat_file_write(W.in, line, (uint32_t)n, &done);
    }
    plat_unlock(&W.lock);
    return mine;
}
/* A clone writes, or is right before its first write: no read of a disk starts. */
bool wd_writer_writes(void) {
    plat_lock(&W.lock);
    bool yes = W.id && W.writes;
    plat_unlock(&W.lock);
    return yes;
}
void wd_writer_end(void) {
    wd_writer_stop(-1);
    if (W.thread) { plat_thread_join(W.thread, PLAT_FOREVER); plat_thread_free(W.thread); W.thread = NULL; }
    plan_free(W.plan);
    W.plan = NULL;
}
