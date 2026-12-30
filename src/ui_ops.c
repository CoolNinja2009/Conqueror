/* ui_ops.c: New folder, Rename and Delete in the window: the sheet that asks for a name or confirms, then the
 * operation (ops.c), a toast saying what happened, and the new or renamed item selected once the folder shows it.
 * The wording follows docs/notes/file-ops-wording.md. Undo, Copy and Move are in ui_transfer.c. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app.h"
#include "picker.h"
#include "icons.h"
#include "plat/plat_ui.h"
#include "addr.h"
#include "ops.h"
#include "rpath.h"
#include "ui_commands.h"
#include "ui_net.h"
#include "ui_safety.h"
#include "ui_seeds.h"
#include "plat/plat_fileop.h"

typedef enum SheetKind { SHEET_NONE = 0, SHEET_NEW, SHEET_RENAME, SHEET_DELETE, SHEET_GROUP, SHEET_TEXT, SHEET_PNG, SHEET_CLOUD } SheetKind;

#define DELETE_LISTED 8   /* names shown in a permanent delete's confirmation */

static struct {
    SheetKind kind;
    bool permanent;            /* delete: for good, not to the Recycle Bin */
    bool focus;                /* give the name field focus when it's next built */
    bool is_dir;               /* rename: a folder; delete: the single item is a folder */
    uint32_t tab;              /* the tab it's for (uid) */
    char name[NAME_MAX_U8];    /* the field */
    char original[NAME_MAX_U8];
    char ext_ok[NAME_MAX_U8];  /* rename: the name whose change of extension was confirmed */
    char error[400];
    bool ext_ask;              /* rename: asking about the extension */
    wchar_t dir[ADDR_MAX];     /* new: where it goes */
    wchar_t path[ADDR_MAX];    /* rename: the item */
    uint32_t waiting;          /* New folder or Rename in a remote location: the Q.gen that it waits for */
    wchar_t **paths;           /* delete */
    OpsId *ids;                /* Add to New Folder: the selected identities */
    wchar_t *text;             /* Paste as text file: the clipboard at the time Paste was invoked */
    bool up;                   /* delete: the Enter that opened the sheet is up, so the next one is an answer */
    bool blank;                /* New text document: an empty file (text is NULL) */
    void *png;
    uint32_t png_size;
    bool choose_parent;
    char parent[ADDR_MAX * 3];
    int count;
    int cloud;                 /* online-only files the content search left out */
    char listed[DELETE_LISTED][NAME_MAX_U8];
} S;

static struct {
    OpsJob *job;
    uint32_t tab;
    bool permanent;
    char first[NAME_MAX_U8];
    wchar_t **paths;           /* the items of the job, for the outcome */
    int count;
    void *seeds;               /* the seeds that a permanent delete removes, for Undo (ui_seeds.c) */
} J;

static bool seeds_ask(bool permanent);   /* below */

/* The outcome of the last delete job (ui_ops_last). */
static struct {
    uint64_t seq;
    UiJobKind kind;
    OpsResult result;
    int pairs;
    UiJobPair pair[UI_JOB_PAIRS];
} Last;

bool ui_ops_sheet_open(void) { return S.kind != SHEET_NONE; }
bool ui_ops_busy(void) { return J.job != NULL; }

static bool busy(void) { return J.job || ui_xfer_busy(); }

static Tab *tab_by_uid(uint32_t uid) {
    return app_tab_by_uid(uid);
}

static void close_sheet(void) {
    for (int i = 0; i < S.count; i++) free(S.paths[i]);
    free(S.paths);
    free(S.ids);
    free(S.text);
    free(S.png);
    memset(&S, 0, sizeof S);
}

/* New folder and Rename in a remote location: the call waits for the server, so it runs on a worker thread. The
 * sheet stays open and waits (S.waiting) until ui_ops_update sees the result. */
static struct {
    PlatThread *thread;
    uint32_t gen;              /* the sheet that waits for it has S.waiting == gen */
    bool made;                 /* New folder (else Rename) */
    uint32_t tab;
    wchar_t dir[ADDR_MAX];     /* New folder: where */
    wchar_t path[ADDR_MAX];    /* Rename: the item */
    wchar_t name[300];
    char name8[NAME_MAX_U8];
    uint32_t error;            /* the worker's result, read after the thread ended */
} Q;

static unsigned quick_main(void *arg) {
    (void)arg;
    Q.error = Q.made ? ops_new_folder(Q.dir, Q.name) : ops_rename(Q.path, Q.name);
    app_wake();
    return 0;
}

/* The items an operation acts on: the selection, or the focused item when nothing is selected and its ring shows. */
static int targets(Tab *t, const FsEntry **out, int cap) {
    int n = 0;
    if (t->sel.count) {
        for (int i = 0; i < tab_count(t) && n < cap; i++) {
            const FsEntry *e = tab_at(t, i);
            if (tab_selected(t, e->id)) out[n++] = e;
        }
    } else if (t->focus && ui_files_focus_shown()) {
        int p = tab_find(t, t->focus);
        if (p >= 0 && cap > 0) out[n++] = tab_at(t, p);
    }
    return n;
}

bool ui_ops_can_new(const Tab *t) { return t && t->kind == LOC_DIR && t->path && !t->arc && !busy(); }
bool ui_ops_can_rename(const Tab *t) {
    if (t && t->arc) return ui_arc_can_rename(t);   /* an entry in an archive: an update of the archive */
    return t && tab_lists(t) && (t->sel.count >= 1 || (t->focus && ui_files_focus_shown())) && !busy();
}
bool ui_ops_can_delete(const Tab *t) {
    if (t && t->arc) return ui_arc_can_delete(t);
    return t && tab_lists(t) && (t->sel.count > 0 || (t->focus && ui_files_focus_shown())) && !busy();
}

/* Files only: Windows' share sheet doesn't take folders. */
bool ui_ops_can_share(const Tab *t) {
    if (!t || t->kind != LOC_DIR || t->arc || !(t->sel.count > 0 || (t->focus && ui_files_focus_shown())) || !shell_can_share())
        return false;
    int left = t->sel.count;
    for (int i = 0, n = tab_count(t); i < n && (left > 0 || !t->sel.count); i++) {
        const FsEntry *e = tab_at((Tab *)t, i);
        bool take = t->sel.count ? tab_selected(t, e->id) : e->id == t->focus;
        if (!take) continue;
        if (fs_is_dir(e)) return false;
        if (!t->sel.count) break;
        left--;
    }
    return true;
}

/* Calls fn for each selected video (or the focused one with nothing selected). */
static int each_video(const Tab *t, void (*fn)(const WatchKey *k, void *ctx), void *ctx) {
    if (!t || !tab_lists(t)) return 0;
    int n = 0, left = t->sel.count;
    static WatchKey k;
    for (int i = 0, c = tab_count(t); i < c && (left > 0 || !t->sel.count); i++) {
        const FsEntry *e = tab_at((Tab *)t, i);
        bool take = t->sel.count ? tab_selected(t, e->id) : (t->focus && e->id == t->focus);
        if (!take) continue;
        if (t->sel.count) left--;
        if (tab_watch_key(t, e, &k)) { fn(&k, ctx); n++; }
        if (!t->sel.count) break;
    }
    return n;
}

static void tally(const WatchKey *k, void *ctx) {
    WatchSel *s = ctx;
    WatchInfo w;
    s->videos++;
    if (watch_find(k, &w) && watch_has_progress(&w)) {
        s->with_progress++;
        if (w.completed) s->watched++;
    }
}

WatchSel ui_ops_watch_sel(const Tab *t) {
    WatchSel s = { 0 };
    each_video(t, tally, &s);
    return s;
}

static void mark_one(const WatchKey *k, void *ctx) { (void)ctx; watch_mark(k); }
static void clear_one(const WatchKey *k, void *ctx) { (void)ctx; watch_clear(k); }

void ui_ops_mark_watched(Tab *t) {
    int n = each_video(t, mark_one, NULL);
    if (n == 1) app_toast("Marked as watched");
    else if (n > 1) app_toast("%d videos marked as watched", n);
    else app_toast("Select a video first");
    bare_wake();
}

void ui_ops_clear_progress(Tab *t) {
    int n = each_video(t, clear_one, NULL);
    if (n == 1) app_toast("Progress cleared");
    else if (n > 1) app_toast("Progress cleared for %d videos", n);
    else app_toast("Select a video first");
    bare_wake();
}

const FsEntry *ui_ops_play_target(const Tab *t) {
    static WatchKey k;
    if (!t) return NULL;
    int f = t->focus ? tab_find((Tab *)t, t->focus) : -1;
    const FsEntry *e = f >= 0 ? tab_at((Tab *)t, f) : NULL;
    if (e && (!t->sel.count || tab_selected(t, e->id)) && tab_watch_key(t, e, &k)) return e;
    for (int i = 0, n = tab_count(t); i < n && t->sel.count; i++) {
        e = tab_at((Tab *)t, i);
        if (tab_selected(t, e->id) && tab_watch_key(t, e, &k)) return e;
    }
    return NULL;
}

bool ui_ops_can_resume(const Tab *t, const FsEntry *e) {
    static WatchKey k;
    WatchInfo w;
    return e && tab_watch_key(t, e, &k) && watch_find(&k, &w) && !w.completed && w.position_ms > 0;
}

void ui_ops_play(Tab *t, const FsEntry *e, bool resume, PlayerKind kind) {
    static WatchKey k;
    if (!e || !tab_watch_key(t, e, &k)) { app_toast("Select a video first"); return; }
    ui_ops_play_file(&k, resume, kind);
}

void ui_ops_play_file(const WatchKey *k, bool resume, PlayerKind kind) {
    if (ui_net_play_peer(k->path, kind)) return;  /* a video of a peer's share: a local stream */
    ui_net_progress_play(k);                      /* newer progress from a peer comes first (ui_net.c) */
    WatchInfo w;
    int64_t start = resume && watch_find(k, &w) ? watch_resume_ms(&w) : 0;
    wchar_t from[WATCH_PATH];   /* a seed plays from its copy at once, and the progress stays with the seed */
    const bool seed = ui_seeds_play_from(k->path, from, WATCH_PATH);
    if (!seed) ui_seeds_opens(k->path);
    switch (player_play_from(k->path, seed ? from : k->path, start, kind)) {
    case PLAYER_STARTED: break;
    case PLAYER_MISSING:
        if (kind == PLAYER_PREFERRED) ui_getplayer_offer(k->path);   /* neither: the default app, and an offer */
        else app_toast(kind == PLAYER_VLC ? "VLC isn't installed" : "mpv isn't installed");
        break;
    default: app_toast("The player couldn't start"); break;
    }
}

PlayerKind ui_ops_other_player(void) {
    PlayerKind other = player_preferred() == PLAYER_VLC ? PLAYER_MPV : PLAYER_VLC;
    return player_available(other) && player_available(player_preferred()) ? other : PLAYER_PREFERRED;
}

void ui_ops_share(Tab *t) {
    if (!ui_ops_can_share(t)) return;
    wchar_t **list;
    int n = ui_xfer_selection(t, &list);
    if (!n) return;
    bool any_dir = false;
    for (int i = 0; i < n; i++) {
        uint32_t a = plat_attrs(list[i]);
        any_dir |= a != PLAT_ATTR_INVALID && (a & PLAT_ATTR_DIRECTORY);
    }
    if (!shell_share((const wchar_t *const *)list, n))
        app_toast(any_dir ? "Folders can't be shared. Share the files inside instead." : "Couldn't open Share");
    for (int i = 0; i < n; i++) free(list[i]);
    free(list);
}

/* A free name in a remote folder, from the listing that the tab shows: a check on the server for each name would
 * wait for the server on the UI thread. The server refuses a name that is in use after all. */
static void listed_free_name(Tab *t, const wchar_t *base, wchar_t *out, int cap) {
    char b8[300], n8[320];
    u8_from_w(b8, sizeof b8, base, -1);
    for (int i = 1; i < 1000; i++) {
        if (i == 1) snprintf(n8, sizeof n8, "%s", b8);
        else snprintf(n8, sizeof n8, "%s (%d)", b8, i);
        bool used = false;
        for (int k = 0; k < tab_count(t) && !used; k++) used = _stricmp(tab_at(t, k)->name, n8) == 0;
        if (!used) break;
    }
    w_from_u8(out, cap, n8, -1);
}

void ui_ops_new_folder(Tab *t) {
    if (!ui_ops_can_new(t)) return;
    close_sheet();
    wchar_t name[300];
    if (rpath_is_remote(t->path)) listed_free_name(t, L"New folder", name, countof(name));
    else if (!ops_free_name(t->path, L"New folder", name, countof(name))) wcscpy(name, L"New folder");
    S.kind = SHEET_NEW;
    S.tab = t->uid;
    S.focus = true;
    wcsncpy(S.dir, t->path, ADDR_MAX - 1);
    u8_from_w(S.name, sizeof S.name, name, -1);
}

static bool paste_name_sheet(Tab *t, SheetKind kind, const char *name) {
    if (!ui_ops_can_new(t)) return false;
    close_sheet();
    S.kind = kind;
    S.tab = t->uid;
    S.focus = true;
    wcsncpy(S.dir, t->path, ADDR_MAX - 1);
    snprintf(S.name, sizeof S.name, "%s", name);
    return true;
}

void ui_ops_paste_text(Tab *t, wchar_t *text) {
    if (paste_name_sheet(t, SHEET_TEXT, "Pasted text.txt")) S.text = text;
    else free(text);
}

/* New > Text document, as in Explorer: an empty file, named in the sheet. */
void ui_ops_new_text_file(Tab *t) {
    if (!ui_ops_can_new(t)) return;
    /* "New Text Document.txt", then "New Text Document (2).txt", as Explorer names them */
    char u8[NAME_MAX_U8];
    bool remote = rpath_is_remote(t->path);
    for (int i = 1; i < 1000; i++) {
        if (i == 1) snprintf(u8, sizeof u8, "New Text Document.txt");
        else snprintf(u8, sizeof u8, "New Text Document (%d).txt", i);
        bool used = false;
        if (remote) {
            for (int k = 0; k < tab_count(t) && !used; k++) used = _stricmp(tab_at(t, k)->name, u8) == 0;
        } else {
            wchar_t w[300];
            used = w_from_u8(w, countof(w), u8, -1) && ops_taken(t->path, w);
        }
        if (!used) break;
    }
    if (paste_name_sheet(t, SHEET_TEXT, u8)) S.blank = true;
}

void ui_ops_paste_png(Tab *t, void *data, uint32_t count) {
    if (paste_name_sheet(t, SHEET_PNG, "Screenshot.png")) { S.png = data; S.png_size = count; }
    else free(data);
}

void ui_ops_group(Tab *t, const wchar_t *const *paths, int n) {
    if (!t || busy()) return;
    close_sheet();
    if (paths && n > 0) {
        S.paths = calloc((size_t)n, sizeof *S.paths);
        for (int i = 0; S.paths && i < n; i++) {
            if (!(S.paths[i] = w_dup(paths[i]))) break;
            S.count++;
        }
        if (S.count != n) { close_sheet(); app_toast("Couldn't read the selection. Try again."); return; }
    } else S.count = ui_xfer_selection(t, &S.paths);
    if (!S.count) { close_sheet(); app_toast("Select files or folders to group first."); return; }
    S.ids = calloc((size_t)S.count, sizeof *S.ids);
    if (!S.ids) { close_sheet(); app_toast("Couldn't read the selection. Try again."); return; }
    for (int i = 0; i < S.count; i++) {
        wchar_t parent[ADDR_MAX];
        if (!ops_identity(S.paths[i], &S.ids[i]) || !path_parent(S.paths[i], parent, ADDR_MAX)) {
            app_toast("Couldn't read a selected item. Refresh, then try again.");
            close_sheet();
            return;
        }
        if (i == 0) wcscpy(S.dir, parent);
        else if (plat_path_cmp(S.dir, parent)) S.choose_parent = true;
    }
    wchar_t name[300] = L"New folder";
    if (!S.choose_parent) ops_free_name(S.dir, L"New folder", name, countof(name));
    S.kind = SHEET_GROUP;
    S.tab = t->uid;
    S.focus = true;
    u8_from_w(S.name, sizeof S.name, name, -1);
}

void ui_ops_rename_path(Tab *t, const wchar_t *path) {
    if (!t || !path || busy() || wcslen(path) >= ADDR_MAX) return;
    wchar_t api[ADDR_MAX + 16];
    path_for_api(api, countof(api), path);
    uint32_t attrs = plat_attrs(api);
    if (attrs == PLAT_ATTR_INVALID) { app_toast("That item is gone. Refresh the folder, then try again."); return; }
    close_sheet();
    S.kind = SHEET_RENAME;
    S.tab = t->uid;
    S.focus = true;
    S.is_dir = (attrs & PLAT_ATTR_DIRECTORY) != 0;
    wcscpy(S.path, path);
    u8_from_w(S.name, sizeof S.name, path_leaf(path), -1);
    strcpy(S.original, S.name);
}

void ui_ops_rename(Tab *t) {
    if (t && t->arc) { ui_arc_rename(t); return; }
    if (!ui_ops_can_rename(t)) return;
    if (t->sel.count > 1) { close_sheet(); ui_rename_open(t); return; }   /* several: the bulk rename sheet */
    const FsEntry *e = NULL;
    if (targets(t, &e, 1) != 1) return;
    close_sheet();
    S.kind = SHEET_RENAME;
    S.tab = t->uid;
    S.focus = true;
    S.is_dir = fs_is_dir(e);
    tab_entry_path(t, e, S.path, ADDR_MAX);
    snprintf(S.name, sizeof S.name, "%s", e->name);
    snprintf(S.original, sizeof S.original, "%s", e->name);
    if (!S.path[0]) close_sheet();
}

/* Content search: online-only files are left out, since reading them downloads them. This asks before including them. */
void ui_ops_search_cloud(Tab *t) {
    if (!t || t->kind != LOC_DIR || !tab_content_shown(t) || !t->search_q[0]) {
        app_toast("Search inside files in a folder first.");
        return;
    }
    if (!t->progress.cloud) { app_toast("This search didn't skip any online-only files."); return; }
    close_sheet();
    S.kind = SHEET_CLOUD;
    S.cloud = t->progress.cloud;
    S.tab = t->uid;
}

void ui_ops_delete(Tab *t, bool permanent) {
    if (t && t->arc) { ui_arc_delete(t); return; }   /* always permanent: an archive has no Recycle Bin */
    if (!ui_ops_can_delete(t)) return;
    int cap = t->sel.count ? t->sel.count : 1;
    const FsEntry **es = malloc(sizeof *es * (size_t)cap);
    if (!es) return;
    int n = targets(t, es, cap);
    close_sheet();
    S.paths = calloc((size_t)(n ? n : 1), sizeof *S.paths);
    for (int i = 0; S.paths && i < n; i++) {
        wchar_t p[ADDR_MAX];
        tab_entry_path(t, es[i], p, ADDR_MAX);
        if (!p[0] || !(S.paths[S.count] = w_dup(p))) continue;
        if (S.count < DELETE_LISTED) snprintf(S.listed[S.count], NAME_MAX_U8, "%s", es[i]->name);
        if (S.count == 0) S.is_dir = fs_is_dir(es[i]);
        S.count++;
    }
    free(es);
    if (!S.count) { close_sheet(); return; }
    if (ui_instant_needs((const wchar_t *const *)S.paths, S.count)) { close_sheet(); return; }
    if (seeds_ask(permanent)) return;
    S.kind = SHEET_DELETE;
    S.permanent = permanent || rpath_is_remote(S.paths[0]);   /* a remote location has no Recycle Bin */
    S.tab = t->uid;
}

static void start_delete(void);

static void delete_paths(const wchar_t *const *paths, int n, bool permanent, bool confirmed);

/* The delete goes on after the question about the seeds that need an item (ui_seeds_asks): that sheet was the confirmation. */
typedef struct Later { wchar_t **paths; int n; bool permanent; } Later;
static void later_free(void *ctx) {
    Later *l = ctx;
    for (int i = 0; i < l->n; i++) free(l->paths[i]);
    free(l->paths);
    free(l);
}
static void later_go(void *ctx) {
    Later *l = ctx;
    delete_paths((const wchar_t *const *)l->paths, l->n, l->permanent, true);
    later_free(l);
}
/* True: the question is open, and it has S.paths now. */
static bool seeds_ask(bool permanent) {
    Later *l = calloc(1, sizeof *l);
    if (!l) return false;
    *l = (Later){ S.paths, S.count, permanent };
    if (!ui_seeds_asks((const wchar_t *const *)S.paths, S.count, permanent ? UI_SEEDS_DELETE_PERMANENT : UI_SEEDS_DELETE, later_go, later_free, l)) { free(l); return false; }
    S.paths = NULL;
    S.count = 0;
    close_sheet();
    return true;
}

void ui_ops_delete_paths(const wchar_t *const *paths, int n, bool permanent) { delete_paths(paths, n, permanent, false); }

/* Retry in the sheet of ui_safety.c: the user confirmed this delete before it failed */
void ui_ops_delete_confirmed(const wchar_t *const *paths, int n, bool permanent) {
    delete_paths(paths, n, permanent, true);
}

static void delete_paths(const wchar_t *const *paths, int n, bool permanent, bool confirmed) {
    bool unattended = ui_cmd_unattended(NULL);
    if (unattended && permanent) {
        app_toast("A rule can't delete items permanently.");
        ui_cmd_unattended_note(UI_NOTE_REFUSED, "A rule can't delete items permanently.");
        return;
    }   /* a second guard */
    if (n <= 0 || !paths) return;
    if (busy()) {
        app_toast("Wait for the current operation to finish, then delete.");
        ui_cmd_unattended_note(UI_NOTE_REFUSED, "Another operation is running.");
        return;
    }
    Tab *t = active_tab();
    if (!t) return;
    close_sheet();
    S.paths = calloc((size_t)n, sizeof *S.paths);
    for (int i = 0; S.paths && i < n; i++) {
        if (!paths[i] || !paths[i][0] || !(S.paths[S.count] = w_dup(paths[i]))) continue;
        if (S.count < DELETE_LISTED) u8_for_view(S.listed[S.count], NAME_MAX_U8, path_leaf(paths[i]));
        if (S.count == 0) {
            wchar_t api[ADDR_MAX + 16];
            path_for_api(api, countof(api), paths[i]);
            uint32_t a = plat_attrs(api);
            S.is_dir = a != PLAT_ATTR_INVALID && (a & PLAT_ATTR_DIRECTORY);
        }
        S.count++;
    }
    if (!S.count) { close_sheet(); return; }
    if (ui_instant_needs((const wchar_t *const *)S.paths, S.count)) {
        ui_cmd_unattended_note(UI_NOTE_REFUSED, "The item is still being copied.");
        close_sheet();
        return;
    }
    if (unattended && ui_seeds_needs((const wchar_t *const *)S.paths, S.count)) {
        ui_cmd_unattended_note(UI_NOTE_REFUSED, "A seed needs the item.");
        close_sheet();
        return;
    }
    if (!unattended && !confirmed && seeds_ask(permanent)) return;
    S.permanent = permanent || rpath_is_remote(S.paths[0]);   /* a remote location has no Recycle Bin */
    S.tab = t->uid;
    S.kind = SHEET_DELETE;
    if (unattended || confirmed) start_delete();   /* the accepted dry run was the confirmation */
}

/* ---- doing it ------------------------------------------------------------------------------------------------ */

static const char *name_problem(OpsName k, const char *name, char *buf, int cap) {
    switch (k) {
    case OPS_NAME_EMPTY: return S.kind == SHEET_NEW || S.kind == SHEET_GROUP ? "Enter a folder name." : "Enter a name.";
    case OPS_NAME_CHARS: return "Names can't contain " W_BAD_CHARS ". Choose another name.";
    case OPS_NAME_RESERVED: snprintf(buf, (size_t)cap, "\"%s\" is reserved by " W_OS ". Choose another name.", name); return buf;
    case OPS_NAME_DOTS: return PLAT_ROOT_LEN == 1 ? "Use a name other than . or .." : "Use a name other than . or .., and remove any space or period at the end.";
    case OPS_NAME_LONG: return "That name is too long. Use 255 characters or fewer.";
    default: return NULL;
    }
}

static const char *ext_of(const char *name) {
    const char *dot = strrchr(name, '.');
    return dot && dot != name ? dot : "";
}

static void win_error(uint32_t e, const char *name) {
    switch (e) {
    case PLAT_ERR_ALREADY_EXISTS:
    case PLAT_ERR_FILE_EXISTS:
        snprintf(S.error, sizeof S.error, "An item named \"%s\" is already here. Choose another name.", name);
        break;
    case PLAT_ERR_SHARING_VIOLATION:
    case PLAT_ERR_LOCK_VIOLATION:
        snprintf(S.error, sizeof S.error, "\"%s\" is open in another app. Close it there, then try again.", S.original);
        break;
    case PLAT_ERR_ACCESS_DENIED:
        snprintf(S.error, sizeof S.error, "You don't have permission to change this folder. Ask its owner, or choose another location.");
        break;
    case PLAT_ERR_WRITE_PROTECT:
        snprintf(S.error, sizeof S.error, "This drive is read-only. Choose another location.");
        break;
    case PLAT_ERR_FILE_NOT_FOUND:
    case PLAT_ERR_PATH_NOT_FOUND:
        snprintf(S.error, sizeof S.error, "It changed or was removed. Refresh the folder and try again.");
        break;
    case PLAT_ERR_FILENAME_EXCED_RANGE:
        snprintf(S.error, sizeof S.error, "The path would be too long. Use a shorter name.");
        break;
    case PLAT_ERR_BUSY:
        snprintf(S.error, sizeof S.error, "Wait for the current transfer to finish.");
        break;
    case PLAT_ERR_CIRCULAR_DEPENDENCY:
        snprintf(S.error, sizeof S.error, "Choose a parent folder outside the selected items.");
        break;
    default:
        snprintf(S.error, sizeof S.error, W_OS " couldn't make the change (" W_ERR_TEXT ").", W_ERR_ARG(e));
        break;
    }
}

static void submit_group(Tab *t, const wchar_t *name) {
    if (!t) { close_sheet(); return; }
    if (S.choose_parent) {
        wchar_t input[ADDR_MAX];
        w_from_u8(input, ADDR_MAX, S.parent, -1);
        bool absolute = plat_is_abs(input);
        if (!absolute || !path_normalize(S.dir, ADDR_MAX, input)) {
            snprintf(S.error, sizeof S.error, "Enter the full path to an existing destination folder.");
            return;
        }
        wchar_t api[ADDR_MAX + 16];
        path_for_api(api, countof(api), S.dir);
        uint32_t attrs = plat_attrs(api);
        if (attrs == PLAT_ATTR_INVALID || !(attrs & PLAT_ATTR_DIRECTORY)) {
            snprintf(S.error, sizeof S.error, "The destination folder is unavailable. Choose another folder.");
            return;
        }
    }
    uint32_t error = ui_xfer_group(t, S.paths, S.ids, S.count, S.dir, name);
    if (error) { win_error(error, S.name); S.focus = true; return; }
    close_sheet();
}

static void named_done(uint32_t e, bool made, Tab *t, const wchar_t *dir, const wchar_t *path, const wchar_t *wname,
                       const char *name8, bool sheet);

static void submit_name(void) {
    char buf[300];
    if (S.waiting) return;   /* the remote change is not finished */
    wchar_t wname[NAME_MAX_U8];   /* all of the field: a name that is too long must come to the check */
    S.error[0] = 0;
    if (S.kind == SHEET_RENAME && !strcmp(S.name, S.original)) { close_sheet(); return; }
    w_from_u8(wname, countof(wname), S.name, -1);
    const char *problem = name_problem(ops_check_name(wname), S.name, buf, sizeof buf);
    if (problem) { snprintf(S.error, sizeof S.error, "%s", problem); return; }
    if (S.kind == SHEET_RENAME && !S.is_dir && _stricmp(ext_of(S.name), ext_of(S.original)) && strcmp(S.ext_ok, S.name)) {
        S.ext_ask = true;   /* asked once for this name */
        return;
    }
    Tab *t = tab_by_uid(S.tab);
    if (S.kind == SHEET_GROUP) { submit_group(t, wname); return; }
    if (S.kind == SHEET_TEXT || S.kind == SHEET_PNG) {
        if (S.kind == SHEET_PNG && _stricmp(ext_of(S.name), ".png")) {
            snprintf(S.error, sizeof S.error, "Use a .png extension for the screenshot.");
            return;
        }
        uint32_t error = S.blank ? ops_new_data(S.dir, wname, "", 0)
                       : S.kind == SHEET_TEXT ? ops_new_text(S.dir, wname, S.text)
                                             : ops_new_data(S.dir, wname, S.png, S.png_size);
        if (error) { win_error(error, S.name); S.focus = true; return; }
        wchar_t path[ADDR_MAX];
        uint32_t mark = ui_undo_mark();
        if (path_join(path, ADDR_MAX, S.dir, wname)) ui_undo_new_file(path, S.name);
        app_toast("Created \"%s\"", S.name);
        app.toast_undo = ui_undo_mark() != mark;   /* a remote file has no record */
        if (app.toast_undo) bare_wake_in(6.2f);
        if (t) { tab_select_soon(t, S.name); tab_reload(t, true); }
        close_sheet();
        return;
    }
    bool made = S.kind == SHEET_NEW;
    if (rpath_is_remote(made ? S.dir : S.path)) {
        if (Q.thread) { snprintf(S.error, sizeof S.error, "Wait for the last change to finish."); return; }
        Q.gen++;
        Q.made = made;
        Q.tab = S.tab;
        wcsncpy(Q.dir, S.dir, ADDR_MAX - 1);
        wcsncpy(Q.path, S.path, ADDR_MAX - 1);
        wcsncpy(Q.name, wname, countof(Q.name) - 1);
        snprintf(Q.name8, sizeof Q.name8, "%s", S.name);
        Q.thread = plat_thread_start(quick_main, NULL);
        if (Q.thread) S.waiting = Q.gen;
        else snprintf(S.error, sizeof S.error, "Couldn't start the change. Try again.");
        return;
    }
    const wchar_t *source = S.path;
    if (!made) ui_seeds_let_go(&source, 1);
    uint32_t e = made ? ops_new_folder(S.dir, wname) : ops_rename(S.path, wname);
    named_done(e, made, t, S.dir, S.path, wname, S.name, true);
}

/* The end of New folder or Rename: an error in the sheet, or the toast, Undo and the selection. sheet: the sheet
 * still shows this change. */
static void named_done(uint32_t e, bool made, Tab *t, const wchar_t *dir, const wchar_t *path, const wchar_t *wname,
                       const char *name8, bool sheet) {
    if (e) {
        /* a program uses the item, or it needs an administrator: the sheet of ui_safety.c, with Retry */
        if (sheet && !made && !rpath_is_remote(path) && ui_safety_failed(UI_SAFE_RENAME, &path, &e, 1, wname)) {
            close_sheet();
            return;
        }
        if (sheet) { win_error(e, name8); S.focus = true; }
        else app_toast("Couldn't %s \"%s\".", made ? "create" : "rename to", name8);
        return;
    }
    char name[NAME_MAX_U8];
    snprintf(name, sizeof name, "%s", name8);
    wchar_t now[ADDR_MAX], old_name[300];
    if (made) path_join(now, ADDR_MAX, dir, wname);
    else {
        wchar_t parent[ADDR_MAX];
        wcsncpy(old_name, path_leaf(path), countof(old_name) - 1);
        old_name[countof(old_name) - 1] = 0;
        if (!path_parent(path, parent, ADDR_MAX) || !path_join(now, ADDR_MAX, parent, wname)) now[0] = 0;
    }
    ui_tree_changed_path(made ? dir : (now[0] ? now : path));
    if (!made && now[0]) icons_moved(path, now);   /* a folder keeps the icon it was given */
    if (!made && now[0]) ui_seeds_moved(path, now);
    const wchar_t *place = now;
    if (!made && now[0]) ui_xfer_tags_moved(&path, &place, 1);
    if (sheet) close_sheet();
    app_toast(made ? "Created \"%s\"" : "Renamed to \"%s\"", name);
    if (now[0]) {
        uint32_t mark = ui_undo_mark();
        if (made) ui_undo_new_folder(now, name);
        else ui_undo_rename(now, old_name);
        app.toast_undo = ui_undo_mark() != mark;   /* a remote item has no record */
        if (app.toast_undo) bare_wake_in(6.2f);
    }
    if (t) {
        if (tab_searching(t)) tab_reload(t, true);   /* a search isn't watched: run it again */
        tab_select_soon(t, name);
        if (made && picker_active()) picker_made(t, name);
    }
}

static void start_delete(void) {
    ui_seeds_let_go((const wchar_t *const *)S.paths, S.count);
    free(J.seeds);
    J.seeds = ui_seeds_before_delete((const wchar_t *const *)S.paths, S.count, !S.permanent);
    J.job = ops_delete((const wchar_t *const *)S.paths, S.count, !S.permanent, plat_ui_owner(), app_wake);
    if (!J.job) {
        app_toast("Couldn't start deleting. Nothing was changed.");
        ui_cmd_unattended_note(UI_NOTE_REFUSED, "Couldn't start deleting. Nothing was changed.");
        close_sheet();
        return;
    }
    J.tab = S.tab;
    J.permanent = S.permanent;
    snprintf(J.first, sizeof J.first, "%s", S.listed[0]);
    J.paths = S.paths;   /* the job keeps the list for the outcome */
    J.count = S.count;
    S.paths = NULL;
    S.count = 0;
    close_sheet();
}

/* Keeps the outcome of the job that ended (ui_ops_last), then frees the list of the job. */
static void keep_outcome(const OpsResult *r) {
    for (int i = 0; i < Last.pairs; i++) free((void *)Last.pair[i].from);
    memset(Last.pair, 0, sizeof Last.pair);
    Last.seq++;
    Last.kind = J.permanent ? UI_JOB_DELETE_PERMANENT : UI_JOB_DELETE;
    Last.result = *r;
    Last.pairs = 0;
    for (int i = 0; i < J.count; i++) {
        if (Last.pairs < UI_JOB_PAIRS) {
            UiJobPair *p = &Last.pair[Last.pairs++];
            p->state = ops_item(J.job, i, NULL, &p->error, NULL);
            p->from = J.paths[i];   /* the outcome takes the string */
            J.paths[i] = NULL;
        }
        free(J.paths[i]);
    }
    free(J.paths);
    J.paths = NULL;
    J.count = 0;
}

bool ui_ops_last(UiJobOutcome *out) {
    if (!Last.seq) return false;
    out->seq = Last.seq;
    out->kind = Last.kind;
    out->result = Last.result;
    out->pairs = Last.pairs;
    out->pair = Last.pair;
    return true;
}

/* The remote New folder or Rename finished: its result goes to the sheet that waits, or to a toast. */
static void quick_update(void) {
    if (!Q.thread || !plat_wait(Q.thread, 0)) return;
    plat_thread_join(Q.thread, PLAT_FOREVER);
    plat_thread_free(Q.thread);
    Q.thread = NULL;
    bool sheet = S.waiting == Q.gen;
    if (sheet) S.waiting = 0;
    Tab *t = tab_by_uid(Q.tab);
    named_done(Q.error, Q.made, t, Q.dir, Q.path, Q.name, Q.name8, sheet);
    if (t && !Q.error) tab_reload(t, true);   /* a remote folder is not watched */
}

void ui_ops_update(void) {
    quick_update();
    OpsResult r;
    if (!J.job || !ops_finished(J.job, &r)) return;
    const bool seeds = J.seeds && r.done > 0 && !r.failed && !r.aborted;   /* Undo makes them again */
    const bool not_binned = seeds && !J.permanent;
    bool can_undo = false;
    if (!J.permanent && r.done > 0) {
        /* Undo puts the items back from the Recycle Bin. An item that the shell deleted for good (too large for the
         * Recycle Bin) has no path there, and Undo leaves it out. */
        const wchar_t **recycled = calloc((size_t)J.count, sizeof *recycled);
        for (int i = 0; recycled && i < J.count; i++) {
            const wchar_t *now = NULL;
            if (ops_item(J.job, i, &now, NULL, NULL) == OPS_ITEM_DONE) recycled[i] = now;
        }
        if (recycled) {
            const wchar_t *const *from = (const wchar_t *const *)J.paths;
            can_undo = seeds ? ui_seeds_after_delete(J.seeds, from, recycled, J.count, J.first) : ui_undo_recycle(from, recycled, J.count, J.first);
            if (seeds) J.seeds = NULL;
        }
        free(recycled);
    }
    if (J.seeds && seeds && J.permanent) can_undo = ui_seeds_after_delete(J.seeds, NULL, NULL, 0, J.first);
    else free(J.seeds);
    J.seeds = NULL;
    /* Windows can delete an item for good after its own warning. It then has no place in the Recycle Bin. */
    int binned = 0, nuked = 0;
    for (int i = 0; !J.permanent && i < J.count; i++) {
        const wchar_t *now = NULL;
        if (ops_item(J.job, i, &now, NULL, NULL) != OPS_ITEM_DONE) continue;
        if (now) binned++;
        else nuked++;
    }
    const bool forever = J.permanent || (nuked && !binned);
    bool sheet = false;   /* items that a program uses or that need an administrator: the sheet of ui_safety.c */
    uint32_t *errors = r.failed ? calloc((size_t)J.count, sizeof *errors) : NULL;
    for (int i = 0; errors && i < J.count; i++) {
        uint32_t e = 0;
        if (ops_item(J.job, i, NULL, &e, NULL) == OPS_ITEM_FAILED) errors[i] = plat_fileop_err_of((PlatResult)e);
    }
    if (errors)
        sheet = ui_safety_failed(J.permanent ? UI_SAFE_DELETE : UI_SAFE_RECYCLE, (const wchar_t *const *)J.paths, errors,
                                 J.count, NULL);
    free(errors);
    ui_seeds_changed((const wchar_t *const *)J.paths, J.count, J.permanent);
    keep_outcome(&r);
    ops_free(J.job);
    J.job = NULL;
    ui_sizes_after_ops();
    if (sheet && r.done == 0) {
        /* the sheet tells what failed */
    } else if (r.done == 0 && (r.aborted || r.failed == 0)) app_toast("Canceled. No items were changed.");
    else if (not_binned && r.count == 1) app_toast("Deleted \"%s\". Seeds don't go to the " W_BIN ".", J.first);
    else if (not_binned) app_toast(r.done == 1 ? "Deleted %d item. Seeds don't go to the " W_BIN "."
                                               : "Deleted %d items. Seeds don't go to the " W_BIN ".", r.done);
    else if (r.failed == 0 && binned && nuked)
        app_toast("Moved to the " W_BIN ": %d. Permanently deleted: %d.", binned, nuked);
    else if (r.failed == 0 && r.count == 1)
        app_toast(forever ? "Permanently deleted \"%s\"" : "Moved \"%s\" to the " W_BIN, J.first);
    else if (r.failed == 0 && r.done == 1)
        app_toast(forever ? "Permanently deleted 1 item" : "Moved 1 item to the " W_BIN);
    else if (r.failed == 0)
        app_toast(forever ? "Permanently deleted %d items" : "Moved %d items to the " W_BIN, r.done);
    else if (r.done == 0)
        app_toast(r.count == 1 ? "\"%s\" couldn't be deleted. It may be open in another app, or you may not have permission."
                               : "None of the items could be deleted. They may be open in another app, or you may not have permission.",
                  J.first);
    else
        app_toast("Deleted %d of %d items. %d couldn't be deleted and may be open "
                  "in another app.", r.done, r.count, r.failed);
    if (can_undo && r.done > 0 && r.failed == 0) {   /* docs/notes/file-ops-wording.md: Undo on the Recycle Bin toast */
        app.toast_undo = true;
        bare_wake_in(6.2f);
    }
    Tab *t = tab_by_uid(J.tab);
    if (t && tab_searching(t)) tab_reload(t, true);
}

/* ---- the sheet ----------------------------------------------------------------------------------------------- */

static void sheet_title(uint32_t glyph, const char *text, BareColor c) {
    bare_row(.gap = 10, .align = BARE_CENTER) {
        ui_icon(glyph, 18, c);
        bare_text(text, .font = app.font, .size = 17, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
    }
}

/* A line breaks only at a space or a hyphen. A longer word than a line (a file name) keeps its start and its end. */
static void body(const char *text, BareColor c) {
    enum { START = 30, END = 14 };   /* characters */
    char out[ADDR_MAX * 3 + 80];
    int n = 0;
    for (const char *p = text; *p && n < (int)sizeof out - 8;) {
        int bytes = 0, chars = 0, head = 0;
        for (; p[bytes] && p[bytes] != ' ' && (!bytes || p[bytes - 1] != '-'); bytes++) {
            if ((p[bytes] & 0xC0) == 0x80) continue;
            if (chars++ == START) head = bytes;
        }
        if (!bytes) { out[n++] = *p++; continue; }
        int tail = bytes;
        if (chars > START + END + 1)
            for (int k = 0; k < END; k++) do tail--; while ((p[tail] & 0xC0) == 0x80);
        else tail = head = 0;
        if (n + head + 3 + bytes - tail >= (int)sizeof out) break;
        memcpy(out + n, p, (size_t)head);
        n += head;
        if (tail) { memcpy(out + n, "\xE2\x80\xA6", 3); n += 3; }
        memcpy(out + n, p + tail, (size_t)(bytes - tail));
        n += bytes - tail;
        p += bytes;
    }
    out[n] = 0;
    bare_text(out, .font = app.font, .size = L.font, .color = c, .shadow = L.text_shadow);
}

/* S.dir for a sentence. A line breaks only at a space or a hyphen, so a long path would leave the sheet: it keeps its
 * start and its last two folders. */
static void where_text(char *out, int cap) {
    enum { FITS = 50 };
    u8_from_w(out, cap, S.dir, -1);
    int n = (int)strlen(out), cut = n, parts = 0;
    if (n <= FITS) return;
    while (cut > 0 && parts < 2)
        if (plat_is_sep((unsigned char)out[--cut])) parts++;
    int head = 0;
    while (head < cut && !plat_is_sep((unsigned char)out[head])) head++;
    head++;
    if (parts < 2 || cut < head + 3) return;
    memcpy(out + head, "\xE2\x80\xA6", 3);
    memmove(out + head + 3, out + cut, (size_t)(n - cut) + 1);
}

static void name_sheet(void) {
    char line[ADDR_MAX * 3 + 80], where[ADDR_MAX * 3];
    bool group = S.kind == SHEET_GROUP;
    if (group) {
        sheet_title(IC_FOLDER, "Add to new folder", L.accent);
        if (S.choose_parent) snprintf(line, sizeof line, S.count == 1 ? "Move %d item into a new folder. Enter the parent folder."
                                                                      : "Move %d items into a new folder. Enter the parent folder.",
                                            S.count);
        else {
            where_text(where, sizeof where);
            if (S.count == 1) snprintf(line, sizeof line, "Move 1 item into a new folder in %s.", where);
            else snprintf(line, sizeof line, "Move %d items into a new folder in %s.", S.count, where);
        }
    } else if (S.kind == SHEET_TEXT || S.kind == SHEET_PNG) {
        sheet_title(IC_DOC, S.blank ? "New text document" : S.kind == SHEET_TEXT ? "Paste as text file" : "Paste screenshot",
                    L.accent);
        where_text(where, sizeof where);
        snprintf(line, sizeof line, S.blank ? "Enter a name. It goes in %s." : S.kind == SHEET_TEXT ? "Save the clipboard text in %s."
                                                                            : "Save the screenshot in %s.", where);
    } else if (S.kind == SHEET_NEW) {
        sheet_title(IC_FOLDER, "New folder", L.accent);
        where_text(where, sizeof where);
        snprintf(line, sizeof line, "Enter a name. It goes in %s.", where);
    } else {
        sheet_title(IC_RENAME, "Rename", L.accent);
        snprintf(line, sizeof line, "Enter a new name for \"%s\".", S.original);
    }
    body(line, L.muted);
    BareBox box = { .padding = 9, .radius = L.liquid ? 12.0f : 4.0f, .color = L.field, .border = 1,
                    .border_color = S.error[0] ? L.danger : L.accent };
    BareId focus = group && S.choose_parent ? BARE_ID("group_parent") : BARE_ID("sheet_name");
    if (S.focus) {   /* before the field is built this frame, or the request is dropped */
        S.focus = false;
        bare_focus(focus);
        /* Rename of a file: the name is selected without its extension, as in Explorer */
        const char *dot = (S.kind == SHEET_RENAME && !S.is_dir && !group) || S.blank ? strrchr(S.name, '.') : NULL;
        if (dot && dot > S.name) bare_edit_select(focus, 0, (int)(dot - S.name));
        else bare_edit(focus, BARE_EDIT_SELECT_ALL);
    }
    bool parent_enter = false;
    if (group && S.choose_parent) {
        body("Parent folder", L.muted);
        BareState parent = bare_input(S.parent, sizeof S.parent, .id = BARE_ID("group_parent"), .style = &box,
                                      .width = BARE_GROW, .caret = L.accent, .label = "Parent folder");
        parent_enter = parent.submitted;
        body("New folder name", L.muted);
    }
    char before[NAME_MAX_U8];
    memcpy(before, S.name, sizeof before);
    BareState f = bare_input(S.name, sizeof S.name, .id = BARE_ID("sheet_name"), .style = &box, .width = BARE_GROW,
                             .caret = L.accent, .label = group ? "New folder name" : "Name");
    if (strcmp(before, S.name)) { S.error[0] = 0; S.ext_ask = false; }   /* typing clears the complaint */
    bool enter = f.submitted || parent_enter;
    if (S.error[0]) body(S.error, L.danger);
    if (S.ext_ask) {
        snprintf(line, sizeof line, "Change the extension from \"%s\" to \"%s\"? The file may not open the same way.",
                 ext_of(S.original)[0] ? ext_of(S.original) : "none", ext_of(S.name)[0] ? ext_of(S.name) : "none");
        body(line, L.text);
    }
    bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
        bool cancel = ui_button(BARE_ID("sheet_cancel"), 0, S.ext_ask ? "Keep editing" : "Cancel", true, false).clicked;
        const char *ok = S.waiting ? (S.kind == SHEET_NEW ? "Creating\xE2\x80\xA6" : "Saving\xE2\x80\xA6")
                         : group ? "Create and move" : S.ext_ask ? "Change" : S.kind == SHEET_NEW ? "Create" : "Save";
        bool go = ui_button(BARE_ID("sheet_ok"), 0, ok, !S.waiting, true).clicked || enter;
        if (cancel && S.ext_ask) { S.ext_ask = false; S.focus = true; }
        else if (cancel) close_sheet();
        else if (go) {
            if (S.ext_ask) { snprintf(S.ext_ok, sizeof S.ext_ok, "%s", S.name); S.ext_ask = false; }
            submit_name();
        }
    }
}

static void delete_sheet(void) {
    char title[96], line[NAME_MAX_U8 + 200];
    bool one = S.count == 1;
    if (!S.permanent) {
        if (one) snprintf(title, sizeof title, S.is_dir ? "Move folder to " W_BIN "?" : "Move to " W_BIN "?");
        else snprintf(title, sizeof title, "Move %d items to " W_BIN "?", S.count);
        if (one) snprintf(line, sizeof line, S.is_dir ? "Move \"%s\" and its contents to the " W_BIN "?"
                                                      : "Move \"%s\" to the " W_BIN "?", S.listed[0]);
        else snprintf(line, sizeof line, "Move the selected items to the " W_BIN "?");
        const bool seeds = ui_seeds_not_in_bin((const wchar_t *const *)S.paths, S.count);
        if (seeds && one) {
            snprintf(title, sizeof title, "Delete this seed?");
            snprintf(line, sizeof line, "\"%s\" is a seed, and seeds don't go to the " W_BIN ". You can undo this.", S.listed[0]);
        } else if (seeds) {
            snprintf(title, sizeof title, "Delete %d items?", S.count);
            snprintf(line, sizeof line, "Seeds don't go to the " W_BIN ". You can undo this.");
        }
        sheet_title(IC_DELETE, title, L.accent);
        body(line, L.muted);
    } else {
        if (one) snprintf(title, sizeof title, S.is_dir ? "Delete folder permanently?" : "Delete permanently?");
        else snprintf(title, sizeof title, "Delete %d items permanently?", S.count);
        if (one) snprintf(line, sizeof line, S.is_dir ? "Delete \"%s\" and its contents? This can't be undone."
                                                      : "Delete \"%s\"? This can't be undone.", S.listed[0]);
        else snprintf(line, sizeof line, "Delete these items? This can't be undone. They don't go to the " W_BIN ".");
        sheet_title(IC_WARN, title, L.danger);
        body(line, L.muted);
        if (!one) {
            bare_column(.width = BARE_GROW, .padding = 10, .gap = 3, .radius = L.liquid ? 12.0f : 4.0f,
                        .color = L.field, .border = 1, .border_color = L.hairline) {
                for (int i = 0; i < S.count && i < DELETE_LISTED; i++)
                    bare_text(S.listed[i], .font = app.font, .size = 12.5f, .color = L.text, .nowrap = true, .ellipsis = true);
                if (S.count > DELETE_LISTED) {
                    snprintf(line, sizeof line, "and %d more", S.count - DELETE_LISTED);
                    bare_text(line, .font = app.font, .size = 12.5f, .color = L.muted, .nowrap = true);
                }
            }
        }
    }
    bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
        bool cancel = ui_button(BARE_ID("sheet_cancel"), 0, "Cancel", true, false).clicked;
        /* Enter confirms a move to the Recycle Bin; a permanent delete takes a click */
        bool go = ui_button(BARE_ID("sheet_ok"), 0, S.permanent ? "Delete permanently" : ui_seeds_not_in_bin((const wchar_t *const *)S.paths, S.count) ? "Delete" : "Move", true, true).clicked;
        if (!S.up) bare_focus(0);   /* the button of the dock that opened the sheet must not get the next Enter */
        if (!S.permanent && S.up && bare_key_pressed(BARE_KEY_ENTER)) go = true;
        if (!bare_key_down(BARE_KEY_ENTER) && !bare_key_pressed(BARE_KEY_ENTER)) S.up = true;
        if (cancel) close_sheet();   /* no return inside a layout block: it would leave the block open */
        else if (go) start_delete();
    }
}

static void cloud_sheet(void) {
    char line[300];
    sheet_title(IC_SEARCH, "Search online-only files too?", L.accent);
    snprintf(line, sizeof line, S.cloud == 1
             ? "1 file in this folder is online-only. Searching inside it downloads it from your cloud service first."
             : "%d files in this folder are online-only. Searching inside them downloads them from your cloud service "
               "first, which can take a while and use disk space.", S.cloud);
    body(line, L.muted);
    body(S.cloud == 1 ? "It stays downloaded afterward. Choose Free up space in File Explorer to make it "
                        "online-only again."
                      : "They stay downloaded afterward. Choose Free up space in File Explorer to make them "
                        "online-only again.",
         L.muted);
    bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
        bool cancel = ui_button(BARE_ID("sheet_cancel"), 0, "Cancel", true, false).clicked;
        bool go = ui_button(BARE_ID("sheet_ok"), 0, "Download and search", true, true).clicked;
        if (cancel) close_sheet();
        else if (go) {
            Tab *t = tab_by_uid(S.tab);
            close_sheet();
            tab_search_cloud(t);
        }
    }
}

void ui_ops_sheet(void) {
    static bool escape_was_down;
    bool escape_down = bare_key_down(BARE_KEY_ESCAPE);
    bool escape = escape_down && !escape_was_down;
    escape_was_down = escape_down;
    if (S.kind == SHEET_NONE) return;
    if (!tab_by_uid(S.tab)) { close_sheet(); return; }   /* its tab was closed */
    if (escape) {
        if (S.ext_ask) { S.ext_ask = false; S.focus = true; }
        else { close_sheet(); return; }
    }
    bare_stack(.id = BARE_ID("ops_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
               .a11y = { .role = BARE_ROLE_DIALOG, .label = NULL },
               .align = BARE_CENTER, .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110)) {
        bare_column(.id = BARE_ID("ops_sheet"), .width = 480, .padding = 22, .gap = 12, .radius = L.liquid ? 26.0f : 8.0f,
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar,
                    .border = 1, .border_color = L.edge, .shadow = L.float_shadow, .animate = L.ui) {
            if (S.kind == SHEET_DELETE) delete_sheet();
            else if (S.kind == SHEET_CLOUD) cloud_sheet();
            else name_sheet();
        }
    }
}
