/* disk_trial.c: see disk_trial.h. */
#include "disk_trial.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "db.h"
#include "plat/plat_file.h"
#include "plat/plat_launch.h"
#include "plat/plat_proc.h"
#include "plat/plat_sync.h"
#include "plat/plat_time.h"
#include "util.h"

#define NOTE "trial.txt"
#define CTL "Disk"

TrialFormat trial_format(const ImageInfo *i) {
    if (i->has_parent) return TRIAL_CHAIN;
    if (i->format != IMAGE_VHD && i->format != IMAGE_VMDK && i->format != IMAGE_VDI) return TRIAL_CONVERT;
    return i->files > 1 ? TRIAL_PARTS : TRIAL_YES;       /* only the first file would be read-only */
}

/* ---- the text of VBoxManage ------------------------------------------------------------------------------------------------ */

static bool line_value(const char *s, const char *key, char *out, size_t cap) {      /* key="value", or `key:   value` */
    size_t k = strlen(key);
    for (; s && *s; s = strchr(s, '\n') ? strchr(s, '\n') + 1 : NULL) {
        if (strncmp(s, key, k)) continue;
        const char *v = s + k;
        while (*v == ' ' || *v == '\t' || *v == '"') v++;
        size_t n = strcspn(v, "\r\n");
        while (n && (v[n - 1] == '"' || v[n - 1] == ' ')) n--;
        snprintf(out, cap, "%.*s", (int)n, v);
        return true;
    }
    return false;
}
TrialState trial_state_of(int code, const char *out) {
    char v[80];
    if (code) return out && strstr(out, "VBOX_E_OBJECT_NOT_FOUND") ? TRIAL_GONE : TRIAL_UNKNOWN;
    if (!line_value(out, "VMState=", v, sizeof v)) return TRIAL_UNKNOWN;
    if (!strcmp(v, "poweroff") || !strcmp(v, "aborted")) return TRIAL_OFF;
    if (!strcmp(v, "saved") || !strcmp(v, "aborted-saved")) return TRIAL_SAVED;
    return TRIAL_RUNS;                                                               /* also a state that this code does not know */
}
/* One separator, also where the text has two: VirtualBox writes a path in its own way. */
static char next_char(const char **p, const char *end) {
    if (*p >= end) return 0;
    char c = *(*p)++;
#ifdef _WIN32
    if (c == 0x5C) c = '/';
    c = (char)tolower((unsigned char)c);
#endif
    if (c == '/') while (*p < end && (**p == '/' || **p == PLAT_SEPC)) (*p)++;
    return c;
}
static bool same_path(const char *a, size_t n, const char *b) {
    const char *ea = a + n, *eb = b + strlen(b);
    for (;;) {
        char x = next_char(&a, ea), y = next_char(&b, eb);
        if (x != y) return false;
        if (!x) return true;
    }
}
/* `path` is below `folder`. */
static bool below(const char *path, size_t n, const char *folder) {
    const char *ea = path + n, *eb = folder + strlen(folder);
    while (folder < eb) if (next_char(&path, ea) != next_char(&folder, eb)) return false;
    return next_char(&path, ea) == '/' && path < ea;
}
/* The next `Location:` of the list. */
static const char *location(const char **s, size_t *n) {
    while (*s && **s) {
        const char *l = *s, *e = strchr(l, '\n');
        *s = e ? e + 1 : l + strlen(l);
        if (strncmp(l, "Location:", 9)) continue;
        for (l += 9; *l == ' ' || *l == '\t';) l++;
        *n = strcspn(l, "\r\n");
        return l;
    }
    return NULL;
}
bool trial_disk_known(const char *hdds, const char *path) {
    size_t n;
    for (const char *l; (l = location(&hdds, &n)) != NULL;) if (same_path(l, n, path)) return true;
    return false;
}

/* ---- the note of a trial --------------------------------------------------------------------------------------------------- */

typedef struct Note { char name[80], image[2300]; bool was_read_only; } Note;

static void join(char *out, size_t cap, const char *folder, const char *name) { snprintf(out, cap, "%s%c%s", folder, PLAT_SEPC, name); }
static bool note_read(const char *folder, Note *n) {
    char p[2600], b[2600];
    join(p, sizeof p, folder, NOTE);
    memset(n, 0, sizeof *n);
    wchar_t *w = w_dup_u8(p);
    PlatFile *f = w ? plat_file_open(w, PLAT_OPEN_READ | PLAT_SHARE_READ) : NULL;
    uint32_t got = 0;
    bool ok = f && plat_file_read(f, b, sizeof b - 1, &got);
    plat_file_close(f);
    free(w);
    if (!ok) return false;
    b[got] = 0;
    char flag[8];
    return line_value(b, "name=", n->name, sizeof n->name) && line_value(b, "image=", n->image, sizeof n->image) && n->name[0] && n->image[0] &&
        line_value(b, "read_only=", flag, sizeof flag) && (n->was_read_only = flag[0] == '1', true);
}
static bool note_write(const char *folder, const Note *n) {
    char p[2600], b[2600];
    join(p, sizeof p, folder, NOTE);
    int k = snprintf(b, sizeof b, "name=%s\nimage=%s\nread_only=%d\n", n->name, n->image, n->was_read_only);
    wchar_t *w = w_dup_u8(p);
    PlatFile *f = w && k > 0 && k < (int)sizeof b ? plat_file_open(w, PLAT_CREATE_NEW | PLAT_OPEN_WRITE) : NULL;
    bool ok = f && plat_file_write_all(f, b, (size_t)k);
    plat_file_close(f);
    free(w);
    return ok;
}
static bool read_only(const char *path, bool on) {
    wchar_t *w = w_dup_u8(path);
    uint32_t a = w ? plat_attrs(w) : PLAT_ATTR_INVALID;
    bool ok = a != PLAT_ATTR_INVALID && plat_set_attrs(w, on ? a | PLAT_ATTR_READONLY : a & ~PLAT_ATTR_READONLY);
    free(w);
    return ok;
}
static uint32_t attrs_of(const char *path) {
    wchar_t *w = w_dup_u8(path);
    uint32_t a = w ? plat_attrs(w) : PLAT_ATTR_INVALID;
    free(w);
    return a;
}

/* ---- the steps ------------------------------------------------------------------------------------------------------------- */

#define RUN(out, ...) run(ctx, (const char *const[]){ __VA_ARGS__ }, (int)(sizeof((const char *const[]){ __VA_ARGS__ }) / sizeof(char *)), (out))

/* The first line of an error, without the name of the program. */
static void say(char *why, size_t cap, const char *out) {
    const char *e = out ? strstr(out, "error: ") : NULL;
    if (e) snprintf(why, cap, "VirtualBox says: %.*s", (int)strcspn(e + 7, "\r\n"), e + 7);
    else snprintf(why, cap, "VirtualBox didn't start the virtual PC.");
}

bool trial_open(const TrialAsk *a, const char *folder, TrialRun run, void *ctx, char *why, size_t cap) {
    char *out = NULL, layer[2600], mb[16];
    Note n = { 0 };
    uint32_t at = attrs_of(a->image);
    snprintf(why, cap, "Couldn't start. Try again.");
    if (note_read(folder, &n)) { snprintf(why, cap, "A virtual PC with an image runs already. Turn it off first."); return false; }
    if (at == PLAT_ATTR_INVALID || strpbrk(a->image, "\r\n")) { snprintf(why, cap, "Couldn't find the image."); return false; }
    /* the end of a trial deletes this folder with all that is in it */
    if (below(a->image, strlen(a->image), folder)) { snprintf(why, cap, "Move the image to a different folder first. Conqueror deletes this folder after the start."); return false; }
    /* a disk of the user's own virtual PC: a layer on it can damage that PC */
    if (RUN(&out, "list", "hdds")) { say(why, cap, out); free(out); return false; }
    bool known = trial_disk_known(out, a->image);
    free(out);
    out = NULL;
    if (known) { snprintf(why, cap, "VirtualBox uses this file already. Start its virtual PC in VirtualBox."); return false; }

    uint64_t r = 0;
    wchar_t *w = w_dup_u8(folder);
    PlatErr made = w ? plat_make_dirs(w) : PLAT_ERR_INVALID_FUNCTION;
    bool ok = (made == PLAT_ERR_SUCCESS || made == PLAT_ERR_ALREADY_EXISTS) && plat_random(&r, sizeof r);
    free(w);
    snprintf(n.name, sizeof n.name, "Conqueror trial %08x", (unsigned)r);
    snprintf(n.image, sizeof n.image, "%s", a->image);
    n.was_read_only = (at & PLAT_ATTR_READONLY) != 0;
    /* the note comes before the first change, so each end finds its way back */
    if (!ok || !note_write(folder, &n)) return false;
    if (!n.was_read_only && (!read_only(a->image, true) || !(attrs_of(a->image) & PLAT_ATTR_READONLY))) {
        snprintf(why, cap, "Couldn't protect the image against changes, so the virtual PC didn't start.");
        trial_close(folder, run, ctx);
        return false;
    }
    join(layer, sizeof layer, folder, "layer.vdi");
    snprintf(mb, sizeof mb, "%d", a->memory_mb);
    const bool efi = a->gpt, hidden = plat_env_get(PL("CONQUEROR_TRIAL_HIDDEN"), NULL, 0) != 0;     /* for tests */
#define STEP(...) (free(out), out = NULL, RUN(&out, __VA_ARGS__) == 0)
    ok = STEP("createvm", "--name", n.name, "--basefolder", folder, "--ostype", a->windows ? "Windows10_64" : "Linux_64", "--register") &&
        STEP("modifyvm", n.name, "--memory", mb, "--cpus", "2", "--vram", "64", "--ioapic", "on", "--firmware", efi ? "efi" : "bios",
             "--nic1", a->network ? "nat" : "none", "--audio-enabled", "off", "--clipboard-mode", "disabled", "--drag-and-drop", "disabled",
             "--graphicscontroller", a->windows ? "vboxsvga" : "vmsvga", "--mouse", "usbtablet", "--usb-ohci", "on") &&
        (a->nvme && efi ? STEP("storagectl", n.name, "--name", CTL, "--add", "pcie", "--controller", "NVMe", "--portcount", "1", "--bootable", "on")
                        : STEP("storagectl", n.name, "--name", CTL, "--add", "sata", "--portcount", "1", "--bootable", "on")) &&
        STEP("createmedium", "disk", "--filename", layer, "--diffparent", n.image, "--format", "VDI") &&
        STEP("storageattach", n.name, "--storagectl", CTL, "--port", "0", "--device", "0", "--type", "hdd", "--medium", layer) &&
        STEP("startvm", n.name, "--type", hidden ? "headless" : "gui");
#undef STEP
    if (!ok) { say(why, cap, out); trial_close(folder, run, ctx); }
    else why[0] = 0;
    free(out);
    return ok;
}

TrialState trial_look(const char *folder, TrialRun run, void *ctx) {
    Note n;
    char *out = NULL;
    if (!note_read(folder, &n)) return TRIAL_ASLEEP;
    int code = RUN(&out, "showvminfo", n.name, "--machinereadable");
    TrialState s = trial_state_of(code, out);
    free(out);
    return s;
}

/* The image gets its old state, and the folder of the trial goes. */
static bool put_back(const char *folder, const Note *n) {
    if (!n->was_read_only && attrs_of(n->image) != PLAT_ATTR_INVALID && !read_only(n->image, false)) return false;
    char note[2600];
    join(note, sizeof note, folder, NOTE);
    wchar_t *w = w_dup_u8(folder), *f = w_dup_u8(note);
    if (w && f) {
        plat_delete_file(f);
        if (!plat_remove_dir(w)) plat_delete_tree_quiet(w);      /* logs and settings of the virtual PC. The Shell needs almost a second */
    }
    free(w);
    free(f);
    return true;
}
/* `unregistervm --delete` is not used: it deletes each disk that is attached, and the image is a parent of one. Each file that goes is
 * in the folder of the trial. */
bool trial_close(const char *folder, TrialRun run, void *ctx) {
    Note n;
    char *out = NULL;
    if (!note_read(folder, &n)) return true;
    if (run == trial_run_real && !trial_there()) return put_back(folder, &n);         /* the user removed VirtualBox */
    TrialState s = trial_look(folder, run, ctx);
    if (s == TRIAL_SAVED) { RUN(&out, "discardstate", n.name); free(out); out = NULL; s = trial_look(folder, run, ctx); }
    if (s != TRIAL_OFF && s != TRIAL_GONE) return false;
    if (s == TRIAL_OFF) {
        int code = RUN(&out, "unregistervm", n.name);
        free(out);
        out = NULL;
        if (code) return false;                          /* its window closes now */
    }
    /* The layers of snapshots have the first layer as their parent, so the last one goes first. VirtualBox can forget a layer together with
     * its virtual PC: then it is only a file in the folder. */
    bool more = true, left = true, image = false;
    while (more) {
        more = left = image = false;
        if (RUN(&out, "list", "hdds")) { free(out); return false; }
        const char *p = out;
        size_t len;
        for (const char *l; (l = location(&p, &len)) != NULL;) {
            if (same_path(l, len, n.image)) { image = true; continue; }
            if (!below(l, len, folder)) continue;      /* a disk of the user */
            char file[2600], *o = NULL;
            snprintf(file, sizeof file, "%.*s", (int)len, l);
            left = true;
            if (RUN(&o, "closemedium", "disk", file, "--delete") == 0) more = true;
            free(o);
        }
        free(out);
        out = NULL;
    }
    if (left) return false;
    if (image) { int code = RUN(&out, "closemedium", "disk", n.image); free(out); if (code) return false; }       /* without --delete */
    return put_back(folder, &n);
}

/* ---- the worker ------------------------------------------------------------------------------------------------------------ */

static bool program(wchar_t *out, int cap) {
#ifdef _WIN32
    static wchar_t dir[PLAT_PATH_MAX];
    return plat_reg_string(PLAT_REG_MACHINE, L"SOFTWARE\\Oracle\\VirtualBox", L"InstallDir", false, dir, PLAT_PATH_MAX) && path_join(out, cap, dir, L"VBoxManage.exe") &&
        plat_attrs(out) != PLAT_ATTR_INVALID;
#else
    return plat_search_path(NULL, L"VBoxManage", NULL, out, cap) > 0;
#endif
}
bool trial_there(void) { wchar_t p[1200]; return program(p, countof(p)); }

int trial_run_real(void *ctx, const char *const *arg, int n, char **out) {
    (void)ctx;
    *out = NULL;
    wchar_t exe[1200], *cl = calloc(16384, sizeof *cl);
    int len = 0, code = -1;
    bool ok = cl && program(exe, countof(exe)) && win_arg_append(cl, 16384, &len, exe) && win_arg_append(cl, 16384, &len, L"-q");
    for (int i = 0; ok && i < n; i++) {
        wchar_t *w = w_dup_u8(arg[i]);
        ok = w && win_arg_append(cl, 16384, &len, w);
        free(w);
    }
    PlatFile *r = NULL, *w = NULL;
    ok = ok && plat_pipe(&r, &w, 1 << 16, false, true);
    PlatProc *p = NULL;
    if (ok) {
        PlatProcSpec spec = { .exe = exe, .cmdline = cl, .flags = PLAT_PROC_NO_WINDOW | PLAT_PROC_INHERIT, .std_out = w, .std_err = w };
        bool refused = false;
        p = plat_launch_helper(&spec, &refused);
    }
    plat_file_close(w);
    free(cl);
    size_t size = 0, room = 0;
    char *text = NULL;
    uint64_t until = plat_ticks_ms() + 90000;
    uint32_t c = 0;
    while (p) {
        uint32_t there = 0, got = 0;
        bool ended = plat_proc_exit_code(p, &c);
        while (plat_pipe_available(r, &there) && there && size < (4u << 20)) {
            if (size + there + 1 > room) { char *t = realloc(text, room = (size + there + 1) * 2); if (!t) break; text = t; }
            if (!plat_file_read(r, text + size, there, &got) || !got) break;
            size += got;
        }
        if (ended) { code = (int)c; break; }
        if (plat_ticks_ms() > until) { plat_proc_kill(p, 1); break; }
        plat_sleep(20);
    }
    if (text) text[size] = 0;
    plat_proc_free(p);
    plat_file_close(r);
    *out = text;
    return code;
}

struct DiskTrial {
    PlatThread *thread;
    PlatAtomic stop, ended, runs, failed;
    TrialAsk ask;
    bool go_on;
    char folder[2300], why[400];       /* why: written before `ended` */
    void (*wake)(void);
};
static bool folder_of(char *out, size_t cap) {
    wchar_t dir[1200], full[1300];
    db_state_dir(dir, countof(dir));
    char *u = dir[0] && path_join(full, countof(full), dir, L"trial") ? u8_dup_w(full) : NULL;
    snprintf(out, cap, "%s", u ? u : "");
    free(u);
    return out[0] != 0;
}
bool trial_left(void) { char f[2300]; Note n; return folder_of(f, sizeof f) && note_read(f, &n); }

static unsigned work(void *arg) {
    DiskTrial *t = arg;
    if (!t->go_on && !trial_open(&t->ask, t->folder, trial_run_real, NULL, t->why, sizeof t->why)) plat_atomic_set(&t->failed, 1);
    else while (!plat_atomic_get(&t->stop)) {
        TrialState s = trial_look(t->folder, trial_run_real, NULL);
        if (s == TRIAL_ASLEEP) break;
        if (plat_atomic_set(&t->runs, s == TRIAL_RUNS) != (s == TRIAL_RUNS)) t->wake();
        if (s != TRIAL_RUNS && trial_close(t->folder, trial_run_real, NULL)) break;
        for (int i = 0; i < 20 && !plat_atomic_get(&t->stop); i++) plat_sleep(100);
    }
    plat_atomic_set(&t->ended, 1);
    t->wake();
    return 0;
}
DiskTrial *trial_start(const TrialAsk *a, void (*wake)(void)) {
    DiskTrial *t = calloc(1, sizeof *t);
    if (!t) return NULL;
    t->wake = wake;
    t->go_on = !a;
    Note n;
    bool ok = folder_of(t->folder, sizeof t->folder);
    if (a) t->ask = *a;
    else if (ok && (ok = note_read(t->folder, &n))) snprintf(t->ask.image, sizeof t->ask.image, "%s", n.image);
    if (!ok || !(t->thread = plat_thread_start(work, t))) { free(t); return NULL; }
    return t;
}
void trial_info(DiskTrial *t, TrialInfo *i) {
    memset(i, 0, sizeof *i);
    i->ended = plat_atomic_get(&t->ended) != 0;
    i->runs = !i->ended && plat_atomic_get(&t->runs) != 0;
    i->failed = i->ended && plat_atomic_get(&t->failed) != 0;
    snprintf(i->image, sizeof i->image, "%s", t->ask.image);
    if (i->failed) snprintf(i->why, sizeof i->why, "%s", t->why);
}
void trial_free(DiskTrial *t) {
    if (!t) return;
    plat_atomic_set(&t->stop, 1);
    plat_thread_join(t->thread, PLAT_FOREVER);
    plat_thread_free(t->thread);
    free(t);
}
