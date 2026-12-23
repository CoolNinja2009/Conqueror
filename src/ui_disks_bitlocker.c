/* ui_disks_bitlocker.c: the sheet BitLocker of a drive (docs/plans/m24-disk-suite.md, features 199 and 200). Windows only.
 *
 * Unlock and lock, turn on and off, a pause for the drive of Windows, and the recovery key. The work is in the request `care` of the session
 * (plat/win/disks_bitlocker.c). A drive gets a recovery key first, the user saves it outside the drive, and only then Windows encrypts. The
 * words are in docs/notes/m24-disks-wording.md. */
#include "ui_disks_int.h"

#ifdef _WIN32
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disk_images.h"
#include "disks_doc.h"
#include "ui_commands.h"
#include "util.h"

#define text(...) dk_text(__VA_ARGS__)
#define para(...) dk_para(__VA_ARGS__)

typedef enum Show { B_NONE = 0, B_ASK, B_LOCKED, B_STATE, B_NEW_KEY, B_KEYS, B_OFF_ASK } Show;
typedef enum Work { W_NONE = 0, W_READ, W_KEY, W_UNLOCK, W_LOCK, W_PREPARE, W_CANCEL, W_ENCRYPT, W_DECRYPT, W_PAUSE, W_RESUME } Work;
static const char *const steps[] = { "", "read", "key", "unlock", "lock", "prepare", "cancel", "encrypt", "decrypt", "pause", "resume" };

static struct {
    Show show;
    DiskInfo *disk;
    int part;
    DiskRead *read;
    Work work;
    double at, next;
    char title[200], mount[260];
    char state[16], kind[12];                /* "off", "on", "encrypting", "decrypting", "locked"; "windows", "fixed", "removable" */
    int percent;
    bool known, stands, protects, restart, tpm, password;
    int n_keys;
    struct { char id[64], key[64]; } key[8];
    char pass[256], again[256], secret[256], error[300], more[300];
    bool full, saved, changed;
} S;

static void wipe(void *p, size_t n) { volatile char *v = p; while (n--) *v++ = 0; }
static void close_now(void) {
    bool changed = S.changed;
    disk_read_free(S.read);
    disk_info_free(S.disk);
    wipe(&S, sizeof S);
    if (changed) dk_refresh();
}
bool dk_bl_open(void) { return S.show != B_NONE; }
void dk_bl_free(void) { if (S.show) close_now(); }

static void start(Work w) {
    static const bool secret[] = { [W_UNLOCK] = true, [W_ENCRYPT] = true, [W_RESUME] = false };
    const char *word = w == W_UNLOCK ? S.secret : S.pass;
    char *q = secret[w] && word[0] ? image_quote(word) : NULL;
    size_t n = (q ? strlen(q) : 0) + 200;
    char *a = malloc(n);
    S.error[0] = S.more[0] = 0;
    disk_read_free(S.read);
    S.read = NULL;
    if (a && (q || !secret[w] || !word[0])) {
        int k = snprintf(a, n, "{\"do\":\"bitlocker\",\"step\":\"%s\"%s%s", steps[w], q ? ",\"secret\":" : "", q ? q : "");
        if (w == W_ENCRYPT) k += snprintf(a + k, n - (size_t)k, ",\"id\":\"%s\",\"full\":%s", S.key[0].id, S.full ? "true" : "false");
        snprintf(a + k, n - (size_t)k, "}");
        S.read = dk_read("care", S.disk, &S.disk->parts[S.part], a, true);
    }
    if (a) wipe(a, strlen(a));
    if (q) wipe(q, strlen(q));
    free(a);
    free(q);
    S.work = S.read ? w : W_NONE;
    if (!S.read) snprintf(S.error, sizeof S.error, "Couldn't start. Nothing changed.");
}

static const char *fail_text(const char *code, const char *message) {
    if (!strcmp(code, "password")) return "That isn't the password or the recovery key of this drive.";
    if (!strcmp(code, "weak")) return "Windows didn't take this password. Use at least 8 characters.";
    if (!strcmp(code, "cancelled")) return "Nothing changed, because Windows didn't get your permission.";
    if (!strcmp(code, "in_use") || (!strcmp(code, "denied") && S.work == W_LOCK)) return "An app uses a file on this drive. Close it, then try again.";
    if (!strcmp(code, "unsupported")) return S.work == W_ENCRYPT || S.work == W_PREPARE ? "This PC can't turn on BitLocker for this drive. It needs Windows Pro, and a TPM for the drive of Windows." : "BitLocker isn't available for this drive.";
    if (!strcmp(code, "identity")) return "This isn't the disk that was in the list. Refresh the disks.";
    if (!strcmp(code, "busy")) return strstr(message, "job") ? "Another disk job is running. Wait until it finishes." : "Another task of this disk is running. Wait until it finishes.";
    if (!strcmp(code, "changed")) return "BitLocker changed on this drive in the meantime. Open this again.";
    if (!strcmp(code, "check") && S.work == W_RESUME) return "This drive has no recovery key and no password, so a fault of the TPM would lock you out. Add a recovery key in the settings of Windows first.";
    if (!strcmp(code, "check") && S.work == W_LOCK) return "This drive has no password and no recovery key, so you couldn't unlock it again.";
    return S.work == W_READ ? "Windows doesn't tell the state of BitLocker." : "Windows didn't take the change.";
}
static bool is(const JsonNode *o, const char *k) { const JsonNode *x = json_get(o, k); return x && x->type == JSON_TRUE; }
static void take_state(const JsonNode *o) {
    const char *s = json_get_str(o, "state"), *d = json_get_str(o, "drive");
    const JsonNode *k = json_get(o, "keys");
    snprintf(S.state, sizeof S.state, "%s", s ? s : "");
    snprintf(S.kind, sizeof S.kind, "%s", d ? d : "");
    S.percent = (int)json_get_num(o, "percent", 0);
    S.stands = is(o, "stands"); S.protects = is(o, "protects"); S.restart = is(o, "restart"); S.tpm = is(o, "tpm"); S.password = is(o, "password");
    S.known = true;
    wipe(S.key, sizeof S.key);
    S.n_keys = 0;
    for (k = k && k->type == JSON_ARRAY ? k->child : NULL; k && S.n_keys < 8; k = k->next, S.n_keys++) {
        const char *id = json_get_str(k, "id"), *key = json_get_str(k, "key");
        snprintf(S.key[S.n_keys].id, sizeof S.key[0].id, "%s", id ? id : "");
        snprintf(S.key[S.n_keys].key, sizeof S.key[0].key, "%s", key ? key : "");
    }
}

static void drop_keys(void) { wipe(S.key, sizeof S.key); S.n_keys = 0; }

static void take(void) {
    DiskReadInfo i;
    if (!S.read) {
        /* Windows encrypts on its own. The sheet only looks */
        if (S.show == B_STATE && (!strcmp(S.state, "encrypting") || !strcmp(S.state, "decrypting")) && dk_write_rights()) {
            if (bare_time() > S.next) start(W_READ); else bare_wake_in(1.0f);
        }
        return;
    }
    disk_read_info(S.read, &i);
    if (i.state < DISK_READ_DONE) return;
    Work w = S.work;
    S.next = bare_time() + 3;
    if (i.state == DISK_READ_DONE) {
        take_state(disk_read_result(S.read));
        bool locked = !strcmp(S.state, "locked");
        if (w != W_READ && w != W_KEY && w != W_PREPARE && w != W_CANCEL) S.changed = true;
        S.show = w == W_PREPARE ? B_NEW_KEY : w == W_KEY ? B_KEYS : locked ? B_LOCKED : B_STATE;
        if (w == W_UNLOCK) { wipe(S.secret, sizeof S.secret); app_toast("%s is unlocked.", S.title); }
        if (w == W_LOCK) app_toast("%s is locked.", S.title);
        if (w == W_ENCRYPT) { wipe(S.pass, sizeof S.pass); wipe(S.again, sizeof S.again); }
        if (w == W_PREPARE) {
            S.saved = false;
            /* no key on the screen: then the user can't save it, and the drive must not encrypt */
            if (S.n_keys != 1 || !S.key[0].key[0]) { drop_keys(); S.show = B_STATE; snprintf(S.error, sizeof S.error, "Windows gave no recovery key. Nothing changed."); }
        }
        if (w != W_READ) S.at = bare_time();
    } else {
        snprintf(S.error, sizeof S.error, "%s", fail_text(i.code, i.message));
        snprintf(S.more, sizeof S.more, "%s", !strcmp(i.code, "password") || !strcmp(i.code, "cancelled") ? "" : i.message);
        S.next = bare_time() + 30;
        /* The remove of the key failed, for example because the session ended. The key opens nothing on a drive that isn't encrypted, and the next
         * start removes it. The sheet must not stay open for it. */
        if (w == W_CANCEL && S.show == B_NEW_KEY) { drop_keys(); S.show = B_STATE; S.at = bare_time(); }
    }
    disk_read_free(S.read);
    S.read = NULL;
    S.work = W_NONE;
    if (w == W_UNLOCK && i.state == DISK_READ_DONE) close_now();      /* the drive is open; there is nothing more to do here */
}

const char *dk_bl_why(const DiskInfo *d, const DiskPartInfo *p) {
    if (!p) return "Select a drive first.";
    if (p->kind != DISK_PART_DATA || (!p->locked && !p->mount[0])) return "Select a drive that you can open first.";
    return d->read_only || d->offline ? "The disk is read-only or offline." : NULL;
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
    snprintf(S.mount, sizeof S.mount, "%s", p->mount);
    S.at = bare_time();
    S.show = p->locked ? B_LOCKED : dk_write_rights() ? B_STATE : B_ASK;
    if (S.show == B_STATE) start(W_READ);
    return true;
}

/* A recovery key is long, so the user can see its digits. A password never shows. */
static bool is_key_text(const char *s) { return strlen(s) >= 40 && !s[strspn(s, "0123456789- ")]; }

static void secret_field(const char *id, const char *name, char *buf, size_t cap, bool hide, bool first, bool *sent) {
    BareBox b = dk_field_box();
    bare_column(.width = BARE_GROW, .gap = 5) {
        dk_label(name);
        BareState f = bare_input(buf, cap, .id = bare_id(id), .style = &b, .width = BARE_GROW, .caret = L.accent, .label = name, .password = hide);
        if (first && !buf[0] && bare_time() - S.at < 0.1) bare_focus(bare_id(id));
        if (sent && f.submitted) *sent = true;
    }
}

static void key_doc(DiskDoc *d) {
    doc_head(d, "BitLocker recovery key");
    doc_fact(d, DOC_PLAIN, "Drive", "%s", S.title);
    for (int i = 0; i < S.n_keys; i++) {
        doc_fact(d, DOC_PLAIN, "Key ID", "%s", S.key[i].id);
        doc_fact(d, DOC_PLAIN, "Recovery key", "%s", S.key[i].key);
    }
    doc_note(d, DOC_PLAIN, "Anyone with this key can open the drive. Keep it in a safe place, not on the drive itself.");
}
static void key_box(void) {
    for (int i = 0; i < S.n_keys; i++) bare_column(.id = BARE_IDI("bl_key", (uint32_t)i), .width = BARE_GROW, .padding = 12, .gap = 5, .radius = L.liquid ? 12.0f : 5.0f, .color = L.field, .a11y = { .role = BARE_ROLE_GROUP, .label = "Recovery key" }) {
        bare_row(.width = BARE_GROW, .clip = true) bare_text(S.key[i].key, .font = app.font, .size = 13, .color = L.text);
        bare_row(.width = BARE_GROW, .clip = true) text(S.key[i].id, 12, L.muted, false);
    }
}
static void key_buttons(void) {
    if (ui_button(BARE_ID("bl_copy"), IC_COPY, "Copy", S.n_keys > 0, false).clicked) {
        char all[1200] = "";
        for (int i = 0; i < S.n_keys; i++) { size_t n = strlen(all); snprintf(all + n, sizeof all - n, "%s\r\n%s\r\n", S.key[i].id, S.key[i].key); }
        bare_set_clipboard(all);
        wipe(all, sizeof all);
        app_toast("Copied");
    }
    if (ui_button(BARE_ID("bl_save"), 0xE74E, "Save" ELL, S.n_keys > 0, false).clicked) {
        DiskDoc d = { 0 };
        char name[260];
        key_doc(&d);
        snprintf(name, sizeof name, "BitLocker recovery key of %.150s", S.title);
        dk_save_doc_away(&d, name, DOC_TEXT, S.mount);
        for (int i = 0; i < d.n; i++) for (int k = 0; k < d.line[i].n; k++) wipe(d.line[i].cell[k], strlen(d.line[i].cell[k]));
        doc_clear(&d);
    }
}

static const char *state_line(void) {
    static char t[200];
    bool windows = !strcmp(S.kind, "windows");
    if (!S.known) return "Reading" ELL;
    if (S.restart) return "BitLocker starts with the next restart";
    if (!strcmp(S.state, "off")) return "BitLocker is off";
    if (!strcmp(S.state, "on")) return S.protects ? "BitLocker is on" : "BitLocker is paused";
    if (!strcmp(S.state, "encrypting") || !strcmp(S.state, "decrypting")) { snprintf(t, sizeof t, "%s: %d%%%s", S.state[0] == 'e' ? "Encrypting" : "Decrypting", S.percent, S.stands ? ", stopped" : ""); return t; }
    return windows ? "BitLocker of the drive of Windows" : "BitLocker";
}

void dk_bl_sheet(bool esc) {
    bool close = false, armed = bare_time() - S.at > 0.25, sent = false;
    Work go = W_NONE;
    take();
    if (!S.show) return;
    bool busy = S.read != NULL, look = S.work == W_READ && S.known, windows = !strcmp(S.kind, "windows");      /* look: the sheet reads the percent again */
    uint32_t shield = dk_write_rights() ? 0 : IC_SHIELD;
    if (look) busy = false;
    if (esc && !busy) { if (S.show == B_NEW_KEY) go = W_CANCEL; else close = true; }      /* no key stays on a drive that isn't encrypted */
    SHEET("bl_sheet", "BitLocker", 500) {
        bare_row(.width = BARE_GROW, .gap = 11, .align = BARE_CENTER) {
            ui_icon(IC_LOCK, 18, L.accent);
            bare_column(.width = BARE_GROW, .gap = 2, .clip = true) { text("BitLocker", 17, L.text, true); text(S.title, 12.5f, L.muted, false); }
        }
        if (S.show == B_ASK) para("BitLocker encrypts a drive, so nobody can read its files without the password or the key. Windows shows its state only to an administrator.", L.text);
        else if (S.show == B_LOCKED) {
            para("This drive is locked. Enter its password, or its recovery key of 48 digits.", L.text);
            secret_field("bl_secret", "Password or recovery key", S.secret, sizeof S.secret, S.secret[0] && !is_key_text(S.secret), true, &sent);
            for (int i = 0; i < S.n_keys; i++) { char t[120]; snprintf(t, sizeof t, "ID of the recovery key: %s", S.key[i].id); dk_label(t); }
            if (sent && S.secret[0] && !busy) go = W_UNLOCK;
        } else if (S.show == B_NEW_KEY) {
            para("Save this recovery key first. If you forget the password or the PC breaks, this is the only way to your files. Nobody can make a new one, also not Microsoft.", L.text);
            key_box();
            bare_row(.gap = 8) key_buttons();
            dk_check(BARE_ID("bl_saved"), "I saved the recovery key outside this drive", &S.saved);
        } else if (S.show == B_KEYS) {
            para(S.n_keys ? "Anyone with this key can open the drive." : "This drive has no recovery key.", L.text);
            key_box();
            bare_row(.gap = 8) key_buttons();
        } else if (S.show == B_OFF_ASK) para("Windows decrypts the full drive. This can take hours, and you can use the drive meanwhile. After it, anyone who has the disk can read its files.", L.text);
        else {
            bool moves = !strcmp(S.state, "encrypting") || !strcmp(S.state, "decrypting");
            text(state_line(), 14.5f, L.text, true);
            if (moves) {
                bare_row(.width = BARE_GROW, .height = 8, .radius = 4, .clip = true, .color = dk_well(), .a11y = { .role = BARE_ROLE_IMAGE, .label = state_line() })
                    bare_box(.width = (float)S.percent * 4.5f, .height = BARE_GROW, .color = L.accent);
                para("You can close this and use the drive. Windows goes on, also after a restart.", L.muted);
            } else if (S.restart) para("Restart this PC. Windows first tests that the TPM can open the drive. Then it encrypts, and you can use the PC meanwhile.", L.text);
            else if (S.known && !strcmp(S.state, "off")) {
                para(windows ? "The TPM of this PC keeps the key, so Windows starts as before. In another PC, nobody can read the drive without the recovery key."
                             : "The drive asks for a password in each PC. Nobody can read its files without it.", L.text);
                if (!windows) { secret_field("bl_pass", "New password", S.pass, sizeof S.pass, true, true, NULL); secret_field("bl_again", "Again", S.again, sizeof S.again, true, false, NULL); }
                bare_column(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "What to encrypt" }) {
                    if (dk_choice(BARE_ID("bl_used"), IC_CHECK, "Only the used space", "Fast. For a new drive", !S.full, true)) S.full = false;
                    if (dk_choice(BARE_ID("bl_full"), IC_DRIVE, "The full drive", "For a drive that had files before", S.full, true)) S.full = true;
                }
            } else if (S.known) {
                char t[300];
                snprintf(t, sizeof t, "Opens with: %s%s%s%s%s", S.tpm ? "the TPM of this PC" : "", S.tpm && (S.password || S.n_keys) ? ", " : "", S.password ? "a password" : "", S.password && S.n_keys ? ", " : "", S.n_keys ? "a recovery key" : "");
                para(t, L.text);
                if (!S.protects) para("The files are encrypted, but the key is open until you turn the protection on again.", L.warn);
                bare_row(.width = BARE_GROW, .gap = 8) {
                    if (ui_button(BARE_ID("bl_show"), shield, "Recovery key", !busy, false).clicked && armed) go = W_KEY;
                    if (!S.protects) { if (ui_button(BARE_ID("bl_resume"), shield, "Protect again", !busy, false).clicked && armed) go = W_RESUME; }
                    else if (windows && ui_button(BARE_ID("bl_pause"), shield, "Pause until restart", !busy, false).clicked && armed) go = W_PAUSE;
                    if (ui_button(BARE_ID("bl_off"), 0, "Turn off" ELL, !busy, false).clicked && armed) { S.show = B_OFF_ASK; S.at = bare_time(); }
                }
            }
        }
        if (S.error[0]) bare_column(.width = BARE_GROW, .gap = 3) { para(S.error, L.danger); if (S.more[0]) para(S.more, L.muted); }
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            bare_row(.width = BARE_GROW) if (busy) dk_label(S.work == W_READ ? "Reading" ELL : "Working" ELL);
            bool off = S.show == B_STATE && S.known && !strcmp(S.state, "off") && !S.restart, first = S.show == B_STATE && !off && strcmp(S.state, "on");
            if (S.show == B_NEW_KEY) { if (ui_button(BARE_ID("bl_no"), 0, "Cancel", !busy, false).clicked && armed) go = W_CANCEL; }
            else if (S.show == B_KEYS || S.show == B_OFF_ASK) { if (ui_button(BARE_ID("bl_back"), 0, "Back", !busy, S.show == B_KEYS).clicked && armed) { for (int i = 0; i < 8; i++) wipe(S.key[i].key, sizeof S.key[i].key); S.error[0] = S.more[0] = 0; S.show = B_STATE; S.at = bare_time(); } }
            else if (ui_button(BARE_ID("bl_close"), 0, first || !strcmp(S.state, "on") ? "Close" : "Cancel", !busy, first).clicked) close = true;
            if (S.show == B_ASK && ui_button(BARE_ID("bl_read"), IC_SHIELD, "Show state", !busy, true).clicked && armed) go = W_READ;
            if (S.show == B_LOCKED && ui_button(BARE_ID("bl_unlock"), shield, "Unlock", !busy && S.secret[0], true).clicked && armed) go = W_UNLOCK;
            if (S.show == B_NEW_KEY && ui_button(BARE_ID("bl_go"), shield, "Encrypt", !busy && S.saved && S.key[0].key[0], true).clicked && armed) go = W_ENCRYPT;
            if (S.show == B_OFF_ASK && ui_button(BARE_ID("bl_dec"), shield, "Decrypt", !busy, true).clicked && armed) go = W_DECRYPT;
            if (S.show == B_STATE && S.restart && ui_button(BARE_ID("bl_undo"), shield, "Don't encrypt", !busy, false).clicked && armed) go = W_CANCEL;
            if (off && ui_button(BARE_ID("bl_on"), shield, "Continue", !busy && (windows || (S.pass[0] && S.again[0])), true).clicked && armed) {
                if (!windows && strcmp(S.pass, S.again)) snprintf(S.error, sizeof S.error, "The passwords are different.");
                else if (!windows && strlen(S.pass) < 8) snprintf(S.error, sizeof S.error, "Use at least 8 characters.");
                else go = W_PREPARE;
            }
            if (S.show == B_STATE && !strcmp(S.state, "on") && !windows && ui_button(BARE_ID("bl_lock"), shield, "Lock", !busy, true).clicked && armed) go = W_LOCK;
        }
    }
    if (go) start(go);
    else if (close) close_now();
}
#else
bool dk_bl_open(void) { return false; }
void dk_bl_free(void) {}
bool dk_bl_cmd(void) { app_toast("This isn't available on this system."); return false; }
void dk_bl_sheet(bool esc) { (void)esc; }
const char *dk_bl_why(const DiskInfo *d, const DiskPartInfo *p) { (void)d; (void)p; return "This isn't available on this system."; }
#endif
