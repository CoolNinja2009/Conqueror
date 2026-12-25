/* disks_reader.c: the reads of an elevated session (docs/notes/disks-read-protocol.md). ConquerorAdmin.exe only.
 *
 * It starts ConquerorDisk.exe one time, after a comparison of its SHA-256, and moves the lines between Conqueror and that program.
 * ConquerorDisk examines each request itself: it knows only operations that read. This file knows which reads are in work, so that a
 * change of a disk does not start during a read of it, and a read does not start during a change.
 * `write_plan` and `write_apply` go to disks_writer.c.
 * Three operations work here: `users` needs the code of disks_users.c, `shadow` the one of disks_shadow.c, and `vdisk_attach` the one of vdisk.c. */
#include "win.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../plat_file.h"
#include "../plat_launch.h"
#include "../plat_proc.h"
#include "../plat_safety.h"
#include "../plat_sync.h"
#include "../plat_vdisk.h"
#include "disks_engine.h"
#include "disks_wmi.h"

enum { MOST = 16, OUT_CAP = WD_LINE_CAP + 1 };

static struct {
    PlatLock lock;
    PlatLock in_lock;             /* one write at a time */
    void (*emit)(WdBuf *);
    uint8_t hash[32];
    PlatProc *proc;
    PlatFile *in, *out;
    HANDLE proved;
    PlatThread *thread;
    struct { int id, disk; } read[MOST];
    int n;
} R;

static bool forget(int id);

/* dir: the folder of the helper, "" when it has none. */
void wd_reader_init(const uint8_t hash[32], const uint8_t disk_writer[32], const wchar_t *dir, void (*emit)(WdBuf *)) {
    memset(&R, 0, sizeof R);
    plat_lock_init(&R.lock);
    plat_lock_init(&R.in_lock);
    memcpy(R.hash, hash, sizeof R.hash);
    R.emit = emit;
    wd_shadow_init(dir, emit, forget);
    wd_writer_init(disk_writer, emit, forget);
    wd_care_init(emit, forget);
    wd_wmi_init(emit, forget);
}

static void answer(int id, const WdErr *e) {
    WdBuf b = { 0 };
    wd_error_line(&b, id, e);
    R.emit(&b);
}

static bool forget(int id) {
    bool was = false;
    plat_lock(&R.lock);
    for (int i = 0; i < R.n && !was; i++) if (R.read[i].id == id) { R.read[i] = R.read[--R.n]; was = true; }
    plat_unlock(&R.lock);
    return was;
}

bool wd_reader_uses(int disk) {
    plat_lock(&R.lock);
    bool yes = false;
    for (int i = 0; i < R.n; i++) yes = yes || R.read[i].disk == disk;
    plat_unlock(&R.lock);
    return yes;
}

/* ---- the program ----------------------------------------------------------------------------------------------------- */

/* One line of ConquerorDisk. Only events of reads that are in work go to Conqueror. */
static void on_line(char *line, size_t n) {
    JsonNode *o = json_parse(line, n);
    const char *e = json_get_str(o, "event");
    int id = (int)json_get_num(o, "id", 0);
    bool last = e && (!strcmp(e, "done") || !strcmp(e, "stopped") || !strcmp(e, "error")), known = false;
    if (e && last) known = forget(id);
    else if (e) {
        plat_lock(&R.lock);
        for (int i = 0; i < R.n; i++) known = known || R.read[i].id == id;
        plat_unlock(&R.lock);
    }
    json_free(o);
    if (!known) return;
    WdBuf b = { 0 };
    wd_put(&b, "%s", line);
    if (last && !wd_buf_ok(&b)) {                     /* without an answer, the read would never end */
        WdErr long_line = { "engine", "The answer is too long." };
        answer(id, &long_line);
        wd_buf_free(&b);
        return;
    }
    R.emit(&b);
}

static unsigned lines(void *arg) {
    PlatFile *f = arg;
    char *b = malloc(OUT_CAP);
    size_t n = 0;
    while (b) {
        uint32_t got = 0;
        if (n == OUT_CAP - 1) break;                  /* no line is that long: the program is not in order */
        if (!plat_file_read(f, b + n, (uint32_t)(OUT_CAP - 1 - n), &got) || !got) break;
        n += got;
        char *from = b, *end;
        while ((end = memchr(from, '\n', n - (size_t)(from - b))) != NULL) {
            *end = 0;
            on_line(from, (size_t)(end - from));
            from = end + 1;
        }
        n -= (size_t)(from - b);
        memmove(b, from, n);
    }
    free(b);
    /* the program ended: its reads have no answer */
    for (;;) {
        plat_lock(&R.lock);
        int id = 0;
        for (int i = 0; i < R.n && !id; i++) if (R.read[i].disk >= 0) id = R.read[i].id;
        plat_unlock(&R.lock);
        if (!id || !forget(id)) break;
        WdErr e = { "engine", "The disk reader ended." };
        answer(id, &e);
    }
    return 0;
}

static void drop(void) {
    if (R.in) plat_file_close(R.in);                  /* the end of its input stops the reads and ends the program */
    R.in = NULL;
    if (R.thread) { plat_thread_join(R.thread, PLAT_FOREVER); plat_thread_free(R.thread); }
    R.thread = NULL;
    if (R.out) plat_file_close(R.out);
    if (R.proc) plat_proc_free(R.proc);
    if (R.proved) CloseHandle(R.proved);
    R.out = NULL;
    R.proc = NULL;
    R.proved = NULL;
}

/* Only the thread of the requests comes here. */
static bool start(WdErr *e) {
    if (R.proc && !plat_proc_exit_code(R.proc, NULL)) return true;
    drop();
    static const uint8_t none[32] = { 0 };
    wchar_t exe[1100], path[1200], cmd[1300], dir[MAX_PATH];
    DWORD k = GetModuleFileNameW(NULL, exe, 1024);
    wchar_t *slash = k && k < 1000 ? wcsrchr(exe, L'\\') : NULL;
    if (!slash || !memcmp(R.hash, none, 32)) return wd_fail(e, "unsupported", "ConquerorDisk.exe isn't a part of this build.");
    wcscpy(slash + 1, L"ConquerorDisk.exe");
    R.proved = wd_engine_open(exe, R.hash, path, 1200, e);
    if (!R.proved) return false;
    bool images = false;
#ifdef CONQUEROR_DEV_TOOLS
    images = !plat_is_elevated();                     /* tests: a file in the place of a disk */
#endif
    swprintf(cmd, 1300, L"\"%ls\" serve%ls", path, images ? L" --images" : L"");
    PlatFile *out_w = NULL, *in_r = NULL;
    PlatFile *nul = plat_file_open(L"NUL", PLAT_OPEN_WRITE | PLAT_SHARE_READ | PLAT_SHARE_WRITE | PLAT_OPEN_INHERIT);
    wchar_t *env = wd_engine_env();
    if (nul && env && GetSystemDirectoryW(dir, MAX_PATH) && plat_pipe(&R.out, &out_w, 1 << 16, false, true) && plat_pipe(&in_r, &R.in, 1 << 16, true, false)) {
        PlatProcSpec spec = { .exe = path, .cmdline = cmd, .cwd = dir, .env = env, .std_in = in_r, .std_out = out_w, .std_err = nul,
                              .flags = PLAT_PROC_NO_WINDOW | PLAT_PROC_INHERIT | PLAT_PROC_UNICODE_ENV | PLAT_PROC_KILL_ON_CLOSE };
        bool create_failed = false;
        R.proc = plat_launch_helper(&spec, &create_failed);
    }
    DWORD err = GetLastError();
    if (out_w) plat_file_close(out_w);
    if (in_r) plat_file_close(in_r);
    if (nul) plat_file_close(nul);
    free(env);
    if (R.proc) R.thread = plat_thread_start(lines, R.out);
    if (R.thread) return true;
    drop();
    return wd_fail(e, "engine", "The disk reader didn't start (Win32 error %lu).", err);
}

static bool send(const char *line) {
    size_t n = strlen(line), at = 0;
    char *b = malloc(n + 1);
    if (!b) return false;
    memcpy(b, line, n);
    b[n++] = '\n';
    plat_lock(&R.in_lock);
    while (at < n && R.in) {
        uint32_t done = 0;
        if (!plat_file_write(R.in, b + at, (uint32_t)(n - at), &done) || !done) break;
        at += done;
    }
    plat_unlock(&R.in_lock);
    free(b);
    return at == n;
}

/* ---- users: the programs that use a disk --------------------------------------------------------------------------------- */

/* ---- vdisk_attach: a VHD needs an administrator ---------------------------------------------------------------------------- */

typedef struct Vdisk { int id; bool attach; wchar_t path[1]; } Vdisk;

static unsigned vdisk_thread(void *arg) {
    Vdisk *v = arg;
    char mount[300] = "";
    uint32_t err = 0;
    PlatVdiskEnd r = v->attach ? plat_vdisk_attach(v->path, mount, sizeof mount, &err) : plat_vdisk_detach(v->path, &err);
    WdErr e = { 0 };
    if (r) wd_fail(&e, plat_vdisk_code(r), "Win32 error %lu.", (unsigned long)err);
    WdBuf b = { 0 };
    if (r) wd_error_line(&b, v->id, &e);
    else { wd_put(&b, "{\"event\":\"done\",\"id\":%d,\"mount\":", v->id); wd_str(&b, mount, sizeof mount); wd_put(&b, "}"); }
    if (forget(v->id)) R.emit(&b); else wd_buf_free(&b);
    free(v);
    return 0;
}
static bool vdisk_start(int id, const JsonNode *a, WdErr *e) {
    const char *p = json_get_str(a, "path");
    const JsonNode *on = json_get(a, "attach");
    size_t n = p ? strlen(p) : 0;
    Vdisk *v = n && n < 4000 && on && (on->type == JSON_TRUE || on->type == JSON_FALSE) ? calloc(1, sizeof *v + n * sizeof(wchar_t)) : NULL;
    if (!v || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, p, -1, v->path, (int)n + 1)) { free(v); return wd_fail(e, "protocol", "The request has no file."); }
    v->id = id;
    v->attach = on->type == JSON_TRUE;
    PlatThread *t = plat_thread_start(vdisk_thread, v);
    if (t) { plat_thread_free(t); return true; }
    free(v);
    return wd_fail(e, "engine", "No thread.");
}

typedef struct Users { int id, disk, count; WdDiskRef ref; } Users;

static void users_of(void *user, const wchar_t *name) {
    Users *u = user;
    int k = wd_volume_number(name);
    wchar_t dev[64], paths[300] = L"";
    char mount[300] = "";
    DWORD got = 0;
    if (!k) return;
    swprintf(dev, 64, L"\\Device\\HarddiskVolume%d", k);
    if (GetVolumePathNamesForVolumeNameW(name, paths, 300, &got) && paths[0]) WideCharToMultiByte(CP_UTF8, 0, paths, -1, mount, sizeof mount, NULL, NULL);
    WdUsers *w = malloc(sizeof *w);
    if (w && wd_volume_programs(dev, w)) {
        for (int i = 0; i < w->n; i++) {
            const WdProgram *p = &w->program[i];
            WdBuf b = { 0 };
            wd_put(&b, "{\"event\":\"row\",\"id\":%d,\"name\":", u->id);
            wd_str(&b, p->name[0] ? p->name : "System", 128);
            wd_put(&b, ",\"pid\":%lu,\"files\":%d,\"watchers\":%d,\"mount\":", (unsigned long)p->pid, p->files, p->watchers);
            wd_str(&b, mount, 260);
            wd_put(&b, "}");
            R.emit(&b);
            u->count++;
        }
    }
    free(w);
}

static unsigned users_thread(void *arg) {
    Users *u = arg;
    uint32_t err = 0;
    WdErr e = { 0 };
    bool com = plat_thread_os_begin(PLAT_APARTMENT_MULTI);
    DiskList *l = wd_list(&err);
    const DiskInfo *d = NULL;
    for (int i = 0; l && i < l->count && !d; i++) if (l->disks[i].number == u->ref.number) d = &l->disks[i];
    bool same = d && d->size == u->ref.size && !strcmp(d->serial, u->ref.serial) && !strcmp(d->model, u->ref.model);
    if (l) plat_disks_free(l);
    if (same) wd_each_volume(u->ref.number, users_of, u);
    else wd_fail(&e, "identity", "Disk %d isn't the disk of the request.", u->ref.number);
    if (com) plat_thread_os_end();
    forget(u->id);
    if (e.code) answer(u->id, &e);
    else {
        WdBuf b = { 0 };
        wd_put(&b, "{\"event\":\"done\",\"id\":%d,\"count\":%d}", u->id, u->count);
        R.emit(&b);
    }
    free(u);
    return 0;
}

/* ---- the requests ---------------------------------------------------------------------------------------------------------- */

void wd_reader_request(const JsonNode *o, const char *line, int busy_disk) {
    WdErr e = { 0 };
    double number = json_get_num(o, "id", 0);
    int id = number >= 1 && number <= 0x7FFFFFFF ? (int)number : 0;
    const char *req = json_get_str(o, "req"), *op = json_get_str(o, "op");
    const JsonNode *disk = json_get(o, "disk");
    if (!id) { wd_fail(&e, "protocol", "The request has no number."); answer(0, &e); return; }
    if (!strcmp(req, "read_stop")) {
        plat_lock(&R.lock);
        bool known = false;
        for (int i = 0; i < R.n; i++) known = known || R.read[i].id == id;
        plat_unlock(&R.lock);
        if (known && !wd_shadow_stop(id) && !wd_writer_stop(id) && !wd_care_stop(id) && !wd_wmi_stop(id) && R.in) send(line);
        return;
    }
    if (!strcmp(req, "read_say")) {               /* to a job of the writer, or to a rescue of ConquerorDisk */
        const char *w = json_get_str(o, "word");
        if (!w || wd_writer_say(id, w) || (strcmp(w, "pause") && strcmp(w, "resume") && strcmp(w, "limit"))) return;
        plat_lock(&R.lock);
        bool known = false;
        for (int i = 0; i < R.n; i++) known = known || (R.read[i].id == id && R.read[i].disk != -2000);
        plat_unlock(&R.lock);
        double v = json_get_num(o, "value", 0);
        char say[120];                            /* only what Conqueror understands goes on */
        snprintf(say, sizeof say, "{\"v\":1,\"id\":%d,\"req\":\"read_say\",\"word\":\"%s\",\"value\":%.0f}", id, w, v > 0 && v < 1e12 ? v : 0);
        if (known && R.in) send(say);
        return;
    }
    double dn = json_get_num(disk, "number", -1);
    int on = dn >= 0 && dn <= 1000 ? (int)dn : -1;
    bool users = op && !strcmp(op, "users"), shadow = op && !strcmp(op, "shadow"), vdisk = op && !strcmp(op, "vdisk_attach");
    bool plan = op && !strcmp(op, "write_plan"), apply = op && !strcmp(op, "write_apply"), care = op && !strcmp(op, "care"), wmi = wd_wmi_is(op);
    if (disks_look_only() && !disks_look_op(op)) wd_fail(&e, "unsupported", DISKS_LOOK_TEXT);
    else if (busy_disk == -2 || (busy_disk >= 0 && busy_disk == on)) wd_fail(&e, "busy", "A disk job is in work.");
    else {
        plat_lock(&R.lock);
        for (int i = 0; i < R.n; i++) if (R.read[i].id == id) wd_fail(&e, "protocol", "A read with this number is in work.");
        if (!e.code && R.n == MOST) wd_fail(&e, "busy", "Too many reads are in work.");
        if (!e.code) {
            R.read[R.n].id = id;
            R.read[R.n++].disk = shadow || vdisk || plan || apply || care || wmi ? -2000 : users ? -1 - on : on < 0 ? 1000000 : on;       /* `users` opens no disk, and it isn't in the program */
        }
        plat_unlock(&R.lock);
    }
    if (e.code) { answer(id, &e); return; }
    if (shadow) wd_shadow_start(id, json_get(o, "args"), &e);
    else if (plan || apply) wd_writer_start(id, apply, line, &e);
    else if (care) wd_care_start(id, o, &e);
    else if (wmi) wd_wmi_start(id, op, json_get(o, "args"), &e);
    else if (vdisk) vdisk_start(id, json_get(o, "args"), &e);
    else if (users) {
        Users *u = calloc(1, sizeof *u);
        const char *serial = json_get_str(disk, "serial"), *model = json_get_str(disk, "model");
        if (u && on >= 0) {
            u->id = id;
            u->ref.number = on;
            u->ref.size = (uint64_t)json_get_num(disk, "size", 0);
            snprintf(u->ref.serial, sizeof u->ref.serial, "%s", serial ? serial : "");
            snprintf(u->ref.model, sizeof u->ref.model, "%s", model ? model : "");
            PlatThread *t = plat_thread_start(users_thread, u);
            if (t) { plat_thread_free(t); return; }
        }
        free(u);
        wd_fail(&e, "protocol", "The disk of the request isn't valid.");
    } else if (start(&e) && !send(line)) wd_fail(&e, "engine", "The disk reader ended.");
    if (e.code && forget(id)) answer(id, &e);
}

void wd_reader_end(void) {
    wd_care_end();
    wd_wmi_end();
    wd_writer_end();                              /* before the shadow copies that it reads */
    wd_shadow_end();
    drop();
}
