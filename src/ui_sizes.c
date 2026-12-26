/* ui_sizes.c: folder sizes in the interface (Milestone 5). The engine is sizes.c; this file connects it to the
 * file list, the selection summary, the actions and the setting. Other UI files only call into here.
 * Wording: docs/notes/m5-wording.md, "Folder sizes at a glance". */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app.h"
#include "ops.h"
#include "sizes.h"
#include "treecache.h"
#include "util.h"

/* The folder listing of t shows e with a file ID of its volume (not a search result). */
static bool in_listing(const Tab *t, const FsEntry *e) {
    return t->kind == LOC_DIR && !e->dir && t->list && t->shown == t->list;
}

bool ui_sizes_info(Tab *t, const FsEntry *e, SizeInfo *out) {
    if (!e || !fs_is_dir(e) || (t && t->arc)) return false;   /* a folder in an archive has no size here */
    wchar_t p[ADDR_MAX];
    tab_entry_path(t, e, p, countof(p));
    if (!p[0]) return false;
    if (in_listing(t, e)) {
        uint32_t vol = fs_volume(t->list);
        if (!vol) { memset(out, 0, sizeof *out); return true; }   /* not known yet: an empty cell */
        sizes_want(vol, e->id, p, sizes_place(t->path));
        *out = sizes_get(vol, e->id);
        return true;
    }
    /* Search results: no automatic calculation, a cached total only. */
    if (!sizes_get_path(p, out)) {
        memset(out, 0, sizeof *out);
        out->why = SIZE_WHY_ON_DEMAND;
    }
    return true;
}

void ui_sizes_cell(Tab *t, const FsEntry *e, char *out, int cap) {
    SizeInfo s;
    out[0] = 0;
    if (ui_sizes_info(t, e, &s)) sizes_cell_text(&s, out, cap);
}

/* The largest item of the folder that t shows, from the files and the folder totals that are known. Two folders are kept, for a split view.
 * New names or totals count again, at most each 500 ms. */
static uint64_t largest(Tab *t) {
    static struct { const Tab *tab; const void *list; uint64_t version, sizes, at, bytes; } seen[2];
    int i = seen[0].tab == t ? 0 : seen[1].tab == t ? 1 : seen[0].at <= seen[1].at ? 0 : 1;
    uint64_t now = now_ms(), sizes = sizes_revision();
    bool same = seen[i].tab == t && seen[i].list == t->shown;
    if (same && seen[i].version == t->snap.version && seen[i].sizes == sizes) return seen[i].bytes;
    if (same && now - seen[i].at < 500) { bare_wake_in((float)(500 - (now - seen[i].at)) / 1000.0f + 0.01f); return seen[i].bytes; }
    uint64_t most = 0;
    uint32_t vol = t->kind == LOC_DIR && t->list && t->shown == t->list && !t->arc ? fs_volume(t->list) : 0;
    for (int k = 0; k < t->snap.count; k++) {
        const FsEntry *e = fs_at(t->shown, &t->snap, k);
        uint64_t v = e->size;
        if (fs_is_dir(e)) {
            if (!vol || e->dir) continue;
            SizeInfo s = sizes_get(vol, e->id);
            v = s.has_total ? s.bytes : 0;
        }
        if (v > most) most = v;
    }
    seen[i].tab = t, seen[i].list = t->shown, seen[i].version = t->snap.version, seen[i].sizes = sizes, seen[i].at = now, seen[i].bytes = most;
    return most;
}

float ui_sizes_share(Tab *t, const FsEntry *e) {
    uint64_t v = e->size, most = largest(t);
    if (fs_is_dir(e)) {
        SizeInfo s;
        if (!ui_sizes_info(t, e, &s) || !s.has_total) return -1;
        v = s.bytes;
    }
    if (!most) return -1;
    return sqrtf((float)((double)(v < most ? v : most) / (double)most));   /* a root, so a small file next to a film still has a length */
}

/* ", 12.4 GB" (to put after "Folder") for a screen reader; nothing for a file. */
void ui_sizes_spoken(Tab *t, const FsEntry *e, char *out, int cap) {
    SizeInfo s;
    out[0] = 0;
    if (!ui_sizes_info(t, e, &s) || cap < 3) return;
    out[0] = ',';
    out[1] = ' ';
    sizes_spoken_text(&s, out + 2, cap - 2);
}

void ui_sizes_help(Tab *t, const FsEntry *e, char *out, int cap) {
    SizeInfo s;
    out[0] = 0;
    if (ui_sizes_info(t, e, &s)) sizes_tooltip_text(e->name, &s, out, cap);
}

/* ---- watch ---- */

#define WATCH_TABS 64
static struct { const Tab *tab; wchar_t *dir; } W[WATCH_TABS];

void ui_sizes_watch(const Tab *t, const wchar_t *dir) {
    int slot = -1;
    for (int i = 0; i < WATCH_TABS; i++) if (W[i].tab == t) { slot = i; break; }
    if (slot >= 0 && W[slot].dir && dir && !wcscmp(W[slot].dir, dir)) return;
    if (slot >= 0) {
        if (W[slot].dir) sizes_unwatch(W[slot].dir);
        free(W[slot].dir);
        W[slot].dir = NULL;
        W[slot].tab = NULL;
    }
    if (!dir || !*dir) return;
    for (int i = 0; i < WATCH_TABS; i++) if (!W[i].tab) { slot = i; break; }
    if (slot < 0 || W[slot].tab) return;
    W[slot].tab = t;
    W[slot].dir = _wcsdup(dir);
    if (W[slot].dir) sizes_watch(dir);
}

/* A file operation of Conqueror ended: totals of the folders that tabs show can be wrong now. The subtree
 * watcher covers watched folders; this covers the rest (for example the other parent of a move). */
void ui_sizes_after_ops(void) {
    for (int i = 0; i < app.tab_count; i++)
        if (app.tabs[i] && app.tabs[i]->kind == LOC_DIR && app.tabs[i]->path) sizes_invalidate_path(app.tabs[i]->path);
    if (app.pane2 && app.pane2->kind == LOC_DIR && app.pane2->path) sizes_invalidate_path(app.pane2->path);
    treecache_invalidate_all_unwatched();
}

/* ---- actions ---- */

/* "Calculate now" when a selected folder has no total, "Recalculate" when they all have one, NULL when no
 * folder is selected. */
const char *ui_sizes_action(Tab *t) {
    if (t->arc) return NULL;
    bool any = false, missing = false;
    int n = tab_count(t);
    for (int i = 0; i < n; i++) {
        const FsEntry *e = tab_at(t, i);
        if (!e || !fs_is_dir(e) || !tab_selected(t, e->id)) continue;
        any = true;
        SizeInfo s;
        if (ui_sizes_info(t, e, &s) && !s.has_total) { missing = true; break; }
    }
    return !any ? NULL : missing ? "Calculate now" : "Recalculate";
}

static void calculate_one(Tab *t, const FsEntry *e, const wchar_t *p) {
    char name[NAME_MAX_U8];
    snprintf(name, sizeof name, "%s", e->name);
    if (sizes_place(p) == SIZE_PLACE_LOCAL) {
        /* A fast look first, so that a folder that is gone gives its message at once. */
        uint32_t a = plat_attrs(p);
        if (a == PLAT_ATTR_INVALID) {
            uint32_t err = plat_last_error();
            if (err == PLAT_ERR_ACCESS_DENIED)
                app_toast("You don't have permission to read %s. Ask for access, then try again.", name);
            else if (err == PLAT_ERR_FILE_NOT_FOUND || err == PLAT_ERR_PATH_NOT_FOUND)
                app_toast("%s is no longer available. Refresh the folder, then try again.", name);
            else app_toast("%s is offline or disconnected. Reconnect it, then try again.", name);
            return;
        }
    }
    uint32_t vol = in_listing(t, e) ? fs_volume(t->list) : 0;
    uint64_t id = e->id;
    if (!vol) {
        /* A search result: its ID is a name hash, so find the real identity. */
        OpsId oid;
        if (!ops_identity(p, &oid)) {
            app_toast("%s is no longer available. Refresh the folder, then try again.", name);
            return;
        }
        vol = (uint32_t)oid.volume;
        id = oid.file;
    }
    sizes_calculate(vol, id, p);
}

void ui_sizes_calculate(Tab *t) {
    if (t->arc) return;
    int n = tab_count(t), done = 0;
    for (int i = 0; i < n; i++) {
        const FsEntry *e = tab_at(t, i);
        if (!e || !fs_is_dir(e) || !tab_selected(t, e->id)) continue;
        wchar_t p[ADDR_MAX];
        tab_entry_path(t, e, p, countof(p));
        if (!p[0]) continue;
        calculate_one(t, e, p);
        done++;
    }
    if (!done) {
        /* No selected folder: the focused one, else a message. */
        for (int i = 0; i < n; i++) {
            const FsEntry *e = tab_at(t, i);
            if (!e || e->id != t->focus || !fs_is_dir(e)) continue;
            wchar_t p[ADDR_MAX];
            tab_entry_path(t, e, p, countof(p));
            if (p[0]) { calculate_one(t, e, p); done++; }
            break;
        }
    }
    if (!done) app_toast("Select a folder to calculate its size.");
}

void ui_sizes_toggle_auto(void) {
    sizes_set_auto(!sizes_auto());
    app_toast(sizes_auto() ? "Folder sizes are calculated automatically" : "Folder sizes are calculated only when you choose Calculate now");
}

/* ---- selection ---- */

/* The selection summary for folders: "2 folders selected: 12.4 GB", "Selected: 12.4 GB", "Selected: at least
 * 4.2 GB (1 folder skipped)", "Calculating selected size…", "Selected: size unavailable". False when no folder is
 * selected or no selected folder has a total or a calculation in progress (the summary keeps its own text). */
bool ui_sizes_selection(Tab *t, char *out, int cap) {
    if (t->arc || !t->sel.count || !t->sel_dirs) return false;
    int n = tab_count(t);
    /* Paths of the selected items, for overlapping roots (search results can hold a folder and its content). */
    wchar_t **paths = calloc((size_t)t->sel.count, sizeof *paths);
    const FsEntry **items = calloc((size_t)t->sel.count, sizeof *items);
    bool *keep = calloc((size_t)t->sel.count, sizeof *keep);
    if (!paths || !items || !keep) { free(paths); free(items); free(keep); return false; }
    int k = 0;
    for (int i = 0; i < n && k < t->sel.count; i++) {
        const FsEntry *e = tab_at(t, i);
        if (!e || !tab_selected(t, e->id)) continue;
        wchar_t p[ADDR_MAX];
        tab_entry_path(t, e, p, countof(p));
        if (!p[0] || !(paths[k] = _wcsdup(p))) continue;
        items[k++] = e;
    }
    if (tab_searching(t)) sizes_distinct_roots((const wchar_t *const *)paths, k, keep);
    else for (int i = 0; i < k; i++) keep[i] = true;
    uint64_t bytes = 0, skipped = 0;
    int folders = 0, totals = 0, busy = 0, failed = 0, files = 0;
    for (int i = 0; i < k; i++) {
        if (!keep[i]) continue;
        const FsEntry *e = items[i];
        if (!fs_is_dir(e)) { bytes += e->size; files++; continue; }
        folders++;
        SizeInfo s;
        if (!ui_sizes_info(t, e, &s)) continue;
        if (s.has_total) { totals++; bytes += s.bytes; skipped += s.skipped; if (s.recalculating) busy++; }
        else if (s.state == SIZE_CALCULATING) busy++;
        else if (s.state == SIZE_UNAVAILABLE) failed++;
    }
    for (int i = 0; i < k; i++) free(paths[i]);
    free(paths);
    free(items);
    free(keep);
    if (!folders || (!totals && !busy && !failed)) return false;
    char size[32];
    fmt_size(size, sizeof size, bytes);
    if (totals < folders && busy) snprintf(out, (size_t)cap, "Calculating selected size\xE2\x80\xA6");
    else if (totals < folders) snprintf(out, (size_t)cap, "Selected: size unavailable");
    else if (skipped)
        snprintf(out, (size_t)cap, "Selected: at least %s (%llu %s skipped)", size, (unsigned long long)skipped,
                 skipped == 1 ? "folder" : "folders");
    else if (!files && folders == 1) snprintf(out, (size_t)cap, "1 folder selected: %s", size);
    else if (!files) snprintf(out, (size_t)cap, "%d folders selected: %s", folders, size);
    else snprintf(out, (size_t)cap, "Selected: %s", size);
    return true;
}

/* ---- tooltip ---- */

/* The file list reports the size cell under the pointer (or the focused folder row) each frame; the overlay shows
 * the tooltip after the pointer rests for 500 ms, or after the keyboard focus rests for 800 ms. Esc, a key, a click
 * or the wheel closes it until the target changes. */
static struct {
    uint64_t id, last_id;
    bool keyboard, mouse_seen, dismissed;
    BareRect at;
    double since;
    int reported, frame, shown_frame;
    BareRect box;
    char text[1024];
} TT;

void ui_sizes_tip(uint64_t id, BareState s, bool keyboard, const char *text) {
    if (!text || !text[0]) return;
    if (!keyboard && !s.hovered) return;
    if (keyboard && TT.reported == TT.frame && TT.mouse_seen) return;   /* the pointer wins */
    TT.reported = TT.frame;
    TT.mouse_seen = !keyboard;
    if (id != TT.last_id || keyboard != TT.keyboard) {
        TT.last_id = id;
        TT.since = bare_time();
        TT.dismissed = false;
        TT.shown_frame = -1;
    }
    TT.id = id;
    TT.keyboard = keyboard;
    TT.at = s.rect;
    if (s.pressed) TT.dismissed = true;
    snprintf(TT.text, sizeof TT.text, "%s", text);
}

void ui_sizes_overlay(void) {
    int frame = TT.frame++;
    if (TT.reported != frame) { TT.last_id = 0; TT.mouse_seen = false; return; }
    TT.mouse_seen = false;
    if (app_sheet_open()) { TT.last_id = 0; return; }   /* the rows are under a sheet (Quick look, rename, ...) */
    BareVec2 wheel = bare_wheel();
    if (wheel.x != 0 || wheel.y != 0) TT.dismissed = true;
    for (int k = 1; k < BARE_KEY_COUNT_ && !TT.dismissed; k++)
        if (bare_key_pressed((BareKey)k)) {
            TT.dismissed = true;
            if (TT.keyboard) TT.since = bare_time();   /* the focus rests again from now */
        }
    if (TT.dismissed && !TT.keyboard) return;
    if (TT.dismissed) TT.dismissed = false;
    double wait = (TT.keyboard ? 0.8 : 0.5) - (bare_time() - TT.since);
    if (wait > 0) { bare_wake_in((float)wait + 0.01f); return; }
    if (TT.shown_frame < 0) TT.shown_frame = frame;
    bool shown = frame != TT.shown_frame;
    if (!shown) bare_wake_in(0.0f);
    float w = 360.0f, x = TT.at.x, y = TT.at.y + TT.at.h + 4;
    if (TT.keyboard) x = TT.at.x + 40;
    if (TT.box.h > 0 && y + TT.box.h > app.win.y - 8) y = TT.at.y - TT.box.h - 4;
    if (x + w > app.win.x - 8) x = app.win.x - 8 - w;
    if (x < 8) x = 8;
    if (y < 8) y = 8;
    bare_column(.id = BARE_ID("size_tip"), .position = BARE_ABSOLUTE, .x = x, .y = y, .width = w, .padding = 10,
                .a11y = { .role = BARE_ROLE_TOOLTIP, .label = TT.text }, .passthrough = true,
                .radius = L.liquid ? 12.0f : 6.0f, .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },
                .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar, .border = 1, .border_color = L.edge,
                .shadow = L.float_shadow, .opacity = shown ? 1.0f : BARE_ZERO, .offset = { 0, shown ? 0.0f : -4.0f },
                .animate = L.fast) {
        TT.box = bare_this().rect;
        bare_text(TT.text, .font = app.font, .size = 12.0f, .color = L.text, .shadow = L.text_shadow);
    }
}
