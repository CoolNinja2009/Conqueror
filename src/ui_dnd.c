/* ui_dnd.c: drag and drop, the way Explorer does it.
 *
 * Dropping in: the window's OLE drop target (replacing SDL's, which only reports file names) reads CF_HDROP from
 * whatever is dragged over it, finds the folder under the pointer among the zones the UI registered last frame
 * (folder rows and tiles, the list's own folder, pinned folders and drives), and offers Explorer's effect: a move on
 * the same drive, a copy to another, Ctrl copies and Shift moves. Windows draws the drag image and its label
 * ("Move to Documents") from the drop description (plat_dnd_describe). The drop itself runs through ui_xfer_drop
 * next frame, so it gets the same checks, conflict question, transfer panel and Undo as Paste. A move is done here,
 * so the source is told nothing was left for it to delete (an optimized move).
 *
 * Dragging out: dragging the selection inside the window is drawn by Bare (the highlight and a label at the
 * pointer). Once the pointer leaves the window, or the user goes to a different window (the Windows key, Alt+Tab, a window on
 * top: plat_dnd_elsewhere), the drag goes on in Windows's own loop (plat_dnd_drag_out) with
 * the shell's data object for the items, so Explorer, the desktop and other apps take them as they would Explorer's.
 *
 * Entries of an archive tab can only be copied. Dropped on a folder in the window, they go through the archive's
 * extract job. Dragged out, they travel in a data object that offers files (CF_HDROP) but extracts them into a
 * temporary folder only when the drop target asks for them (delayed rendering). */
#include "app.h"
#include "plat/plat.h"
#include "plat/plat_dnd.h"
#include "plat/plat_clip.h"
#include "plat/plat_shell.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "clip.h"
#include "ops.h"
#include "ui_net.h"
#include "rpath.h"
#include "picker.h"

/* CONQUEROR_DND_LOG=file: what the drag code decides, for finding out why a drag went wrong. */
void ui_dnd_log(const char *fmt, ...) {
    static FILE *f;
    static bool tried;
    if (!tried) {
        tried = true;
        const char *p = getenv("CONQUEROR_DND_LOG");
        if (p && p[0]) f = fopen(p, "w");
    }
    if (!f) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fflush(f);
}

/* ---- zones -------------------------------------------------------------------------------------------------- */

#define ZONES 384

typedef struct Zone {
    BareId id;
    BareRect r;
    wchar_t *dir;                 /* folder, or executable when execute is true */
    bool execute;
    bool peer;                    /* a computer of the Conqueror network: dir is its device ID, a drop sends */
    int pin;                      /* the Pinned section: a drop pins the folders before pin - 1 (0: not this kind) */
    bool bin;                     /* the Recycle Bin: a drop deletes (after the usual question) */
    bool board;                   /* the board of the Open dialog: a drop chooses the files */
    bool rest;                    /* takes nothing: a tab with no folder, which opens when a drag rests on it */
} Zone;

static Zone *zones[2];
static int zone_cap[2];
static int zone_n[2];
static int zw;                  /* the set this frame writes; the other is the last complete one */
static bool zw_dirty;
static BareRect clip_r;
static bool clipping;

static void zones_publish(void) {
    if (!zw_dirty) return;
    int old = zw ^ 1;
    for (int i = 0; i < zone_n[old]; i++) free(zones[old][i].dir);
    zone_n[old] = 0;
    zw = old;                   /* what was written is now the complete set */
    zw_dirty = false;
}

void ui_dnd_clip(BareRect r) { clip_r = r; clipping = true; }
void ui_dnd_unclip(void) { clipping = false; }

static void add_zone(BareId id, BareRect r, const wchar_t *dir, bool execute) {
    if (!dir || r.w <= 0 || r.h <= 0) return;
    if (clipping) {
        float x0 = r.x > clip_r.x ? r.x : clip_r.x, y0 = r.y > clip_r.y ? r.y : clip_r.y;
        float x1 = r.x + r.w < clip_r.x + clip_r.w ? r.x + r.w : clip_r.x + clip_r.w;
        float y1 = r.y + r.h < clip_r.y + clip_r.h ? r.y + r.h : clip_r.y + clip_r.h;
        if (x1 <= x0 || y1 <= y0) return;
        r = (BareRect){ x0, y0, x1 - x0, y1 - y0 };
    }
    int w = zw;
    if (!zw_dirty) {            /* first zone of a new frame: start the set afresh */
        for (int i = 0; i < zone_n[w]; i++) free(zones[w][i].dir);
        zone_n[w] = 0;
        zw_dirty = true;
    }
    if (zone_n[w] == zone_cap[w]) {
        int cap = zone_cap[w] ? 2 * zone_cap[w] : ZONES;
        Zone *next = realloc(zones[w], (size_t)cap * sizeof *next);
        if (!next) return;
        zones[w] = next;
        zone_cap[w] = cap;
    }
    wchar_t *d = w_dup(dir);
    if (!d) return;
    zones[w][zone_n[w]++] = (Zone){ id, r, d, execute };
}

void ui_dnd_zone(BareId id, BareRect r, const wchar_t *dir) { if (dir && dir[0]) add_zone(id, r, dir, false); }
void ui_dnd_exec_zone(BareId id, BareRect r, const wchar_t *path) { if (path && path[0]) add_zone(id, r, path, true); }
void ui_dnd_pin_zone(BareId id, BareRect r, int at) {
    int before = zw_dirty ? zone_n[zw] : 0;
    add_zone(id, r, L"", false);
    if (zw_dirty && zone_n[zw] > before) zones[zw][zone_n[zw] - 1].pin = at + 1;
}
void ui_dnd_bin_zone(BareId id, BareRect r) {
    int before = zw_dirty ? zone_n[zw] : 0;
    add_zone(id, r, L"", false);
    if (zw_dirty && zone_n[zw] > before) zones[zw][zone_n[zw] - 1].bin = true;
}
void ui_dnd_board_zone(BareId id, BareRect r) {
    int before = zw_dirty ? zone_n[zw] : 0;
    add_zone(id, r, L"", false);
    if (zw_dirty && zone_n[zw] > before) zones[zw][zone_n[zw] - 1].board = true;
}
void ui_dnd_rest_zone(BareId id, BareRect r) {
    int before = zw_dirty ? zone_n[zw] : 0;
    add_zone(id, r, L"", false);
    if (zw_dirty && zone_n[zw] > before) zones[zw][zone_n[zw] - 1].rest = true;
}
void ui_dnd_peer_zone(BareId id, BareRect r, const char *device) {
    wchar_t d[64];
    if (!w_from_u8(d, 64, device, -1)) return;
    int before = zw_dirty ? zone_n[zw] : 0;
    add_zone(id, r, d, false);
    if (zw_dirty && zone_n[zw] > before) zones[zw][zone_n[zw] - 1].peer = true;
}

/* The last zone registered that holds the point: rows come after the list behind them. */
static const Zone *zone_at(float x, float y) {
    int set = zw ^ 1;
    for (int i = zone_n[set] - 1; i >= 0; i--) {
        const Zone *z = &zones[set][i];
        if (x >= z->r.x && y >= z->r.y && x < z->r.x + z->r.w && y < z->r.y + z->r.h) return z;
    }
    return NULL;
}

/* The folder row behind a pin zone. */
static const Zone *row_behind(const Zone *pin, float x, float y) {
    for (const Zone *z = pin - 1; z >= zones[zw ^ 1]; z--)
        if (!z->pin && !z->rest && z->dir[0] && x >= z->r.x && y >= z->r.y && x < z->r.x + z->r.w && y < z->r.y + z->r.h) return z;
    return NULL;
}

/* ---- the drag under way --------------------------------------------------------------------------------------- */

static struct {
    bool active;                /* something is being dragged over us, or ours is being dragged */
    bool internal;              /* ours, drawn by Bare (the pointer is still in the window) */
    bool ours;                  /* ours, in Windows's loop */
    bool to_ole;                /* ours left the window: hand it to Windows after this frame */
    wchar_t **paths;
    int count;
    uint32_t allowed;           /* what the source allows (PLAT_DROP_*) */
    BareId hot;
    wchar_t hot_dir[ADDR_MAX];
    bool hot_execute;
    bool hot_peer;              /* the zone is a computer of the Conqueror network: hot_dir is its device ID */
    int hot_pin;                /* the zone is the Pinned section: pin before pin hot_pin - 1 (0: not this kind) */
    bool hot_bin;               /* the zone is the Recycle Bin */
    bool hot_board;             /* the zone is the board of the Open dialog */
    int folders;                /* 0: not looked at yet, 1: all dragged items are folders, 2: not all */
    uint32_t effect;            /* what a drop now would do */
    int refusal;                /* why nothing would: 0, or REFUSE_* */
    BareVec2 at;                /* the pointer, logical window coordinates */
    bool from_arc;              /* entries of an archive tab are dragged (copy only) ... */
    ArcDrag *arc;               /* ... and extracted when they are dropped, as they were when the drag started */
    bool right;                 /* dragged with the right button: the drop asks what to do */
    bool of_place;              /* a folder of the sidebar (ui_dnd_start_folder) */
    int other;                  /* from another program, with no file paths: OTHER_* */
    wchar_t *text;              /* OTHER_TEXT and OTHER_URL: the text */
} D;

/* What another program drags when it has no file paths: files that it gives only as data (an e-mail attachment,
 * a link from a browser), a web link, or text. */
enum { OTHER_NONE = 0, OTHER_VIRTUAL, OTHER_URL, OTHER_TEXT };

enum { REFUSE_NONE = 0, REFUSE_ITSELF, REFUSE_HERE, REFUSE_LINK, REFUSE_ARCHIVE, REFUSE_PIN };

/* A drop that arrived: done next frame through ui_xfer_drop. */
static struct {
    bool waiting;
    wchar_t **paths;
    int count;
    bool move;
    bool execute;
    bool peer;
    int pin;                    /* pinned before pin - 1 (0: not a pin drop) */
    bool bin;                   /* deleted (to the Recycle Bin) */
    bool board;                 /* goes to the board of the Open dialog */
    bool link;                  /* shortcuts to them made in dir */
    ArcDrag *arc;               /* archive entries: extracted into dir */
    wchar_t *text;              /* a web link or text: a file made from it in dir */
    bool url;
    wchar_t dir[ADDR_MAX];
} P;

static int swallow;             /* frames left in which a click is the end of a drag */

static bool registered;

static void free_paths(wchar_t **p, int n) {
    for (int i = 0; p && i < n; i++) free(p[i]);
    free(p);
}

static void drag_clear(void) {
    free_paths(D.paths, D.count);
    free(D.text);
    ui_arc_drag_end(D.arc);
    memset(&D, 0, sizeof D);
}

bool ui_dnd_active(void) { return D.internal || D.ours; }
bool ui_dnd_swallow(void) { return swallow > 0 || D.internal; }
bool ui_dnd_hot(BareId id) { return D.active && D.hot == id && D.effect != PLAT_DROP_NONE; }
bool ui_dnd_over(BareId id) { return D.active && D.hot == id; }
bool ui_dnd_pointer(BareVec2 *at) {
    if (!D.active || D.to_ole) return false;
    if (at) *at = D.at;
    return true;
}
bool ui_dnd_of_place(void) { return D.active && D.of_place; }

/* After a rest opened something, the drag must move before the next rest counts: the parts of the address bar move when a
 * folder opens, so a pointer that stays there can be on a different folder. */
static struct { bool on; BareVec2 at; } rest_held;

bool ui_dnd_held(void) {
    BareVec2 m;
    if (!rest_held.on) return false;
    if (ui_dnd_pointer(&m)) {
        float dx = m.x - rest_held.at.x, dy = m.y - rest_held.at.y;
        if (dx * dx + dy * dy < 20.0f * 20.0f) return true;
    }
    rest_held.on = false;
    return false;
}

bool ui_dnd_rested(BareId id, bool on, double least) {
    static BareId rest_id;
    static double rest_t0;
    if (on || !ui_dnd_over(id) || ui_dnd_held()) {
        if (rest_id == id) rest_id = 0;
        return false;
    }
    double now = bare_time();
    if (rest_id != id) { rest_id = id; rest_t0 = now; }
    if (now - rest_t0 < least) { bare_wake_in((float)(least - (now - rest_t0)) + 0.02f); return false; }
    rest_id = 0;
    rest_held.on = ui_dnd_pointer(&rest_held.at);
    return true;
}
int ui_dnd_pin_hot(void) { return D.active && D.hot_pin && D.effect != PLAT_DROP_NONE ? D.hot_pin - 1 : -1; }

/* Only folders go in the Pinned section, and never archive entries. Looked at once for each drag. */
static uint32_t pin_effect(void) {
    if (!D.folders) {
        D.folders = 1;
        for (int i = 0; i < D.count && D.folders == 1; i++) {
            uint32_t a = plat_attrs(D.paths[i]);
            if (a == PLAT_ATTR_INVALID || !(a & PLAT_ATTR_DIRECTORY) || ui_arc_in_archive(D.paths[i])) D.folders = 2;
        }
    }
    if (D.from_arc || D.folders != 1) { D.refusal = REFUSE_PIN; return PLAT_DROP_NONE; }
    D.refusal = REFUSE_NONE;
    /* Nothing happens to the folders: the effect tells the source to keep them as they are */
    return (D.allowed & PLAT_DROP_LINK) ? PLAT_DROP_LINK : (D.allowed & PLAT_DROP_COPY) ? PLAT_DROP_COPY : PLAT_DROP_NONE;
}

/* A drop with Alt, or "Create shortcuts here": a shortcut in dir to each item. All of them are one Undo step. */
static void link_drop(wchar_t *const *paths, int count, const wchar_t *dir) {
    int made = 0, kept = 0;
    uint32_t err = 0;
    wchar_t **links = calloc((size_t)count, sizeof *links), path[ADDR_MAX];
    for (int i = 0; i < count; i++) {
        path[0] = 0;
        uint32_t e = ops_new_shortcut(dir, paths[i], path, ADDR_MAX);
        if (e) { err = e; continue; }
        made++;
        if (links && path[0] && (links[kept] = w_dup(path))) kept++;
    }
    if (kept == 1) {
        char name[NAME_MAX_U8];
        u8_from_w(name, sizeof name, path_leaf(links[0]), -1);
        ui_undo_new_file(links[0], name);
    } else if (kept) {
        char what[64];
        snprintf(what, sizeof what, "%d " W_SHORTCUT "s", kept);
        ui_undo_copies((const wchar_t *const *)links, kept, what);
    }
    free_paths(links, kept);
    if (made && !err) app_toast(made == 1 ? "Created a " W_SHORTCUT : "Created %d " W_SHORTCUT "s", made);
    else if (made) app_toast("Created %d " W_SHORTCUT "s. Some couldn't be created (" W_ERROR " %lu).", made, (unsigned long)err);
    else app_toast("Couldn't create the " W_SHORTCUT " (" W_ERROR " %lu).", (unsigned long)err);
    for (int i = 0; i < app.tab_count; i++)
        if (app.tabs[i]->kind == LOC_DIR && app.tabs[i]->path && !plat_path_cmp(app.tabs[i]->path, dir)) tab_reload(app.tabs[i], false);
}

/* A web link in plain text: one line that starts with a scheme such as "https://". */
static bool looks_like_url(const wchar_t *s) {
    if (_wcsnicmp(s, L"http://", 7) && _wcsnicmp(s, L"https://", 8) && _wcsnicmp(s, L"ftp://", 6)) return false;
    for (const wchar_t *p = s; *p; p++)
        if (*p == L' ' || *p == L'\n' || *p == L'\r' || *p == L'\t') return false;
    return true;
}

/* A free name in dir: "base.ext", then "base (2).ext". */
static bool free_file_name(const wchar_t *dir, const wchar_t *base, const wchar_t *ext, wchar_t *out, int cap) {
    for (int i = 1; i < 1000; i++) {
        if (i == 1) _snwprintf(out, (size_t)cap, L"%ls%ls", base, ext);
        else _snwprintf(out, (size_t)cap, L"%ls (%d)%ls", base, i, ext);
        out[cap - 1] = 0;
        if (!ops_taken(dir, out)) return true;
    }
    return false;
}

/* A web link or text dropped from another program, as Explorer does: a link becomes an Internet shortcut (.url)
 * named after its site, and text becomes a text file. */
static void text_drop(const wchar_t *text, bool url, const wchar_t *dir) {
    wchar_t base[128] = L"Dropped text", name[160];
    if (url) {
        /* the site's name: "https://www.example.com/a" gives "www.example.com" */
        const wchar_t *host = wcsstr(text, L"://");
        host = host ? host + 3 : text;
        int n = 0;
        while (host[n] && host[n] != L'/' && host[n] != L'?' && host[n] != L'#' && host[n] != L':' && n < 100) n++;
        if (n > 0) {
            wmemcpy(base, host, (size_t)n);
            base[n] = 0;
        }
        for (wchar_t *p = base; *p; p++)
            if (wcschr(L"<>:\"/" PLAT_SEPW L"|?*", *p)) *p = L'_';
    }
    if (!free_file_name(dir, base, url ? L".url" : L".txt", name, (int)countof(name))) {
        app_toast("Couldn't find a free name for the file.");
        return;
    }
    uint32_t err;
    if (url) {
        int n = (int)wcslen(text);
        char *u8 = malloc((size_t)n * 3 + 64);
        if (!u8) return;
        int k = snprintf(u8, 32, "[InternetShortcut]\r\nURL=");
        k += u8_from_w(u8 + k, n * 3 + 1, text, -1);
        k += snprintf(u8 + k, 8, "\r\n");
        err = ops_new_data(dir, name, u8, (uint32_t)k);
        free(u8);
    } else {
        err = ops_new_text(dir, name, text);
    }
    char leaf[NAME_MAX_U8];
    u8_from_w(leaf, sizeof leaf, name, -1);
    if (err) {
        app_toast("Couldn't save \"%s\" (" W_ERROR " %lu).", leaf, (unsigned long)err);
        return;
    }
    wchar_t full[ADDR_MAX];
    if (path_join(full, ADDR_MAX, dir, name)) ui_undo_new_file(full, leaf);
    app_toast(url ? "Saved the link as \"%s\"" : "Saved the text as \"%s\"", leaf);
    for (int i = 0; i < app.tab_count; i++)
        if (app.tabs[i]->kind == LOC_DIR && app.tabs[i]->path && !plat_path_cmp(app.tabs[i]->path, dir)) {
            tab_reload(app.tabs[i], false);
            if (app_tab_shown(app.tabs[i])) tab_select_soon(app.tabs[i], leaf);
        }
}

/* A drop on the Pinned section: the folders go in, in their order, at the place of the drop. */
static void pin_drop(wchar_t *const *paths, int count, int at) {
    for (int i = 0; i < count; i++) at = pins_insert(paths[i], at);
}

static bool same_volume(const wchar_t *a, const wchar_t *b) {
    wchar_t va[PLAT_PATH_MAX], vb[PLAT_PATH_MAX];
    if (!plat_volume_root(a, va, PLAT_PATH_MAX) || !plat_volume_root(b, vb, PLAT_PATH_MAX)) return false;
    return plat_path_cmp(va, vb) == 0;
}

static bool parent_is(const wchar_t *path, const wchar_t *dir) {
    wchar_t parent[ADDR_MAX];
    if (!path_parent(path, parent, ADDR_MAX)) return false;
    size_t na = wcslen(parent), nb = wcslen(dir);
    while (na > PLAT_ROOT_LEN && parent[na - 1] == PLAT_SEP) na--;
    while (nb > PLAT_ROOT_LEN && dir[nb - 1] == PLAT_SEP) nb--;
    return na == nb && !plat_path_ncmp(parent, dir, na);
}

/* Shortcuts can go in this folder: a folder on this PC, not in an archive, and not of archive entries. */
static bool links_ok(const wchar_t *dir) {
    return !D.from_arc && (D.allowed & PLAT_DROP_LINK) && !ui_arc_in_archive(dir) && !rpath_is_remote(dir);
}

static bool all_here(const wchar_t *dir) {
    for (int i = 0; i < D.count; i++)
        if (!parent_is(D.paths[i], dir)) return false;
    return true;
}

/* Explorer's rule: Ctrl copies, Shift moves, Alt (or Ctrl+Shift) makes shortcuts; otherwise a move on the same
 * drive and a copy to another. Only what the source allows. */
static uint32_t decide(const wchar_t *dir, bool ctrl, bool shift, bool alt) {
    D.refusal = REFUSE_NONE;
    if (!dir || !D.count) return PLAT_DROP_NONE;
    if (alt || (ctrl && shift)) {
        if (links_ok(dir)) return PLAT_DROP_LINK;
        D.refusal = REFUSE_LINK;
        return PLAT_DROP_NONE;
    }
    if (D.from_arc) {   /* archive entries: extracted to a folder, never into an archive */
        if (ui_arc_in_archive(dir)) { D.refusal = REFUSE_ARCHIVE; return PLAT_DROP_NONE; }
        return PLAT_DROP_COPY;
    }
    for (int i = 0; i < D.count; i++)
        if (ops_inside(dir, D.paths[i])) { D.refusal = REFUSE_ITSELF; return PLAT_DROP_NONE; }
    if (ui_arc_in_archive(dir)) return D.allowed & PLAT_DROP_COPY;   /* adding to an archive copies */
    uint32_t e = ctrl ? PLAT_DROP_COPY : shift ? PLAT_DROP_MOVE
            : same_volume(D.paths[0], dir) ? PLAT_DROP_MOVE : PLAT_DROP_COPY;
    if (!(D.allowed & e)) e = (D.allowed & PLAT_DROP_COPY) ? PLAT_DROP_COPY
                           : (D.allowed & PLAT_DROP_MOVE) ? PLAT_DROP_MOVE : PLAT_DROP_NONE;
    if (e == PLAT_DROP_MOVE && all_here(dir)) {
#ifdef _WIN32
        /* The right button asks what to do, so a copy or shortcuts in the same folder stay possible. Linux has no
         * such menu (plat_dnd_choose takes the preferred effect): there, a short slip must not copy the file. */
        if (D.right && (D.allowed & PLAT_DROP_COPY)) return PLAT_DROP_COPY;
        if (D.right && links_ok(dir)) return PLAT_DROP_LINK;
#endif
        D.refusal = REFUSE_HERE;
        return PLAT_DROP_NONE;
    }
    return e;
}

static void dir_name(const wchar_t *dir, char *out, int cap) {
    if (path_is_root(dir)) u8_from_w(out, cap, dir, -1);
    else u8_from_w(out, cap, path_leaf(dir), -1);
}

/* The shell's "open" (ShellExecuteEx) gives .exe, .com, .bat and .cmd their ordinary Windows launch behavior.
 * Quote each source as one command-line argument; a trailing slash needs doubling. */
/* A drop on a computer of the Conqueror network: a quick send (ui_net.c asks nothing more; the other user accepts). */
static void peer_drop(const wchar_t *device, wchar_t *const *paths, int count) {
    char dev[64];
    u8_from_w(dev, sizeof dev, device, -1);
    ui_net_send(dev, (const wchar_t *const *)paths, count);
}

static void open_with_drop(const wchar_t *program, wchar_t *const *paths, int count) {
    enum { LIMIT = 32767 };
    wchar_t *args = calloc(LIMIT, sizeof *args);
    if (!args) { app_toast("Couldn't prepare the files for this app."); return; }
    size_t at = 0;
    for (int i = 0; i < count; i++) {
        const wchar_t *p = paths[i];
        size_t n = wcslen(p), trailing = 0;
        while (trailing < n && p[n - trailing - 1] == L'\\') trailing++;
        if (at + n + trailing + 4 >= LIMIT) {
            free(args);
            app_toast("Too many files to open at once. Select fewer, then try again.");
            return;
        }
        if (i) args[at++] = L' ';
        args[at++] = L'"';
        memcpy(args + at, p, n * sizeof *p);
        at += n;
        for (size_t k = 0; k < trailing; k++) args[at++] = L'\\';
        args[at++] = L'"';
    }
    wchar_t workdir[ADDR_MAX];
    bool has_dir = path_parent(program, workdir, countof(workdir));
    if (!plat_shell_run(program, args, has_dir ? workdir : NULL))
        app_toast("Couldn't open these files with the app (" W_ERROR " %lu).", (unsigned long)plat_last_error());
    free(args);
}

/* Where the pointer is over the window now, in logical pixels (x, y: the window's pixels). */
static BareVec2 pointer_at(int x, int y) {
    float k = bare_pixel_scale();
    if (k <= 0) k = 1;
    return (BareVec2){ (float)x / k, (float)y / k };
}

/* The board only reads the files. A web link and text are not files. */
static uint32_t board_effect(void) {
    if (D.from_arc || D.other == OTHER_URL || D.other == OTHER_TEXT) return PLAT_DROP_NONE;
    return (D.allowed & PLAT_DROP_COPY) ? PLAT_DROP_COPY : D.other ? PLAT_DROP_NONE : D.allowed & PLAT_DROP_LINK;
}

static void retarget(BareVec2 at, bool ctrl, bool shift, bool alt) {
    D.at = at;
    const Zone *z = zone_at(at.x, at.y);
    if (z && z->pin && (D.other || pin_effect() == PLAT_DROP_NONE)) {   /* files can't be pinned: they have the whole row of the folder */
        const Zone *row = row_behind(z, at.x, at.y);
        if (row) z = row;
    }
    BareId was = D.hot;
    uint32_t was_e = D.effect;
    if (z) {
        D.hot = z->id;
        wcsncpy(D.hot_dir, z->dir, ADDR_MAX - 1);
        D.hot_dir[ADDR_MAX - 1] = 0;
        bool self = false;       /* a dragged program is not a target for itself */
        for (int i = 0; z->execute && i < D.count && !self; i++) self = plat_path_cmp(z->dir, D.paths[i]) == 0;
        D.hot_execute = z->execute && !self;
        D.hot_peer = z->peer;
        D.hot_pin = z->pin;
        D.hot_bin = z->bin;
        D.hot_board = z->board;
        D.refusal = REFUSE_NONE;
        D.effect = z->rest || self ? PLAT_DROP_NONE
                 : z->board ? board_effect()
                 : z->pin ? pin_effect()
                 : z->bin ? (D.from_arc ? PLAT_DROP_NONE : D.allowed & PLAT_DROP_MOVE)
                 : z->peer ? (!D.from_arc && (D.allowed & PLAT_DROP_COPY) ? PLAT_DROP_COPY : PLAT_DROP_NONE)
                 : z->execute && D.from_arc ? PLAT_DROP_NONE
                 : z->execute ? ((D.allowed & PLAT_DROP_LINK) ? PLAT_DROP_LINK :
                                (D.allowed & PLAT_DROP_COPY) ? PLAT_DROP_COPY : PLAT_DROP_NONE)
                              : decide(D.hot_dir, ctrl, shift, alt);
        if (D.other && !z->board) {   /* no file paths: only a folder takes them, as a copy (a link: as a shortcut) */
            bool folder = !z->pin && !z->bin && !z->peer && !z->execute && D.hot_dir[0] && !ui_arc_in_archive(D.hot_dir);
            D.effect = !folder ? PLAT_DROP_NONE
                     : (D.allowed & PLAT_DROP_COPY) ? PLAT_DROP_COPY
                     : (D.allowed & PLAT_DROP_LINK) ? PLAT_DROP_LINK : PLAT_DROP_NONE;
        }
    } else {
        D.hot = 0;
        D.hot_dir[0] = 0;
        D.hot_execute = false;
        D.hot_peer = false;
        D.hot_pin = 0;
        D.hot_bin = false;
        D.hot_board = false;
        D.effect = PLAT_DROP_NONE;
        D.refusal = REFUSE_NONE;
    }
    if (was != D.hot || was_e != D.effect) bare_wake();
}

/* The label Windows shows under the drag image: "Move to %1" with the folder's name. */
static void describe(PlatDragData *data) {
    if (D.effect != PLAT_DROP_NONE && D.hot_board) {
        plat_dnd_describe(data, PLAT_DROP_IMAGE_COPY, L"Choose for the app", NULL);
    } else if (D.effect != PLAT_DROP_NONE && D.hot_pin) {
        plat_dnd_describe(data, PLAT_DROP_IMAGE_LINK, L"Pin to sidebar", NULL);
    } else if (D.effect != PLAT_DROP_NONE && D.hot_bin) {
        plat_dnd_describe(data, PLAT_DROP_IMAGE_MOVE, L"Move to %1", W_WIDE(W_BIN));
    } else if (D.refusal == REFUSE_PIN) {
        plat_dnd_describe(data, PLAT_DROP_IMAGE_NONE, L"Only folders can be pinned", NULL);
    } else if (D.effect != PLAT_DROP_NONE && D.hot_peer) {
        char dev[64];
        wchar_t name[NAME_MAX_U8];
        u8_from_w(dev, sizeof dev, D.hot_dir, -1);
        if (!w_from_u8(name, NAME_MAX_U8, ui_net_peer_name(dev), -1)) name[0] = 0;
        plat_dnd_describe(data, PLAT_DROP_IMAGE_COPY, L"Send to %1", name);
    } else if (D.effect != PLAT_DROP_NONE) {
        PlatDropImage image = D.hot_execute || D.effect == PLAT_DROP_LINK ? PLAT_DROP_IMAGE_LINK
                            : D.effect == PLAT_DROP_MOVE ? PLAT_DROP_IMAGE_MOVE : PLAT_DROP_IMAGE_COPY;
        const wchar_t *msg = D.hot_execute ? L"Open with %1" : D.effect == PLAT_DROP_LINK ? L"Create " W_WIDE(W_SHORTCUT) L" in %1"
                           : D.effect == PLAT_DROP_MOVE ? L"Move to %1" : L"Copy to %1";
        const wchar_t *name = path_is_root(D.hot_dir) ? D.hot_dir : path_leaf(D.hot_dir);
        plat_dnd_describe(data, image, msg, name);
    } else if (D.refusal == REFUSE_ITSELF) {
        plat_dnd_describe(data, PLAT_DROP_IMAGE_NONE, L"Can't go inside itself", NULL);
    } else {
        plat_dnd_describe(data, D.hot ? PLAT_DROP_IMAGE_NONE : PLAT_DROP_IMAGE_INVALID, NULL, NULL);
    }
}

/* ---- the drop target ---------------------------------------------------------------------------------------------- */

static void keys_of(uint32_t ks, bool *ctrl, bool *shift, bool *alt) {
    *ctrl = (ks & PLAT_DRAG_CTRL) != 0;
    *shift = (ks & PLAT_DRAG_SHIFT) != 0;
    *alt = (ks & PLAT_DRAG_ALT) != 0;
}

/* Our own drag that left the window is in the system's loop, which keeps the thread. When that drag comes back over the
 * window, the frames come from here: else no folder lights up, and no tab or folder opens when the drag rests on it.
 * Windows calls dt_over again and again, also while the pointer is still. (Linux reports only the drop.) */
static void loop_frame(bool now) {
#ifdef _WIN32
    static uint64_t last;
    if (!D.ours) return;
    uint64_t t = plat_perf_counter();
    if (!now && t - last < (uint64_t)plat_perf_frequency() / 60) return;
    last = t;
    app_frame_inside();
#else
    (void)now;
#endif
}

/* A tab from a Conqueror window (ui_tabdock.c): it goes to the tab bar, not to a folder. */
static struct { bool on; char token[40]; PlatDragData *data; uint32_t effect; BareVec2 at; } TabDrag;

static uint32_t tab_over(BareVec2 at, uint32_t ks) {
    uint32_t e = ui_tabdock_over(at, (ks & PLAT_DRAG_CTRL) != 0);
    TabDrag.at = at;
    if (e != TabDrag.effect && TabDrag.data)
        plat_dnd_describe(TabDrag.data, e ? PLAT_DROP_IMAGE_MOVE : PLAT_DROP_IMAGE_NONE,
                          e ? L"Move to this window" : L"Open in a new window", NULL);
    TabDrag.effect = e;
    return e;
}

static uint32_t dt_enter(PlatDragData *data, uint32_t ks, int x, int y, uint32_t allowed) {
    TabDrag.on = !D.ours && plat_dnd_tab_token(data, TabDrag.token, (int)sizeof TabDrag.token);
    if (TabDrag.on) {
        TabDrag.data = data;
        TabDrag.effect = 0xFFFFFFFFu;   /* describe it the first time */
        return tab_over(pointer_at(x, y), ks);
    }
    if (!D.ours) {
        drag_clear();
        D.count = plat_dnd_files(data, &D.paths);
        if (D.count <= 0) {
            bool url = false;
            if (plat_clip_data_has_virtual_files(data)) D.other = OTHER_VIRTUAL;
            else if ((D.text = plat_dnd_text(data, &url)) != NULL) D.other = url || looks_like_url(D.text) ? OTHER_URL : OTHER_TEXT;
        }
    }
    D.active = D.count > 0 || D.other;
    D.allowed = allowed;
    if (!D.ours) D.right = (ks & PLAT_DRAG_RIGHT) != 0;
    bool c, s, a;
    keys_of(ks, &c, &s, &a);
    if (D.active) retarget(pointer_at(x, y), c, s, a);
    uint32_t effect = D.active ? D.effect : PLAT_DROP_NONE;
    if (D.active) describe(data);
    loop_frame(true);
    return effect;
}

static uint32_t dt_over(uint32_t ks, int x, int y, uint32_t allowed) {
    if (TabDrag.on) return tab_over(pointer_at(x, y), ks);
    if (!D.active) return PLAT_DROP_NONE;
    D.allowed = allowed;
    if (!D.ours) D.right = (ks & PLAT_DRAG_RIGHT) != 0;
    bool c, s, a;
    keys_of(ks, &c, &s, &a);
    retarget(pointer_at(x, y), c, s, a);
    loop_frame(false);
    return D.effect;
}

static void dt_leave(void) {
    if (TabDrag.on) {
        TabDrag.on = false;
        TabDrag.data = NULL;
        ui_tabdock_leave();
        return;
    }
    if (D.ours) {               /* ours went back out: keep the list for when it returns */
        D.active = true;
        D.hot = 0;
        D.effect = PLAT_DROP_NONE;
        loop_frame(true);       /* nothing stays lit */
    } else {
        drag_clear();
    }
    bare_wake();
}

static uint32_t dt_drop_at(uint32_t ks, int x, int y, uint32_t allowed) {
    if (TabDrag.on) return tab_over(pointer_at(x, y), ks);
    uint32_t e = PLAT_DROP_NONE;
    if (D.active) {
        D.allowed = allowed;
        if (!D.ours) D.right = (ks & PLAT_DRAG_RIGHT) != 0;
        bool c, s, a;
        keys_of(ks, &c, &s, &a);
        retarget(pointer_at(x, y), c, s, a);
        e = D.effect;
        /* The right button dragged to a folder: Explorer's menu of what to do */
        if ((ks & PLAT_DRAG_RIGHT) && e != PLAT_DROP_NONE && !D.other && !D.hot_board && !D.hot_pin && !D.hot_bin && !D.hot_peer && !D.hot_execute &&
            !D.from_arc) {
            uint32_t can = D.allowed & (PLAT_DROP_COPY | PLAT_DROP_MOVE);
            if (ui_arc_in_archive(D.hot_dir)) can &= PLAT_DROP_COPY;
            if (all_here(D.hot_dir)) can &= ~PLAT_DROP_MOVE;
            if (links_ok(D.hot_dir)) can |= PLAT_DROP_LINK;
            static const wchar_t *const labels[4] = { L"Move here", L"Copy here", L"Create " W_WIDE(W_SHORTCUT) L"s here", L"Cancel" };
            e = plat_dnd_choose(x, y, can, e, labels);
            D.effect = e;
        }
    }
    return e;
}

static uint32_t dt_drop(PlatDragData *data, uint32_t e) {
    if (TabDrag.on) {
        TabDrag.on = false;
        TabDrag.data = NULL;
        return e != PLAT_DROP_NONE ? ui_tabdock_drop(TabDrag.token, TabDrag.at) : PLAT_DROP_NONE;
    }
    if (e != PLAT_DROP_NONE && D.other == OTHER_VIRTUAL && D.hot_board) {
        picker_board_data(data);
    } else if (e != PLAT_DROP_NONE && D.other == OTHER_VIRTUAL) {
        ui_xfer_drop_virtual(data, D.hot_dir);   /* the files are read from the data now, on a worker */
    } else if (e != PLAT_DROP_NONE && D.other && !P.waiting) {
        P.waiting = true;
        P.text = D.text;        /* taken over */
        P.url = D.other == OTHER_URL;
        D.text = NULL;
        wcsncpy(P.dir, D.hot_dir, ADDR_MAX - 1);
        P.dir[ADDR_MAX - 1] = 0;
    } else if (e != PLAT_DROP_NONE && !P.waiting) {
        P.waiting = true;
        P.paths = D.paths;      /* taken over */
        P.count = D.count;
        P.move = e == PLAT_DROP_MOVE;
        P.execute = D.hot_execute;
        P.peer = D.hot_peer;
        P.pin = D.hot_pin;
        P.bin = D.hot_bin;
        P.board = D.hot_board;
        P.link = e == PLAT_DROP_LINK && !D.hot_board && !D.hot_pin && !D.hot_execute && !D.hot_peer;
        P.arc = D.arc;          /* taken over */
        D.arc = NULL;
        wcsncpy(P.dir, D.hot_dir, ADDR_MAX - 1);
        P.dir[ADDR_MAX - 1] = 0;
        D.paths = NULL;
        D.count = 0;
    }
    if (e == PLAT_DROP_MOVE) {
        /* Conqueror moves the items itself: the source must not delete anything afterwards */
        plat_dnd_report_moved(data);
        e = PLAT_DROP_NONE;
    }
    bool ours = D.ours;
    drag_clear();
    D.ours = ours;              /* the system's drag loop is still returning */
    swallow = 2;
    bare_wake();
    return e;
}

static const PlatDropTarget drop_target = { dt_enter, dt_over, dt_leave, dt_drop_at, dt_drop, ui_dnd_log };

static void register_target(void) {
    if (registered) return;
    registered = plat_dnd_register(&drop_target);
}

/* ---- dragging out ------------------------------------------------------------------------------------------------- */

/* ---- archive entries: files made when the drop target asks ---------------------------------------------------- */

/* The data object owns the ArcDrag, so a target that keeps the object after the drag still finds it. */
static int arc_files(void *ctx, const wchar_t *const **paths) {
    ui_dnd_log("archive files asked for");
    return ui_arc_drag_files((ArcDrag *)ctx, paths);
}
static void arc_end(void *ctx) { ui_arc_drag_end((ArcDrag *)ctx); }

/* The shell's data object for the items, as Explorer makes for its own: files, shell IDs and the drag image. */
static void drag_out(void) {
    PlatDragData *obj = NULL;
    if (D.arc) {
        /* the object has its own reference: ours stays for a drop back on this window */
        obj = plat_dnd_lazy_files(arc_files, arc_end, ui_arc_drag_ref(D.arc));
    } else {
        obj = clip_shell_data((const wchar_t *const *)D.paths, D.count);
    }
    if (!obj) { drag_clear(); app_toast("Couldn't start dragging these items."); return; }
    D.internal = false;
    D.ours = true;
    D.active = true;
    D.hot = 0;
    D.effect = PLAT_DROP_NONE;
    uint32_t done = plat_dnd_drag_out(obj, D.allowed ? D.allowed : PLAT_DROP_COPY | PLAT_DROP_MOVE | PLAT_DROP_LINK);
    ui_dnd_log("windows drag done, effect %u", done);
    drag_clear();
    swallow = 2;
    /* Windows's loop took the button's release: tell the window so it doesn't think the button is still down */
    plat_dnd_end_button();
    for (int i = 0; i < app.tab_count; i++)
        if (app.tabs[i]->kind == LOC_DIR) tab_reload(app.tabs[i], false);
    bare_wake();
}

/* ---- our own drag, inside the window --------------------------------------------------------------------------- */

static struct {
    BareId id;
    BareVec2 at;
    bool armed;
} Press;

bool ui_dnd_press(BareId id, bool pressed, BareRect r) {
    if (!pressed) {
        if (Press.armed && Press.id == id) Press.armed = false;
        return false;
    }
    if (D.active) return false;
    BareVec2 m = bare_mouse();
    if (!Press.armed || Press.id != id) {
        /* only the item actually under the pointer: never drag one Bare still had there a frame ago */
        if (m.x < r.x || m.y < r.y || m.x >= r.x + r.w || m.y >= r.y + r.h) return false;
        ui_dnd_log("arm %08x at %.0f,%.0f", (unsigned)id, m.x, m.y);
        Press.armed = true;
        Press.id = id;
        Press.at = m;
        return false;
    }
    float dx = m.x - Press.at.x, dy = m.y - Press.at.y;
    if (dx * dx + dy * dy < 36.0f) return false;
    Press.armed = false;
    return true;
}

void ui_dnd_start_right(Tab *t) {
    ui_dnd_start(t);
    if (D.internal) D.right = true;
}

void ui_dnd_start(Tab *t) {
    if (D.active || !t) return;
    wchar_t **list;
    int n = ui_xfer_selection(t, &list);
    if (!n) return;
    drag_clear();
    if (t->arc && !(D.arc = ui_arc_drag_begin(t))) { free_paths(list, n); return; }
    D.from_arc = D.arc != NULL;
    D.paths = list;
    D.count = n;
    D.allowed = D.from_arc ? PLAT_DROP_COPY : PLAT_DROP_COPY | PLAT_DROP_MOVE | PLAT_DROP_LINK;
    D.active = true;
    D.internal = true;
    app.menu = MENU_NONE;
    ui_dnd_log("start %d items, first %ls", n, list[0]);
}

/* A folder of the sidebar: it can go to the Pinned section, or out as a shortcut. Never moved or copied: a slip
 * of the mouse must not move Documents. */
static void drag_path(const wchar_t *path, uint32_t allowed) {
    if (D.active || !path || !path[0]) return;
    wchar_t **list = calloc(1, sizeof *list);
    if (!list || !(list[0] = w_dup(path))) { free(list); return; }
    drag_clear();
    D.paths = list;
    D.count = 1;
    D.allowed = allowed;
    D.active = true;
    D.internal = true;
    app.menu = MENU_NONE;
    ui_dnd_log("start path %ls", path);
}

void ui_dnd_start_folder(const wchar_t *path) {
    if (D.active) return;
    drag_path(path, PLAT_DROP_LINK);
    D.of_place = D.internal;
}
void ui_dnd_start_path(const wchar_t *path, bool right) {
    if (D.active) return;
    drag_path(path, PLAT_DROP_COPY | PLAT_DROP_MOVE | PLAT_DROP_LINK);
    if (D.internal) D.right = right;
}

/* Played input (BARE_EVENTS, bare test): a test or a recording drags with the pointer and the button of its script. The real
 * mouse, which the user can move at the same time, has no effect on it. */
static bool played(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("BARE_EVENTS");
        on = (e && e[0]) || plat_test_run();
    }
    return on > 0;
}
static bool played_button;      /* the button of the script, from the last frame (ui_dnd_overlay) */

static bool button_down(void) {
    if (played()) return played_button;
    return D.right ? plat_dnd_right_down() : plat_dnd_button_down();
}

void ui_dnd_frame(void) {
    zones_publish();
    if (!registered) register_target();
    if (swallow > 0) swallow--;
    if (P.waiting) {
        P.waiting = false;
        if (P.board) picker_board_files(active_tab(), (const wchar_t *const *)P.paths, P.count);
        else if (!P.arc && !P.execute && !P.peer && !P.link && !P.bin && !P.pin && ui_download_drop(P.text, P.paths, P.paths ? P.count : 0, P.dir)) { }
        else if (P.text) text_drop(P.text, P.url, P.dir);
        else if (P.pin) pin_drop(P.paths, P.count, P.pin - 1);
        else if (P.bin) ui_ops_delete_paths((const wchar_t *const *)P.paths, P.count, false);
        else if (P.link) link_drop(P.paths, P.count, P.dir);
        else if (P.arc) ui_arc_extract_drag_to(P.arc, P.dir);
        else if (P.execute) open_with_drop(P.dir, P.paths, P.count);
        else if (P.peer) peer_drop(P.dir, P.paths, P.count);
        else ui_xfer_drop((const wchar_t *const *)P.paths, P.count, P.move, P.dir);
        free_paths(P.paths, P.count);
        P.paths = NULL;
        P.count = 0;
        ui_arc_drag_end(P.arc);
        P.arc = NULL;
        P.pin = 0;
        P.bin = false;
        P.board = P.link = P.execute = P.peer = P.move = false;   /* a drop of text or a link does not set them */
        free(P.text);
        P.text = NULL;
    }
    if (!D.internal) return;
    int sx, sy;
    plat_dnd_cursor(&sx, &sy);
    BareVec2 at = played() ? bare_mouse() : pointer_at(sx, sy);
    bool ctrl = bare_key_down(BARE_KEY_CTRL), shift = bare_key_down(BARE_KEY_SHIFT), alt = bare_key_down(BARE_KEY_ALT);
    if (bare_key_pressed(BARE_KEY_ESCAPE)) { ui_dnd_log("escape"); drag_clear(); swallow = 2; return; }
    bool outside = at.x < 0 || at.y < 0 || at.x >= app.win.x || at.y >= app.win.y;
    bool elsewhere = !played() && plat_dnd_elsewhere();
    if (!button_down()) {
        if (elsewhere) {        /* the release was for the other window: the folder below it must not get the files */
            ui_dnd_log("release over a different window");
            drag_clear();
            swallow = 2;
            return;
        }
        retarget(at, ctrl, shift, alt);
        ui_dnd_log("release at %.0f,%.0f effect %u into %ls", at.x, at.y, D.effect, D.hot_dir);
        uint32_t e = D.effect;
        if (D.right && e != PLAT_DROP_NONE && !D.hot_board && !D.hot_pin && !D.hot_bin && !D.hot_peer && !D.hot_execute) {
            /* the right button: Explorer's menu of what to do */
            uint32_t can = D.allowed & (PLAT_DROP_COPY | PLAT_DROP_MOVE);
            if (D.from_arc || ui_arc_in_archive(D.hot_dir)) can &= PLAT_DROP_COPY;
            if (all_here(D.hot_dir)) can &= ~PLAT_DROP_MOVE;
            if (links_ok(D.hot_dir)) can |= PLAT_DROP_LINK;
            static const wchar_t *const labels[4] = { L"Move here", L"Copy here", L"Create " W_WIDE(W_SHORTCUT) L"s here", L"Cancel" };
            e = plat_dnd_choose(sx, sy, can, e, labels);
        }
        if (e != PLAT_DROP_NONE && D.hot_board) {
            picker_board_files(active_tab(), (const wchar_t *const *)D.paths, D.count);
        } else if (e != PLAT_DROP_NONE && D.hot_pin) {
            pin_drop(D.paths, D.count, D.hot_pin - 1);
        } else if (e != PLAT_DROP_NONE && D.hot_bin) {
            ui_ops_delete_paths((const wchar_t *const *)D.paths, D.count, false);
        } else if (e != PLAT_DROP_NONE && D.from_arc) {
            ui_arc_extract_drag_to(D.arc, D.hot_dir);
        } else if (e != PLAT_DROP_NONE) {
            if (D.hot_peer) peer_drop(D.hot_dir, D.paths, D.count);
            else if (D.hot_execute) open_with_drop(D.hot_dir, D.paths, D.count);
            else if (e == PLAT_DROP_LINK) link_drop(D.paths, D.count, D.hot_dir);
            else ui_xfer_drop((const wchar_t *const *)D.paths, D.count, e == PLAT_DROP_MOVE, D.hot_dir);
        }
        drag_clear();
        swallow = 2;
        return;
    }
    if (outside || elsewhere) {
        ui_dnd_log("%s at %.0f,%.0f (window %.0fx%.0f)", outside ? "out" : "elsewhere", at.x, at.y, app.win.x, app.win.y);
        D.to_ole = true;        /* out of the window, or to a window on top of it: Windows carries it on */
        D.hot = 0;
        return;
    }
    retarget(at, ctrl, shift, alt);
    bare_wake_in(0.05f);        /* keeps up with the modifier keys and the pointer */
}

void ui_dnd_after_frame(void) {
    if (!D.to_ole) return;
#ifndef _WIN32
    /* the drag loop draws nothing, and the frame without the label can still wait for the screen */
    static int frames;
    if (++frames < 3) { bare_wake(); return; }
    frames = 0;
#endif
    D.to_ole = false;
    zones_publish();
    drag_out();
}

/* ---- what's being dragged, at the pointer ------------------------------------------------------------------------ */

void ui_dnd_overlay(void) {
    if (played()) {
        BareState root = bare_this();   /* the whole window: a press on any part of it */
        played_button = root.pressed || root.right_pressed;
    }
    if (!D.internal || D.to_ole) return;
    char what[NAME_MAX_U8 + 40], where[NAME_MAX_U8], label[NAME_MAX_U8 * 2 + 40];
    if (D.count == 1) {
        char name[NAME_MAX_U8];
        u8_from_w(name, sizeof name, path_leaf(D.paths[0]), -1);
        snprintf(what, sizeof what, "%s", name);
    } else {
        snprintf(what, sizeof what, "%d items", D.count);
    }
    uint32_t glyph = IC_COPY;
    BareColor tint = L.accent;
    if (D.effect != PLAT_DROP_NONE && D.hot_board) {
        snprintf(label, sizeof label, "Choose for the app");
        glyph = IC_PASTE;
    } else if (D.effect != PLAT_DROP_NONE && D.hot_pin) {
        snprintf(label, sizeof label, "Pin to sidebar");
        glyph = IC_PIN;
    } else if (D.effect != PLAT_DROP_NONE && D.hot_bin) {
        snprintf(label, sizeof label, "Move to " W_BIN);
        glyph = IC_DELETE;
    } else if (D.effect != PLAT_DROP_NONE) {
        dir_name(D.hot_dir, where, sizeof where);
        if (D.hot_peer) {
            char dev[64];
            u8_from_w(dev, sizeof dev, D.hot_dir, -1);
            snprintf(label, sizeof label, "Send to %s", ui_net_peer_name(dev));
        } else if (D.hot_execute) snprintf(label, sizeof label, "Open with %s", where);
        else if (D.effect == PLAT_DROP_LINK) snprintf(label, sizeof label, "Create " W_SHORTCUT " in %s", where);
        else snprintf(label, sizeof label, "%s to %s", D.effect == PLAT_DROP_MOVE ? "Move" : "Copy", where);
        glyph = D.hot_peer ? IC_SHARE : D.hot_execute ? IC_DOC : D.effect == PLAT_DROP_LINK ? IC_LINK : D.effect == PLAT_DROP_MOVE ? IC_CUT : IC_COPY;
    } else if (D.refusal == REFUSE_ITSELF) {
        snprintf(label, sizeof label, "Can't go inside itself");
        glyph = IC_WARN;
        tint = L.muted;
    } else if (D.refusal == REFUSE_HERE) {
        snprintf(label, sizeof label, D.count == 1 ? "It's already here" : "They're already here");
        glyph = IC_INFO;
        tint = L.muted;
    } else if (D.refusal == REFUSE_ARCHIVE) {
        snprintf(label, sizeof label, "Extract the entries first");
        glyph = IC_INFO;
        tint = L.muted;
    } else if (D.refusal == REFUSE_PIN) {
        snprintf(label, sizeof label, "Only folders can be pinned");
        glyph = IC_INFO;
        tint = L.muted;
    } else if (D.refusal == REFUSE_LINK) {
        snprintf(label, sizeof label, W_SHORTCUTS " can't be made here");
        glyph = IC_INFO;
        tint = L.muted;
    } else {
        label[0] = 0;
    }
    float x = D.at.x + 14, y = D.at.y + 18;
    if (x > app.win.x - 260) x = app.win.x - 260;
    if (y > app.win.y - 60) y = app.win.y - 60;
    bare_column(.id = BARE_ID("dnd_ghost"), .position = BARE_ABSOLUTE, .x = x, .y = y, .padding = 10, .gap = 4,
                .max_width = 320, .radius = L.liquid ? 14.0f : 6.0f, .passthrough = true,
                .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_CLEAR : L.bar,
                .border = 1, .border_color = L.edge, .shadow = L.float_shadow) {
        bare_row(.gap = 8, .align = BARE_CENTER) {
            ui_icon(D.count == 1 ? IC_DOC : IC_FOLDER, 14, L.muted);
            bare_text(what, .font = app.font, .size = L.font, .color = L.text, .nowrap = true, .ellipsis = true,
                      .shadow = L.text_shadow);
        }
        if (label[0]) {
            bare_row(.gap = 8, .align = BARE_CENTER) {
                ui_icon(glyph, 13, tint);
                bare_text(label, .font = app.font, .size = L.font - 1, .color = D.effect ? L.text : L.muted,
                          .weight = D.effect ? BARE_SEMIBOLD : BARE_REGULAR, .nowrap = true, .ellipsis = true,
                          .shadow = L.text_shadow);
            }
        }
    }
}
