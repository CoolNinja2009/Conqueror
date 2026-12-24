/* ui_disks_clonetrial.c: "Start the copy in a virtual PC" (`:disks trial`): the sheet after a clone and as a tool. The model is
 * clone_trial.c, the VHD comes from the image engine (ui_images.c), and the virtual PC from disk_trial.c. */
#include "ui_disks_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "clone_trial.h"
#include "db.h"
#include "ui_commands.h"
#include "ui_disks_sample.h"
#include "util.h"
#include "plat/plat_file.h"
#include "plat/plat_time.h"

#define text(...) dk_text(__VA_ARGS__)
#define para(...) dk_para(__VA_ARGS__)
#define NOTE L"clone-trial.txt"
#define HOLD L"clone-trial.lock"

static struct {
    bool open, making, given;  /* given: the virtual PC has the file, but its note is not there yet */
    int disk;                  /* in dk_list(), -1: none */
    DiskInfo *source;          /* the disk of the image in work */
    char folder[2048], file[2400], error[300];
    PlatFile *lock;            /* one window at a time: the others leave the file alone */
    uint64_t avail;
    double looked, cleaned;
} C;

static bool state_file(const wchar_t *leaf, wchar_t *out, int cap) {
    static wchar_t dir[ADDR_MAX];
    dir[0] = 0;
    db_state_dir(dir, ADDR_MAX);
    return dir[0] && path_join(out, cap, dir, leaf);
}
static bool lock(void) {
    static wchar_t path[ADDR_MAX];
    if (!C.lock && state_file(HOLD, path, ADDR_MAX)) C.lock = plat_file_open(path, PLAT_OPEN_READ | PLAT_OPEN_WRITE | PLAT_OPEN_ALWAYS);
    return C.lock != NULL;
}
static void unlock(void) {
    if (C.lock) plat_file_close(C.lock);
    C.lock = NULL;
}
static bool note_write(const char *file) {
    static wchar_t path[ADDR_MAX];
    if (!state_file(NOTE, path, ADDR_MAX)) return false;
    PlatFile *f = plat_file_open(path, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
    bool ok = f && plat_file_write_all(f, file, strlen(file)) && plat_file_flush(f);
    if (f) plat_file_close(f);
    return ok;
}
/* The VHD of an earlier trial goes away when no virtual PC has it. */
static void clean(void) {
    static wchar_t path[ADDR_MAX];
    char file[2400] = "";
    if (C.making || C.given || !state_file(NOTE, path, ADDR_MAX)) return;
    PlatFile *f = plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    if (!f) return;
    uint32_t got = 0;
    if (!plat_file_read(f, file, sizeof file - 1, &got)) got = 0;
    plat_file_close(f);
    file[got] = 0;
    if (trial_left() || !lock()) return;
    wchar_t *w = clone_trial_file(file) ? w_dup_u8(file) : NULL;
    bool gone = !w || plat_delete_file(w) || plat_attrs(w) == PLAT_ATTR_INVALID;
    free(w);
    if (gone) plat_delete_file(path);
    unlock();
}

static void close_sheet(void) { C.open = false; C.error[0] = 0; }
bool dk_trial_open(void) { return C.open; }
bool dk_trial_show(const DiskInfo *d) {
    const DiskList *l = dk_list();
    C.open = true;
    C.error[0] = 0;
    C.disk = l && d ? disk_find(l, d) : -1;
    C.looked = 0;
    if (!C.folder[0] && !dk_sample()) db_get_text("disks.trial_folder", C.folder, sizeof C.folder);
    if (dk_sample()) snprintf(C.folder, sizeof C.folder, "D:\\Temp");
    ui_cmd(UC_DISKS_TOOLS, active_tab());
    app_wake();
    return true;
}

static const DiskInfo *chosen(void) {
    const DiskList *l = dk_list();
    return l && C.disk >= 0 && C.disk < l->count ? &l->disks[C.disk] : NULL;
}
static uint64_t free_in(const char *folder) {
    uint64_t avail = 0;
    if (dk_sample()) return 400ull << 30;
    wchar_t *w = w_dup_u8(folder);
    if (!w || !plat_disk_space(w, &avail, NULL, NULL)) avail = 0;
    free(w);
    return avail;
}
static void failed(const char *why) {
    C.making = false;
    snprintf(C.error, sizeof C.error, "%s", why);
    disk_info_free(C.source);
    C.source = NULL;
    unlock();
    clean();
    if (!C.open) app_toast("%s", why);
}
static void made(void *ctx, bool good, const char *code, const char *say, const JsonNode *result) {
    (void)ctx; (void)code; (void)result;
    TrialAsk a;
    char why[300];
    if (!C.making) return;
    if (!good) { failed(say); return; }
    if (!C.source || !clone_trial_ask(C.source, C.file, &a)) { failed("Couldn't start the virtual PC."); return; }
    if (!dk_image_trial(&a, why, sizeof why)) { failed(why); return; }
    C.making = false;
    disk_info_free(C.source);
    C.source = NULL;
    C.given = true;            /* the lock stays until the trial has its own note: dk_trial_frame */
    close_sheet();
    ui_cmd(UC_DISKS_IMAGES, active_tab());
}
static void go(void) {
    const DiskInfo *d = chosen();
    if (dk_sample()) { snprintf(C.error, sizeof C.error, "This is sample data. Nothing changes."); return; }
    if (clone_trial_wrong(d, C.folder, free_in(C.folder), C.error, sizeof C.error)) return;
    if (!trial_there()) { snprintf(C.error, sizeof C.error, "This needs VirtualBox, and it isn't on this PC."); return; }
    clean();
    if (C.given || trial_left()) { snprintf(C.error, sizeof C.error, "A virtual PC of an earlier trial is still there. Turn it off first."); return; }
    if (!lock()) { snprintf(C.error, sizeof C.error, "Another Conqueror window makes a trial."); return; }
    ImageAsk *a = calloc(1, sizeof *a);
    if (!a) { unlock(); return; }
    PlatDate at = { 0 };
    char stamp[32] = "";
    if (plat_time_to_local(plat_time_now(), &at)) snprintf(stamp, sizeof stamp, "%04d%02d%02d-%02d%02d%02d", at.year, at.month, at.day, at.hour, at.minute, at.second);
    image_ask_init(a);
    image_ask_disk(a, d, NULL);
    snprintf(a->folder, sizeof a->folder, "%.2047s", C.folder);
    clone_trial_name(d, stamp, a->name, sizeof a->name);
    a->format = IMAGE_VHD;
    a->fixed = false;
    disk_info_free(C.source);
    C.source = disk_info_copy(d);
    bool ok = C.source && image_ask_target(a, C.file, sizeof C.file) && clone_trial_file(C.file) && note_write(C.file);
    C.making = ok;
    if (ok) ok = dk_image_task(a, made, NULL);
    image_ask_free(a);
    free(a);
    if (!ok) failed("Couldn't start. Another image can be in work.");
    else db_set_text("disks.trial_folder", C.folder);
}

void dk_trial_frame(void) {
    if (dk_sample() || bare_time() - C.cleaned < 3) return;
    C.cleaned = bare_time();
    if (C.given) {
        if (clone_trial_waits(&C.given, trial_left(), dk_image_trial_runs())) return;
        unlock();
    }
    if (!C.making) clean();
}

static const char *disk_chip(int i, char *b, size_t cap) { disk_title(&dk_list()->disks[i], b, cap); return b; }
void dk_trial_sheet(bool esc) {
    bool close = esc, start = false, stop = false;
    SHEET("ct_sheet", "Start the copy in a virtual PC", 520) {
        text("Start the copy in a virtual PC", 17, L.text, true);
        para("Conqueror reads the disk with the copy and writes a temporary file of it. A virtual PC starts from that file, with no network. The disk doesn't change, and the file goes away at the end.", L.muted);
        const DiskList *l = dk_list();
        if (C.making) {
            DiskReadInfo i;
            char line[300] = "";
            dk_image_task_info(&i, line, sizeof line);
            para("Writing the temporary file" ELL, L.text);
            if (line[0]) para(line, L.muted);
        } else if (!l) text("Reading the disks" ELL, L.font, L.muted, false);
        else {
            text("Disk with the copy", L.font, L.text, true);
            int hit = dk_chips("ct_disk", "Disk", 470, l->count, disk_chip, C.disk);
            if (hit >= 0) { C.disk = hit; C.error[0] = 0; C.looked = 0; }
            text("Folder for the temporary file", L.font, L.text, true);
            bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
                bare_row(.width = BARE_GROW, .clip = true) text(C.folder[0] ? C.folder : "No folder", L.font, C.folder[0] ? L.text : L.muted, false);
                if (ui_button(BARE_ID("ct_folder"), 0, "Choose" ELL, true, false).clicked && !dk_sample()) {
                    static wchar_t dir[ADDR_MAX];
                    if (shell_pick_folder(NULL, dir, ADDR_MAX)) { u8_from_w(C.folder, sizeof C.folder, dir, -1); C.looked = 0; C.error[0] = 0; }
                }
            }
            const DiskInfo *d = chosen();
            if (d && C.folder[0]) {
                if (!C.looked || bare_time() - C.looked > 3) { C.looked = bare_time(); C.avail = free_in(C.folder); }
                char need[32], have[32], s[160];
                disk_size_text(clone_trial_need(d), need, sizeof need);
                disk_size_text(C.avail, have, sizeof have);
                snprintf(s, sizeof s, "It needs up to %s. The folder has %s free.", need, have);
                para(s, L.muted);
            }
        }
        if (C.error[0]) para(C.error, L.danger);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            if (C.making) {
                if (ui_button(BARE_ID("ct_stop"), 0, "Stop", true, false).clicked) stop = true;
                if (ui_button(BARE_ID("ct_hide"), 0, "Hide", true, true).clicked) close = true;
            } else {
                if (ui_button(BARE_ID("ct_close"), 0, "Close", true, false).clicked) close = true;
                if (ui_button(BARE_ID("ct_go"), dk_rights() ? 0 : IC_SHIELD, "Make the file and start", chosen() && C.folder[0], true).clicked) start = true;
            }
        }
        if (C.making) bare_wake_in(0.5f);
    }
    if (stop) dk_image_task_stop();
    if (start) go();
    if (close) close_sheet();
}
void dk_trial_tiles(float w) {
    bare_row(.width = BARE_GROW, .gap = 8)
        if (dk_tile(BARE_ID("ct_tile"), 0xE7F4, "Try a copy", "Does a copied disk start?", "", false, w)) ui_cmd(UC_DISKS_TRIAL, active_tab());
}
void dk_trial_quit(void) {
    disk_info_free(C.source);
    C.source = NULL;
    unlock();                  /* the next start removes a file that stayed */
    memset(&C, 0, sizeof C);
}
