/* ui_disks_care.c: the care of a disk on the page Tools (docs/plans/m24-disk-suite.md, features 149, 151, 185, 261 and 262).
 *
 * TRIM, the state of a disk, a drive in a folder, the stop of the motor, the levels of noise and power, defragmentation, the write cache,
 * the space that Windows keeps, the compression of a folder and the Dev Drive (features 147, 211, 212, 214, 216 and 219). Only the Dev
 * Drive erases, so it asks for the word. There is no plan. The words are in docs/notes/m24-disks-wording.md. The work with rights is in the
 * request `care` of the session; the rest is in plat/plat_care.h. */
#include "ui_disks_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ui_commands.h"
#include "util.h"
#include "words.h"
#include "json.h"
#include "plat/plat_care.h"
#include "plat/plat_sync.h"
#include "plat/plat_ui.h"
#ifdef CONQUEROR_DEV_TOOLS
#include "ui_disks_sample.h"
#endif

#define text(...) dk_text(__VA_ARGS__)
#define para(...) dk_para(__VA_ARGS__)

#ifdef _WIN32
#define ON_WINDOWS true
#define CARE_WEEK "Windows does this each week."
#define CARE_STATE "Offline or read-only", "", ""
#define CARE_AWAY ""
#else
#define ON_WINDOWS false
#define CARE_WEEK "Many Linux systems do this each week."
#define CARE_STATE "Read-only or not", "", "The disk is writable again after a restart, or when you connect it again."
#define CARE_AWAY " Its drives unmount first."
#endif

/* system: also for the disk of the system. win: only Windows has it. */
typedef struct Care { int cmd; const char *word; uint32_t glyph; const char *name, *line, *about, *more, *button, *done; bool part, system, win; } Care;
static const Care cares[] = {
    { UC_DISKS_TRIM, "trim", 0xE945, "TRIM", "Keeps an SSD fast", "Tells the SSD which space is free, so it can prepare that space for new files. Your files don't change.", CARE_WEEK " Use it after you deleted a lot.",
      "Run TRIM", "The SSD knows which space is free.", true, true },
    { UC_DISKS_STATE, "state", IC_LOCK, "Disk state", CARE_STATE, "Change", "The disk has its new state.", false, false },
    { UC_DISKS_FOLDER, "folder", IC_FOLDER, "Show in a folder", "A drive without a letter", "The drive shows in an empty folder on another drive. It keeps its letter too.", "The folder must be on an NTFS drive in this PC.",
      "Show there", "The drive shows in the folder.", true, false, true },
    { UC_DISKS_LEVELS, "power", 0xE767, "Noise and power", "Levels of a hard disk", "Some hard disks have levels for noise and power. Many disks go back to their own levels when the PC restarts.", "",
      "Change", "The disk has its new levels.", false, true },
    { UC_DISKS_PARK, "sleep", 0xE708, "Stop the motor", "For a hard disk at rest", "Conqueror writes the cache of the disk first, then the motor stops. It starts again when an app opens a file on the disk.", "",
      "Stop motor", "The motor stops.", false, false },
    { UC_DISKS_DEFRAG, "defrag", 0xE9F5, "Defragment", "For a hard disk", "Puts the pieces of each file together, so a hard disk reads them faster. Your files don't change.",
      "This can take hours. Keep Disks open: when you close it, the work stops.", "Defragment", "The drive is defragmented.", true, true, true },
    { UC_DISKS_CACHE, "cache", 0xE8B7, "Write cache", "Speed or safety", "With the cache on, the disk says that data is written before it is. That is faster.",
      "A power cut or a pulled cable can then lose files or damage the drive. Some disks go back to their own setting when the PC restarts.", "Change", "The disk has the new setting.", false, true, true },
    { UC_DISKS_COMPRESS, "compress", 0xE73F, "Compress a folder", "Apps and games take less space",
      "Makes the files of an app or a game smaller on the drive. Apps open them as before, and a file that an app changes gets its full size again.", "", "Compress", "", false, true, true },
    { UC_DISKS_KEEPS, "keeps", 0xEDA2, "Space that Windows keeps", "Hibernation, page file, restore points", "", "", "", "", false, true, true },
    { UC_DISKS_DEVDRIVE, "devdrive", 0xE943, "Dev Drive", "A faster drive for code",
      "A drive with ReFS for code and builds. Windows checks its files for threats later, so builds can run faster.",
      "It needs a current Windows 11 and a partition of 50 GB or more. It formats the partition.", "Format as Dev Drive", "The Dev Drive is ready.", true, false, true },
#ifdef _WIN32
    { UC_DISKS_BITLOCKER, "bitlocker", IC_LOCK, "BitLocker", "Encrypt, lock or unlock a drive", "", "", "", "", true, true, true },      /* its sheet is in ui_disks_bitlocker.c */
#else
    { UC_DISKS_BITLOCKER, "encrypt", IC_LOCK, "Encryption", "Encrypt, lock or unlock a drive", "", "", "", "", true, true, false },      /* its sheet is in ui_disks_luks.c */
#endif
};

static struct {
    const Care *care;
    DiskInfo *disk;
    int part;                  /* -1: the full disk */
    DiskRead *read;
    double at;
    bool asks_levels, have_levels, ended, away;
    bool offline, read_only;
    int apm, aam, apm_was, aam_was;
    int sleep;                 /* minutes, 0: never, -1: not known */
    char folder[ADDR_MAX * 3], error[300], more[300];
    bool cache, cache_was, have_cache;
    bool have_points;
    int hibernate;             /* keeps: -1: no question, 0: turn off?, 1: turn on? */
    double used, most;         /* the restore points; most < 0: no limit */
    PlatKept kept;
    char label[40], word[200];
    int progress;              /* percent, -1: none */
} C;

/* The compression goes on when its sheet closes. */
static struct {
    PlatPackJob *job;
    PlatPackInfo info;
    wchar_t folder[ADDR_MAX];
    char shown[ADDR_MAX * 3], why[200];
    int how;                   /* the chip: PlatPack */
    bool undo;                 /* the job in work or the last one */
} P = { .how = PLAT_PACK_XPRESS8K };

/* What the tiles need to know about the selected disk, read on a worker. */
static struct {
    PlatThread *thread;
    PlatLock lock;
    bool done, ready;
    int number, seek;
    char mount[260];
    PlatWeekly weekly;
    double at;
} K = { .number = -1 };

static unsigned look_thread(void *arg) {
    (void)arg;
    int seek = plat_disk_seek(K.number);
    PlatWeekly weekly = plat_weekly_optimize(K.mount);
    plat_lock(&K.lock);
    K.seek = seek;
    K.weekly = weekly;
    K.done = true;
    plat_unlock(&K.lock);
    app_wake();
    return 0;
}

/* True: K has the values of this disk and drive. */
static bool look(const DiskInfo *d, const DiskPartInfo *p) {
    const char *mount = p ? p->mount : "";
    if (!d) return false;
    if (dk_sample()) {
#ifdef CONQUEROR_DEV_TOOLS
        K.seek = disks_sample_has("hdd") && d->number == 1;
        K.weekly = disks_sample_has("noweekly") ? PLAT_WEEKLY_OFF : PLAT_WEEKLY_ON;
#endif
        return true;
    }
    plat_lock(&K.lock);
    bool done = K.done;
    plat_unlock(&K.lock);
    if (K.thread && done) { plat_thread_join(K.thread, PLAT_FOREVER); plat_thread_free(K.thread); K.thread = NULL; K.ready = true; K.at = bare_time(); }
    bool same = K.number == d->number && !strcmp(K.mount, mount);
    if (!K.thread && (!same || bare_time() - K.at > 20)) {
        K.number = d->number;
        snprintf(K.mount, sizeof K.mount, "%s", mount);
        K.done = false;
        if (!same) K.ready = false;
        K.thread = plat_thread_start(look_thread, NULL);
        same = true;
    }
    return same && K.ready;
}

/* Linux has the care of disk/src/write/care.rs. */
static bool care_here(const Care *c) { const bool windows = ON_WINDOWS; return windows || !c->win; }
static const Care *care_of(int cmd) { for (int i = 0; i < countof(cares); i++) if (cares[i].cmd == cmd && care_here(&cares[i])) return &cares[i]; return NULL; }
bool dk_is_care(int cmd) { return care_of(cmd) != NULL; }
bool dk_care_open(void) { return C.care != NULL; }
/* A format can't stop: its sheet and its read stay until it ends. */
bool dk_care_writes(void) { return C.care && C.care->cmd == UC_DISKS_DEVDRIVE && C.read; }
void dk_care_free(void) {
    if (dk_care_writes()) return;
    disk_read_free(C.read);
    disk_info_free(C.disk);
    memset(&C, 0, sizeof C);
}
void dk_care_quit(void) {
    plat_pack_free(P.job);                      /* after the file in work */
    P.job = NULL;
    if (K.thread) { plat_thread_join(K.thread, 3000); plat_thread_free(K.thread); K.thread = NULL; }
}

static const DiskInfo *system_disk(void) {
    const DiskList *l = dk_list();
    for (int i = 0; l && i < l->count; i++) if (l->disks[i].system) return &l->disks[i];
    return NULL;
}

/* The same rules as in the helper, which checks them again. */
static const char *defrag_why(const DiskInfo *d, const DiskPartInfo *p) {
    if (d->removable || d->bus == DISK_BUS_SD || d->bus == DISK_BUS_VIRTUAL) return "This is for hard disks, not for a stick, a card or a virtual disk.";
    if (d->bus == DISK_BUS_NVME) return "This disk is an SSD. Run TRIM for it.";
    if (d->health.level == DISK_HEALTH_FAILING) return "The disk is failing. Copy its files to another disk first.";
    if (strcmp(p->fs, "NTFS") && strcmp(p->fs, "FAT32")) return "This is for an NTFS or FAT32 drive.";
    if (!look(d, p)) return "Reading the disk" ELL;
    if (K.seek == 0) return "This disk is an SSD. Run TRIM for it.";
    return K.seek < 0 ? W_OS " doesn't tell what kind of disk this is." : NULL;
}

static const char *devdrive_why(const DiskInfo *d, const DiskPartInfo *p) {
    for (int i = 0; i < d->n_parts; i++) if (d->parts[i].system) return "This isn't possible for the disk of " W_OS ".";
    if (d->removable || d->bus == DISK_BUS_USB || d->bus == DISK_BUS_SD) return "A Dev Drive stays in the PC. This disk can be removed.";
    if (d->health.level == DISK_HEALTH_FAILING) return "The disk is failing. Copy its files to another disk first.";
    if (p->kind != DISK_PART_DATA || strlen(p->mount) != 2) return "Select a drive with a letter first.";
    return p->length < (50ull << 30) ? "A Dev Drive needs a partition of 50 GB or more." : NULL;
}

static bool possible(const Care *c, char *why, size_t cap) {
    const DiskInfo *d = dk_disk();
    const DiskPartInfo *p = dk_part();
    bool changes = c->cmd == UC_DISKS_STATE || c->cmd == UC_DISKS_FOLDER || c->cmd == UC_DISKS_DEFRAG || c->cmd == UC_DISKS_DEVDRIVE;
    const char *w = NULL;
    why[0] = 0;
    if (c->cmd == UC_DISKS_COMPRESS) return true;
    if (c->cmd == UC_DISKS_KEEPS) { if (!system_disk() && !dk_sample()) snprintf(why, cap, "The disk of " W_OS " isn't in the list."); return !why[0]; }
    if (!d) snprintf(why, cap, "Select a disk first.");
    else if (d->error) snprintf(why, cap, "Couldn't read this disk (" W_ERR_TEXT ").", W_ERR_ARG(d->error));
    else if (c->part && !p) snprintf(why, cap, "Select a partition first.");
    else if (c->cmd == UC_DISKS_BITLOCKER) { w = dk_bl_why(d, p); snprintf(why, cap, "%s", w ? w : ""); }
    else if (c->part && p->locked) snprintf(why, cap, "This drive is locked. Unlock it first.");
    else if ((c->cmd == UC_DISKS_TRIM || c->cmd == UC_DISKS_DEFRAG) && !p->mount[0]) snprintf(why, cap, "Select a drive that you can open first.");
    else if (c->cmd == UC_DISKS_FOLDER && (!p->fs[0] || p->kind != DISK_PART_DATA)) snprintf(why, cap, "Select a drive that you can open first.");
    else if (!c->system && d->system) snprintf(why, cap, "This isn't possible for the disk of " W_OS ".");
    else if (c->cmd == UC_DISKS_STATE && d->style == DISK_OTHER && !d->offline && !d->read_only) snprintf(why, cap, "The system manages this disk, so Conqueror can't change it.");
    else if (c->cmd == UC_DISKS_DEFRAG && (w = defrag_why(d, p)) != NULL) snprintf(why, cap, "%s", w);
    else if (c->cmd == UC_DISKS_DEVDRIVE && (w = devdrive_why(d, p)) != NULL) snprintf(why, cap, "%s", w);
    else if (changes && disk_queue_is(dk_planned(), d)) snprintf(why, cap, "This disk has planned changes. Run them or clear the list first.");
    else if (changes || c->cmd == UC_DISKS_PARK) return dk_can_write(d, why, cap);
    return !why[0];
}

/* ---- the work ----------------------------------------------------------------------------------------------------------- */

static void start(const char *args, bool ask) {
    const DiskPartInfo *p = C.care->part && C.part >= 0 ? &C.disk->parts[C.part] : NULL;
    disk_read_free(C.read);
    C.error[0] = C.more[0] = 0;
    C.progress = -1;
    C.asks_levels = ask;
    C.read = dk_read("care", C.disk, p, args, true);
    if (!C.read) snprintf(C.error, sizeof C.error, "Couldn't start. Nothing changed.");
}

static void go(void) {
    char a[ADDR_MAX * 6 + 80], f[ADDR_MAX * 6];
    size_t k = 0;
    switch (C.care->cmd) {
    case UC_DISKS_STATE:
        k = (size_t)snprintf(a, sizeof a, "{\"do\":\"state\"");
        if (C.offline != C.disk->offline) k += (size_t)snprintf(a + k, sizeof a - k, ",\"offline\":%s", C.offline ? "true" : "false");
        if (C.read_only != C.disk->read_only) k += (size_t)snprintf(a + k, sizeof a - k, ",\"read_only\":%s", C.read_only ? "true" : "false");
        snprintf(a + k, sizeof a - k, "}");
        break;
    case UC_DISKS_LEVELS:
        k = (size_t)snprintf(a, sizeof a, "{\"do\":\"power\"");
        if (C.apm != C.apm_was) k += (size_t)snprintf(a + k, sizeof a - k, ",\"apm\":%d", C.apm);
        if (C.aam != C.aam_was) k += (size_t)snprintf(a + k, sizeof a - k, ",\"aam\":%d", C.aam);
        snprintf(a + k, sizeof a - k, "}");
        break;
    case UC_DISKS_FOLDER:
        for (const char *s = C.folder; *s && k + 3 < sizeof f; s++) { if (*s == 0x5C || *s == '"') f[k++] = 0x5C; f[k++] = *s; }
        f[k] = 0;
        snprintf(a, sizeof a, "{\"do\":\"folder\",\"on\":%s,\"folder\":\"%s\"}", C.away ? "false" : "true", f);
        break;
    case UC_DISKS_CACHE: snprintf(a, sizeof a, "{\"do\":\"cache\",\"on\":%s}", C.cache ? "true" : "false"); break;
    case UC_DISKS_KEEPS: snprintf(a, sizeof a, "{\"do\":\"hibernate\",\"on\":%s}", C.hibernate == 1 ? "true" : "false"); break;
    case UC_DISKS_DEVDRIVE: snprintf(a, sizeof a, "{\"do\":\"devdrive\",\"label\":\"%s\"}", C.label); break;      /* label_ok: nothing to escape */
    default: snprintf(a, sizeof a, "{\"do\":\"%s\"}", C.care->word); break;
    }
    start(a, false);
}

static const char *fail_text(const char *code, const char *message) {
    if (!strcmp(code, "folder")) return "The folder must be empty and on an NTFS drive in this PC.";
    if (!strcmp(code, "changed")) return "The folder doesn't show this drive any more.";
    if (!strcmp(code, "cancelled")) return "Nothing changed, because " W_OS " didn't get your permission.";
    if (!strcmp(code, "denied") && strstr(message, "use")) return "An app uses a file on this disk. Close it and try again.";
    if (!strcmp(code, "busy") && strstr(message, "job")) return "Another disk job is running. Wait until it finishes.";
    if (!strcmp(code, "locked") || !strcmp(code, "busy")) return "An app uses a file on this disk. Close it and try again.";
    if (!strcmp(code, "unsupported")) return C.disk->bus == DISK_BUS_USB ? "This disk or its USB adapter doesn't support that." : "This disk doesn't support that.";
    if (!strcmp(code, "identity")) return "This isn't the disk that was in the list. Refresh the disks.";
    if (!strcmp(code, "check")) return C.care->cmd == UC_DISKS_DEFRAG || C.care->cmd == UC_DISKS_DEVDRIVE ? "This disk or drive isn't right for that." : "This isn't possible for the disk of " W_OS ".";
    return C.asks_levels ? "The disk couldn't be read." : "The disk didn't take the change.";
}

static void take(void) {
    DiskReadInfo i;
    if (!C.read) return;
    disk_read_info(C.read, &i);
    if (i.state == DISK_READ_ASKING || i.state == DISK_READ_RUNNING) {
        if (i.total) C.progress = (int)(i.done * 100 / i.total);
        return;
    }
    if (i.state == DISK_READ_DONE) {
        const JsonNode *r = disk_read_result(C.read);
        if (C.care->cmd == UC_DISKS_LEVELS) {
            C.apm = C.apm_was = (int)json_get_num(r, "apm", -1);
            C.aam = C.aam_was = (int)json_get_num(r, "aam", -1);
            C.have_levels = true;
            if (C.apm < 0 && C.aam < 0) snprintf(C.error, sizeof C.error, "This disk has no levels to change.");
        }
        if (C.care->cmd == UC_DISKS_CACHE && C.asks_levels) {
            C.cache = C.cache_was = json_get(r, "on") && json_get(r, "on")->type == JSON_TRUE;
            C.have_cache = true;
        }
        if (C.care->cmd == UC_DISKS_KEEPS) {
            if (C.asks_levels) { C.used = json_get_num(r, "used", 0); C.most = json_get_num(r, "most", 0); C.have_points = true; }
            else { plat_kept_space(&C.kept); if (!dk_sample()) C.kept.hibernate_on = C.hibernate; C.hibernate = -1; }
        }
        C.ended = !C.asks_levels && C.care->cmd != UC_DISKS_KEEPS;
        if (C.ended && (C.care->cmd == UC_DISKS_STATE || C.care->cmd == UC_DISKS_FOLDER || C.care->cmd == UC_DISKS_DEVDRIVE)) dk_refresh();
    } else if (i.state == DISK_READ_FAILED) {
        snprintf(C.error, sizeof C.error, "%s", fail_text(i.code, i.message));
        snprintf(C.more, sizeof C.more, "%s", i.message);
    }
    disk_read_free(C.read);
    C.read = NULL;
}

bool dk_care_cmd(int cmd) {
    const Care *c = care_of(cmd);
    char why[260];
    if (!c) return false;
    if (c->win && !ON_WINDOWS) { app_toast("This isn't available on this system."); return false; }
    if (cmd == UC_DISKS_BITLOCKER) return dk_bl_cmd();
    if (dk_care_writes()) return true;
    if (!possible(c, why, sizeof why)) { app_toast("%s", why); return false; }
    const DiskInfo *of = cmd == UC_DISKS_KEEPS ? system_disk() : dk_disk();
    if (cmd == UC_DISKS_KEEPS && !of) of = dk_disk();
    DiskInfo *d = of && cmd != UC_DISKS_COMPRESS ? disk_info_copy(of) : NULL;
    if (!d && cmd != UC_DISKS_COMPRESS) return false;
    int part = -1;
    for (int i = 0; c->part && i < d->n_parts; i++) if (d->parts[i].start == dk_part()->start) part = i;
    dk_care_free();
    C.care = c;
    C.disk = d;
    C.part = part;
    C.at = bare_time();
    C.offline = d && d->offline;
    C.read_only = d && d->read_only;
    C.apm = C.aam = C.apm_was = C.aam_was = -1;
    C.hibernate = C.progress = -1;
    snprintf(C.label, sizeof C.label, "Dev Drive");
    if (cmd == UC_DISKS_KEEPS) {
        plat_kept_space(&C.kept);
        if (dk_sample()) C.kept = (PlatKept){ .hibernation = 13ull << 30, .page = 4864ull << 20, .swap = 256ull << 20, .hibernate_on = 1 };
    }
    if (part >= 0 && strlen(d->parts[part].mount) > 3 && cmd == UC_DISKS_FOLDER) { C.away = true; snprintf(C.folder, sizeof C.folder, "%s", d->parts[part].mount); }
    C.sleep = cmd != UC_DISKS_LEVELS ? -1 : dk_sample() ? 20 : plat_disks_sleep();
    if (cmd == UC_DISKS_LEVELS && dk_write_rights()) start("{\"do\":\"power\"}", true);
    if (cmd == UC_DISKS_CACHE && dk_write_rights()) start("{\"do\":\"cache\"}", true);
    return true;
}

/* ---- the sheet ---------------------------------------------------------------------------------------------------------------- */

static void levels(const char *id, const char *name, const int *at, const char *const *names, int n, int *v) {
    if (*v < 0) return;
    dk_label(name);
    bare_row(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = name })
        for (int i = 0; i < n; i++) {
            /* a disk can have a level between two of ours: the nearest one below it is on */
            bool on = i + 1 < n ? *v >= at[i] && *v < at[i + 1] : *v >= at[i];
            if (dk_chip(BARE_IDI(id, (uint32_t)i), names[i], names[i], on, !C.read, 0) && !on) *v = at[i];
        }
}

/* The sleep time of all hard disks is a setting of the user, so a click changes it at once (feature 215). */
static void sleep_time(void) {
    static const int at[] = { 5, 10, 20, 60, 0 };
    static const char *const names[] = { "5 minutes", "10 minutes", "20 minutes", "1 hour", "Never" };
    if (C.sleep < 0) return;
    dk_label("Stop the motor after");
    bare_row(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Stop the motor after" })
        for (int i = 0; i < countof(at); i++) {
            bool on = C.sleep == at[i];
            if (!dk_chip(BARE_IDI("dc_sleep", (uint32_t)i), names[i], names[i], on, true, 0) || on) continue;
            if (dk_sample() || plat_disks_sleep_set(at[i])) C.sleep = at[i];
            else snprintf(C.error, sizeof C.error, "Windows didn't change the sleep time.");
        }
    para("For all hard disks of this PC. The change is immediate.", L.muted);
}

static void size_line(const char *name, uint64_t bytes) {
    char size[32], line[200];
    disk_size_text(bytes, size, sizeof size);
    snprintf(line, sizeof line, "%s: %s", name, bytes ? size : "none");
    text(line, L.font, L.text, false);
}

static void keeps_body(bool busy, bool armed, bool *ask_points) {
    dk_label("On the drive of " W_OS);
    size_line("Hibernation file", C.kept.hibernation);
    size_line("Page file", C.kept.page);
    size_line("Swap file", C.kept.swap);
    if (C.have_points) {
        char used[32], most[32], line[200];
        disk_size_text((uint64_t)C.used, used, sizeof used);
        disk_size_text(C.most > 0 ? (uint64_t)C.most : 0, most, sizeof most);
        if (C.most < 0) snprintf(line, sizeof line, "Restore points: %s, with no limit", used);
        else if (C.most == 0) snprintf(line, sizeof line, "Restore points: none");
        else snprintf(line, sizeof line, "Restore points: %s of at most %s", used, most);
        text(line, L.font, L.text, false);
    } else if (ui_button(BARE_ID("dc_points"), dk_write_rights() ? 0 : IC_SHIELD, "Read the restore points", !busy, false).clicked && armed) *ask_points = true;
    bare_row(.width = BARE_GROW, .gap = 8) {
        if (ui_button(BARE_ID("dc_restore"), 0, "Restore point settings", !dk_sample(), false).clicked && armed) plat_care_page(PLAT_PAGE_RESTORE);
        if (ui_button(BARE_ID("dc_perf"), 0, "Page file settings", !dk_sample(), false).clicked && armed) plat_care_page(PLAT_PAGE_PERFORMANCE);
    }
    if (C.kept.hibernate_on < 0) return;
    if (C.hibernate < 0) {
        bool on = C.kept.hibernate_on != 0;
        para(on ? "Hibernation is on. Its file takes space all the time." : "Hibernation is off.", L.muted);
        if (ui_button(BARE_ID("dc_hib"), 0, on ? "Turn off hibernation" ELL : "Turn on hibernation" ELL, !busy, false).clicked && armed) C.hibernate = !on;
    } else {
        para(C.hibernate ? W_OS " makes the hibernation file again, so it takes space again."
                         : "The PC can't hibernate any more, and fast startup goes away too, so it can start slower. The hibernation file goes away.", L.text);
    }
}

static void pack_start(PlatPack how) {
    plat_pack_free(P.job);
    C.error[0] = C.more[0] = 0;
    P.undo = how == PLAT_PACK_UNDO;
    P.job = plat_pack_start(P.folder, how, app_wake);
    if (!P.job) snprintf(C.error, sizeof C.error, "Couldn't start. Nothing changed.");
    memset(&P.info, 0, sizeof P.info);
}

static void compress_sheet(const Care *c, bool esc, bool armed) {
    static const char *const names[] = { "Fast", "Balanced", "Smaller", "Smallest" };
    if (dk_sample()) {
#ifdef CONQUEROR_DEV_TOOLS
        if (!P.shown[0]) {
            snprintf(P.shown, sizeof P.shown, "F:\\Games\\Blue Harbor");
            if (disks_sample_has("done")) P.info = (PlatPackInfo){ .state = PLAT_PACK_DONE, .files = 1840, .total = 1840, .changed = 1612, .in_use = 3, .before = 48000000000ull, .after = 31200000000ull };
        }
#endif
    }
    if (P.job) plat_pack_info(P.job, &P.info);
    bool busy = P.job && (P.info.state == PLAT_PACK_COUNTING || P.info.state == PLAT_PACK_RUNNING);
    bool ended = !busy && (P.job || P.info.total) && P.info.state != PLAT_PACK_COUNTING && P.info.state != PLAT_PACK_RUNNING;
    bool close = esc && !busy, go = false, undo = false;
    if (esc && busy) plat_pack_stop(P.job);
    SHEET("dc_sheet", c->name, 480.0f) {
        bare_row(.width = BARE_GROW, .gap = 11, .align = BARE_CENTER) {
            ui_icon(c->glyph, 18, L.accent);
            bare_column(.width = BARE_GROW, .gap = 2, .clip = true) {
                text(c->name, 17, L.text, true);
                text(c->line, 12.5f, L.muted, false);
            }
        }
        para(c->about, L.muted);
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            bare_row(.width = BARE_GROW, .clip = true) text(P.shown[0] ? P.shown : "No folder yet", L.font, P.shown[0] ? L.text : L.muted, false);
            if (ui_button(BARE_ID("dc_pick"), IC_FOLDER, "Choose folder" ELL, !busy, !P.shown[0]).clicked && armed) {
                wchar_t got[ADDR_MAX];
                if (shell_pick_folder(NULL, got, ADDR_MAX)) {
                    plat_pack_free(P.job);
                    P.job = NULL;
                    memset(&P.info, 0, sizeof P.info);
                    wcscpy(P.folder, got);
                    u8_from_w(P.shown, sizeof P.shown, got, -1);
                    plat_pack_can(got, P.why, sizeof P.why);
                    C.error[0] = 0;
                }
            }
        }
        dk_label("Method");
        bare_row(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Method" })
            for (int i = 0; i < 4; i++)
                if (dk_chip(BARE_IDI("dc_how", (uint32_t)i), names[i], names[i], P.how == i + 1, !busy, 0)) P.how = i + 1;
        para("A smaller result takes more time now, and a little more each time an app reads the files.", L.muted);
        if (busy) {
            char line[200];
            if (P.info.state == PLAT_PACK_COUNTING) snprintf(line, sizeof line, "Looking for files" ELL);
            else snprintf(line, sizeof line, "%s: %llu of %llu files", P.undo ? "Expanding" : "Compressing", (unsigned long long)P.info.files, (unsigned long long)P.info.total);
            text(line, L.font, L.text, true);
            bare_row(.width = BARE_GROW, .clip = true) text(P.info.file, 12, L.muted, false);
        }
        if ((busy || ended) && P.info.state != PLAT_PACK_COUNTING) {
            char was[32], is[32], line[300];
            disk_size_text(P.info.before, was, sizeof was);
            disk_size_text(P.info.after, is, sizeof is);
            snprintf(line, sizeof line, "%s before, %s now.", was, is);
            para(line, L.text);
        }
        if (ended) {
            char line[300];
            snprintf(line, sizeof line, "%s%llu files %s.", P.info.state == PLAT_PACK_STOPPED ? "Stopped. " : "", (unsigned long long)P.info.changed, P.undo ? "expanded" : "compressed");
            para(line, L.text);
            if (P.info.in_use) { snprintf(line, sizeof line, "%llu files were open in an app, or you can't read them. They didn't change.", (unsigned long long)P.info.in_use); para(line, L.muted); }
            if (P.info.linked) { snprintf(line, sizeof line, "%llu files also have a name in another place. They didn't change.", (unsigned long long)P.info.linked); para(line, L.muted); }
            if (P.info.error[0]) para(P.info.error, L.danger);
        }
        if (P.why[0]) para(P.why, L.danger);
        if (C.error[0]) para(C.error, L.danger);
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            bool ready = !busy && P.shown[0] && !P.why[0] && !dk_sample();
            bare_row(.width = BARE_GROW) if (ui_button(BARE_ID("dc_undo"), 0, "Undo compression", ready, false).clicked && armed) undo = true;
            if (busy) { if (ui_button(BARE_ID("dc_stop"), 0, "Stop", true, false).clicked) plat_pack_stop(P.job); }
            else if (ui_button(BARE_ID("dc_close"), 0, ended ? "Done" : "Cancel", true, ended).clicked) close = true;
            if (!ended && ui_button(BARE_ID("dc_go"), 0, c->button, ready, true).clicked && armed) go = true;
        }
    }
    if (go) pack_start((PlatPack)P.how);
    if (undo) pack_start(PLAT_PACK_UNDO);
    if (close) {
        if (ended) { plat_pack_free(P.job); P.job = NULL; memset(&P.info, 0, sizeof P.info); P.shown[0] = 0; }
        dk_care_free();
    }
}

static bool label_ok(const char *s) {
    size_t n = strlen(s);
    if (!n || n > 32 || s[0] == ' ' || s[n - 1] == ' ') return false;
    for (const char *p = s; *p; p++) if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == ' ' || *p == '-' || *p == '_')) return false;
    return true;
}

void dk_care_sheet(bool esc) {
    static const int apm[] = { 0, 1, 128, 254 }, aam[] = { 0, 128, 254 };
    static const char *const apm_names[] = { "Off", "Save power", "Balanced", "Fast" }, *const aam_names[] = { "Off", "Quiet", "Fast" };
    const Care *c = C.care;
    char title[300], part[200];
    bool close = false, run = false, ask_points = false;
    take();
    bool busy = C.read != NULL, armed = bare_time() - C.at > 0.25;
    if (c->cmd == UC_DISKS_COMPRESS) { compress_sheet(c, esc, armed); return; }
    bool writes = dk_care_writes();
    if (esc) { if (busy) { if (!writes) disk_read_stop(C.read); } else close = true; }
    disk_title(C.disk, title, sizeof title);
    if (C.part >= 0) { disk_part_title(&C.disk->parts[C.part], part, sizeof part); dk_join(title, sizeof title, part); }
    SHEET("dc_sheet", c->name, 480.0f) {
        bare_row(.width = BARE_GROW, .gap = 11, .align = BARE_CENTER) {
            ui_icon(c->glyph, 18, L.accent);
            bare_column(.width = BARE_GROW, .gap = 2, .clip = true) {
                text(c->name, 17, L.text, true);
                text(c->cmd == UC_DISKS_KEEPS ? c->line : title, 12.5f, L.muted, false);
            }
        }
        if (C.ended) para(C.away ? "The drive doesn't show in the folder any more." : c->done, L.text);
        else {
            if (c->about[0]) para(c->about, L.muted);
            if (c->more[0] && !(c->cmd == UC_DISKS_TRIM && ON_WINDOWS)) para(c->more, L.muted);
            if (c->cmd == UC_DISKS_TRIM && ON_WINDOWS) {
                const DiskPartInfo *p = C.part >= 0 ? &C.disk->parts[C.part] : NULL;
                PlatWeekly w = look(C.disk, p) ? K.weekly : PLAT_WEEKLY_UNKNOWN;
                para(w == PLAT_WEEKLY_ON ? W_OS " also optimizes this drive on its own schedule. It is on."
                   : w == PLAT_WEEKLY_OFF ? "The weekly optimization of " W_OS " is off."
                   : w == PLAT_WEEKLY_NOT_THIS_DRIVE ? "The weekly optimization of " W_OS " is on, but not for this drive."
                   : "To see the weekly schedule of " W_OS " for this drive, open Optimize Drives.", L.muted);
                if (ui_button(BARE_ID("dc_optimize"), 0, "Open Optimize Drives", !dk_sample(), false).clicked && armed) plat_care_page(PLAT_PAGE_OPTIMIZE);
            }
            if (c->cmd == UC_DISKS_KEEPS) keeps_body(busy, armed, &ask_points);
            else if (c->cmd == UC_DISKS_CACHE && C.have_cache) {
                dk_check(BARE_ID("dc_cache"), "Write cache", &C.cache);
            } else if (c->cmd == UC_DISKS_DEFRAG && busy && C.progress >= 0) {
                char line[40];
                snprintf(line, sizeof line, "%d%% done", C.progress);
                text(line, L.font, L.text, true);
            } else if (c->cmd == UC_DISKS_DEVDRIVE && !busy) {
                const DiskPartInfo *p = &C.disk->parts[C.part];
                char loss[1024];
                dk_loss_text(C.disk, p, loss, sizeof loss);
                dk_loss_box(loss, "");
                dk_label("Name");
                BareBox box = dk_field_box();
                bare_input(C.label, sizeof C.label, .id = BARE_ID("dc_name"), .style = &box, .width = BARE_GROW, .caret = L.accent, .placeholder = "Dev Drive", .label = "Name");
                if (!label_ok(C.label)) para("The name takes letters, digits, spaces, \"-\" and \"_\".", L.muted);
                dk_word_field(BARE_ID("dc_word"), C.disk, C.word, sizeof C.word);
            }
            if (c->cmd == UC_DISKS_STATE) {
#ifdef _WIN32
                dk_check(BARE_ID("dc_off"), "Offline", &C.offline);
                bare_row(.width = BARE_GROW, .pad = { 0, 0, 6, 27 }) para("The drives of the disk go away until you turn this off. Close your files on it first.", L.muted);
#endif
                dk_check(BARE_ID("dc_ro"), "Read-only", &C.read_only);
                bare_row(.width = BARE_GROW, .pad = { 0, 0, 6, 27 }) para("No app can change or delete a file on the disk." CARE_AWAY, L.muted);
            } else if (c->cmd == UC_DISKS_FOLDER) {
                bare_row(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "What to do" }) {
                    if (dk_chip(BARE_ID("dc_show"), "Show", "Show", !C.away, !busy, 0)) C.away = false;
                    if (dk_chip(BARE_ID("dc_hide"), "Remove from a folder", "Remove from a folder", C.away, !busy, 0)) C.away = true;
                }
                bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
                    bare_row(.width = BARE_GROW, .clip = true) text(C.folder[0] ? C.folder : "No folder yet", L.font, C.folder[0] ? L.text : L.muted, false);
                    if (ui_button(BARE_ID("dc_pick"), IC_FOLDER, "Choose folder" ELL, !busy, !C.folder[0]).clicked && armed) {
                        wchar_t got[ADDR_MAX];
                        if (shell_pick_folder(NULL, got, ADDR_MAX)) { char *s = u8_dup_w(got); if (s) snprintf(C.folder, sizeof C.folder, "%s", s); free(s); C.error[0] = C.more[0] = 0; }
                    }
                }
            } else if (c->cmd == UC_DISKS_LEVELS) {
                sleep_time();
                if (C.have_levels) levels("dc_aam", "Noise", aam, aam_names, countof(aam), &C.aam);
                if (C.have_levels) levels("dc_apm", "Power", apm, apm_names, countof(apm), &C.apm);
            }
        }
        if (C.error[0]) bare_column(.width = BARE_GROW, .gap = 3) {
            para(C.error, L.danger);
            if (C.more[0]) para(C.more, L.muted);
        }
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            bare_row(.width = BARE_GROW) if (busy) dk_label(C.asks_levels ? "Reading" ELL : writes ? "Formatting. This can't stop." : "Working" ELL);
            if (C.ended) { if (ui_button(BARE_ID("dc_done"), 0, "Done", true, true).clicked) close = true; }
            else if (c->cmd == UC_DISKS_KEEPS) {
                if (C.hibernate >= 0) {
                    if (ui_button(BARE_ID("dc_back"), 0, "Cancel", !busy, false).clicked) C.hibernate = -1;
                    if (ui_button(BARE_ID("dc_go"), dk_write_rights() ? 0 : IC_SHIELD, C.hibernate == 1 ? "Turn on hibernation" : "Turn off hibernation", !busy, true).clicked && armed) run = true;
                } else if (ui_button(BARE_ID("dc_close"), 0, "Close", !busy, true).clicked) close = true;
            } else {
                bool read = (c->cmd == UC_DISKS_LEVELS && !C.have_levels) || (c->cmd == UC_DISKS_CACHE && !C.have_cache), none = C.have_levels && C.apm < 0 && C.aam < 0;
                bool ready = !busy && !none;
                if (c->cmd == UC_DISKS_STATE) ready = ready && (C.offline != C.disk->offline || C.read_only != C.disk->read_only);
                if (c->cmd == UC_DISKS_FOLDER) ready = ready && C.folder[0];
                if (C.have_levels) ready = ready && (C.apm != C.apm_was || C.aam != C.aam_was);
                if (C.have_cache) ready = ready && C.cache != C.cache_was;
                if (c->cmd == UC_DISKS_DEVDRIVE) ready = ready && label_ok(C.label) && disk_confirm_ok(C.disk, C.word);
                if (busy && (c->cmd == UC_DISKS_TRIM || c->cmd == UC_DISKS_DEFRAG)) { if (ui_button(BARE_ID("dc_stop"), 0, "Stop", true, false).clicked) disk_read_stop(C.read); }
                else if (ui_button(BARE_ID("dc_close"), 0, none ? "Close" : "Cancel", !busy, none).clicked) close = true;
                if (c->cmd == UC_DISKS_DEVDRIVE) { if (dk_start_button(BARE_ID("dc_go"), c->button, true, ready) && armed) run = true; }
                else if (!none && ui_button(BARE_ID("dc_go"), dk_write_rights() ? 0 : IC_SHIELD, read ? (c->cmd == UC_DISKS_CACHE ? "Read the setting" : "Read levels") : C.away ? "Remove" : c->button, ready, true).clicked && armed)
                    run = true;
            }
        }
    }
    if (ask_points) start("{\"do\":\"keeps\"}", true);
    if (run) {
        if (c->cmd == UC_DISKS_LEVELS && !C.have_levels) start("{\"do\":\"power\"}", true);
        else if (c->cmd == UC_DISKS_CACHE && !C.have_cache) start("{\"do\":\"cache\"}", true);
        else go();
    }
    if (close) dk_care_free();
}

/* ---- the tiles, for the page Tools ----------------------------------------------------------------------------------------------- */

/* One tile of the page. True: the user opens it. why: the reason that it is not possible now, or "". */
bool dk_tile(BareId id, uint32_t glyph, const char *name, const char *line, const char *why, bool shield, float w) {
    BareState s = { 0 };
    char all[500];
    bool ok = !why || !why[0];
    snprintf(all, sizeof all, "%s. %s", name, ok ? line : why);
    bare_row(.id = id, .width = w, .height = 58, .pad = { 0, 12, 0, 14 }, .gap = 13, .align = BARE_CENTER, .radius = L.liquid ? 14.0f : 5.0f, .color = L.field, .border = 1,
             .border_color = app.high_contrast ? L.edge : BARE_CLEAR, .hover = { .color = ok ? L.hover : L.field }, .focus = { .border_color = L.accent }, .focusable = ok,
             .cursor = ok ? BARE_CURSOR_DEFAULT : BARE_CURSOR_NOT_ALLOWED, .animate = L.fast, .a11y = { .role = BARE_ROLE_BUTTON, .label = all, .disabled = !ok }) {
        s = bare_this();
        ui_icon(glyph, 17, ok ? L.accent : L.faint);
        bare_column(.width = BARE_GROW, .gap = 2, .clip = true) {
            text(name, L.font, ok ? L.text : L.faint, true);
            text(line, 12, ok ? L.muted : L.faint, false);
        }
        if (shield) ui_icon(IC_SHIELD, 12, L.faint);
    }
    if (!ok) ui_arc_tip(id, s, why); else if (shield) ui_arc_tip(id, s, T_ASK_RIGHTS);
    return ok && (s.clicked || (s.focused && (bare_key_pressed(BARE_KEY_ENTER) || bare_key_pressed(BARE_KEY_SPACE))));
}

void dk_care_tiles(float w, int cols) {
    int shown[32], n = 0;
    for (int i = 0; i < countof(cares); i++) if (care_here(&cares[i])) shown[n++] = i;
    for (int i = 0; i < n;) bare_row(.width = BARE_GROW, .gap = 8) for (int k = 0; k < cols && i < n; k++, i++) {
        const Care *c = &cares[shown[i]];
        char why[260];
        const char *line = c->line;
        possible(c, why, sizeof why);
        if (c->cmd == UC_DISKS_TRIM && ON_WINDOWS && look(dk_disk(), dk_part()))
            line = K.weekly == PLAT_WEEKLY_ON ? "Weekly optimization: on" : K.weekly == PLAT_WEEKLY_OFF ? "Weekly optimization: off"
                 : K.weekly == PLAT_WEEKLY_NOT_THIS_DRIVE ? "Weekly optimization: not this drive" : c->line;
        bool shield = !dk_write_rights() && c->cmd != UC_DISKS_COMPRESS && c->cmd != UC_DISKS_KEEPS;
        if (dk_tile(BARE_IDI("dc_tile", (uint32_t)shown[i]), c->glyph, c->name, line, why, shield, w)) ui_cmd(c->cmd, active_tab());
    }
}
