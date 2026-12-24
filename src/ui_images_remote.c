/* ui_images_remote.c: "Copy an image to a remote location" and "Get an image from a remote location" (`:disks remoteimage`). The model
 * is image_remote.c. One copy at a time, on a worker. */
#include "ui_disks_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "db.h"
#include "image_remote.h"
#include "rpath.h"
#include "ui_commands.h"
#include "ui_disks_sample.h"
#include "util.h"
#include "plat/plat_sync.h"

#define text(...) dk_text(__VA_ARGS__)
#define para(...) dk_para(__VA_ARGS__)
enum { SHOWN = 30 };

typedef struct Work {
    PlatThread *thread;
    PlatAtomic done;
    int kind;                                  /* 0 up, 1 down, 2 list */
    RiJob job;
    char loc[1100], inner[1100], folder[2048];
    char *file[RI_FILES];
    int n;
    bool ok;
    char found[SHOWN][256];
    int n_found;
} Work;

static struct {
    bool open, down, remove;
    Work *w;
    char *file[RI_FILES];                      /* up: the files of the image */
    int n;
    char url[1100], folder[2048], result[400];
    bool good;
    char found[SHOWN][256];                    /* down: the images in the folder of url */
    int n_found;
} F;

static char *copy(const char *s) {
    size_t n = strlen(s) + 1;
    char *c = malloc(n);
    if (c) memcpy(c, s, n);
    return c;
}
static unsigned run(void *arg) {
    Work *w = arg;
    RemoteOpened o;
    RemoteError e = { 0 };
    int rc = remote_open(w->loc, &o, &e);
    if (rc == REMOTE_E_NEEDS_AUTH || rc == REMOTE_E_NEEDS_TRUST) snprintf(w->job.error, sizeof w->job.error, "Open this location in a tab first and sign in. Then try again.");
    else if (rc != REMOTE_OK) snprintf(w->job.error, sizeof w->job.error, "%s", e.message[0] ? e.message : remote_error_text(rc));
    else {
        RiFar far = ri_far(&o.loc);
        if (w->kind == 0) w->ok = ri_up(&far, (const char *const *)w->file, w->n, w->inner, &w->job);
        else if (w->kind == 1) w->ok = ri_down(&far, w->inner, w->folder, &w->job);
        else {
            RemoteListing l = { 0 };
            rc = remote_list(o.loc, w->inner, &l, &e);
            w->ok = rc == REMOTE_OK;
            if (!w->ok) snprintf(w->job.error, sizeof w->job.error, "%s", e.message[0] ? e.message : remote_error_text(rc));
            for (int i = 0; w->ok && i < l.count && w->n_found < SHOWN; i++) {
                size_t n = strlen(l.items[i].name), s = strlen(RI_SUFFIX);
                if (l.items[i].kind == REMOTE_DIR && n > s && n < sizeof *w->found && !strcmp(l.items[i].name + n - s, RI_SUFFIX)) snprintf(w->found[w->n_found++], sizeof *w->found, "%s", l.items[i].name);
            }
            remote_listing_free(&l);
        }
        remote_close(o.loc);
    }
    plat_atomic_set(&w->done, 1);
    app_wake();
    return 0;
}
static void work_free(Work *w) {
    for (int i = 0; w && i < w->n; i++) free(w->file[i]);
    free(w);
}
static void files_free(void) {
    for (int i = 0; i < F.n; i++) free(F.file[i]);
    F.n = 0;
}
static void start(int kind, const char *more) {          /* more: a folder below the address */
    wchar_t url[2048], norm[2048];
    char address[1500];
    F.result[0] = 0;
    F.good = false;
    if (dk_sample()) { snprintf(F.result, sizeof F.result, "This is sample data. Nothing changes."); return; }
    snprintf(address, sizeof address, "%s%s%s", F.url, more ? "/" : "", more ? more : "");
    Work *w = calloc(1, sizeof *w);
    if (!w) return;
    w->kind = kind;
    w_from_u8(url, 2048, address, -1);
    if (!rpath_normalize(url, norm, 2048) || !rpath_split(norm, w->loc, sizeof w->loc, w->inner, sizeof w->inner)) {
        snprintf(F.result, sizeof F.result, "Enter the address of a folder, for example sftp://me@server/backups.");
        free(w);
        return;
    }
    snprintf(w->folder, sizeof w->folder, "%s", F.folder);
    w->job.remove_local = kind == 0 && F.remove;
    if (kind == 0) for (int i = 0; i < F.n; i++) if ((w->file[w->n] = copy(F.file[i])) != NULL) w->n++;
    if (kind == 0 && w->n != F.n) { work_free(w); snprintf(F.result, sizeof F.result, "Couldn't start. Try again."); return; }      /* never a part of an image */
    w->thread = plat_thread_start(run, w);
    if (!w->thread) { work_free(w); snprintf(F.result, sizeof F.result, "Couldn't start. Try again."); return; }
    F.w = w;
    db_set_text("images.remote", F.url);
}

static void show(bool down) {
    F.open = true;
    if (!F.w) { F.down = down; F.result[0] = 0; F.n_found = 0; }
    if (!F.url[0] && !dk_sample()) db_get_text("images.remote", F.url, sizeof F.url);
    if (!F.folder[0] && !dk_sample()) db_get_text("images.folder", F.folder, sizeof F.folder);
    if (dk_sample() && !F.url[0]) { snprintf(F.url, sizeof F.url, "sftp://alex@nas/backups"); snprintf(F.folder, sizeof F.folder, "D:\\Images"); }
    ui_cmd(UC_DISKS_IMAGES, active_tab());
    app_wake();
}
bool dk_remote_show(const char *what) {
    if (!F.w && what && what[0] && strcmp(what, "get")) {
        files_free();
        F.remove = false;                      /* the choice belongs to one image */
        if ((F.file[0] = copy(what)) != NULL) F.n = 1;
    }
    show(what && !strcmp(what, "get"));
    return true;
}
bool dk_remote_open(void) { return F.open; }
bool dk_remote_runs(void) { return F.w != NULL; }

void dk_remote_frame(void) {
    Work *w = F.w;
    if (!w) return;
    if (!plat_atomic_get(&w->done)) { bare_wake_in(0.5f); return; }
    plat_thread_join(w->thread, PLAT_FOREVER);
    plat_thread_free(w->thread);
    F.w = NULL;
    F.good = w->ok;
    if (w->kind == 2) {
        F.n_found = w->n_found;
        memcpy(F.found, w->found, sizeof F.found);
        if (w->job.error[0]) snprintf(F.result, sizeof F.result, "%s", w->job.error);
        else if (!w->n_found) snprintf(F.result, sizeof F.result, "There's no image in this folder.");
    } else {
        if (w->job.error[0]) snprintf(F.result, sizeof F.result, "%s", w->job.error);
        else if (!w->ok) snprintf(F.result, sizeof F.result, "%s", w->kind ? "Stopped. Get it again to go on where it was." : "Stopped. Copy it again to go on where it was.");
        else if (w->kind == 0) {
            snprintf(F.result, sizeof F.result, "%s", w->job.removed ? "The image is at the location, and it isn't on this PC any more." : "The image is at the location, and all parts are right.");
            if (w->job.removed) files_free();
        } else snprintf(F.result, sizeof F.result, "The image is on this PC: %.300s", w->job.first);
        if (!F.open) app_toast("%s", F.result);
        else if (w->ok && w->kind == 1) { F.open = false; app_toast("%s", F.result); dk_image_show(w->job.first); }
    }
    work_free(w);
}

static void line(const char *name, const char *value, const char *none, BareId id, bool *clicked) {
    text(name, L.font, L.text, true);
    bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
        bare_row(.width = BARE_GROW, .clip = true) text(value[0] ? value : none, L.font, value[0] ? L.text : L.muted, false);
        if (ui_button(id, 0, "Choose" ELL, !F.w, false).clicked) *clicked = true;
    }
}
void dk_remote_sheet(bool esc) {
    bool close = esc, go = false, list = false, pick = false, stop = false;
    int get = -1;
    SHEET("ir_sheet", F.down ? "Get an image from a remote location" : "Copy an image to a remote location", 540) {
        text(F.down ? "Get an image from a remote location" : "Copy an image to a remote location", 17, L.text, true);
        para(F.down ? "Each part is checked before the image gets its name." : "The image goes up in parts. Conqueror reads each part back and compares it.", L.muted);
        if (!F.down) {
            char s[2500] = "";
            if (F.n == 1) snprintf(s, sizeof s, "%s", F.file[0]);
            else if (F.n) snprintf(s, sizeof s, "%s and %d more files", F.file[0], F.n - 1);
            line("Image", s, "No file", BARE_ID("ir_file"), &pick);
        }
        BareBox b = dk_field_box();
        text("Remote folder", L.font, L.text, true);
        BareState f = bare_input(F.url, sizeof F.url, .id = bare_id("ir_url"), .style = &b, .width = BARE_GROW, .caret = L.accent, .placeholder = "sftp://me@server/backups", .label = "Remote folder");
        if (f.submitted && F.down) list = true;
        if (F.down) {
            line("Save to", F.folder, "No folder", BARE_ID("ir_dir"), &pick);
            for (int i = 0; i < F.n_found; i++) if (ui_button(BARE_IDI("ir_found", (uint32_t)i), 0, F.found[i], !F.w && F.folder[0], false).clicked) get = i;
        } else dk_check(BARE_ID("ir_remove"), "Remove the image from this PC after the copy is checked", &F.remove);
        if (F.w && F.w->kind == 2) para("Looking" ELL, L.muted);
        else if (F.w) {
            char a[32], t[32], s[120];
            disk_size_text((uint64_t)plat_atomic_get64(&F.w->job.done), a, sizeof a);
            disk_size_text((uint64_t)plat_atomic_get64(&F.w->job.total), t, sizeof t);
            snprintf(s, sizeof s, F.w->kind ? "%s of %s" : "%s of %s, the check included", a, t);
            para(s, L.muted);
            bare_wake_in(0.5f);
        }
        if (F.result[0]) para(F.result, F.good ? L.text : L.danger);
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            bare_row(.width = BARE_GROW) if (!F.w && ui_button(BARE_ID("ir_mode"), 0, F.down ? "Copy an image up" ELL : "Get an image" ELL, true, false).clicked) { F.down = !F.down; F.result[0] = 0; F.n_found = 0; }
            if (F.w) {
                if (F.w->kind != 2 && ui_button(BARE_ID("ir_stop"), 0, "Stop", true, false).clicked) stop = true;
                if (ui_button(BARE_ID("ir_hide"), 0, "Hide", true, true).clicked) close = true;
            } else {
                if (ui_button(BARE_ID("ir_close"), 0, "Close", true, false).clicked) close = true;
                if (F.down) { if (ui_button(BARE_ID("ir_list"), 0, "Show images", F.url[0] != 0, true).clicked) list = true; }
                else if (ui_button(BARE_ID("ir_go"), 0, "Copy", F.n && F.url[0], true).clicked) go = true;
            }
        }
    }
    if (pick && !F.w && !dk_sample()) {
        if (F.down) {
            static wchar_t dir[ADDR_MAX];
            if (shell_pick_folder(NULL, dir, ADDR_MAX)) u8_from_w(F.folder, sizeof F.folder, dir, -1);
        } else {
            wchar_t **v = NULL;
            int n = shell_pick_files(NULL, L"Choose the files of the image", &v);
            if (n > 0) { files_free(); F.remove = false; }
            for (int i = 0; i < n; i++) { if (F.n < RI_FILES && (F.file[F.n] = u8_dup_w(v[i])) != NULL) F.n++; free(v[i]); }
            free(v);
        }
    }
    if (stop && F.w) plat_atomic_set(&F.w->job.stop, 1);
    if (!F.w) {
        if (go) start(0, NULL);
        else if (list) { F.n_found = 0; start(2, NULL); }
        else if (get >= 0 && get < F.n_found) start(1, F.found[get]);
    }
    if (close) F.open = false;
}
void dk_remote_quit(void) {
    if (F.w) {
        plat_atomic_set(&F.w->job.stop, 1);
        /* a server that does not answer must not hold the end of the program: the memory of the worker stays */
        if (plat_thread_join(F.w->thread, 3000)) { plat_thread_free(F.w->thread); work_free(F.w); }
        F.w = NULL;
    }
    files_free();
    memset(&F, 0, sizeof F);
}
