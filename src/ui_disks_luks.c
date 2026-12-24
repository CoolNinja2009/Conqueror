/* ui_disks_luks.c: the sheet Encryption of a drive on Linux (docs/plans/m24-disk-suite.md, features 199 and 201). The sheet of Windows is in
 * ui_disks_bitlocker.c, with the same five functions.
 *
 * Unlock and lock of LUKS and BitLocker, and a new password of LUKS. The work is in plat_crypt.h, on a thread. A drive gets its encryption
 * in the sheet Format. The words are in docs/notes/m24-disks-wording.md. */
#include "ui_disks_int.h"

#ifndef _WIN32
#include <stdio.h>
#include <string.h>

#include "plat/plat_crypt.h"
#include "ui_commands.h"

#define text(...) dk_text(__VA_ARGS__)
#define para(...) dk_para(__VA_ARGS__)

typedef enum Show { E_NONE = 0, E_LOCKED, E_OPEN, E_CHANGE, E_PLAIN } Show;

static struct {
    Show show;
    DiskInfo *disk;
    int part;
    PlatCrypt *job;
    PlatCryptStep step;
    double at;
    char title[200];
    char pass[256], next[256], again[256], error[300], more[300];
} S;

static void wipe(void *p, size_t n) { volatile char *v = p; while (n--) *v++ = 0; }
static void wipe_fields(void) { wipe(S.pass, sizeof S.pass); wipe(S.next, sizeof S.next); wipe(S.again, sizeof S.again); }
static void close_now(void) {
    plat_crypt_free(S.job);
    disk_info_free(S.disk);
    wipe(&S, sizeof S);
}
bool dk_bl_open(void) { return S.show != E_NONE; }
void dk_bl_free(void) { if (S.show) close_now(); }

static const DiskPartInfo *part(void) { return &S.disk->parts[S.part]; }

const char *dk_bl_why(const DiskInfo *d, const DiskPartInfo *p) {
    if (!p) return "Select a drive first.";
    if (p->kind != DISK_PART_DATA && !p->encrypted) return "Select a drive with files first.";
    return d->offline ? "The disk is offline." : NULL;
}
bool dk_bl_cmd(void) {
    const DiskInfo *d = dk_disk();
    const DiskPartInfo *p = dk_part();
    const char *why = !d ? "Select a disk first." : dk_bl_why(d, p);
    if (why) { app_toast("%s", why); return false; }
    close_now();
    S.disk = disk_info_copy(d);
    if (!S.disk) return false;
    for (int i = 0; i < d->n_parts; i++) if (d->parts[i].start == p->start) S.part = i;
    disk_part_title(p, S.title, sizeof S.title);
    S.at = bare_time();
    S.show = !p->encrypted ? E_PLAIN : p->locked ? E_LOCKED : E_OPEN;
    return true;
}

static void start(PlatCryptStep step) {
    S.error[0] = S.more[0] = 0;
    if (dk_sample()) { snprintf(S.error, sizeof S.error, "This is sample data. Nothing changes."); return; }
    S.step = step;
    S.job = plat_crypt_start(S.disk, S.part, step, step == PLAT_CRYPT_LOCK ? NULL : S.pass, step == PLAT_CRYPT_PASSWORD ? S.next : NULL, app_wake);
    if (!S.job) snprintf(S.error, sizeof S.error, "Couldn't start. Nothing changed.");
}

static const char *fail_text(const char *code) {
    if (!strcmp(code, "password")) return strcmp(part()->crypt, "BitLocker") ? "That isn't the password of this drive." : "That isn't the password or the recovery key of this drive.";
    if (!strcmp(code, "weak")) return "Use at least 8 characters.";
    if (!strcmp(code, "in_use")) return "An app uses a file on this drive. Close it, then try again.";
    if (!strcmp(code, "identity")) return "This drive changed since the list. Close this and select it again.";
    if (!strcmp(code, "locked")) return "The running system uses this drive, so it stays open.";
    if (!strcmp(code, "denied")) return "Nothing changed, because you don't have permission for this.";
    if (!strcmp(code, "cancelled")) return "Nothing changed, because the password request was closed.";
    if (!strcmp(code, "unsupported")) return "This system can't do this with this drive.";
    return "The system didn't take the change.";
}

static void take(void) {
    const char *code = "", *message = "";
    if (!S.job || !plat_crypt_done(S.job, &code, &message)) return;
    bool done = !code[0], mount = !strcmp(code, "mount");
    if (done || mount) {
        if (mount) app_toast("%s is unlocked, but it couldn't be mounted.", S.title);
        else if (S.step == PLAT_CRYPT_UNLOCK) app_toast("%s is unlocked.", S.title);
        else if (S.step == PLAT_CRYPT_LOCK) app_toast("%s is locked.", S.title);
        else app_toast("The password of %s is changed.", S.title);
        dk_refresh();
        if (S.step != PLAT_CRYPT_PASSWORD) { close_now(); return; }
        S.show = E_OPEN;
        S.at = bare_time();
        wipe_fields();
    } else {
        snprintf(S.error, sizeof S.error, "%s", fail_text(code));
        snprintf(S.more, sizeof S.more, "%s", !strcmp(code, "password") || !strcmp(code, "cancelled") || !strcmp(code, "weak") ? "" : message);
    }
    plat_crypt_free(S.job);
    S.job = NULL;
}

static void secret_field(const char *id, const char *name, char *buf, size_t cap, bool first, bool *sent) {
    BareBox b = dk_field_box();
    bare_column(.width = BARE_GROW, .gap = 5) {
        dk_label(name);
        BareState f = bare_input(buf, cap, .id = bare_id(id), .style = &b, .width = BARE_GROW, .caret = L.accent, .label = name, .password = true);
        if (first && !buf[0] && bare_time() - S.at < 0.1) bare_focus(bare_id(id));
        if (f.changed) S.error[0] = S.more[0] = 0;
        if (sent && f.submitted) *sent = true;
    }
}

/* The sheet Format of this partition, with "Encrypt with a password" on. */
static void open_format(void) {
    uint64_t at = part()->start;
    const DiskInfo *d = dk_disk();
    const DiskPartInfo *p = dk_part();
    bool same = d && p && p->start == at && disk_same(d, S.disk);
    close_now();
    if (!same) { app_toast("This drive changed since the list. Select it again."); return; }
    dk_format_encrypted();
}

void dk_bl_sheet(bool esc) {
    take();
    if (!S.show) return;
    bool close = false, armed = bare_time() - S.at > 0.25, sent = false, format = false, busy = S.job != NULL;
    bool bitlocker = !strcmp(part()->crypt, "BitLocker");
    int go = -1;
    if (esc) close = true;      /* a job in work goes on to its end */
    SHEET("bl_sheet", "Encryption", 500) {
        bare_row(.width = BARE_GROW, .gap = 11, .align = BARE_CENTER) {
            ui_icon(IC_LOCK, 18, L.accent);
            bare_column(.width = BARE_GROW, .gap = 2, .clip = true) { text("Encryption", 17, L.text, true); text(S.title, 12.5f, L.muted, false); }
        }
        if (S.show == E_LOCKED) {
            para(bitlocker ? "BitLocker locked this drive. Enter its password, or its recovery key of 48 digits." : "This drive is locked. Enter its password.", L.text);
            secret_field("bl_secret", bitlocker ? "Password or recovery key" : "Password", S.pass, sizeof S.pass, true, &sent);
            if (sent && S.pass[0] && !busy) go = PLAT_CRYPT_UNLOCK;
        } else if (S.show == E_OPEN) {
            text("This drive is unlocked", 14.5f, L.text, true);
            para(part()->system ? "The running system uses this drive, so it stays unlocked." : "Lock it, and nobody can read its files without the password.", L.text);
        } else if (S.show == E_CHANGE) {
            para("The new password replaces the old one. A lost password can't be replaced, so nobody can open the drive again.", L.text);
            secret_field("bl_old", "Old password", S.pass, sizeof S.pass, true, NULL);
            secret_field("bl_pass", "New password", S.next, sizeof S.next, false, NULL);
            secret_field("bl_again", "Again", S.again, sizeof S.again, false, &sent);
        } else para("This drive isn't encrypted. A drive gets encryption when you format it, which erases its files.", L.text);
        if (S.error[0]) bare_column(.width = BARE_GROW, .gap = 3) { para(S.error, L.danger); if (S.more[0]) para(S.more, L.muted); }
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            bare_row(.width = BARE_GROW) if (busy) dk_label("Working" ELL);
            if (S.show == E_CHANGE) { if (ui_button(BARE_ID("bl_back"), 0, "Back", !busy, false).clicked && armed) { S.show = E_OPEN; S.at = bare_time(); S.error[0] = 0; wipe_fields(); } }
            else if (ui_button(BARE_ID("bl_close"), 0, "Close", true, false).clicked) close = true;
            if (S.show == E_LOCKED && ui_button(BARE_ID("bl_unlock"), 0, "Unlock", !busy && S.pass[0], true).clicked && armed) go = PLAT_CRYPT_UNLOCK;
            if (S.show == E_OPEN && !bitlocker && !S.disk->read_only && ui_button(BARE_ID("bl_change"), 0, "Change password" ELL, !busy, false).clicked && armed) { S.show = E_CHANGE; S.at = bare_time(); S.error[0] = 0; }
            if (S.show == E_OPEN && ui_button(BARE_ID("bl_lock"), 0, "Lock", !busy && !part()->system, true).clicked && armed) go = PLAT_CRYPT_LOCK;
            if (S.show == E_CHANGE) {
                bool full = S.pass[0] && S.next[0] && S.again[0];
                if ((ui_button(BARE_ID("bl_set"), 0, "Change", !busy && full, true).clicked && armed) || (sent && full && !busy)) {
                    if (strcmp(S.next, S.again)) snprintf(S.error, sizeof S.error, "The passwords are different.");
                    else if (!disk_password_ok(S.next)) snprintf(S.error, sizeof S.error, "Use at least 8 characters.");
                    else go = PLAT_CRYPT_PASSWORD;
                }
            }
            if (S.show == E_PLAIN && ui_button(BARE_ID("bl_format"), 0, "Format" ELL, !S.disk->read_only, true).clicked && armed) format = true;
        }
    }
    if (go >= 0) start((PlatCryptStep)go);
    else if (format) open_format();
    else if (close) close_now();
}
#endif
