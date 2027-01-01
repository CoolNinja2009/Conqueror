/* ui_workspace.c: workspaces in the app (ui_workspace.h; docs/plans/m14-workspaces.md, section 2).
 *
 * A save makes a WsLayout from the window: each folder tab (its location, sort, view and column widths), the active
 * tab, the panes, and the sidebar and the preview pane with their widths. An open saves the
 * workspace that is open now (so a switch back gives the same tabs), then puts the tabs now in the closed list and
 * opens the tabs of the workspace (app_replace_tabs). Each tab opens its folder as any navigation does, on a worker:
 * a folder that is not there shows "not found" in its tab. The setting workspace.current keeps the open name.
 *
 * The open changes the tabs at the start of the next frame (ui_workspace_frame), not in the command: the caller of a
 * command (the address bar, a menu, the sheet) can still use its Tab pointer after the command returns. */
#include "ui_workspace.h"
#include "ui_commands.h"
#include "workspace.h"
#include "db.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LIST_MAX 64

static struct {
    bool open;
    char name[WS_NAME_MAX];       /* the name field */
    WsInfo list[LIST_MAX];
    int n;
    bool dirty;                   /* read the list again */
    int confirm;                  /* the row that asks "Delete?", -1: none */
} W = { .confirm = -1 };

static char current[WS_NAME_MAX];
static bool current_read;
static WsLayout pending;          /* the layout that ui_workspace_frame applies */
static bool have_pending;
/* This window holds the open workspace: it restored the session, or it saved or opened a workspace. A folder window
 * or a new window has other tabs, and must not write them to the workspace. */
static bool owned;
/* This window saves the session. The setting workspace.current goes with the saved session: from a folder window, it
 * would put its name on the tabs of the main window, and the next quit would write those tabs to it. */
static bool keeps_session;

void ui_workspace_session(bool restored) {
    keeps_session = true;
    owned = restored;
    if (!restored) db_unset("workspace.current");   /* the session that this window saves has other tabs */
}

const char *ui_workspace_current(void) {
    if (!owned) return "";
    if (!current_read) {
        current_read = true;
        if (!db_get_text("workspace.current", current, sizeof current) || !ws_exists(current)) current[0] = 0;
    }
    return current;
}

static void set_current(const char *name) {
    snprintf(current, sizeof current, "%s", name ? name : "");
    current_read = true;
    owned = true;
    if (!keeps_session) return;
    if (current[0]) db_set_text("workspace.current", current);
    else db_unset("workspace.current");
}

/* ---- the layout of the window ---- */

static void tab_of(const Tab *t, WsTab *out) {
    memset(out, 0, sizeof *out);
    out->kind = t->kind == LOC_DIR ? WS_DIR : t->kind == LOC_THISPC ? WS_THISPC : WS_HOME;
    out->path = t->kind == LOC_DIR && t->path ? w_dup(t->path) : NULL;
    if (out->kind == WS_DIR && !out->path) out->kind = WS_HOME;
    out->sort = (int)t->sort;
    out->desc = t->desc;
    out->mode = (int)t->mode;
    for (int c = 0; c < COL_COUNT && c < WS_COLS; c++) out->col_w[c] = t->col_w[c];
}

static void capture(WsLayout *l) {
    memset(l, 0, sizeof *l);
    for (int i = 0; i < app.tab_count && l->ntabs < WS_MAX_TABS; i++) {
        WsTab *w = &l->tabs[l->ntabs++];
        tab_of(app.tabs[i], w);
        w->pane = app.tabs[i]->pane;
        w->open = app_tab_shown(app.tabs[i]);
    }
    l->active = app.active;
    if (app_is_split()) panes_write(&app.panes, l->panes, sizeof l->panes);
    l->sidebar = app.sidebar;
    l->preview = app.preview;
    l->sidebar_w = ui_edge_w(UI_EDGE_SIDEBAR);
    l->preview_w = ui_edge_w(UI_EDGE_PREVIEW);
}

static LocKind loc_of(WsKind k) { return k == WS_DIR ? LOC_DIR : k == WS_THISPC ? LOC_THISPC : LOC_HOME; }

/* A tab from a saved tab: its location, then the view of the workspace (not the saved view of the folder). */
static Tab *make_tab(const WsTab *w) {
    Tab *t = tab_new(loc_of(w->kind), w->kind == WS_DIR ? w->path : NULL);
    if (!t) return NULL;
    if (w->mode >= VIEW_DETAILS && w->mode <= VIEW_TREE) {
        t->mode = (ViewMode)w->mode;
        t->view_fit = 0;   /* the workspace knows the view: the content does not decide */
    }
    for (int c = 0; c < COL_COUNT && c < WS_COLS; c++)
        if (w->col_w[c] >= 40 && w->col_w[c] <= 1200) t->col_w[c] = w->col_w[c];
    if (w->sort >= 0 && w->sort <= FS_SORT_TAKEN) {   /* not tab_set_sort: it would write this into the saved view of the folder */
        t->sort = (FsSort)w->sort;
        t->desc = w->desc;
        if (t->list) fs_sort(t->list, t->sort, t->desc);
    }
    return t;
}

static void apply(const WsLayout *l) {
    Tab *tabs[MAX_TABS];
    int n = 0, active = 0;
    PaneLayout panes;
    panes_read(&panes, l->panes);       /* "" and a damaged text give one pane */
    uint32_t open[PANES_MAX] = { 0 };
    int over = l->ntabs - MAX_TABS;     /* an older version had room for one more tab, in the second pane: leave out a tab behind another */
    for (int i = 0; i < l->ntabs && n < MAX_TABS; i++) {
        const WsTab *w = &l->tabs[i];
        if (over > 0 && !w->open && i != l->active) { over--; continue; }
        Tab *t = tabs[n] = make_tab(w);
        if (!t) continue;
        t->pane = panes_has(&panes, w->pane) ? w->pane : -1;
        if (w->open && t->pane >= 0) open[t->pane] = t->uid;
        if (i == l->active) active = n;
        n++;
    }
    if (!n && (tabs[0] = tab_new(LOC_HOME, NULL)) != NULL) n = 1;
    if (!n) return;
    app_replace_tabs(tabs, n, active, &panes, open);
    app.sidebar = l->sidebar;   /* settings_save (main.c) keeps them */
    app.preview = l->preview;
    ui_edge_set(UI_EDGE_SIDEBAR, l->sidebar_w);
    ui_edge_set(UI_EDGE_PREVIEW, l->preview_w);
    bare_wake();
}

/* ---- the commands ---- */

static bool busy(void) {
    if (ui_xfer_busy() || ui_ops_busy()) { app_toast("Wait until the job ends. Then open the workspace."); return true; }
    return false;
}

static void trim(const char *in, char *out, int cap) {
    while (*in == ' ') in++;
    snprintf(out, (size_t)cap, "%s", in);
    int n = (int)strlen(out);
    while (n > 0 && out[n - 1] == ' ') out[--n] = 0;
}

bool ui_workspace_save(const char *raw) {
    char name[WS_NAME_MAX * 2];
    trim(raw ? raw : "", name, (int)sizeof name);
    if (!name[0]) { ui_workspace_show(); return true; }   /* no name: the sheet, with its name field */
    if (!ws_name_ok(name)) { app_toast("A workspace name has 1 to 60 characters."); return false; }
    WsLayout l;
    capture(&l);
    bool replaced = ws_exists(name);
    bool ok = ws_save(name, &l);
    ws_layout_free(&l);
    if (!ok) { app_toast("Couldn't save the workspace."); return false; }
    char saved[WS_NAME_MAX];
    WsLayout tmp;
    if (ws_load(name, &tmp, saved)) ws_layout_free(&tmp);
    else snprintf(saved, sizeof saved, "%s", name);
    set_current(saved);
    W.dirty = true;
    app_toast(replaced ? "Saved the workspace \"%s\" again." : "Saved the workspace \"%s\".", saved);
    return true;
}

bool ui_workspace_open(const char *raw) {
    char name[WS_NAME_MAX * 2];
    trim(raw ? raw : "", name, (int)sizeof name);
    if (!name[0]) { ui_workspace_show(); return true; }
    if (busy()) return false;
    WsLayout l;
    char saved[WS_NAME_MAX];
    if (!ws_load(name, &l, saved)) { app_toast("There is no workspace \"%s\".", name); return false; }
    const char *cur = ui_workspace_current();
    if (cur[0] && !have_pending && _stricmp(cur, saved)) {   /* keep the open workspace as it is now, so a switch back gives it */
        WsLayout now;
        capture(&now);
        ws_save(cur, &now);
        ws_layout_free(&now);
    }
    if (have_pending) ws_layout_free(&pending);
    pending = l;   /* ui_workspace_frame applies it, and frees it */
    have_pending = true;
    bare_wake();
    set_current(saved);
    W.dirty = true;
    app_toast("Opened the workspace \"%s\". Ctrl+Shift+T reopens your earlier tabs.", saved);
    return true;
}

bool ui_workspace_delete(const char *raw) {
    char name[WS_NAME_MAX * 2];
    trim(raw ? raw : "", name, (int)sizeof name);
    if (!name[0]) { app_toast("Name the workspace to delete."); return false; }
    if (!ws_delete(name)) { app_toast("There is no workspace \"%s\".", name); return false; }
    if (!_stricmp(ui_workspace_current(), name)) set_current("");
    W.dirty = true;
    app_toast("Deleted the workspace \"%s\". Its folders didn't change.", name);
    return true;
}

void ui_workspace_frame(void) {
    if (!have_pending) return;
    have_pending = false;
    apply(&pending);
    ws_layout_free(&pending);
}

void ui_workspace_quit(void) {
    if (have_pending) {   /* the tabs are still those of the workspace before, which ui_workspace_open saved */
        have_pending = false;
        ws_layout_free(&pending);
        return;
    }
    const char *cur = ui_workspace_current();
    if (!cur[0]) return;
    WsLayout l;
    capture(&l);
    ws_save(cur, &l);
    ws_layout_free(&l);
}

int ui_workspace_names(const char *prefix, char (*out)[64], int cap) {
    WsInfo all[LIST_MAX];
    int n = ws_list(all, LIST_MAX), k = 0;
    size_t pl = prefix ? strlen(prefix) : 0;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < n && k < cap; i++) {
            bool starts = !pl || !_strnicmp(all[i].name, prefix, pl);
            bool has = !starts && pl && strstr(all[i].name, prefix);   /* the case of the text (a short list) */
            if (pass == 0 ? starts : has) snprintf(out[k++], 64, "%s", all[i].name);
        }
    return k;
}

/* ---- the Workspaces sheet ---- */

bool ui_workspace_sheet_open(void) { return W.open; }

void ui_workspace_show(void) {
    W.open = true;
    W.dirty = true;
    W.confirm = -1;
    snprintf(W.name, sizeof W.name, "%s", ui_workspace_current());
}

static void close_sheet(void) { W.open = false; }

static void when_text(long long ms, char *out, int cap) {
    long long ago = (db_now() - ms) / 1000;
    if (ago < 60) snprintf(out, (size_t)cap, "Saved just now");
    else if (ago < 3600) snprintf(out, (size_t)cap, "Saved %lld min ago", ago / 60);
    else if (ago < 86400) snprintf(out, (size_t)cap, "Saved %lld h ago", ago / 3600);
    else snprintf(out, (size_t)cap, ago / 86400 == 1 ? "Saved %lld day ago" : "Saved %lld days ago", ago / 86400);
}

static void row(int i) {
    const WsInfo *w = &W.list[i];
    bool here = !_stricmp(w->name, ui_workspace_current());
    char info[96], when[48];
    when_text(w->updated_at, when, sizeof when);
    snprintf(info, sizeof info, "%d %s  \xC2\xB7  %s", w->ntabs, w->ntabs == 1 ? "tab" : "tabs", when);
    bare_row(.id = BARE_IDI("ws_row", (uint32_t)i), .width = BARE_GROW, .height = 44, .gap = 10, .pad = { 0, 10, 0, 10 },
             .align = BARE_CENTER, .radius = L.liquid ? 10.0f : 4.0f, .color = here ? L.accent_soft : BARE_CLEAR,
             .hover = { .color = here ? L.accent_soft : L.hover }, .animate = L.fast,
             .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = w->name, .selected = here, .help = info }) {
        ui_icon(IC_WORKSPACE, 15, here ? L.accent : L.muted);
        bare_column(.width = BARE_GROW, .gap = 2) {
            bare_text(w->name, .font = app.font, .size = 14, .weight = here ? BARE_SEMIBOLD : BARE_REGULAR, .color = L.text,
                      .nowrap = true, .ellipsis = true);
            bare_text(here ? "Open now" : info, .font = app.font, .size = 12, .color = L.muted, .nowrap = true);
        }
        if (W.confirm == i) {
            bare_text("Delete it?", .font = app.font, .size = 13, .color = L.danger, .nowrap = true);
            if (ui_button(BARE_IDI("ws_del_yes", (uint32_t)i), IC_DELETE, "Delete", true, false).clicked) {
                char name[WS_NAME_MAX];
                snprintf(name, sizeof name, "%s", w->name);
                const char *one[1] = { name };
                ui_cmd_run(UC_WS_DELETE, active_tab(), one, 1, NULL, 0);
                W.confirm = -1;
            }
            if (ui_button(BARE_IDI("ws_del_no", (uint32_t)i), 0, "Keep", true, false).clicked) W.confirm = -1;
        } else {
            if (ui_button(BARE_IDI("ws_open", (uint32_t)i), IC_OPEN, "Open", true, !here).clicked) {
                char name[WS_NAME_MAX];
                snprintf(name, sizeof name, "%s", w->name);
                const char *one[1] = { name };
                close_sheet();
                ui_cmd_run(UC_WS_OPEN, active_tab(), one, 1, NULL, 0);
            }
            if (ui_icon_button(BARE_IDI("ws_del", (uint32_t)i), IC_DELETE, true, "Delete").clicked) W.confirm = i;
        }
    }
}

void ui_workspace_sheet(void) {
    if (!W.open) return;
    if (bare_key_pressed(BARE_KEY_ESCAPE)) { close_sheet(); return; }
    if (W.dirty) {
        W.dirty = false;
        W.n = ws_list(W.list, LIST_MAX);
    }
    bare_stack(.id = BARE_ID("ws_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
               .align = BARE_CENTER, .a11y = { .role = BARE_ROLE_DIALOG, .label = "Workspaces" },
               .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110)) {
        bare_column(.id = BARE_ID("ws_sheet"), .width = 560, .padding = 22, .gap = 12, .radius = L.liquid ? 26.0f : 8.0f,
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar,
                    .border = 1, .border_color = L.edge, .shadow = L.float_shadow, .animate = L.ui) {
            bare_row(.gap = 10, .align = BARE_CENTER) {
                ui_icon(IC_WORKSPACE, 18, L.accent);
                bare_text("Workspaces", .font = app.font, .size = 17, .weight = BARE_SEMIBOLD, .color = L.text,
                          .shadow = L.text_shadow);
            }
            bare_text("A workspace keeps your tabs, the split view and the panes. Open one to go back to them.",
                      .font = app.font, .size = 13, .color = L.muted);
            bare_column(.id = BARE_ID("ws_list"), .width = BARE_GROW, .height = BARE_FIT, .max_height = 320,
                        .scroll = BARE_SCROLL_Y, .gap = 2, .a11y = { .role = BARE_ROLE_LIST, .label = "Workspaces" }) {
                if (!W.n)
                    bare_text("You have no workspaces. Enter a name and choose Save.", .font = app.font, .size = 13,
                              .color = L.faint);
                for (int i = 0; i < W.n; i++) row(i);
            }
            bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
                BareBox box = { .padding = 8, .radius = L.liquid ? 10.0f : 4.0f, .color = L.field, .border = 1,
                                .border_color = L.field_border };
                BareState f = bare_input(W.name, sizeof W.name, .id = BARE_ID("ws_name"), .style = &box, .width = BARE_GROW,
                                         .caret = L.accent, .placeholder = "Workspace name", .label = "Workspace name");
                bool can = ws_name_ok(W.name);
                bool enter = f.focused && bare_key_pressed(BARE_KEY_ENTER);
                if ((ui_button(BARE_ID("ws_save"), IC_ADD, "Save", can, true).clicked || enter) && can) {
                    const char *one[1] = { W.name };
                    ui_cmd_run(UC_WS_SAVE, active_tab(), one, 1, NULL, 0);
                }
            }
            bare_row(.width = BARE_GROW, .justify = BARE_END) {
                if (ui_button(BARE_ID("ws_close"), 0, "Close", true, false).clicked) close_sheet();
            }
        }
    }
}
