/* ui_disks_recover.c: the rescue of a damaged disk into an image, and the search for lost partitions and lost files (docs/plans/m24-disk-suite.md,
 * stage 6). Both only read the disk. The model is disk_found.c. The words are in docs/notes/m24-disks-wording.md.
 *
 * A rescue can take days, so its sheet hides, and a card on each page of the view shows it. The search has one sheet with four steps: what to
 * search, the search, the list of files with a preview, and the copy of the marked files to another disk. */
#include "ui_disks_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "copy_jobs.h"
#include "disk_found.h"
#include "plugins.h"
#include "ui_commands.h"
#include "util.h"

#define text(...) dk_text(__VA_ARGS__)
#define para(...) dk_para(__VA_ARGS__)

enum { MAP = 600, ROW = 30, LOST = 64, PEEK = 40960 };
typedef enum Step { R_NONE = 0, R_CHOOSE, R_RUN, R_END } Step;
typedef enum Find { F_NONE = 0, F_CHOOSE, F_SCAN, F_LIST, F_SAVE, F_END } Find;
typedef enum How { HOW_DELETED = 0, HOW_ALL, HOW_TYPES } How;

static struct {                          /* the rescue */
    Step step;
    DiskInfo *disk;                      /* a copy: the list can change */
    int part;                            /* a place in disk->parts, -1: the full disk */
    RescueAsk a;
    char dir[2048], name[200], folders[1100];      /* folders: the ones that come first */
    DiskRead *read;
    DiskReadInfo i;
    char map[4097], state[16], end[500], error[400], message[300];
    int celsius;
    RescueEnd e;
    bool hidden, paused, stop, more, good, again;
    double at;
    DiskRead *report;                    /* the files in the image that have a bad place */
    DiskDoc hit;
    char hits[300];
    bool show;
} S;

static struct {                          /* the search */
    Find step;
    DiskInfo *disk;
    int part;                            /* a place in disk->parts, -1: a lost partition, -2: nothing is chosen */
    char image[2300], password[128];     /* an image in the place of the disk, or "" */
    ImageInfo *info;                     /* its partitions */
    LostPart lost[LOST]; int n_lost, on_lost;
    uint64_t start, length;              /* what the search reads */
    How how; bool kind[FOUND_OTHER];
    DiskRead *read;                      /* find_partitions, image_info, find_files or recover_files */
    enum { JOB_NOTHING = 0, JOB_INFO, JOB_PARTS, JOB_FILES, JOB_SAVE } work;
    DiskReadInfo i;
    Found f;
    bool dirty, stopped, trim;
    bool halt;                           /* the user stopped the copy: no next part of the list starts */
    double fresh;                        /* the list was sorted at this time */
    int at;                              /* a place in f.view: the file of the preview */
    DiskRead *peek; int peek_of;         /* a place in f.file */
    char *bytes; int n_bytes; BareImage pic; char lines[1600];
    char to[2048], error[400], message[300], end[500];
    bool folders;                        /* keep the folders */
    int next; uint64_t files, saved, bad;
    double opened;
} F;

static struct { bool ask, quit, back; } Q;     /* the window closes */

static uint64_t now_time(void) { return plat_time_now(); }
static void head(const char *s) { text(s, L.font, L.text, true); }
static void failed_box(const char *s, const char *detail) {
    if (!s[0]) return;
    bare_row(.width = BARE_GROW, .gap = 9) { ui_icon(IC_WARN, 14, L.danger); bare_row(.width = BARE_GROW) para(s, L.danger); }
    if (detail && detail[0]) dk_label(detail);
}
static bool folder_pick(char *out, size_t cap) {
    static wchar_t dir[ADDR_MAX];
    if (!shell_pick_folder(NULL, dir, ADDR_MAX)) return false;
    return u8_from_w(out, (int)cap, dir, -1) > 0;
}
static void folder_row(const char *id, char *dir, size_t cap, char *error) {
    bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
        ui_icon(IC_FOLDER, 14, L.muted);
        bare_row(.width = BARE_GROW, .clip = true) text(dir[0] ? dir : "No folder", L.font, dir[0] ? L.text : L.muted, false);
        if (ui_button(bare_id(id), 0, dir[0] ? "Change" ELL : "Choose a folder" ELL, true, false).clicked && folder_pick(dir, cap)) error[0] = 0;
    }
}

/* ---- the rescue ------------------------------------------------------------------------------------------------------------------------ */

static void rescue_free(void) {
    disk_read_free(S.read);
    disk_read_free(S.report);
    if (S.hit.line) dk_doc_forget();
    doc_clear(&S.hit);
    disk_info_free(S.disk);
    memset(&S, 0, sizeof S);
}
/* The image is a file of the user, so this read needs no rights, and the damaged disk rests. */
static void report_start(void) {
    char *q = image_quote(S.a.target), *args = q ? malloc(strlen(q) + 16) : NULL;
    if (args) { sprintf(args, "{\"target\":%s}", q); S.report = dk_read("rescue_report", NULL, NULL, args, false); }
    free(args);
    free(q);
    doc_clear(&S.hit);
    dk_doc_forget();
    snprintf(S.hits, sizeof S.hits, S.report ? "Looking for the files" ELL : "The list couldn't be made. Try again.");
    S.show = true;
}
static void report_frame(void) {
    DiskReadInfo i;
    if (!S.report) return;
    for (JsonNode *o; (o = disk_read_row(S.report)) != NULL; json_free(o)) { rescue_report_row(&S.hit, o); dk_doc_forget(); }
    disk_read_info(S.report, &i);
    if (i.state < DISK_READ_DONE) return;
    if (i.state == DISK_READ_DONE) rescue_report_end(disk_read_result(S.report), S.hits, sizeof S.hits);
    else snprintf(S.hits, sizeof S.hits, "%s", recover_fail_text(i.code, i.message));
    disk_read_free(S.report);
    S.report = NULL;
    bare_announce(S.hits, false);
}
bool dk_rescue_runs(void) { return S.step == R_RUN; }
bool dk_rescue_open(void) { return S.step != R_NONE && !S.hidden; }
/* A change must not write to the disk that a rescue reads, or to the one that gets the image. */
bool dk_rescue_uses(const DiskInfo *d) { return S.step == R_RUN && S.disk && (S.disk->number == d->number || disk_holds(d, S.a.target)); }

static void rescue_open(void) {
    const DiskInfo *d = dk_disk();
    if (S.step == R_RUN) { S.hidden = false; return; }
    if (!d) { app_toast("Select a disk first."); return; }
    rescue_free();
    S.disk = disk_info_copy(d);
    if (!S.disk) return;
    S.part = -1;
    S.a.depth = RESCUE_ALL;
    S.a.cool = true;
    if (dk_sample()) snprintf(S.dir, sizeof S.dir, "%s", "J:" PLAT_SEPS "Rescued");      /* a capture can't use the dialog of the system */
    disk_title(d, S.name, sizeof S.name - 8);
    for (char *c = S.name; *c; c++) if (strchr("/:*?\"<>|", *c) || *c == 0x5C) *c = '_';
    S.step = R_CHOOSE;
    S.at = bare_time();
}

static void rescue_start(void) {
    size_t n = strlen(S.dir);
    S.error[0] = S.message[0] = 0;
    if (!n) { snprintf(S.error, sizeof S.error, "Choose a folder on another disk."); return; }
    if (!S.name[0]) { snprintf(S.error, sizeof S.error, "Give the image a name."); return; }
    if (strpbrk(S.name, "/:*?\"<>|") || strchr(S.name, 0x5C)) { snprintf(S.error, sizeof S.error, "The name has a character that a file name can't have."); return; }
    if (disk_holds(S.disk, S.dir)) { snprintf(S.error, sizeof S.error, "%s", recover_fail_text("same_disk", NULL)); return; }
    snprintf(S.a.target, sizeof S.a.target, "%s%s%s.img", S.dir, plat_is_sep((unsigned char)S.dir[n - 1]) ? "" : PLAT_SEPS, S.name);
    if (!rescue_first(&S.a, S.folders)) { snprintf(S.error, sizeof S.error, "Enter at most 3 folders, with a semicolon between them."); return; }
    char *args = rescue_args(&S.a);
    disk_read_free(S.read);
    S.read = args ? dk_read("rescue", S.disk, S.part >= 0 ? &S.disk->parts[S.part] : NULL, args, true) : NULL;
    free(args);
    if (!S.read) { snprintf(S.error, sizeof S.error, "Couldn't start. Close some apps, then try again."); return; }
    memset(&S.i, 0, sizeof S.i);
    S.map[0] = S.state[0] = 0;
    S.paused = S.stop = false;
    S.step = R_RUN;
    S.at = bare_time();
    bare_announce("The rescue started.", false);
}

static void rescue_frame(void) {
    report_frame();
    if (S.step != R_RUN) return;
    for (JsonNode *o; (o = disk_read_row(S.read)) != NULL; json_free(o)) {
        const char *area = json_get_str(o, "area"), *t;
        if (!area) continue;
        if (!strcmp(area, "map") && (t = json_get_str(o, "cells")) != NULL) snprintf(S.map, sizeof S.map, "%s", t);
        else if (!strcmp(area, "state") && (t = json_get_str(o, "state")) != NULL) { snprintf(S.state, sizeof S.state, "%s", t); S.celsius = (int)json_get_num(o, "celsius", 0); }
    }
    disk_read_info(S.read, &S.i);
    if (S.i.state < DISK_READ_DONE) return;
    S.good = S.again = false;
    if (S.i.state == DISK_READ_DONE) {
        rescue_end_read(&S.e, disk_read_result(S.read));
        rescue_end_text(&S.e, S.end, sizeof S.end);
        S.good = rescue_end_good(&S.e);
        S.again = !S.good;
    } else if (S.i.state == DISK_READ_STOPPED) {
        snprintf(S.end, sizeof S.end, "Stopped. The image keeps what is read, and you can continue later.");
        S.again = true;
    } else {
        snprintf(S.end, sizeof S.end, "%s", recover_fail_text(S.i.code, S.i.message));
        snprintf(S.message, sizeof S.message, "%s", S.i.message);
        S.again = strcmp(S.i.code, "cancelled") != 0;
        if (!S.i.done && strcmp(S.i.code, "io")) {                    /* nothing began: the sheet keeps what the user chose */
            snprintf(S.error, sizeof S.error, "%s", S.end);
            disk_read_free(S.read);
            S.read = NULL;
            S.step = R_CHOOSE;
            S.hidden = false;
            return;
        }
    }
    disk_read_free(S.read);
    S.read = NULL;
    S.step = R_END;
    S.at = bare_time();
    bare_announce(S.end, false);
    if (S.hidden && !ui_disks_shown()) { app_toast("%s", S.end); app.toast_cmd = UC_DISKS_RESCUE; app.toast_cmd_label = "Show"; }
    S.hidden = false;
}

static const char *rescue_word(void) {
    if (S.i.state == DISK_READ_ASKING) return "Waiting for permission" ELL;
    if (S.stop) return "Stopping" ELL;
    if (!strcmp(S.state, "no_answer")) return "The disk doesn't answer. Waiting" ELL;
    if (!strcmp(S.state, "hot")) return "Paused, because the disk is hot";
    if (!strcmp(S.state, "rest")) return "A short rest for the disk";
    if (S.paused) return "Paused";
    if (!strcmp(S.i.phase, "files")) return "Reading the list of files";
    if (!strcmp(S.i.phase, "trim") || !strcmp(S.i.phase, "scrape")) return "Reading around the bad places";
    if (!strcmp(S.i.phase, "retry")) return "Trying the bad places again";
    return "Reading the good parts";
}
static void rescue_line(char *out, size_t cap) {
    char a[32], b[32], left[60];
    out[0] = 0;
    if (!S.i.total) return;
    disk_size_text(S.i.rescued ? S.i.rescued : S.i.done, a, sizeof a);
    disk_size_text(S.i.total, b, sizeof b);
    snprintf(out, cap, "%s of %s", a, b);
    if (S.paused) return;
    if (S.i.rate) { disk_size_text(S.i.rate, a, sizeof a); snprintf(left, sizeof left, "%s/s", a); dk_join(out, cap, left); }
    copy_left_text(S.i.left_ms, left, sizeof left);
    if (left[0]) dk_join(out, cap, left);
}
/* The disk as a strip. Red: can't be read. Amber: not finished. Dark: not tried. A cell keeps its worst state, so a bad place always shows. */
static void map_strip(float w) {
    int n = (int)strlen(S.map);
    if (!n) return;
    bare_row(.id = BARE_ID("dr_map"), .width = BARE_GROW, .height = 26, .radius = 4, .clip = true, .color = dk_well(), .a11y = { .role = BARE_ROLE_IMAGE, .label = "Map of the disk" }) {
        for (int i = 0; i < n;) {
            int k = i + 1;
            while (k < n && S.map[k] == S.map[i]) k++;
            char c = S.map[i];
            bare_box(.width = w * (float)(k - i) / (float)n, .height = BARE_GROW, .color = c == '+' ? dk_alpha(L.accent, 150) : c == '-' ? L.danger : c == '*' || c == '/' ? L.warn : BARE_CLEAR);
            i = k;
        }
    }
    bare_row(.gap = 16) {
        static const char *const names[] = { "Read", "Can't be read", "Not finished", "Not tried" };
        const BareColor c[] = { dk_alpha(L.accent, 150), L.danger, L.warn, L.field };
        for (int i = 0; i < 4; i++) bare_row(.gap = 6, .align = BARE_CENTER) { bare_box(.width = 10, .height = 10, .radius = 2, .color = c[i], .border = i == 3 ? 1.0f : 0, .border_color = L.edge); text(names[i], 12, L.muted, false); }
    }
}
static void rescue_numbers(void) {
    char t[300], a[32], b[32];
    disk_size_text(S.i.bad, a, sizeof a);
    disk_size_text(S.i.failed, b, sizeof b);
    snprintf(t, sizeof t, "%s can't be read" DOT "%s not finished" DOT "%llu read errors", a, b, (unsigned long long)S.i.errors);
    text(t, 12.5f, S.i.bad || S.i.failed ? L.text : L.muted, false);
}
static void rescue_buttons(int k) {
    bool can = S.i.state == DISK_READ_RUNNING && !S.stop;
    if (ui_button(BARE_IDI("dr_pause", (uint32_t)k), S.paused ? IC_PLAY : 0xE769, S.paused ? "Continue" : "Pause", can, false).clicked) { S.paused = !S.paused; disk_read_say(S.read, S.paused ? "pause" : "resume", 0); }
    if (ui_button(BARE_IDI("dr_stop", (uint32_t)k), 0, "Stop", can, false).clicked) { S.stop = true; disk_read_stop(S.read); }
}
static float part_done(void) { return S.i.total ? (float)((double)(S.i.rescued ? S.i.rescued : S.i.done) / (double)S.i.total) : 0; }

void dk_rescue_card(void) {
    char t[300];
    if (S.step != R_RUN || !S.hidden) return;
    rescue_line(t, sizeof t);
    bare_column(.id = BARE_ID("dr_card"), .width = BARE_GROW, .padding = 14, .gap = 8, .radius = L.liquid ? 16.0f : 6.0f, .color = L.field, .border = 1, .border_color = app.high_contrast ? L.edge : BARE_CLEAR,
                .a11y = { .role = BARE_ROLE_GROUP, .label = "Rescue" }) {
        dk_tank(part_done(), rescue_word(), t, "");
        bare_row(.width = BARE_GROW, .gap = 8) {
            bare_box(.width = BARE_GROW, .height = 1);
            rescue_buttons(1);
            if (ui_button(BARE_ID("dr_show"), 0, "Show", true, false).clicked) S.hidden = false;
        }
    }
}

static const char *what_chip(int i, char *b, size_t cap) {
    if (!i) return "Full disk";
    disk_part_title(&S.disk->parts[i - 1], b, cap);
    return b;
}
static const char *depth_line(RescueDepth d) {
    return d == RESCUE_QUICK ? "Reads the good parts and jumps over the bad ones. Use it when the disk can stop soon." : d == RESCUE_CAREFUL ? "Also reads up to the edge of each bad place." : "Also reads each sector of the bad places, and tries them again. This can take days.";
}

void dk_rescue_sheet(bool esc) {
    bool close = false, start = false, files = false, armed = bare_time() - S.at > 0.25, go = armed && bare_key_pressed(BARE_KEY_ENTER);
    char t[500];
    if (esc) { if (S.step == R_RUN) { S.hidden = true; return; } close = true; }
    SHEET("dr_sheet", "Rescue a damaged disk", 640) {
        bare_row(.gap = 12, .align = BARE_CENTER) { ui_icon(IC_DRIVE, 18, L.accent); text("Rescue a damaged disk", 17, L.text, true); }
        disk_title(S.disk, t, sizeof t);
        if (S.step == R_CHOOSE) {
            text(t, 12.5f, L.muted, false);
            para("Conqueror copies everything that the disk can still read into an image file. It reads the good parts first, so you get most of your files before the disk gets worse. It never writes to the disk.", L.text);
            if (S.disk->n_parts) { int hit = dk_chips("dr_what", "What to rescue", 590, S.disk->n_parts + 1, what_chip, S.part + 1); if (hit >= 0) S.part = hit - 1; }
            head("How far");
            bare_column(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "How far" }) {
                static const char *const n[] = { "Good parts only", "Up to the bad places", "Everything" };
                for (int i = 0; i < 3; i++) if (dk_choice(BARE_IDI("dr_far", (uint32_t)i), i ? IC_DRIVE : IC_CHECK, n[i], "", (int)S.a.depth == i, true)) S.a.depth = (RescueDepth)i;
            }
            para(depth_line(S.a.depth), L.muted);
            head("Folder for the image");
            folder_row("dr_dir", S.dir, sizeof S.dir, S.error);
            BareBox b = dk_field_box();
            bare_column(.width = BARE_GROW, .gap = 5) { dk_label("Name"); bare_input(S.name, sizeof S.name, .id = BARE_ID("dr_name"), .style = &b, .width = BARE_GROW, .caret = L.accent, .label = "Name"); }
            disk_size_text(S.part >= 0 ? S.disk->parts[S.part].length : S.disk->size, t + 300, 40);
            snprintf(t, 300, "The drive needs up to %s of free space. To continue a rescue, choose the same folder and name.", t + 300);
            para(t, L.muted);
            if (S.more) {
                BareBox f = dk_field_box();
                bare_column(.width = BARE_GROW, .gap = 5) { dk_label("Folders to read first"); bare_input(S.folders, sizeof S.folders, .id = BARE_ID("dr_first"), .style = &f, .width = BARE_GROW, .caret = L.accent, .placeholder = "Users/Ann/Pictures; Work", .label = "Folders to read first"); }
                dk_check(BARE_ID("dr_used"), "Leave out the free space", &S.a.only_used);
                dk_check(BARE_ID("dr_back"), "Read from the end to the start", &S.a.reverse);
                dk_check(BARE_ID("dr_cool"), "Rest when the disk is hot or very slow", &S.a.cool);
            }
        } else if (S.step == R_RUN) {
            rescue_line(t, sizeof t);
            dk_tank(part_done(), rescue_word(), t, "");
            map_strip((app.win.x < 664 ? app.win.x - 24 : 640.0f) - 46);
            rescue_numbers();
            para("You can stop at any time and continue later. Don't use the disk for anything else until then.", L.muted);
        } else {
            bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_START, .pad = { 6, 0, 6, 0 }) { ui_icon(S.good ? IC_CHECK : IC_WARN, 18, S.good ? L.good : L.warn); bare_row(.width = BARE_GROW) para(S.end, L.text); }
            map_strip((app.win.x < 664 ? app.win.x - 24 : 640.0f) - 46);
            text(S.a.target, 12.5f, L.muted, false);
            if (S.show) {
                float most = app.win.y - 430, all = (float)S.hit.n * 26 + 16;
                para(S.hits, L.text);
                if (S.hit.n) bare_column(.id = BARE_ID("dr_hits"), .width = BARE_GROW, .height = all < most ? all : most < 140 ? 140 : most, .scroll = BARE_SCROLL_Y, .focusable = true, .a11y = { .role = BARE_ROLE_LIST, .label = "Damaged files" }) {
                    BareState s = bare_this();
                    dk_doc(&S.hit, "dr_hit", s.rect.w - 12, s.scroll.y, s.rect.h > 0 ? s.rect.h : most);
                }
            } else para("Next, take your files from the image. Or restore the image to a new disk: Images, Open image, Restore.", L.text);
        }
        failed_box(S.error, S.message);
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            if (S.step == R_CHOOSE && ui_button(BARE_ID("dr_more"), 0, S.more ? "Fewer options" : "More options", true, false).clicked) S.more = !S.more;
            bare_box(.width = BARE_GROW, .height = 1);
            if (S.step == R_CHOOSE) {
                if (ui_button(BARE_ID("dr_cancel"), 0, "Cancel", true, false).clicked) close = true;
                if (!dk_rights()) ui_icon(IC_SHIELD, 13, L.muted);
                if (ui_button(BARE_ID("dr_start"), 0, "Start", S.dir[0] && S.name[0], true).clicked || (go && S.dir[0])) start = true;
            } else if (S.step == R_RUN) {
                rescue_buttons(0);
                if (ui_button(BARE_ID("dr_hide"), 0, "Hide", true, false).clicked) S.hidden = true;
            } else {
                if (!S.good && !S.show && S.map[0] && ui_button(BARE_ID("dr_report"), 0, "Damaged files", armed, false).clicked) report_start();
                if (S.show && S.hit.n && !S.report && ui_button(BARE_ID("dr_save"), 0xE74E, "Save list" ELL, true, false).clicked) dk_save_doc(&S.hit, "Damaged files", DOC_TEXT);
                if (S.again && ui_button(BARE_ID("dr_again"), 0, "Continue", true, false).clicked && armed) start = true;
                if (ui_button(BARE_ID("dr_files"), IC_FOLDER, "Recover files" ELL, armed, true).clicked) files = true;
                if (ui_button(BARE_ID("dr_done"), 0, "Done", true, false).clicked) close = true;
            }
        }
    }
    if (files) {
        char file[2300];
        snprintf(file, sizeof file, "%s", S.a.target);
        rescue_free();
        dk_recover_open(file, NULL);
    } else if (close) rescue_free();
    else if (start) { S.show = false; rescue_start(); }
}

/* ---- the search ------------------------------------------------------------------------------------------------------------------------- */

static void peek_free(void) {
    disk_read_free(F.peek);
    F.peek = NULL;
    free(F.bytes);
    F.bytes = NULL;
    F.n_bytes = 0;
    if (F.pic) bare_image_free(F.pic);
    F.pic = 0;
    F.lines[0] = 0;
    F.peek_of = -1;
}
static void recover_free(void) {
    peek_free();
    disk_read_free(F.read);
    disk_info_free(F.disk);
    free(F.info);
    found_free(&F.f);
    memset(&F, 0, sizeof F);
    F.peek_of = -1;
}
bool dk_recover_shown(void) { return F.step != F_NONE; }
bool dk_recover_runs(void) { return F.step == F_SAVE; }

static void work_start(int work, const char *op, char *args, bool rights) {
    disk_read_free(F.read);
    F.read = !args ? NULL : work == JOB_INFO && !dk_sample() ? disk_image_start(op, args, app_wake) : dk_read(op, F.image[0] ? NULL : F.disk, NULL, args, rights && !F.image[0]);      /* an image is a file of the user */
    free(args);
    F.work = work;
    F.error[0] = F.message[0] = 0;
    memset(&F.i, 0, sizeof F.i);
    if (!F.read) { F.work = JOB_NOTHING; snprintf(F.error, sizeof F.error, "Couldn't start. Close some apps, then try again."); }
}
/* The members that say where the search reads: the image, and the partition. */
static char *source(const char *more) {
    char *r = F.image[0] ? image_ref_json(F.image, F.password, NULL) : NULL;
    size_t n = (r ? strlen(r) : 0) + strlen(more) + 160;
    char *s = F.image[0] && !r ? NULL : malloc(n);
    if (s) snprintf(s, n, "%s%s%s\"part\":{\"start\":%llu,\"length\":%llu}%s%s", r ? "\"image\":" : "", r ? r : "", r ? "," : "", (unsigned long long)F.start, (unsigned long long)F.length, more[0] ? "," : "", more);
    free(r);
    return s;
}
static char *braces(char *in) {
    size_t n = in ? strlen(in) + 3 : 0;
    char *s = in ? malloc(n) : NULL;
    if (s) snprintf(s, n, "{%s}", in);
    free(in);
    return s;
}

/* file: an image, or NULL for the selected disk. */
void dk_recover_open(const char *file, const char *password) {
    const DiskInfo *d = dk_disk();
    if (F.step == F_SAVE) return;
    if (!d && !(file && file[0])) { app_toast("Select a disk first."); return; }
    recover_free();
    F.step = F_CHOOSE;
    F.opened = bare_time();
    F.folders = true;
    F.part = -2;
    F.on_lost = -1;
    for (int i = 0; i < FOUND_OTHER; i++) F.kind[i] = true;
    if (file && file[0]) {
        snprintf(F.image, sizeof F.image, "%s", file);
        snprintf(F.password, sizeof F.password, "%s", password ? password : "");
        F.info = calloc(1, sizeof *F.info);
        char *r = F.info ? image_ref_json(F.image, F.password, NULL) : NULL, *a = r ? malloc(strlen(r) + 20) : NULL;
        if (a) sprintf(a, "{\"image\":%s}", r);
        free(r);
        work_start(JOB_INFO, "image_info", a, false);
        return;
    }
    F.disk = disk_info_copy(d);
    const DiskPartInfo *p = dk_part();
    for (int i = 0; F.disk && i < F.disk->n_parts; i++) if (p && F.disk->parts[i].start == p->start) F.part = i;
    if (!F.disk) recover_free();
}
static int n_parts(void) { return F.info ? F.info->n_parts : F.disk ? F.disk->n_parts : 0; }
static bool where(void) {               /* what the user chose */
    if (F.part >= 0 && F.part < n_parts()) {
        F.start = F.info ? F.info->part[F.part].start : F.disk->parts[F.part].start;
        F.length = F.info ? F.info->part[F.part].length : F.disk->parts[F.part].length;
        return true;
    }
    if (F.part == -1 && F.on_lost >= 0 && F.on_lost < F.n_lost) { F.start = F.lost[F.on_lost].start; F.length = F.lost[F.on_lost].length; return true; }
    return false;
}
static void files_start(void) {
    static const char *const how[] = { "deleted", "all", "types" };
    char more[600];
    if (!where()) return;
    int n = snprintf(more, sizeof more, "\"how\":\"%s\"", how[F.how]);
    if (F.how == HOW_TYPES) {
        unsigned kinds = 0;
        for (int i = 0; i < FOUND_OTHER; i++) if (F.kind[i]) kinds |= 1u << i;
        more[n++] = ',';
        if (!found_types(kinds, more + n, sizeof more - (size_t)n)) { snprintf(F.error, sizeof F.error, "Select a type of file."); return; }
    }
    found_free(&F.f);
    peek_free();
    F.stopped = F.trim = F.dirty = false;
    F.at = 0;
    work_start(JOB_FILES, "find_files", braces(source(more)), true);
    if (F.read) { F.step = F_SCAN; F.opened = bare_time(); }
}
static void parts_start(void) {
    F.n_lost = 0;
    F.on_lost = -1;
    char *r = F.image[0] ? image_ref_json(F.image, F.password, NULL) : NULL, *a = malloc((r ? strlen(r) : 0) + 60);
    if (a && (r || !F.image[0])) sprintf(a, "{%s%s%s\"deep\":true}", r ? "\"image\":" : "", r ? r : "", r ? "," : "");
    free(r);
    work_start(JOB_PARTS, "find_partitions", a, true);
}
static void save_next(void) {
    char *to = image_quote(F.to), *head = NULL, *args = NULL;
    if (to) {
        size_t n = strlen(to) + 60;
        char *m = malloc(n);
        if (m) snprintf(m, n, "\"to\":%s,\"keep_folders\":%s", to, F.folders ? "true" : "false");
        head = m ? source(m) : NULL;
        free(m);
    }
    free(to);
    if (head) args = found_ask(&F.f, &F.next, 4000, head);
    free(head);
    if (args) { work_start(JOB_SAVE, "recover_files", args, true); if (F.read) { F.step = F_SAVE; return; } }
    disk_read_free(F.read);
    F.read = NULL;
    F.work = JOB_NOTHING;
    F.step = F_END;
    F.opened = bare_time();
    char z[32];
    disk_size_text(F.saved, z, sizeof z);
    char n[32];
    disk_number_text(n, sizeof n, F.files);
    snprintf(F.end, sizeof F.end, "%s %s in %.300s. That is %s.", n, F.files == 1 ? "file is" : "files are", F.to, z);
    bare_announce(F.end, false);
}
static void save_start(void) {
    F.error[0] = 0;
    if (dk_sample()) snprintf(F.to, sizeof F.to, "%s", "J:" PLAT_SEPS "Rescued");
    if (!F.to[0] && !folder_pick(F.to, sizeof F.to)) return;
    if (F.disk && disk_holds(F.disk, F.to)) { snprintf(F.error, sizeof F.error, "%s", recover_fail_text("same_disk", NULL)); F.to[0] = 0; return; }
    F.next = 0;
    F.files = F.saved = F.bad = 0;
    F.halt = false;
    save_next();
}

static void peek_ask(int i) {
    peek_free();
    F.peek_of = i;
    if (i < 0 || i >= F.f.n) return;
    char more[600], *id = image_quote(found_str(&F.f, F.f.file[i].id));
    if (!id) return;
    snprintf(more, sizeof more, "\"id\":%s", id);
    free(id);
    char *a = braces(source(more));
    if (a) F.peek = dk_read("peek", F.image[0] ? NULL : F.disk, NULL, a, !F.image[0]);
    free(a);
}
static void peek_take(void) {
    DiskReadInfo i;
    if (!F.peek) return;
    disk_read_info(F.peek, &i);
    if (i.state < DISK_READ_DONE) return;
    const char *t = i.state == DISK_READ_DONE ? json_get_str(disk_read_result(F.peek), "data") : NULL;
    if (t && (F.bytes = malloc(PEEK + 4)) != NULL) {
        F.n_bytes = plugins_base64_decode(t, (unsigned char *)F.bytes, PEEK);
        if (F.n_bytes < 0) F.n_bytes = 0;
    }
    if (F.n_bytes > 0 && F.f.file[F.peek_of].kind == FOUND_PICTURES) F.pic = bare_image_from_memory(F.bytes, F.n_bytes);
    if (F.n_bytes > 0 && !F.pic) {
        int odd = 0, n = F.n_bytes < 1500 ? F.n_bytes : 1500, k = 0;
        for (int c = 0; c < n; c++) { unsigned char b = (unsigned char)F.bytes[c]; if (b < 32 && b != 9 && b != 10 && b != 13) odd++; }
        if (!odd) { for (int c = 0; c < n; c++) if (F.bytes[c] != 13) F.lines[k++] = F.bytes[c] == 9 ? ' ' : F.bytes[c]; F.lines[k] = 0; }
        while (k && ((uint8_t)F.lines[k - 1] & 0xC0) == 0x80) F.lines[--k] = 0;      /* no half of a character at the end */
        if (k && (uint8_t)F.lines[k - 1] >= 0xC0) F.lines[k - 1] = 0;
    }
    disk_read_free(F.peek);
    F.peek = NULL;
}

static void recover_frame(void) {
    if (F.step == F_NONE) return;
    peek_take();
    if (F.dirty && bare_time() - F.fresh > (F.f.n > 100000 ? 3 : 0.7)) { found_view(&F.f, now_time()); F.dirty = false; F.fresh = bare_time(); }
    if (F.dirty) bare_wake_in(0.3f);
    if (!F.read) return;
    for (JsonNode *o; (o = disk_read_row(F.read)) != NULL; json_free(o)) {
        if (F.work == JOB_FILES) { if (found_row(&F.f, o)) F.dirty = true; }
        else if (F.work == JOB_INFO && F.info) image_info_part(F.info, o);
        else if (F.work == JOB_PARTS && F.n_lost < LOST && lost_part_read(&F.lost[F.n_lost], o)) { if (!F.lost[F.n_lost].in_table) F.n_lost++; }
        else if (F.work == JOB_SAVE) { const JsonNode *ok = json_get(o, "ok"); if (json_get_num(o, "bad_bytes", 0) > 0 || (ok && ok->type == JSON_FALSE)) F.bad++; }
    }
    disk_read_info(F.read, &F.i);
    if (F.i.state < DISK_READ_DONE) return;
    int work = F.work;
    const JsonNode *done = F.i.state == DISK_READ_DONE ? disk_read_result(F.read) : NULL;
    if (F.i.state == DISK_READ_FAILED) {
        snprintf(F.error, sizeof F.error, "%s", recover_fail_text(F.i.code, F.i.message));
        snprintf(F.message, sizeof F.message, "%s", strcmp(F.error, F.i.message) ? F.i.message : "");
    }
    if (work == JOB_INFO && done) image_info_read(F.info, done);
    if (work == JOB_FILES) {
        const JsonNode *t = json_get(done, "trim");
        F.trim = t && t->type == JSON_TRUE;
        F.stopped = F.i.state == DISK_READ_STOPPED;
        found_view(&F.f, now_time());
        F.dirty = false;
        F.step = F.i.state == DISK_READ_FAILED && !F.f.n ? F_CHOOSE : F_LIST;
        bare_announce(F.step == F_LIST ? "The search is done." : F.error, false);
    }
    if (work == JOB_SAVE) {
        F.files += done ? (uint64_t)json_get_num(done, "files", 0) : F.i.files;
        F.saved += done ? (uint64_t)json_get_num(done, "bytes", 0) : F.i.done;
        if (done && !F.halt) { save_next(); return; }
        F.step = F_LIST;
        if (F.i.state == DISK_READ_STOPPED || F.halt) snprintf(F.error, sizeof F.error, "Stopped. %llu files are in the folder.", (unsigned long long)F.files);
    }
    disk_read_free(F.read);
    F.read = NULL;
    F.work = JOB_NOTHING;
}

/* ---- the parts of the sheet */

static const char *part_word(int i, char *b, size_t cap) {
    if (F.info) {
        const ImagePart *p = &F.info->part[i];
        char z[32];
        disk_size_text(p->length, z, sizeof z);
        snprintf(b, cap, "%.60s, %s", p->label[0] ? p->label : p->fs[0] ? p->fs : "Partition", z);
    } else disk_part_title(&F.disk->parts[i], b, cap);
    return b;
}
static const char *kind_word(int i, char *b, size_t cap) {
    static const char *const k[] = { "Pictures", "Videos", "Music", "Documents", "Archives", "Other" };
    (void)b; (void)cap;
    return k[i];
}
/* The lost partition goes to the sheet of the repairs, which takes the place of this one. */
static void put_back(void) {
    LostPart p = F.lost[F.on_lost];
    DiskInfo *d = disk_info_copy(F.disk);
    char fs[24];
    snprintf(fs, sizeof fs, "%s", p.fs);
    for (char *c = fs; *c && strcmp(p.fs, "exfat"); c++) if (*c >= 'a' && *c <= 'z') *c -= 32;
    recover_free();
    if (d) dk_clone_lost(d, p.start, p.length, strcmp(p.fs, "exfat") ? fs : "exFAT", p.label);
    disk_info_free(d);
}
static void choose_body(float w) {
    char t[400], z[32];
    bool back = false;
    bool busy = F.read != NULL;
    para(F.image[0] ? "Conqueror reads only the image, so the damaged disk can rest. It copies what it finds to a folder." : "Stop using this disk now. Each new file on it can overwrite a lost one. Conqueror only reads the disk, and it copies what it finds to another disk.", L.text);
    if (n_parts()) {
        int hit = dk_chips("dr_part", "Where to look", w, n_parts(), part_word, F.part);
        if (hit >= 0) { F.part = hit; F.error[0] = 0; }
    }
    if (F.work == JOB_INFO) text("Reading the image" ELL, L.font, L.muted, false);
    for (int i = 0; i < F.n_lost; i++) {
        const LostPart *p = &F.lost[i];
        disk_size_text(p->length, z, sizeof z);
        snprintf(t, sizeof t, "%s%s%s", p->label[0] ? p->label : "Lost partition", p->fs[0] ? DOT : "", p->fs);
        for (char *c = t + strlen(t) - strlen(p->fs); *c; c++) if (*c >= 'a' && *c <= 'z' && strcmp(p->fs, "exfat")) *c -= 32;
        char note[120];
        snprintf(note, sizeof note, "%s" DOT "%s", z, p->score >= 80 ? "Looks complete" : p->score >= 50 ? "Partly there" : "Not certain");
        if (dk_choice(BARE_IDI("dr_lost", (uint32_t)i), IC_DRIVE, t, note, F.part == -1 && F.on_lost == i, true)) { F.part = -1; F.on_lost = i; F.error[0] = 0; }
    }
    if (F.work == JOB_PARTS) {
        dk_tank(F.i.total ? (float)((double)F.i.done / (double)F.i.total) : 0, "Looking for lost partitions", F.n_lost ? "The first ones are in the list" : "", "");
        bare_row(.width = BARE_GROW) { if (ui_button(BARE_ID("dr_pstop"), 0, "Stop", true, false).clicked) disk_read_stop(F.read); }
    } else bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
        if (ui_button(BARE_ID("dr_parts"), IC_SEARCH, F.n_lost ? "Look again" : "Look for lost partitions", !busy, false).clicked) parts_start();
        bare_row(.width = BARE_GROW) para("For a deleted partition, or a disk that shows as empty. It reads all of the disk.", L.muted);
    }
    if (F.part == -1 && F.on_lost >= 0 && F.on_lost < F.n_lost && !F.info) bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
        const LostPart *p = &F.lost[F.on_lost];
        if (ui_button(BARE_ID("dr_back"), IC_HISTORY, "Put it back" ELL, !busy, false).clicked) back = true;
        bare_row(.width = BARE_GROW) para(p->score >= 80 ? "Adds this partition to the table again. Copy the files that you need first." : "Conqueror isn't certain about this one. Copy its files before you add it to the table.", L.muted);
    }
    if (back) Q.back = true;
    head("What to look for");
    bare_column(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "What to look for" }) {
        if (dk_choice(BARE_ID("dr_del"), IC_DELETE, "Deleted files", "With their names and folders. Takes minutes", F.how == HOW_DELETED, true)) F.how = HOW_DELETED;
        if (dk_choice(BARE_ID("dr_all"), IC_FOLDER, "All files", "Also when the drive doesn't open", F.how == HOW_ALL, true)) F.how = HOW_ALL;
        if (dk_choice(BARE_ID("dr_types"), IC_SEARCH, "Files by their type", "For a drive that was formatted. Without names, and it takes hours", F.how == HOW_TYPES, true)) F.how = HOW_TYPES;
    }
    if (F.how == HOW_TYPES) bare_row(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Types" })
        for (int i = 0; i < FOUND_OTHER; i++) if (dk_chip(BARE_IDI("dr_type", (uint32_t)i), kind_word(i, NULL, 0), kind_word(i, NULL, 0), F.kind[i], true, 0)) F.kind[i] = !F.kind[i];
}

static void sort_by(FoundSort s) {
    if (F.f.sort == s) F.f.down = !F.f.down; else { F.f.sort = s; F.f.down = s == FOUND_BY_SIZE || s == FOUND_BY_DATE; }
    found_view(&F.f, now_time());
    F.at = 0;
}
static void header(const char *name, FoundSort s, float w) {
    bare_row(.id = BARE_IDI("dr_head", (uint32_t)s), .width = w > 0 ? w : BARE_GROW, .height = 28, .gap = 5, .align = BARE_CENTER, .radius = 4, .hover = { .color = L.hover }, .focusable = true, .clip = true,
             .a11y = { .role = BARE_ROLE_HEADER, .label = name }) {
        BareState st = bare_this();
        text(name, 12, F.f.sort == s ? L.text : L.muted, F.f.sort == s);
        if (F.f.sort == s) text(F.f.down ? "\xE2\x86\x93" : "\xE2\x86\x91", 12, L.muted, false);
        if (st.clicked || (st.focused && bare_key_pressed(BARE_KEY_ENTER))) sort_by(s);
    }
}
static void files_text(char *out, size_t cap, int n) {
    char z[32];
    disk_number_text(z, sizeof z, (uint64_t)n);
    snprintf(out, cap, "%s %s", z, n == 1 ? "file" : "files");
}
static const char *state_word(int s) { static const char *const t[] = { "Complete", "Damaged", "Overwritten", "Not known" }; return t[s]; }
static BareColor state_ink(int s) { return s == FOUND_COMPLETE ? L.good : s == FOUND_PARTLY ? L.warn : s == FOUND_GONE ? L.danger : L.muted; }

static void list_box(float w, float h) {
    float all = (float)F.f.n_view * ROW;
    bool wide = w > 620;
    bare_row(.width = BARE_GROW, .gap = 8, .pad = { 0, 14, 0, 38 }) {
        header("Name", FOUND_BY_NAME, 0);
        if (wide) header("Folder", FOUND_BY_FOLDER, w * 0.27f);
        header("Date", FOUND_BY_DATE, 140);
        header("Size", FOUND_BY_SIZE, 70);
        header("State", FOUND_BY_STATE, 82);
    }
    bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
    bare_column(.id = BARE_ID("dr_list"), .width = BARE_GROW, .height = h, .scroll = BARE_SCROLL_Y, .focusable = true, .a11y = { .role = BARE_ROLE_LIST, .label = "Files" }) {
        BareState s = bare_this();
        int from = (int)(s.scroll.y / ROW) - 4, to = from + (int)(h / ROW) + 10, old = F.at;
        if (from < 0) from = 0;
        if (to > F.f.n_view) to = F.f.n_view;
        if (from > to) from = to;
        if (s.focused) {
            if (bare_key_pressed(BARE_KEY_DOWN)) F.at++;
            if (bare_key_pressed(BARE_KEY_UP)) F.at--;
            if (F.at >= F.f.n_view) F.at = F.f.n_view - 1;
            if (F.at < 0) F.at = 0;
            if (bare_key_pressed(BARE_KEY_SPACE) && F.f.n_view) { int i = F.f.view[F.at]; found_mark(&F.f, i, !F.f.file[i].on); }
            if (F.at != old) {
                float y = (float)F.at * ROW;
                if (y < s.scroll.y) bare_scroll_to(BARE_ID("dr_list"), -1, y, true); else if (y + ROW > s.scroll.y + h) bare_scroll_to(BARE_ID("dr_list"), -1, y + ROW - h, true);
            }
        }
        if (from) bare_box(.width = 1, .height = (float)from * ROW);
        for (int v = from; v < to; v++) {
            int i = F.f.view[v];
            const FoundFile *y = &F.f.file[i];
            const char *name = found_str(&F.f, y->name), *path = found_str(&F.f, y->path);
            char z[32], when[60] = "";
            fmt_size(z, sizeof z, y->size);
            if (y->modified > -11644473600000ll) fmt_time(when, sizeof when, (uint64_t)(y->modified + 11644473600000ll) * 10000);
            bare_row(.id = BARE_IDI("dr_row", (uint32_t)i), .width = BARE_GROW, .height = ROW, .gap = 8, .pad = { 0, 14, 0, 8 }, .align = BARE_CENTER, .radius = 4, .color = v == F.at ? dk_alpha(L.accent, 46) : BARE_CLEAR,
                     .hover = { .color = v == F.at ? dk_alpha(L.accent, 60) : L.hover }, .a11y = { .role = BARE_ROLE_ROW, .label = name, .value = state_word(y->state), .checked = y->on }) {
                BareState r = bare_this();
                bare_row(.id = BARE_IDI("dr_box", (uint32_t)i), .width = 20, .height = ROW, .align = BARE_CENTER, .justify = BARE_CENTER) {
                    BareState b = bare_this();
                    if (b.clicked) found_mark(&F.f, i, !y->on);
                    else if (r.clicked) F.at = v;
                    bare_row(.width = 15, .height = 15, .radius = 3, .align = BARE_CENTER, .justify = BARE_CENTER, .border = 1, .border_color = y->on ? L.accent : L.muted, .color = y->on ? L.accent : BARE_CLEAR) if (y->on) ui_icon(IC_CHECK, 10, L.on_accent);
                }
                bare_row(.width = BARE_GROW, .clip = true) text(name, L.font, y->state == FOUND_GONE ? L.muted : L.text, false);
                if (wide) bare_row(.width = w * 0.27f, .clip = true) text(y->lost ? "Folder not known" : path[0] ? path : "/", 12, L.muted, false);
                bare_row(.width = 140, .clip = true) text(when, 12, L.muted, false);
                bare_row(.width = 70, .clip = true) text(z, 12, L.muted, false);
                bare_row(.width = 82, .gap = 6, .align = BARE_CENTER) { bare_box(.width = 7, .height = 7, .radius = 3.5f, .color = state_ink(y->state)); text(state_word(y->state), 12, L.muted, false); }
            }
        }
        if (to < F.f.n_view) bare_box(.width = 1, .height = all - (float)to * ROW);
    }
}
static void preview(float w, float h) {
    int i = F.f.n_view && F.at < F.f.n_view ? F.f.view[F.at] : -1;
    if (i != F.peek_of && F.step == F_LIST) peek_ask(i);
    bare_column(.id = BARE_ID("dr_peek"), .width = w, .height = h, .padding = 12, .gap = 10, .radius = 6, .color = L.field, .clip = true, .a11y = { .role = BARE_ROLE_GROUP, .label = "Preview" }) {
        if (i < 0) { dk_label("Select a file to see it here."); continue; }
        const FoundFile *y = &F.f.file[i];
        text(found_str(&F.f, y->name), L.font, L.text, true);
        dk_label(state_word(y->state));
        if (F.pic) {
            BareVec2 z = bare_image_size(F.pic);
            float k = z.x > 0 && z.y > 0 ? (w - 24) / z.x : 1;
            if (z.y * k > h - 110) k = (h - 110) / z.y;
            bare_box(.width = z.x * k, .height = z.y * k, .image = F.pic);
        } else if (F.lines[0]) bare_column(.width = BARE_GROW, .height = BARE_GROW, .clip = true) para(F.lines, L.muted);
        else if (F.peek) dk_label("Reading" ELL);
        else para(F.step == F_SCAN ? "The preview works when the search is done." : y->state == FOUND_GONE ? "Other data is in this place now." : "No preview for this file.", L.muted);
    }
}
static void list_body(float w, float h) {
    char t[300], a[32];
    bool scan = F.step == F_SCAN;
    if (scan) {
        files_text(t, sizeof t, F.f.n);
        char left[60];
        copy_left_text(F.i.left_ms, left, sizeof left);
        if (left[0]) dk_join(t, sizeof t, left);
        dk_tank(F.i.total ? (float)((double)F.i.done / (double)F.i.total) : 0, F.i.state == DISK_READ_ASKING ? "Waiting for permission" ELL : F.how == HOW_TYPES ? "Looking for files by their type" : "Reading the list of files", t, "");
        h -= 82;
    }
    bare_row(.width = BARE_GROW, .gap = 6, .align = BARE_CENTER) {
        BareBox b = dk_field_box();
        BareState s = bare_input(F.f.query, sizeof F.f.query, .id = BARE_ID("dr_query"), .style = &b, .width = 230, .caret = L.accent, .placeholder = "Filter, for example *.jpg", .label = "Filter");
        if (s.changed) { found_view(&F.f, now_time()); F.at = 0; }
        for (int i = 0; i < FOUND_KINDS && w > 760; i++) if (dk_chip(BARE_IDI("dr_kind", (uint32_t)i), kind_word(i, NULL, 0), kind_word(i, NULL, 0), F.f.kinds >> i & 1, true, 0)) { F.f.kinds ^= 1u << i; found_view(&F.f, now_time()); F.at = 0; }
        bare_box(.width = BARE_GROW, .height = 1);
        bool good = F.f.states == 1u << FOUND_COMPLETE;
        if (dk_chip(BARE_ID("dr_good"), "Complete only", "Complete only", good, true, 0)) { F.f.states = good ? 0 : 1u << FOUND_COMPLETE; found_view(&F.f, now_time()); F.at = 0; }
    }
    if (F.f.wrong[0]) { dk_label(F.f.wrong); h -= 20; }
    if (F.trim && !scan) { para("This SSD has probably cleared deleted files already. Many of them are empty, and no app can bring them back.", L.warn); h -= 30; }
    if (F.f.full) { dk_label("The list is full. Use a filter by type to find the rest."); h -= 20; }
    bool side = w > 820;
    float pw = side ? 250.0f : 0, lh = h - 118;
    bare_row(.width = BARE_GROW, .gap = 12) {
        bare_column(.width = w - pw - (side ? 12 : 0)) {
            if (F.f.n_view || scan) list_box(w - pw - (side ? 12 : 0), lh);
            else bare_column(.width = BARE_GROW, .height = lh + 29, .align = BARE_CENTER, .justify = BARE_CENTER) text(F.f.n ? "No file fits the filter." : "Nothing was found. Try \"Files by their type\".", L.font, L.muted, false);
        }
        if (side) preview(pw, lh + 29);
    }
    disk_size_text(F.f.marked_bytes, a, sizeof a);
    if (F.f.marked) snprintf(t, sizeof t, "%d selected" DOT "%s", F.f.marked, a); else files_text(t, sizeof t, F.f.n_view);
    bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
        text(t, 12.5f, L.muted, false);
        if (F.stopped) dk_label("The search was stopped, so the list isn't complete.");
        bare_box(.width = BARE_GROW, .height = 1);
        bool on = found_view_marked(&F.f);
        if (ui_button(BARE_ID("dr_mark"), 0, on ? "Clear selection" : "Select all", F.f.n_view > 0, false).clicked) found_mark_view(&F.f, !on);
        bare_row(.width = 150) dk_check(BARE_ID("dr_tree"), "Keep the folders", &F.folders);
    }
}

void dk_recover_sheet(bool esc) {
    bool list = F.step == F_SCAN || F.step == F_LIST, armed = bare_time() - F.opened > 0.25, go = armed && bare_key_pressed(BARE_KEY_ENTER), close = false;
    float w = list ? app.win.x > 1220 ? 1180 : app.win.x - 40 : 660, h = app.win.y > 900 ? 780 : app.win.y - 110;
    char t[500];
    if (esc) { if (F.step == F_LIST && F.f.n) F.step = F_CHOOSE; else if (F.step == F_SCAN) disk_read_stop(F.read); else if (F.step != F_SAVE) close = true; }
    SHEET("dr_find", "Recover files", w) {
        bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_CENTER) {
            ui_icon(IC_SEARCH, 18, L.accent);
            text("Recover files", 17, L.text, true);
            if (F.image[0]) { const char *leaf = F.image; for (const char *c = F.image; *c; c++) if (plat_is_sep((unsigned char)*c)) leaf = c + 1; snprintf(t, sizeof t, "%s", leaf); }
            else disk_title(F.disk, t, sizeof t);
            bare_row(.width = BARE_GROW, .clip = true) text(t, 12.5f, L.muted, false);
        }
        if (F.step == F_CHOOSE) choose_body(612);
        else if (list) list_body(w - 46, h - 120);
        else if (F.step == F_SAVE) {
            char a[32], b[32];
            disk_size_text(F.saved + F.i.done, a, sizeof a);
            disk_size_text(F.f.marked_bytes, b, sizeof b);
            snprintf(t, sizeof t, "%s of %s", a, b);
            dk_tank(F.f.marked_bytes ? (float)((double)(F.saved + F.i.done) / (double)F.f.marked_bytes) : 0, "Copying files", t, "");
            dk_label(F.i.file);
        } else {
            bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_START, .pad = { 6, 0, 6, 0 }) { ui_icon(F.bad ? IC_WARN : IC_CHECK, 18, F.bad ? L.warn : L.good); bare_row(.width = BARE_GROW) para(F.end, L.text); }
            if (F.bad) { snprintf(t, sizeof t, F.bad == 1 ? "1 file is damaged, because the disk can't read all of it." : "%llu files are damaged, because the disk can't read all of them.", (unsigned long long)F.bad); para(t, L.text); }
            para("Open some of the files before you erase or throw away the disk.", L.muted);
        }
        failed_box(F.error, F.message);
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            if (F.step == F_LIST && ui_button(BARE_ID("dr_back"), 0, "Back", true, false).clicked) { F.step = F_CHOOSE; F.error[0] = 0; }
            bare_box(.width = BARE_GROW, .height = 1);
            if (F.step == F_CHOOSE) {
                if (ui_button(BARE_ID("dr_fcancel"), 0, "Close", true, false).clicked) close = true;
                if (!dk_rights()) ui_icon(IC_SHIELD, 13, L.muted);
                bool can = !F.read && where();
                if (ui_button(BARE_ID("dr_go"), 0, "Start search", can, true).clicked || (go && can)) files_start();
            } else if (F.step == F_SCAN) {
                if (ui_button(BARE_ID("dr_fstop"), 0, "Stop", true, false).clicked) disk_read_stop(F.read);
            } else if (F.step == F_LIST) {
                if (ui_button(BARE_ID("dr_close"), 0, "Close", true, false).clicked) close = true;
                snprintf(t, sizeof t, F.f.marked ? "Copy %d to a folder" ELL : "Copy to a folder" ELL, F.f.marked);
                if (ui_button(BARE_ID("dr_save"), IC_COPY, t, F.f.marked > 0, true).clicked) { F.to[0] = 0; save_start(); }
            } else if (F.step == F_SAVE) {
                if (ui_button(BARE_ID("dr_sstop"), 0, "Stop", F.read != NULL, false).clicked) { F.halt = true; disk_read_stop(F.read); }
            } else {
                if (ui_button(BARE_ID("dr_open"), IC_FOLDER, "Open folder", true, false).clicked) {
                    wchar_t *p = w_dup_u8(F.to);
                    if (p && !dk_sample()) tab_go(active_tab(), LOC_DIR, p, NULL);
                    free(p);
                    close = true;
                }
                if (ui_button(BARE_ID("dr_to_list"), 0, "Back to the list", true, false).clicked) F.step = F_LIST;
                if (ui_button(BARE_ID("dr_fdone"), 0, "Done", true, true).clicked || go) close = true;
            }
        }
    }
    if (close) recover_free();
    else if (Q.back) put_back();                           /* the other sheet takes the place of this one */
    Q.back = false;
}

/* ---- for the view ------------------------------------------------------------------------------------------------------------------------- */

static const struct { int cmd; uint32_t glyph; const char *name, *line; } cmds[] = {
    { UC_DISKS_RECOVER, IC_SEARCH, "Recover files", "Deleted or lost files" },
    { UC_DISKS_RESCUE, IC_DRIVE, "Rescue a damaged disk", "Copy what it still reads" },
    { UC_DISKS_FIX, 0xE90F, "Repair damage", "Table, boot sector, file table" },
};
bool dk_recover_cmd(int cmd, const char *file) {
    if (cmd == UC_DISKS_RESCUE) { rescue_open(); return true; }
    if (cmd == UC_DISKS_RECOVER) { dk_recover_open(file, NULL); return true; }
    return false;
}
void dk_recover_tiles(float w, int cols) {
    for (int i = 0; i < countof(cmds);) bare_row(.width = BARE_GROW, .gap = 8) for (int k = 0; k < cols && i < countof(cmds); k++, i++)
        if (dk_tile(BARE_IDI("dr_tile", (uint32_t)i), cmds[i].glyph, cmds[i].name, cmds[i].line, "", !(cmds[i].cmd == UC_DISKS_FIX ? dk_write_rights() : dk_rights()), w)) ui_cmd(cmds[i].cmd, active_tab());
}
void dk_recover_ask(void) { Q.ask = true; }
bool dk_recover_asks(void) { return Q.ask; }
void dk_recover_ask_sheet(bool esc) {
    const char *title = S.step == R_RUN ? "A rescue is running" : "Files are being copied";
    if (esc) Q.ask = false;
    SHEET("dr_ask", title, 480) {
        text(title, 17, L.text, true);
        para(S.step == R_RUN ? "If you close Conqueror, the rescue stops. The image keeps what is read, and you can continue later." : "If you close Conqueror, the copy stops. The files that are complete stay in the folder.", L.text);
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            bare_box(.width = BARE_GROW, .height = 1);
            if (ui_button(BARE_ID("dr_ask_stop"), 0, "Stop and close", true, false).clicked) {
                Q.ask = false;
                Q.quit = true;
                S.stop = true;
                if (S.read) disk_read_stop(S.read);
                if (F.step == F_SAVE && F.read) { F.halt = true; disk_read_stop(F.read); }
            }
            if (ui_button(BARE_ID("dr_ask_keep"), 0, "Keep working", true, true).clicked) Q.ask = false;
        }
    }
}
void dk_recover_frame(void) {
    rescue_frame();
    recover_frame();
    if (S.step == R_RUN || F.step == F_SAVE) return;
    Q.ask = false;
    if (Q.quit) { Q.quit = false; ui_vedit_window_close(); }     /* the close that waited for this */
}
void dk_recover_quit(void) {
    if (S.read) {                        /* the map is saved before the end of the program */
        DiskReadInfo i;
        disk_read_stop(S.read);
        for (int k = 0; k < 150; k++) { disk_read_info(S.read, &i); if (i.state >= DISK_READ_DONE) break; plat_sleep(20); }
    }
    rescue_free();
    recover_free();
}
