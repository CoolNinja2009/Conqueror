/* ui_vedit_project.c: the project file of the edit, its automatic copy and its recovery (see ui_vedit.h, and
 * docs/notes/video-editor.md, section "Project files").
 *
 * The automatic copy is <folder of db_file()>\video-edits\edit-<GUID>.cqedit. It is written 2 seconds after a change. A
 * lock file next to it is open while the edit is open, so another window does not offer the edit. The copy goes when the
 * edit is saved, or when the user closes it. After a crash it stays, and the next start offers it. */
#include "plat/plat_text.h"
#include "ui_vedit.h"
#include "ui_commands.h"
#include "db.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WAIT_S 2.0          /* after the last change */
#define WAIT_MOST_S 15.0    /* also while the changes go on */
#define KEEP_DAYS 60        /* an old copy goes at the start */

static struct {
    wchar_t   file[VEDIT_PATH];     /* the copy of this edit, or "" */
    PlatFile *lock;
    bool      mine;                 /* this edit wrote the copy or read it: it can delete it */
    uint32_t  seen, written;        /* list->changes */
    double    first_at, last_at;    /* of the changes that the copy does not have; 0: none */
    bool      failed;               /* the message about a copy that can not be written came already */
    int       found;                /* copies that wait, from the last look */
    wchar_t   newest[VEDIT_PATH];
    bool      say;                  /* the message of the start did not show yet */
    bool      then;                 /* the save ended: V.then runs in the next frame */
    bool      then_after;           /* the file dialog is open for the Close sheet */
} P;

static bool folder(wchar_t *out, int cap) {
    wchar_t state[VEDIT_PATH];
    const wchar_t *db = db_file();
    if (!db || !db[0] || !path_parent(db, state, VEDIT_PATH)) return false;
    return path_join(out, cap, state, L"video-edits");
}

static bool api_path(wchar_t *out, int cap, const wchar_t *path) {
    path_for_api(out, (size_t)cap, path);
    return out[0] != 0;
}

/* Opens the lock file of a copy. NULL when another window has it. */
static PlatFile *lock_open(const wchar_t *copy) {
    wchar_t name[VEDIT_PATH + 8], api[VEDIT_PATH + 16];
    _snwprintf(name, VEDIT_PATH + 7, L"%ls.lock", copy);
    name[VEDIT_PATH + 7] = 0;
    api_path(api, VEDIT_PATH + 16, name);
    return plat_file_open(api, PLAT_OPEN_WRITE | PLAT_OPEN_DELETE | PLAT_OPEN_ALWAYS | PLAT_OPEN_DELETE_ON_CLOSE);
}

static void delete_copy(const wchar_t *path) {
    wchar_t api[VEDIT_PATH + 8];
    api_path(api, VEDIT_PATH + 8, path);
    plat_delete_file(api);
}

/* Looks for the copies that no window has open. */
static void look(void) {
    wchar_t dir[VEDIT_PATH], api[VEDIT_PATH + 8];
    P.found = 0;
    P.newest[0] = 0;
    if (!folder(dir, VEDIT_PATH)) return;
    api_path(api, VEDIT_PATH + 8, dir);
    PlatDir *d = plat_dir_open(api, 0);
    if (!d) return;
    PlatDirEntry e;
    uint64_t best = 0, now = plat_time_now();
    while (plat_dir_next(d, &e)) {
        wchar_t path[VEDIT_PATH];
        if ((e.attrs & PLAT_ATTR_DIRECTORY) || !vedit_is_project(e.name) || !path_join(path, VEDIT_PATH, dir, e.name)) continue;
        if (P.file[0] && !plat_path_cmp(path, P.file)) continue;
        PlatFile *lock = lock_open(path);
        if (!lock) continue;
        plat_file_close(lock);
        if (now > e.written && now - e.written > (uint64_t)KEEP_DAYS * 86400 * 10000000) { delete_copy(path); continue; }
        P.found++;
        if (e.written >= best) { best = e.written; wcscpy(P.newest, path); }
    }
    plat_dir_close(d);
}

static void write_copy(void) {
    VeditList *l = V.list;
    char err[200];
    if (!P.file[0]) {
        wchar_t dir[VEDIT_PATH], api[VEDIT_PATH + 8], guid[39], leaf[64];
        if (!folder(dir, VEDIT_PATH) || !plat_guid_text(guid)) return;
        api_path(api, VEDIT_PATH + 8, dir);
        plat_make_dirs(api);
        _snwprintf(leaf, 63, L"edit-%.36ls%ls", guid + 1, VEDIT_PROJECT_EXT);
        leaf[63] = 0;
        if (!path_join(P.file, VEDIT_PATH, dir, leaf)) { P.file[0] = 0; return; }
        P.lock = lock_open(P.file);
        P.mine = true;
    }
    VeditProject x = { 0 };
    x.playhead_us = V.playhead;
    wcscpy(x.saved_as, V.project);
    if (!vedit_project_save(l, &x, P.file, err, (int)sizeof err) && !P.failed) {
        P.failed = true;
        app_toast("Couldn't keep a copy of the edit. Save it as a project.");
    }
    P.written = l->changes;   /* after an error too: the next change tries again */
    P.first_at = P.last_at = 0;
}

static void copy_off(bool del) {
    if (del && P.mine && P.file[0]) delete_copy(P.file);
    if (P.lock) plat_file_close(P.lock);
    P.lock = NULL;
    P.file[0] = 0;
    P.mine = false;
    P.first_at = P.last_at = 0;
}

void vp_forget(void) {
    copy_off(true);
    P.seen = P.written = 0;
    P.failed = false;
}

void vp_quit(void) {
    if (ui_vedit_dirty() && P.written != V.list->changes) write_copy();
    copy_off(!ui_vedit_dirty());
}

void vp_init(void) {
    look();
    P.say = P.found > 0;
}

int vp_recoverable(void) { return P.found; }
int vp_look(void) { look(); return P.found; }

/* The servers of the videos that the user opened, as "|nas|media|". A project of another person must not make Windows sign in
 * to a server that the user never used. */
#define SERVERS "edit.servers"
void vp_servers(wchar_t *out, int cap) {
    char u8[1500] = "";
    out[0] = 0;
    if (db_get_text(SERVERS, u8, sizeof u8)) w_from_u8(out, cap, u8, -1);
}

void vp_trust(const wchar_t *path) {
    wchar_t name[256], all[1500], next[1800];
    char u8[1500];
    vp_servers(all, 1500);
    if (!vedit_server_of(path, name, 256) || vedit_server_known(all, name)) return;
    _snwprintf(next, 1799, L"|%ls%ls", name, all[0] ? all : L"|");
    next[1799] = 0;
    if (wcslen(next) < 480) { u8_from_w(u8, sizeof u8, next, -1); db_set_text(SERVERS, u8); }
    else { _snwprintf(next, 1799, L"|%ls|", name); u8_from_w(u8, sizeof u8, next, -1); db_set_text(SERVERS, u8); }   /* full: start again */
}

void vp_frame(void) {
    if (P.then) {
        P.then = false;
        ve_do_then();
        return;
    }
    if (P.say && bare_time() > 1) {
        P.say = false;
        if (!V.open) {
            app_toast("Conqueror closed before you saved your last edit.");
            app.toast_cmd = UC_EDIT_RESTORE;
            app.toast_cmd_label = "Restore";
        }
    }
    if (!ve_have_edit()) return;
    if (!ui_vedit_dirty()) {
        if (P.file[0]) copy_off(true);
        P.written = P.seen = V.list->changes;
        return;
    }
    uint32_t c = V.list->changes;
    if (c == P.written) return;
    double now = bare_time();
    if (c != P.seen || P.last_at == 0) {
        P.seen = c;
        P.last_at = now;
        if (P.first_at == 0) P.first_at = now;
    }
    if (!ve_dragging() && (now - P.last_at >= WAIT_S || now - P.first_at >= WAIT_MOST_S)) write_copy();
    else bare_wake_in((float)WAIT_S / 4);
}

bool vp_restore(void) {
    look();
    if (!P.found) { app_toast("There is no edit to restore."); return false; }
    wchar_t path[VEDIT_PATH];
    wcscpy(path, P.newest);
    if (!ve_edit_start(path)) return false;
    wcscpy(P.file, path);
    P.lock = lock_open(path);
    P.mine = false;   /* until it is read: a video that is away must not cost the edit */
    if (V.probe) V.probe->recovered = true;
    return true;
}

void vp_adopted(const VeProbe *p) {
    if (!p->recovered) {
        wcscpy(V.project, p->path);
        return;
    }
    wcscpy(V.project, p->extra.saved_as);
    P.mine = true;
    P.written = P.seen = V.list->changes;
    V.clean = V.list->changes - 1;   /* it is not saved in a project */
    if (P.found > 0) P.found--;
}

/* ---- save --------------------------------------------------------------------------------------------------------- */

static bool save_to(const wchar_t *path) {
    char err[256], name[256];
    VeditProject x = { 0 };
    x.playhead_us = V.playhead;
    if (!vedit_project_save(V.list, &x, path, err, (int)sizeof err)) {
        app_toast("%s", err[0] ? err : "Couldn't save the project.");
        return false;
    }
    wcsncpy(V.project, path, VEDIT_PATH - 1);
    V.project[VEDIT_PATH - 1] = 0;
    V.clean = V.list->changes;
    u8_from_w(name, sizeof name, path_leaf(path), -1);
    app_toast("Saved \"%s\".", name);
    return true;
}

bool vp_save_as(const wchar_t *path) {
    if (path) return save_to(path);
    wchar_t dir[VEDIT_PATH], leaf[256], full[VEDIT_PATH];
    char u8[VEDIT_PATH * 3] = "";
    const wchar_t *from = V.project[0] ? V.project : V.list->sources[0].path;
    if (path_parent(from, dir, VEDIT_PATH)) {
        wcsncpy(leaf, path_leaf(from), 240);
        leaf[240] = 0;
        wchar_t *dot = wcsrchr(leaf, L'.');
        if (dot) *dot = 0;
        wcscat(leaf, VEDIT_PROJECT_EXT);
        if (path_join(full, VEDIT_PATH, dir, leaf)) u8_from_w(u8, sizeof u8, full, -1);
    }
    bare_file_dialog(BARE_ID("ve_save_dialog"), BARE_FILE_SAVE, "Video projects:cqedit", u8[0] ? u8 : NULL);
    return true;
}

bool vp_save(void) { return V.project[0] ? save_to(V.project) : vp_save_as(NULL); }

void vp_save_then(void) {
    if (!V.project[0]) {
        P.then_after = true;
        vp_save_as(NULL);
    } else if (save_to(V.project)) P.then = true;
    else V.then = THEN_NONE;
}

static void ask(BareId id, const char *types) {
    wchar_t dir[VEDIT_PATH];
    char u8[VEDIT_PATH * 3] = "";
    if (V.list->nsources && path_parent(V.list->sources[0].path, dir, VEDIT_PATH)) u8_from_w(u8, sizeof u8, dir, -1);
    bare_file_dialog(id, BARE_FILE_OPEN, types, u8[0] ? u8 : NULL);
}

void vp_ask_music(void) { ask(BARE_ID("ve_music_dialog"), "Sound:mp3;m4a;aac;wav;flac;ogg;opus;wma"); }
void vp_ask_picture(void) { ask(BARE_ID("ve_picture_dialog"), "Pictures:png;jpg;jpeg;webp;bmp;tif;tiff"); }

void vp_dialogs(void) {
    wchar_t w[VEDIT_PATH];
    const char *c = bare_file_chosen(BARE_ID("ve_save_dialog"));
    if (c) {
        bool ok = false;
        if (c[0] && ve_have_edit()) {
            w_from_u8(w, VEDIT_PATH - 16, c, -1);
            bool added = !vedit_is_project(w);
            if (added) wcscat(w, VEDIT_PROJECT_EXT);
            wchar_t api[VEDIT_PATH + 8];
            api_path(api, VEDIT_PATH + 8, w);
            if (added && plat_attrs(api) != PLAT_ATTR_INVALID)   /* the dialog asked about the name without the extension */
                app_toast("A project with this name is already there. Choose another name.");
            else ok = save_to(w);
        }
        if (P.then_after) {
            P.then_after = false;
            if (ok) P.then = true;
            else V.then = THEN_NONE;
        }
    }
    c = bare_file_chosen(BARE_ID("ve_music_dialog"));
    if (c && c[0] && ve_have_edit()) { w_from_u8(w, VEDIT_PATH, c, -1); ve_get(GET_SOUND, w); }
    c = bare_file_chosen(BARE_ID("ve_picture_dialog"));
    if (c && c[0] && ve_have_edit()) { w_from_u8(w, VEDIT_PATH, c, -1); ve_get(GET_PICTURE, w); }
}
