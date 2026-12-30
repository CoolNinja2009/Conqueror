/* ui_panels.c: the main panel (Normal: command bar and status line; Liquid:
 * the folder header and a floating dock), the menus, the preview pane, and the
 * overlays (address suggestions, toast, the review sheet for pasted commands). Menus stay declared while closed, faded
 * to nothing and out of the mouse's way, so they can emerge from their button
 * and retarget smoothly when toggled quickly. */
#include "app.h"
#include "icons.h"
#include "ui_commands.h"
#include "ui_openalways.h"
#include "ui_rules.h"
#include "ui_quick.h"
#include "sizes.h"
#include "facts.h"
#include "ui_term.h"
#include "ui_hashes.h"
#include "ui_props.h"
#include "ui_persona.h"
#include "ui_storage.h"
#include "ui_seeds.h"
#include "ui_timeline.h"
#include "ui_git.h"
#include "git.h"
#include "ui_nexus.h"
#include "ui_tags.h"
#include "doc_preview.h"
#include "pics.h"
#include "ui_pics.h"

#include <math.h>
#include <stdio.h>
#include <string.h>


static uint64_t menu_opened_frame, frame_no;
static uint32_t menu_seq[4];    /* each opening is a fresh menu at its own button (see menu()) */
static BareRect menu_rect[4];   /* each menu's box, last frame: where it fits, and what's outside it */
static double menu_closed_at[4];/* when each menu last closed (0: never opened): it leaves once it has faded */
static bool menu_was_open[4];
#define FADE_GONE 0.35          /* seconds: a closed menu or toast is gone from the layout after this */

/* ---- Normal: the command bar --------------------------------------------------------------------------- */

static void open_menu(Menu m, BareRect at) {
    if (app.menu == m) { app.menu = MENU_NONE; return; }
    app.menu = m;
    app.menu_at = at;
    menu_opened_frame = frame_no;
    menu_seq[m]++;
}

static void sep(void) {
    bare_box(.width = 1, .height = 22, .color = L.hairline);
}

/* An archive's commands (Normal). A command that isn't available shows, disabled, with the reason as its tooltip. */
static void archive_commands(Tab *t) {
    const char *change = ui_arc_why_not(t, UI_ARC_CHANGE);
    const char *ren = ui_arc_why_not(t, UI_ARC_RENAME), *del = ui_arc_why_not(t, UI_ARC_DELETE);
    if (ui_button(BARE_ID("cmd_arc_all"), IC_DOWNLOAD, "Extract all\xE2\x80\xA6", ui_arc_can_extract(t, false), false).clicked)
        ui_arc_extract(t, false);
    BareState s = ui_button(BARE_ID("cmd_arc_sel"), 0, "Extract selected\xE2\x80\xA6", ui_arc_can_extract(t, true), false);
    if (s.clicked) ui_arc_extract(t, true);
    ui_arc_tip(BARE_ID("cmd_arc_sel"), s, ui_arc_why_not(t, UI_ARC_SELECT));
    if (ui_button(BARE_ID("cmd_arc_test"), IC_CHECK, "Test integrity", ui_arc_can_test(t), false).clicked) ui_arc_test(t);
    sep();
    BareState a = ui_button(BARE_ID("cmd_arc_add"), IC_ADD, "Add files\xE2\x80\xA6", ui_arc_can_change(t), false);
    if (a.clicked) ui_arc_add_files(t);
    ui_arc_tip(BARE_ID("cmd_arc_add"), a, change);
    if (ui_icon_button(BARE_ID("cmd_paste"), IC_PASTE, ui_xfer_can_paste(t), "Paste (Ctrl+V)").clicked) ui_xfer_paste(t);
    BareState r = ui_icon_button_help(BARE_ID("cmd_arc_ren"), IC_RENAME, ui_arc_can_rename(t), "Rename (F2)", ren);
    if (r.clicked) ui_arc_rename(t);
    ui_arc_tip(BARE_ID("cmd_arc_ren"), r, ren);
    BareState d = ui_icon_button_help(BARE_ID("cmd_arc_del"), IC_DELETE, ui_arc_can_delete(t), "Delete", del);
    if (d.clicked) ui_arc_delete(t);
    ui_arc_tip(BARE_ID("cmd_arc_del"), d, del);
}

static void command_bar(Tab *t) {
    bool dir = t && tab_lists(t);
    bool any = dir && t->sel.count > 0;
    bare_row(.id = BARE_ID("commands"), .width = BARE_GROW, .height = 48, .pad = { 0, 10, 0, 10 }, .gap = 2,
             .align = BARE_CENTER, .color = L.bar) {
        if (t && t->arc) archive_commands(t);
        else {
            if (ui_button(BARE_ID("cmd_new"), IC_ADD, "New folder", ui_ops_can_new(t), false).clicked) ui_ops_new_folder(t);
            sep();
            if (ui_icon_button(BARE_ID("cmd_cut"), IC_CUT, ui_xfer_can_copy(t), "Cut (Ctrl+X)").clicked) ui_xfer_copy(t, true);
            if (ui_icon_button(BARE_ID("cmd_copy"), IC_COPY, ui_xfer_can_copy(t), "Copy (Ctrl+C)").clicked) ui_xfer_copy(t, false);
            if (ui_icon_button(BARE_ID("cmd_paste"), IC_PASTE, ui_xfer_can_paste(t), "Paste (Ctrl+V)").clicked) ui_xfer_paste(t);
            if (ui_icon_button(BARE_ID("cmd_rename"), IC_RENAME, ui_ops_can_rename(t), "Rename (F2)").clicked) ui_ops_rename(t);
            if (ui_cmd_here(UC_SHARE) && ui_icon_button(BARE_ID("cmd_share"), IC_SHARE, ui_ops_can_share(t), "Share").clicked) ui_ops_share(t);
            if (ui_icon_button(BARE_ID("cmd_delete"), IC_DELETE, ui_ops_can_delete(t), "Delete (Shift+Delete: permanently)").clicked)
                ui_ops_delete(t, bare_key_down(BARE_KEY_SHIFT));
            sep();
            if (ui_icon_button(BARE_ID("cmd_qzip"), IC_ZIP, ui_arc_can_compress(t), "Quick ZIP").clicked) ui_arc_quick(t, false);
            if (ui_button(BARE_ID("cmd_compress"), 0, "Compress\xE2\x80\xA6", ui_arc_can_compress(t), false).clicked)
                ui_arc_compress(t);
        }
        sep();
        BareState s = ui_button(BARE_ID("cmd_sort"), IC_SORT, "Sort", dir, false);
        if (s.clicked) open_menu(MENU_SORT, s.rect);
        BareState v = ui_button(BARE_ID("cmd_view"), t && (t->mode == VIEW_TILES || t->mode == VIEW_TREE) ? IC_TILES : IC_LIST, "View", true, false);
        if (v.clicked) open_menu(MENU_VIEW, v.rect);
        bare_box(.width = BARE_GROW);
        (void)any;
        BareState p = ui_icon_button(BARE_ID("cmd_preview"), IC_PREVIEW, true, "Preview pane");
        if (p.clicked) ui_cmd(UC_SHOW_PREVIEW, active_tab());
        BareState m = ui_icon_button(BARE_ID("cmd_more"), IC_MORE, true, "More");
        if (m.clicked) open_menu(MENU_MORE, m.rect);
    }
}

void ui_commandbar(void) {
    if (!L.liquid) {
        command_bar(active_tab());
        bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
    }
}

/* ---- counts --------------------------------------------------------------------------------------- */

/* "14 items · 2 selected · 3.1 MB", the status line's text (and Liquid's header trail). */
void ui_summary(Tab *t, char *out, int cap) {
    int k = 0;
    out[0] = 0;
    if (tab_lists(t)) {
        int n = tab_count(t);
        bool searching = tab_searching(t);
        if (!searching && t->kind == LOC_HOME) {   /* nothing found yet: how far it has got */
            int folders = t->search ? fs_search_progress(t->search).folders : 0;
            if (!search_root_count()) snprintf(out, (size_t)cap, "No folders included in global search");
            else if (folders) snprintf(out, (size_t)cap, folders == 1 ? "Global search  \xC2\xB7  1 folder read"
                                                                      : "Global search  \xC2\xB7  %d folders read", folders);
            else snprintf(out, (size_t)cap, "Searching selected folders\xE2\x80\xA6");
            return;
        }
        if (!searching && t->kind == LOC_THISPC) {
            int folders = t->search ? fs_search_progress(t->search).folders : 0;
            if (folders) snprintf(out, (size_t)cap, folders == 1 ? W_PC "  \xC2\xB7  1 folder read"
                                                                 : W_PC "  \xC2\xB7  %d folders read", folders);
            else snprintf(out, (size_t)cap, "Searching your drives\xE2\x80\xA6");
            return;
        }
        if (searching && t->kind == LOC_THISPC) {
            static Drive covered[DRIVES_MAX];
            int drives = search_pc_drives(covered, DRIVES_MAX);
            k += snprintf(out + k, (size_t)(cap - k), "%d %s on %d %s", n, n == 1 ? "result" : "results",
                          drives, drives == 1 ? "drive" : "drives");
        } else if (searching && t->kind == LOC_HOME) {
            int roots = search_root_count();
            k += snprintf(out + k, (size_t)(cap - k), "%d %s across %d selected %s", n, n == 1 ? "result" : "results",
                          roots, roots == 1 ? "folder" : "folders");
        } else if (searching && tab_content_shown(t)) {
            if (n == 1) k += snprintf(out + k, (size_t)(cap - k), "1 file in %s and its subfolders contains it", t->title);
            else k += snprintf(out + k, (size_t)(cap - k), "%d files in %s and its subfolders contain it", n, t->title);
        } else if (searching) {   /* the scope stays in view with the results */
            if (n == 1) k += snprintf(out + k, (size_t)(cap - k), "1 result in %s and its subfolders", t->title);
            else k += snprintf(out + k, (size_t)(cap - k), "%d results in %s and its subfolders", n, t->title);
        } else {
            k += snprintf(out + k, (size_t)(cap - k), n == 1 ? "1 item" : "%d items", n);
            if (t->filter[0] && k < cap) k += snprintf(out + k, (size_t)(cap - k), " of %d", t->snap.count);
        }
        if (t->continue_watching && k < cap)
            k += snprintf(out + k, (size_t)(cap - k), "  \xC2\xB7  Continue watching");
        char folders[160];
        if (t->sel.count && k < cap && ui_sizes_selection(t, folders, sizeof folders))
            k += folders[0] >= '0' && folders[0] <= '9'   /* "2 folders selected: 12.4 GB" has the count already */
                     ? snprintf(out + k, (size_t)(cap - k), "  \xC2\xB7  %s", folders)
                     : snprintf(out + k, (size_t)(cap - k), "  \xC2\xB7  %d selected  \xC2\xB7  %s", t->sel.count, folders);
        else if (t->sel.count && k < cap) {
            char sz[32] = "";
            if (t->sel_files) fmt_size(sz, sizeof sz, t->sel_bytes);
            k += snprintf(out + k, (size_t)(cap - k), "  \xC2\xB7  %d selected%s%s%s", t->sel.count,
                          sz[0] ? "  \xC2\xB7  " : "", sz, t->sel_dirs && t->sel_files ? " + folders" : "");
        }
        if (searching && t->progress.skipped && k < cap)
            k += snprintf(out + k, (size_t)(cap - k), t->progress.skipped == 1 ? "  \xC2\xB7  1 folder skipped"
                                                                              : "  \xC2\xB7  %d folders skipped",
                          t->progress.skipped);
        if (searching && t->progress.cloud && k < cap)
            k += snprintf(out + k, (size_t)(cap - k), t->progress.cloud == 1 ? "  \xC2\xB7  1 online-only file not searched"
                                                                            : "  \xC2\xB7  %d online-only files not searched",
                          t->progress.cloud);
        if (searching && t->progress.documents_unread && k < cap)
            k += snprintf(out + k, (size_t)(cap - k),
                          t->progress.documents_unread == 1 ? "  \xC2\xB7  1 document not fully read"
                                                            : "  \xC2\xB7  %d documents not fully read",
                          t->progress.documents_unread);
        if (searching && t->progress.truncated && k < cap)
            k += snprintf(out + k, (size_t)(cap - k), "  \xC2\xB7  first %d shown", FS_SEARCH_MAX);
        if (searching && t->progress.indexed && k < cap)
            k += snprintf(out + k, (size_t)(cap - k), t->progress.index_incomplete ? "  \xC2\xB7  from the index, still indexing"
                                                                                  : "  \xC2\xB7  from the index");
        /* in split view, the focused pane says so while it has nothing else to report */
        if (app.split && t == active_tab() && !searching && !t->sel.count && k < cap)
            k += snprintf(out + k, (size_t)(cap - k),
                          "  \xC2\xB7  Commands act on the focused pane (F6 switches)");
        if (tab_search_pending(t) && k < cap) {
            snprintf(out + k, (size_t)(cap - k), "  \xC2\xB7  searching\xE2\x80\xA6");
        } else {
            bool loading = t->snap.status == FS_LOADING || (t->snap.status == FS_READY && !t->snap.sorted);
            bool reading = searching && t->snap.status == FS_LOADING && t->progress.documents_read < t->progress.documents;
            if (reading && k < cap)
                snprintf(out + k, (size_t)(cap - k), t->progress.documents == 1 ? "  \xC2\xB7  %d of %d document read\xE2\x80\xA6"
                                                  : "  \xC2\xB7  %d of %d documents read\xE2\x80\xA6", t->progress.documents_read,
                         t->progress.documents);
            else if (loading && k < cap) snprintf(out + k, (size_t)(cap - k), "  \xC2\xB7  loading\xE2\x80\xA6");
        }
    } else {
        Drive d[DRIVES_MAX];
        int dn = shell_drives(d, 26);
        if (t->kind == LOC_HOME) {
            PlatDate st;
            plat_date_now(&st);
            char d8[128] = "";
            plat_format_date(d8, sizeof d8, &st, PLAT_DATE_LONG);
            snprintf(out, (size_t)cap, "%s%s%d place%s  \xC2\xB7  %d drive%s", d8, d8[0] ? "  \xC2\xB7  " : "",
                     app.place_count, app.place_count == 1 ? "" : "s", dn, dn == 1 ? "" : "s");
        } else {
            snprintf(out, (size_t)cap, dn == 1 ? "1 drive" : "%d drives", dn);
        }
    }
}

/* ---- Normal: the status line ------------------------------------------------------------------------- */

static void status_line(Tab *t) {
    char text[256];
    ui_summary(t, text, sizeof text);
    bare_row(.id = BARE_ID("status"), .width = BARE_GROW, .height = 26, .pad = { 0, 14, 0, 16 }, .gap = 14,
             .align = BARE_CENTER, .color = L.panel) {
        bare_text(text, .font = app.font, .size = 12, .color = L.muted, .nowrap = true, .ellipsis = true);
        bare_box(.width = BARE_GROW);
        if (app.win.x >= 760) ui_persona_chip();   /* "Programmer 71%" (ui_persona.c) */
        if (L.part[TP_STATUS] == 1 && t->kind == LOC_DIR && t->path && !t->remote && app.win.x >= 1200) {
            Drive drives[DRIVES_MAX];
            int n = shell_drives(drives, countof(drives));
            int i = shell_drive_of(drives, n, t->path);
            if (i >= 0 && drives[i].ready) {
                char size[32], label[200], tag[128];
                fmt_size(size, sizeof size, drives[i].free);
                snprintf(label, sizeof label, "%s %s free", shell_drive_tag(&drives[i], tag, sizeof tag), size);
                bare_text(label, .font = app.font, .size = 12, .color = L.faint, .nowrap = true);
            }
        }
        if (L.part[TP_STATUS] == 1 && t->kind == LOC_DIR && t->path && !t->remote && !t->arc && git_available() && app.win.x >= 1200) {
            char rel[8], label[64];      /* the state against the server */
            const GitStatus *st = git_folder(t->path, rel, sizeof rel);
            if (st && st->has_ab) {
                if (!st->ahead && !st->behind) snprintf(label, sizeof label, "Git: up to date");
                else if (!st->behind) snprintf(label, sizeof label, "Git: %d to push", st->ahead);
                else if (!st->ahead) snprintf(label, sizeof label, "Git: %d to pull", st->behind);
                else snprintf(label, sizeof label, "Git: %d to push, %d to pull", st->ahead, st->behind);
                bare_text(label, .font = app.font, .size = 12, .color = L.faint, .nowrap = true);
            }
        }
        if (tab_lists(t)) {
            for (int m = 0; m < 2; m++) {
                bool on = (int)t->mode == m;
                bare_stack(.id = BARE_IDI("mode", m), .width = 26, .height = 22, .radius = 3, .align = BARE_CENTER,
                           .color = on ? L.hover : BARE_CLEAR, .hover = { .color = L.hover }, .animate = L.fast) {
                    if (bare_this().clicked) views_set_mode(t, (ViewMode)m);
                    ui_icon(m ? IC_TILES : IC_LIST, 12, on ? L.text : L.muted);
                }
            }
        }
    }
}

/* ---- Liquid: the dock ----------------------------------------------------------------------------------
 *
 * Liquid's commands float in a glass dock at the foot of the folder, over the list (which scrolls clear of
 * it). With a selection it grows a chip that counts it and clears it. */

static BareState dock_button_help(BareId id, uint32_t glyph, bool enabled, bool on, const char *name, const char *help);
static BareState dock_button(BareId id, uint32_t glyph, bool enabled, bool on, const char *name) {
    return dock_button_help(id, glyph, enabled, on, name, NULL);
}

static BareState dock_button_help(BareId id, uint32_t glyph, bool enabled, bool on, const char *name, const char *help) {
    BareState st = { 0 };
    /* under the mouse a command shows its colour: Delete red, the rest the accent */
    BareColor tint = glyph == IC_DELETE ? L.danger : L.accent;
    bare_stack(.id = id, .width = 38, .height = 38, .radius = 19, .align = BARE_CENTER, .focusable = enabled,
               .a11y = { .role = BARE_ROLE_BUTTON, .label = name, .disabled = !enabled, .help = help },
               .color = on ? BARE_RGBA(L.accent.r, L.accent.g, L.accent.b, L.dark ? 90 : 70) : BARE_CLEAR,
               .hover = { .color = enabled ? (on ? BARE_RGBA(L.accent.r, L.accent.g, L.accent.b, 120)
                                                 : BARE_RGBA(tint.r, tint.g, tint.b, L.dark ? 34 : 40)) : BARE_CLEAR,
                          .scale = enabled ? 1.08f : 0 },
               .press = { .scale = enabled ? 0.88f : 0 }, .focus = { .border_color = L.accent }, .border = 1,
               .border_color = BARE_CLEAR, .cursor = enabled ? BARE_CURSOR_DEFAULT : BARE_CURSOR_NOT_ALLOWED,
               .animate = L.ui) {
        st = bare_this();
        ui_icon(glyph, 15, !enabled ? L.faint : st.hovered || on ? tint : L.text);
    }
    if (!enabled) st.clicked = false;
    if (st.clicked && st.focused) bare_focus(0);   /* as in ui_icon_button_help (look.c) */
    if (enabled && st.focused && bare_key_pressed(BARE_KEY_ENTER)) st.clicked = true;
    return st;
}

static void dock_sep(void) {
    if (L.glassy) bare_box(.width = 10);   /* space makes the groups */
    else bare_box(.width = 1, .height = 24, .color = L.hairline);
}

void ui_more_menu(BareRect at) { open_menu(MENU_MORE, at); }

/* The dock fills with the liquid of the glass as a copy or a move goes on, and drains after it. */
static BareGlass dock_glass(void) {
    static UiVessel v;
    BareGlass g = L.glass_dock;
    float done = 0;
    bool busy = ui_xfer_fraction(&done);
    if (L.glassy) ui_vessel(&v, &g, busy ? 0.08f + 0.92f * done : 0, L.accent, 0.12f, false);
    return g;
}

static void dock(Tab *t, BareRect panel) {
    if (L.part[TP_DOCK] == 2) return;   /* the theme hides it: the menus and the shortcuts have the same commands */
    bool dir = tab_lists(t);        /* also the results of a search on Home and This PC */
    int selected = dir && L.part[TP_DOCK] == 0 ? t->sel.count : 0;
    bare_row(.position = BARE_ABSOLUTE, .y = panel.h > 0 ? panel.h - (L.glassy ? 60 : 66) : 0, .width = BARE_GROW, .justify = BARE_CENTER,
             .passthrough = true, .opacity = panel.h > 0 ? 1.0f : BARE_ZERO) {
        bare_row(.id = BARE_ID("dock"), .height = 50, .pad = { 0, 6, 0, 6 }, .gap = 2, .align = BARE_CENTER, .radius = 25,
                 .glass = dock_glass(), .color = L.glassy ? BARE_CLEAR : L.dark ? BARE_RGBA(40, 42, 58, 60) : BARE_RGBA(255, 255, 255, 90),
                 .border = 1, .border_color = L.edge, .shadow = { 0, 14, 34, -6, BARE_RGBA(0, 0, 0, L.dark ? 140 : L.glassy ? 50 : 70) },
                 .animate = L.ui, .animate_layout = L.ui) {
            /* the selection chip, when there is one */
            bare_row(.id = BARE_ID("dock_sel"), .width = selected ? BARE_FIT : BARE_ZERO, .height = 38, .clip = true,
                     .opacity = selected ? 1.0f : BARE_ZERO, .animate = L.ui, .animate_layout = L.ui) {
                /* the selection count: the figure in the display face, on the quiet accent tint */
                bare_row(.height = 38, .pad = { 0, 6, 0, 8 }, .gap = 8, .align = BARE_CENTER, .radius = 19,
                         .color = L.accent_soft, .border = 1, .border_color = BARE_RGBA(L.accent.r, L.accent.g, L.accent.b, 110)) {
                    char n[32];
                    snprintf(n, sizeof n, "%d", selected);
                    bare_stack(.height = 24, .pad = { 0, 8, 0, 8 }, .radius = 12, .align = BARE_CENTER, .color = L.rail) {
                        bare_text(n, .font = app.display, .size = 13, .color = L.dark ? BARE_RGB(10, 12, 18) : BARE_WHITE,
                                  .nowrap = true);
                    }
                    bare_text("selected", .font = app.font, .size = 12.5f, .color = L.text, .nowrap = true,
                              .shadow = L.text_shadow);
                    bare_stack(.id = BARE_ID("dock_sel_x"), .width = 26, .height = 26, .radius = 13, .align = BARE_CENTER,
                               .hover = { .color = L.hover }, .animate = L.fast) {
                        if (bare_this().clicked) tab_select_none(t);
                        ui_icon(IC_CLOSE, 9, L.muted);
                    }
                }
                bare_box(.width = 6);
            }
            if (t->arc) {   /* an archive: extract and test; changes show, disabled, with the reason */
                const char *change = ui_arc_why_not(t, UI_ARC_CHANGE);
                const char *ren = ui_arc_why_not(t, UI_ARC_RENAME), *del = ui_arc_why_not(t, UI_ARC_DELETE);
                if (dock_button(BARE_ID("cmd_arc_all"), IC_DOWNLOAD, ui_arc_can_extract(t, false), false,
                                "Extract all\xE2\x80\xA6").clicked)
                    ui_arc_extract(t, false);
                BareState xs = dock_button(BARE_ID("cmd_arc_sel"), IC_OPEN, ui_arc_can_extract(t, true), false,
                                           "Extract selected\xE2\x80\xA6");
                if (xs.clicked) ui_arc_extract(t, true);
                ui_arc_tip(BARE_ID("cmd_arc_sel"), xs, ui_arc_why_not(t, UI_ARC_SELECT));
                if (dock_button(BARE_ID("cmd_arc_test"), IC_CHECK, ui_arc_can_test(t), false, "Test integrity").clicked)
                    ui_arc_test(t);
                dock_sep();
                BareState da = dock_button_help(BARE_ID("cmd_arc_add"), IC_ADD, ui_arc_can_change(t), false,
                                                "Add files\xE2\x80\xA6", change);
                if (da.clicked) ui_arc_add_files(t);
                ui_arc_tip(BARE_ID("cmd_arc_add"), da, change);
                if (dock_button(BARE_ID("cmd_paste"), IC_PASTE, ui_xfer_can_paste(t), false, "Paste").clicked) ui_xfer_paste(t);
                BareState dr = dock_button_help(BARE_ID("cmd_arc_ren"), IC_RENAME, ui_arc_can_rename(t), false, "Rename", ren);
                if (dr.clicked) ui_arc_rename(t);
                ui_arc_tip(BARE_ID("cmd_arc_ren"), dr, ren);
                BareState dd = dock_button_help(BARE_ID("cmd_arc_del"), IC_DELETE, ui_arc_can_delete(t), false, "Delete", del);
                if (dd.clicked) ui_arc_delete(t);
                ui_arc_tip(BARE_ID("cmd_arc_del"), dd, del);
            } else if (L.part[TP_DOCK] == 1) {
                if (dock_button(BARE_ID("cmd_new"), IC_ADD, ui_ops_can_new(t), false, "New folder").clicked) ui_cmd(UC_NEW_FOLDER, t);
                if (panel.w > 470) {
                    if (dock_button(BARE_ID("cmd_cut"), IC_CUT, ui_xfer_can_copy(t), false, "Cut").clicked) ui_cmd(UC_CUT, t);
                    if (dock_button(BARE_ID("cmd_copy"), IC_COPY, ui_xfer_can_copy(t), false, "Copy").clicked) ui_cmd(UC_COPY, t);
                    if (dock_button(BARE_ID("cmd_paste"), IC_PASTE, ui_xfer_can_paste(t), false, "Paste").clicked) ui_cmd(UC_PASTE, t);
                    if (dock_button(BARE_ID("cmd_delete"), IC_DELETE, ui_ops_can_delete(t), false, "Delete").clicked) ui_cmd(UC_DELETE, t);
                }
                if (t->kind == LOC_DIR && !t->remote && panel.w > 365 && dock_button(BARE_ID("nx_term"), IC_CMD, true, ui_term_height() > 0, "Terminal").clicked)
                    ui_cmd(UC_TERM_PANE, t);
                if (dock_button(BARE_ID("nx_settings"), IC_SETTINGS, true, false, "Settings").clicked) ui_cmd(UC_SETTINGS, t);
            } else {
                if (dock_button(BARE_ID("cmd_new"), IC_ADD, ui_ops_can_new(t), false, "New folder").clicked) ui_ops_new_folder(t);
                dock_sep();
                if (dock_button(BARE_ID("cmd_cut"), IC_CUT, ui_xfer_can_copy(t), false, "Cut").clicked) ui_xfer_copy(t, true);
                if (dock_button(BARE_ID("cmd_copy"), IC_COPY, ui_xfer_can_copy(t), false, "Copy").clicked) ui_xfer_copy(t, false);
                if (dock_button(BARE_ID("cmd_paste"), IC_PASTE, ui_xfer_can_paste(t), false, "Paste").clicked) ui_xfer_paste(t);
                if (dock_button(BARE_ID("cmd_rename"), IC_RENAME, ui_ops_can_rename(t), false, "Rename").clicked) ui_ops_rename(t);
                if (ui_cmd_here(UC_SHARE) && dock_button(BARE_ID("cmd_share"), IC_SHARE, ui_ops_can_share(t), false, "Share").clicked) ui_ops_share(t);
                if (dock_button(BARE_ID("cmd_delete"), IC_DELETE, ui_ops_can_delete(t), false, "Delete").clicked)
                    ui_ops_delete(t, bare_key_down(BARE_KEY_SHIFT));
                if (dock_button(BARE_ID("cmd_qzip"), IC_ZIP, ui_arc_can_compress(t), false, "Quick ZIP").clicked)
                    ui_arc_quick(t, false);
            }
            dock_sep();
            BareState so = dock_button(BARE_ID("cmd_sort"), IC_SORT, dir, app.menu == MENU_SORT, "Sort");
            if (so.clicked) open_menu(MENU_SORT, so.rect);
            BareState v = dock_button(BARE_ID("cmd_view"), (t->mode == VIEW_TILES || t->mode == VIEW_TREE) ? IC_TILES : IC_LIST, true,
                                      app.menu == MENU_VIEW, "View");
            if (v.clicked) open_menu(MENU_VIEW, v.rect);
            dock_sep();
            if (dock_button(BARE_ID("cmd_preview"), IC_PREVIEW, true, app.preview, "Preview pane").clicked) ui_cmd(UC_SHOW_PREVIEW, active_tab());
            BareState m = dock_button(BARE_ID("cmd_more"), IC_MORE, true, app.menu == MENU_MORE, "More");
            if (m.clicked) open_menu(MENU_MORE, m.rect);
        }
    }
}

/* ---- the main panel --------------------------------------------------------------------------------- */


/* One pane's content: the folder, or Home and This PC (the second pane shows Home as cards too, since Home's own
 * page exists once). */
static void pane_content(Tab *t, int pane) {
    if (t->arc && tab_lists(t)) ui_arc_bar(t);
    if (tab_lists(t)) ui_folder(t);
    else if (t->kind == LOC_HOME && L.liquid && pane == 0) ui_home(t);
    else ui_places(t);
}

/* Split view: the pane's name over it, marked when it has focus; the second one can be closed. */
static void pane_title(Tab *t, int pane) {
    bool focus = app.pane == pane;
    bare_row(.id = BARE_IDI("pane_title", (uint32_t)pane), .width = BARE_GROW, .height = 30, .pad = { 0, 6, 0, 12 },
             .gap = 8, .align = BARE_CENTER) {
        ui_icon(t->kind == LOC_DIR ? IC_FOLDER : t->kind == LOC_HOME ? IC_HOME : IC_PC, 13, focus ? L.accent : L.faint);
        bare_text(t->title, .font = app.font, .size = L.font - 0.5f, .nowrap = true, .ellipsis = true,
                  .weight = focus ? BARE_SEMIBOLD : BARE_REGULAR, .color = focus ? L.text : L.muted,
                  .shadow = L.text_shadow);
        bare_box(.width = BARE_GROW);
        if (pane == 1 && ui_icon_button(BARE_ID("pane_close"), IC_CLOSE, true, "Close the second pane (Ctrl+W)").clicked)
            app_split(false);       /* it closes before the next frame, so this frame can still draw it */
    }
    bare_box(.width = BARE_GROW, .height = focus ? 2.0f : 1.0f, .color = focus ? L.accent : L.hairline);
}

static void panes(void) {
    Tab *left = app.tabs[app.active], *right = app.pane2;
    /* A press anywhere in a pane focuses it, the rows and buttons inside included, so the column's own pressed
     * state isn't enough: a button going down while the mouse is over the pane counts too. */
    bool went = ui_mouse_went_down();
    float share = ui_edge_w(UI_EDGE_SPLIT);   /* the user drags the edge between the panes (ui_edges.c) */
    bare_row(.width = BARE_GROW, .height = BARE_GROW, .gap = L.liquid ? 8.0f : 0) {
        ui_edge_panel(UI_EDGE_SPLIT, bare_this().rect, L.liquid ? 8.0f : 1.0f);
        for (int p = 0; p < 2; p++) {
            Tab *t = p ? right : left;
            ui_pane = (uint32_t)p;
            bare_column(.id = BARE_IDI("pane", (uint32_t)p), .width = BARE_GROW, .grow = p ? 1 - share : share,
                        .height = BARE_GROW, .clip = true,
                        .radius = L.liquid ? L.r_card : 0) {
                BareState st = bare_this();
                if ((st.pressed || (went && st.hovered)) && app.pane != p) ui_focus_pane(p);
                pane_title(t, p);
                pane_content(t, p);
            }
            if (p == 0 && !L.liquid) bare_box(.width = 1, .height = BARE_GROW, .color = L.hairline);
        }
        ui_pane = 0;
    }
}

/* The row above the list: the Git timeline in a repository, else the storage graph (the drop-down of the row chooses). */
static void history_strip(Tab *t) {
    if (!ui_timeline_strip(t)) ui_storage_strip(t);
}

/* The folder with its header, or the Tree. */
static void folder_panel(Tab *t) {
    if (!t) return;
    bool in_tree = ui_tools_map_shown();
    bool split = app.split && app.pane2 && !in_tree;
    if (!L.liquid) {
        ui_list_top = 0;   /* Liquid could set it before a change of the appearance */
        bare_column(.id = BARE_ID("main"), .width = BARE_GROW, .height = BARE_GROW, .color = L.panel,
                    .a11y = in_tree ? (BareA11y){ .role = BARE_ROLE_PANE, .label = "Disk map" } : (BareA11y){ 0 }) {
            history_strip(t);
            if (in_tree) ui_tools_map_body();
            else if (split) panes();
            else if (tab_lists(t)) { if (t->arc) ui_arc_bar(t); ui_folder(t); }
            else ui_places(t);
            ui_term_pane();   /* the terminal, when it is open (ui_term.c) */
            if (!in_tree) status_line(t);
        }
        return;
    }
    /* The rows of a folder scroll under the header, which is drawn after them (L.glass_strip). A split view, an archive and
     * the disk map have bars of their own between the header and the rows, so there the header is above them. */
    bool over = L.glassy && !in_tree && !split && tab_lists(t) && !t->arc;
    static float top_h;
    if (top_h <= 0) top_h = L.compact ? 60.0f : 130.0f;
    float top = over ? top_h : 0;
    ui_list_top = top;
    bare_column(.id = BARE_ID("main"), .width = BARE_GROW, .height = BARE_GROW, .radius = L.radius, .clip = true,
                .glass = L.glass_panel, .color = L.panel, .border = L.glassy ? 0.0f : 1.0f, .border_color = L.panel_edge,
                .shadow = L.panel_shadow, .animate = L.panel_anim,
                .a11y = in_tree ? (BareA11y){ .role = BARE_ROLE_PANE, .label = "Disk map" } : (BareA11y){ 0 }) {
        BareRect panel = bare_this().rect;
        if (!over) {
            ui_header();
            history_strip(t);
        }
        if (in_tree) ui_tools_map_body();
        else if (split) panes();
        else pane_content(t, 0);
        ui_term_pane();   /* the terminal, when it is open (ui_term.c) */
        if (over) {
            bare_column(.id = BARE_ID("header_strip"), .position = BARE_ABSOLUTE, .x = 0, .y = 0, .width = BARE_GROW,
                        .pad = { 0, 0, L.glass_strip.fade * 0.5f, 0 }, .glass = t->scroll_y > 0.5f ? L.glass_strip : (BareGlass){ 0 }, .animate = L.fast, .animate_layout = BARE_INSTANT) {
                float h = bare_this().rect.h;
                if (h > 0 && fabsf(h - top_h) > 0.5f) { top_h = h; bare_wake_in(0); }
                ui_header();
                history_strip(t);
                ui_folder_bars(t);
            }
        }
        panel.h -= ui_term_height();   /* the dock stays above the terminal */
        if (L.part[TP_STATUS] == 1 && !in_tree) {
            status_line(t);
            panel.h -= 26;
        }
        dock(t, panel);
    }
}

/* The view that has the place of the folder and its header, or NULL. The Tree keeps the header. */
static void (*full_view(void))(void) {
    if (ui_coder_shown()) return ui_coder_workspace;         /* the Editor tab */
    if (ui_vedit_shown()) return ui_vedit_workspace;         /* the Video editor tab */
    if (ui_download_shown()) return ui_download_workspace;   /* the Downloads tab */
    if (ui_tools_shown() && !ui_tools_map_shown()) return ui_tools_view;   /* a tool of the tab (Clean, compare, duplicates) */
    return NULL;
}

void ui_main(void) {
    Tab *t = active_tab();
    if (!t) return;
    frame_no++;
    void (*view)(void) = full_view();
    if (!view) { folder_panel(t); return; }
    if (!L.liquid) { view(); return; }   /* Normal has the address field in its tool bar */
    bare_column(.id = BARE_ID("full_view"), .width = BARE_GROW, .height = BARE_GROW, .gap = L.compact ? 2.0f : 6.0f) {
        ui_address_strip();   /* only while the address is edited; Enter can close the view or show another one */
        view = full_view();
        if (view) view();
        else folder_panel(active_tab());
    }
}

/* ---- preview ------------------------------------------------------------------------------------------- */

static void meta(const char *k, const char *v) {
    if (!v || !v[0]) return;
    bare_column(.width = BARE_GROW, .gap = 1) {
        bare_text(k, .font = app.font, .size = 11, .color = L.faint, .nowrap = true, .shadow = L.text_shadow);
        bare_text(v, .font = app.font, .size = L.font, .color = L.text, .shadow = L.text_shadow);
    }
}

void ui_preview(void) {
    Tab *t = active_tab();
    bool det = app.details && !app.preview;   /* the Details pane takes the place of the preview (ui_details.c) */
    bool in_tree = ui_tools_map_shown();
    bool show = (app.preview || det) && app.win.x >= 900 && !ui_coder_shown();   /* the Editor tab shows no preview */
    if (ui_vedit_shown() || ui_download_shown() || (ui_tools_shown() && !in_tree)) show = false;   /* nor do the workspaces and other tools */
    float w = ui_edge_w(UI_EDGE_PREVIEW);   /* the user drags its left edge (ui_edges.c) */
    const FsEntry *e = NULL;
    wchar_t tree_path[ADDR_MAX] = { 0 };
    FsEntry tree_entry = { 0 };
    bool tree_combined = false;
    double tree_pct = 0;
    const wchar_t *explicit_path = NULL;
    if (in_tree) {
        if (ui_tools_map_preview(tree_path, countof(tree_path), &tree_entry, &tree_combined, &tree_pct)) {
            e = &tree_entry;
            explicit_path = tree_path[0] ? tree_path : NULL;
        }
    } else if (t && tab_lists(t)) {
        int p = t->focus ? tab_find(t, t->focus) : -1;
        if (p >= 0) e = tab_at(t, p);
    }
    /* an entry in an archive: from a copy, once it is extracted */
    const wchar_t *copy = show && !det && !in_tree && e && t && t->arc ? ui_arc_preview_path(t, e) : NULL;
    bool copy_busy = show && !det && !in_tree && e && t && t->arc && !copy && ui_arc_preview_busy(t, e);
    /* a text file (by its content): the editor draws the pane (ui_coder.c) */
    bool coder = !tree_combined && ui_coder_preview_wants_path(t, e, explicit_path, show && !det, copy, copy_busy);
#ifdef CONQUEROR_DOC_PREVIEW
    bool try_doc = show && !coder && !tree_combined && e && !fs_is_dir(e) && (in_tree || (t && !t->remote));
    if (!try_doc && !ui_quick_shows_doc()) doc_preview_clear();
#endif
    bool tree_tag_ok = false;
    TagInfo tree_tag_info = { 0 };
    bool tree_in_repo = false;
    GitState tree_git_state = GIT_CLEAN;
    if (show && !det && in_tree && explicit_path && !tree_combined) {
        static wchar_t cached_tag_path[ADDR_MAX];
        static uint64_t cached_tag_rev;
        static TagInfo cached_tag_info;
        static bool cached_tag_ok;
        uint64_t rev = tags_revision();
        if (wcscmp(cached_tag_path, explicit_path) != 0 || cached_tag_rev != rev) {
            wcsncpy(cached_tag_path, explicit_path, countof(cached_tag_path) - 1);
            cached_tag_path[countof(cached_tag_path) - 1] = 0;
            cached_tag_rev = rev;
            TagKey tk;
            cached_tag_ok = tags_identify(explicit_path, &tk) && tags_find(&tk, &cached_tag_info);
            if (!cached_tag_ok) memset(&cached_tag_info, 0, sizeof cached_tag_info);
        }
        tree_tag_ok = cached_tag_ok;
        tree_tag_info = cached_tag_info;
        if (git_available()) {
            wchar_t gdir[ADDR_MAX];
            char grel[1024];
            bool is_dir = e && fs_is_dir(e);
            if (is_dir) {
                const GitStatus *gst = git_folder(explicit_path, grel, (int)sizeof grel);
                if (gst) {
                    tree_in_repo = true;
                    tree_git_state = git_state(gst, grel, true);
                }
            } else if (path_parent(explicit_path, gdir, countof(gdir))) {
                const GitStatus *gst = git_folder(gdir, grel, (int)sizeof grel);
                if (gst) {
                    char leaf[NAME_MAX_U8], frel[1536];
                    u8_from_w(leaf, sizeof leaf, path_leaf(explicit_path), -1);
                    if (grel[0]) snprintf(frel, sizeof frel, "%s/%s", grel, leaf);
                    else snprintf(frel, sizeof frel, "%s", leaf);
                    tree_in_repo = true;
                    tree_git_state = git_state(gst, frel, false);
                }
            }
        }
    }
    if (!L.liquid && show) bare_box(.width = 1, .height = BARE_GROW, .color = L.hairline);
    static BareRect inspect_at;      /* the Inspect pane has edges that rise to the right: a picture draws them */
    bool shaped = L.liquid && L.part[TP_PREVIEW] == 1 && L.part[TP_BACKDROP] != 0 && show && !det;
    BareImage shape = shaped ? ui_inspect_shape(inspect_at.w, inspect_at.h) : 0;
    bare_column(.id = BARE_ID("preview"), .width = show ? w : BARE_ZERO, .height = BARE_GROW, .clip = true,
                .a11y = { .role = show ? BARE_ROLE_PANE : BARE_ROLE_NONE, .label = det ? "Details" : "Preview" },
                .radius = L.radius, .glass = L.liquid && show ? L.glass_panel : (BareGlass){ 0 }, .image = shape,
                .color = shape ? BARE_CLEAR : L.glassy ? (show ? L.card : BARE_CLEAR) : L.liquid ? (show ? L.side : BARE_CLEAR) : L.panel,
                .border = L.liquid && show && !shape && !L.glassy ? 1.0f : 0, .border_color = L.panel_edge,
                .shadow = L.liquid && show && !shape ? L.panel_shadow : (BareShadow){ 0 },
                .animate = L.panel_anim, .animate_layout = ui_edge_anim(UI_EDGE_PREVIEW, L.panel_anim)) {
        inspect_at = bare_this().rect;
        if (show) ui_edge_panel(UI_EDGE_PREVIEW, bare_this().rect, L.liquid ? L.gap : 0);
        if (L.part[TP_PREVIEW] == 1 && show && !det) {
            bare_row(.width = BARE_GROW, .height = shape ? 52.0f : 40.0f, .pad = { shape ? 18.0f : 4.0f, 16, 4, 18 }, .gap = 8, .align = BARE_CENTER,
                     .color = shape ? BARE_CLEAR : L.card) {
                ui_icon(IC_PREVIEW, 14, L.accent);
                bare_text("INSPECT", .font = app.font, .size = 12, .letter_spacing = 1.6f, .color = L.text);
                if (t && t->kind == LOC_DIR && !app.editing) ui_git_branch(t, true);
            }
        }
        if (det) {
            if (show) ui_details_draw_path(t, tree_combined ? NULL : e, in_tree ? tree_path : NULL, w);
        } else if (coder) ui_coder_preview_draw();
        else bare_column(.width = w, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .padding = 18, .gap = 14) {
            if (!e && L.part[TP_PREVIEW] == 1 && show && (in_tree || (t && t->kind == LOC_DIR))) {
                char summary[256];
                const wchar_t *mdir = in_tree ? ui_tools_map_dir() : NULL;
                char title_buf[NAME_MAX_U8];
                if (in_tree && mdir) {
                    u8_from_w(title_buf, sizeof title_buf, path_leaf(mdir), -1);
                    snprintf(summary, sizeof summary, "Tree view");
                } else {
                    snprintf(title_buf, sizeof title_buf, "%s", t->title);
                    ui_summary(t, summary, sizeof summary);
                }
                bare_column(.width = BARE_GROW, .gap = 10, .padding = 14, .radius = 12,
                            .color = L.panel, .border = 1, .border_color = L.hairline) {
                    ui_icon(in_tree ? IC_TILES : IC_FOLDER, 28, L.accent);
                    bare_text(title_buf, .font = app.display, .size = 18, .color = L.text, .max_lines = 2, .ellipsis = true);
                    bare_text(summary, .font = app.font, .size = 13, .color = L.muted);
                }
                bare_text("Select a file or folder to inspect it.", .font = app.font, .size = L.font, .color = L.muted);
                meta("Quick look", "Space");
                meta("Command palette", "Ctrl+K");
                meta("Toggle Inspect", "Alt+P");
            } else if (!e) {
                bare_column(.width = BARE_GROW, .height = 300, .align = BARE_CENTER, .justify = BARE_CENTER, .gap = 10) {
                    ui_icon(IC_PREVIEW, 30, L.faint);
                    bare_text("Select a file or folder to preview it", .font = app.font, .size = L.font, .color = L.muted,
                              .align = BARE_CENTER, .shadow = L.text_shadow);
                }
            } else if (tree_combined) {
                char size[48], pct[48];
                fmt_size(size, sizeof size, e->size);
                snprintf(pct, sizeof pct, "%.2f%% of current view", tree_pct);
                bare_stack(.width = BARE_GROW, .height = 120, .align = BARE_CENTER, .justify = BARE_CENTER) {
                    ui_icon(IC_TILES, 44, L.faint);
                }
                bare_text(e->name, .font = app.font, .size = 16, .weight = BARE_SEMIBOLD, .color = L.text,
                          .shadow = L.text_shadow);
                meta("Type", "Combined items");
                meta("Size", size);
                meta("Share", pct);
            } else {
                char p[ADDR_MAX * 3], where[ADDR_MAX * 3];
                wchar_t wp[ADDR_MAX], wparent[ADDR_MAX];
                if (explicit_path) {
                    wcsncpy(wp, explicit_path, countof(wp) - 1);
                    wp[countof(wp) - 1] = 0;
                } else {
                    tab_entry_path(t, e, wp, countof(wp));
                }
                u8_from_w(p, sizeof p, wp, -1);
                if (path_parent(wp, wparent, countof(wparent))) u8_from_w(where, sizeof where, wparent, -1);
                else if (t) snprintf(where, sizeof where, "%s", t->path_u8);
                else where[0] = 0;
                float k = bare_pixel_scale();
                const char *x = e->name + e->ext;
                bool pic = !fs_is_dir(e) && ui_pic_class_shows(x) && (in_tree || (t && !t->remote));
                PicClass pc = pics_class(x);
                char copy8[ADDR_MAX * 3];
                if (!in_tree && t && t->arc) {   /* no picture until the copy is there */
                    if (copy) u8_from_w(copy8, sizeof copy8, copy, -1);
                    pic = pic && copy;
                }
                bool cloud = (e->attrs & (FS_ATTR_OFFLINE | FS_ATTR_RECALL | PLAT_ATTR_RECALL_ON_OPEN)) != 0;
                /* the picture fills the pane's width (4:3); it decodes in steps of 64 pixels, so a drag of the
                 * pane's edge does not decode it again for each pixel */
                float pw = w - 36, ph = pw * 0.75f;
                int dw = ((int)(pw * k) + 63) / 64 * 64;
                bool whole = pc == PIC_MADE;   /* a cover, a drawing or a model shows whole, a photo fills the area */
                BareImage img = 0;
                if (pic && !in_tree && t->arc) ui_copy_picture(copy, dw, whole ? 0 : dw * 3 / 4, &img);
                else if (pic) ui_file_picture(wp, e->size, e->mtime, e->attrs, dw, whole ? 0 : dw * 3 / 4, &img);
#ifdef CONQUEROR_DOC_PREVIEW
                const DocPreview *doc = try_doc && !cloud ? ui_doc_preview(!in_tree && t && t->arc ? copy : wp, e->size, e->mtime) : NULL;
                BareImage page = doc ? doc->image : 0;
                if (try_doc && (in_tree || (t && (!t->arc || copy))) && (!_stricmp(x, "ppt") || !_stricmp(x, "pps"))) {
                    page = bare_picture(!in_tree && t && t->arc ? copy8 : p, .width = dw, .poster = true, .still = true, .cached_only = cloud);
                }
                BareVec2 dims = page ? bare_image_size(page) : (BareVec2){0};
                if (img && whole) {
                    bare_row(.width = BARE_GROW, .justify = BARE_CENTER) { ui_pic_whole(img, pw, app.win.y * 0.55f, x, 4); }
                } else if (dims.x > 0 && dims.y > 0) {
                    float scale = fminf(pw / dims.x, app.win.y * 0.55f / dims.y);
                    bare_row(.width = BARE_GROW, .justify = BARE_CENTER) {
                        bare_box(.width = dims.x * scale, .height = dims.y * scale, .image = page,
                                 .shadow = { 0, 4, 12, 0, BARE_RGBA(0, 0, 0, 60) });
                    }
                    if (doc && doc->image) ui_doc_pages(doc, 0);
                } else if (doc && doc->text[0]) {
                    bare_column(.width = BARE_GROW, .padding = 14, .radius = 6, .color = L.panel,
                                .border = 1, .border_color = L.hairline) {
                        bare_text(doc->text, .font = app.font, .size = 14, .color = L.text, .max_lines = 12, .ellipsis = true);
                    }
                } else
#else
                if (img && whole) {
                    bare_row(.width = BARE_GROW, .justify = BARE_CENTER) { ui_pic_whole(img, pw, app.win.y * 0.55f, x, 4); }
                } else
#endif
                bare_stack(.width = BARE_GROW, .height = ph, .align = BARE_CENTER) {
                    if (img) bare_box(.width = pw, .height = ph, .radius = L.liquid ? 14.0f : 4.0f, .image = img,
                                      .image_fit = BARE_FIT_COVER, .shadow = { 0, 8, 22, 0, BARE_RGBA(0, 0, 0, L.sheet ? 0 : 80) });
                    else {
                        BareImage big = fs_is_dir(e) ? (in_tree ? icons_for_folder(wp, 128) : icons_for_entry(t, e, 128)) : 0;
                        if (!big) big = shell_big_icon(e);
                        if (big) bare_box(.width = 128, .height = 128, .image = big);
                        else if (L.lines) ui_icon(ui_line_icon(e), 48, L.muted);
                    }
                }
                bare_text(e->name, .font = app.font, .size = 16, .weight = BARE_SEMIBOLD, .color = L.text,
                          .shadow = L.text_shadow);
                char when[64] = "", size[64] = "";
                if (e->mtime) fmt_time(when, sizeof when, e->mtime);
                if (in_tree) {
                    char raw[48];
                    fmt_size(raw, sizeof raw, e->size);
                    snprintf(size, sizeof size, "%s (%.2f%%)", raw, tree_pct);
                } else if (!fs_is_dir(e)) fmt_size(size, sizeof size, e->size);
                meta("Type", shell_type_name(e));
                meta("Size", size);
#ifdef CONQUEROR_DOC_PREVIEW
                for (int i = 0; doc && i < doc->facts.n; i++) meta(doc->facts.row[i].label, doc->facts.row[i].value);
#endif
                if (fs_is_dir(e)) {
                    SizeInfo si;
                    char holds[96];
                    if (sizes_get_path(wp, &si) && si.has_total) {
                        fmt_size(size, sizeof size, si.bytes);
                        if (!in_tree) meta("Size", size);
                        sizes_holds_text(&si, holds, sizeof holds);
                        meta("Contains", holds);
                    }
                }
                const wchar_t *local = !in_tree && t && t->arc ? copy : in_tree || (t && !t->remote) ? wp : NULL;
                const Facts *facts = local ? facts_get(local, e->size, e->mtime, e->attrs) : NULL;
                for (int i = 0; facts && i < facts->n; i++) meta(facts->row[i].label, facts->row[i].value);
                char made[64] = "";
                if (facts && local == wp) fmt_time(made, sizeof made, facts->created);
                meta("Modified", when);
                meta("Created", made);
                meta("Location", where);
                char seed[NAME_MAX_U8 + 80];
                if (cloud && ui_seeds_line(wp, seed, sizeof seed)) meta("Content", seed);
                if (in_tree && tree_in_repo) {
                    const char *gw = git_state_word(tree_git_state);
                    meta("Git", gw[0] ? gw : "Clean");
                }
                if (in_tree && tree_tag_ok) {
                    if (tree_tag_info.label) meta("Label", tags_label_title(tree_tag_info.label));
                    if (tree_tag_info.tags[0]) meta("Tags", tree_tag_info.tags);
                }
                if (in_tree && explicit_path) {
                    const wchar_t *one[1] = { wp };
                    bare_column(.width = BARE_GROW, .gap = 6) {
                        bare_row(.width = BARE_GROW, .gap = 6) {
                            if (ui_button(BARE_ID("pv_open"), IC_OPEN, "Open", true, !L.part[TP_PREVIEW] == 1).clicked)
                                ui_cmd_on(UC_OPEN, active_tab(), one, 1);
                            if (!fs_is_dir(e) && ui_button(BARE_ID("pv_quick"), IC_EYE, "Quick look", true, false).clicked)
                                ui_cmd_on(UC_QUICK, active_tab(), one, 1);
                        }
                        if (ui_button(BARE_ID("pv_reveal"), IC_FOLDER, "Show in folder", true, false).clicked)
                            ui_cmd(UC_MAP_REVEAL, active_tab());
                    }
                }
            }
        }
        bool nx_tree = in_tree && explicit_path && !tree_combined && e;
        bool nx_list = !in_tree && e && t && !t->remote && !t->arc && tab_selected(t, e->id) && t->sel.count == 1;
        if (L.part[TP_PREVIEW] == 1 && show && !det && (nx_tree || nx_list)) {
            bare_column(.width = BARE_GROW, .pad = { 12, 14, shape ? 24.0f : 12.0f, 16 }, .gap = 6, .color = shape ? BARE_CLEAR : L.card) {
                TagInfo tags = { 0 };
                bool has_tags = nx_tree ? tree_tag_ok : ui_tags_of(t, e, &tags);
                if (nx_tree) tags = tree_tag_info;
                if (has_tags && tags.tags[0])
                    ui_tag_chips(tags.tags);
                if (!fs_is_dir(e)) {      /* the commits of the file, below any kind of preview */
                    wchar_t file[ADDR_MAX];
                    if (nx_tree) { wcsncpy(file, tree_path, ADDR_MAX - 1); file[ADDR_MAX - 1] = 0; }
                    else tab_entry_path(t, e, file, ADDR_MAX);
                    ui_file_activity(file, w - 36);
                }
                const wchar_t *one[1] = { tree_path };
                if (ui_button(BARE_ID("nx_code"), IC_CMD, "Open in VS Code", true, false).clicked) {
                    if (nx_tree) ui_cmd_on(UC_CODE, t, one, 1);
                    else ui_cmd(UC_CODE, t);
                }
                bool show_hist = nx_tree ? (tree_in_repo || ui_git_column_shown(t)) : ui_git_column_shown(t);
                if (show_hist && ui_button(BARE_ID("nx_history"), IC_HISTORY, "Commit history and diffs", true, false).clicked) {
                    const char *action[] = { "open" };
                    ui_cmd_run(UC_TIMELINE, t, action, 1, NULL, 0);
                }
                bool can_share = nx_tree ? (shell_can_share() && !fs_is_dir(e)) : ui_ops_can_share(t);
                if (can_share && ui_button(BARE_ID("nx_share"), IC_SHARE, "Share", true, false).clicked) {
                    if (nx_tree) ui_cmd_on(UC_SHARE, t, one, 1);
                    else ui_cmd(UC_SHARE, t);
                }
            }
        }
    }
}

/* ---- menus ------------------------------------------------------------------------------------------- */

static bool menu_item(BareId id, const char *label, bool checked, bool enabled) {
    bool clicked = false;
    /* Nothing inside a menu item takes the mouse but the row itself, and a closed (fading) menu's rows
     * not even that: whatever is under them gets the click. */
    bool live = app.menu != MENU_NONE;
    bool ring = live && ui_nav_ring(NAV_MENU, id);
    bare_row(.id = id, .width = BARE_GROW, .height = 32, .pad = { 0, 14, 0, 10 }, .gap = 10, .align = BARE_CENTER,
             .a11y = { .role = live ? BARE_ROLE_MENU_ITEM : BARE_ROLE_NONE, .label = label, .checked = checked,
                       .disabled = !enabled, .focused = ring },
             .radius = L.liquid ? 10.0f : 4.0f, .color = ring ? L.hover : BARE_CLEAR,
             .hover = { .color = enabled ? L.hover : BARE_CLEAR },
             .press = { .scale = enabled && L.liquid ? 0.98f : 0 }, .passthrough = !live, .animate = L.fast) {
        NavState ns = live && enabled ? ui_nav_item(NAV_MENU, id, bare_this().rect) : (NavState){ 0 };
        clicked = (bare_this().clicked || ns.activate) && enabled;
        bare_box(.width = 16, .height = 16, .passthrough = true);
        if (checked) {
            bare_stack(.position = BARE_ABSOLUTE, .x = 10, .y = 8, .width = 16, .height = 16, .align = BARE_CENTER,
                       .passthrough = true) {
                ui_icon(IC_CHECK, 12, L.accent);
            }
        }
        bare_text(label, .font = app.font, .size = L.font, .color = enabled ? L.text : L.faint, .nowrap = true,
                  .shadow = L.text_shadow);
    }
    return clicked;
}

static void menu_label(const char *label) {
    bare_row(.width = BARE_GROW, .pad = { 8, 12, 2, 12 }, .passthrough = true) {
        bare_text(label, .font = app.font, .size = 11, .weight = BARE_SEMIBOLD, .color = L.faint, .nowrap = true,
                  .shadow = L.text_shadow);
    }
}

static void menu_sep(void) { bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline, .passthrough = true); }

/* One menu, always declared: open, it springs out of its button; closed, it fades back into it. */
static void menu(Menu which, float width) {
    Tab *t = active_tab();
    bool open = app.menu == which;
    /* Every opening is a new element placed at its button, shown from the following frame: so it
     * springs out of the button that opened it rather than flying in from wherever it last was.
     * Closing keeps the element, so it fades back into its button. */
    bool shown = open && frame_no != menu_opened_frame;
    /* A closed menu stays only while it fades: an invisible one would still be under the mouse. */
    if (menu_was_open[which] && !open) menu_closed_at[which] = bare_time();
    menu_was_open[which] = open;
    if (!open && (menu_closed_at[which] == 0 || bare_time() - menu_closed_at[which] > FADE_GONE)) return;
    if (!open) bare_wake_in((float)FADE_GONE);   /* one more frame once it has faded, to take it away */
    BareRect at = app.menu_at;
    /* At least `width`, wider when a label needs it: labels don't wrap, so a fixed width would let a long one
     * run out of the menu. Placed by the width it had last frame (the first, hidden frame measures it). */
    float min_width = width;
    if (menu_rect[which].w > width) width = menu_rect[which].w;
    float x = at.x + at.w - width;
    if (which == MENU_SORT || which == MENU_VIEW) x = at.x;
    if (x < 8) x = 8;
    if (x + width > app.win.x - 8) x = app.win.x - 8 - width;
    /* below its button, or above it when the button is low (Liquid's dock) */
    bool up = at.y > app.win.y * 0.5f;
    float y = up ? at.y - menu_rect[which].h - 10 : at.y + at.h + 6;
    if (up && x == at.x + at.w - width && which != MENU_MORE) x = at.x;
    bare_column(.id = BARE_IDI("menu", (uint32_t)which * 4096u + (menu_seq[which] & 4095u)), .position = BARE_ABSOLUTE, .x = x, .y = y,
                .a11y = { .role = open ? BARE_ROLE_MENU : BARE_ROLE_NONE,
                          .label = which == MENU_SORT ? "Sort" : which == MENU_VIEW ? "View" : "More" },
                .min_width = min_width, .max_width = app.win.x - 16, .padding = 6, .gap = 1,
                .max_height = fmaxf(120, up ? at.y - 18 : app.win.y - y - 8), .scroll = BARE_SCROLL_Y,   /* a low window */
                .radius = L.liquid ? 18.0f : 8.0f,
                .glass = L.liquid && shown ? L.glass_menu : (BareGlass){ 0 },
                .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar, .border = 1, .border_color = L.edge,
                .shadow = L.float_shadow, .opacity = shown ? 1.0f : BARE_ZERO, .scale = shown ? 1.0f : 0.92f,
                /* it grows out of its button: the pivot is the button's centre, on the menu's near edge */
                .pivot = { ui_pivot(at.x + at.w * 0.5f, x, width), up ? 1.0f : BARE_ZERO },
                .offset = { 0, shown ? 0.0f : up ? 10.0f : -10.0f }, .passthrough = !open, .animate = L.ui) {
        menu_rect[which] = bare_this().rect;
        if (which == MENU_SORT && t) {
            menu_label("Sort by");
            for (int c = 0; c < 7; c++) {
                static const char *names[7] = { "Name", "Date modified", "Type", "Size", "Rating", "Dimensions", "Date taken" };
                static const FsSort sorts[7] = { FS_SORT_NAME, FS_SORT_DATE, FS_SORT_TYPE, FS_SORT_SIZE,
                                                 FS_SORT_RATING, FS_SORT_DIMS, FS_SORT_TAKEN };
                if (c >= 4 && !tab_lists(t)) break;
                if (menu_item(BARE_IDI("sort_by", c), names[c], !t->last_watched && tab_sort(t) == sorts[c], open)) {
                    const char *order[1] = { tab_desc(t) ? "descending" : "ascending" };   /* keeps the order */
                    ui_cmd_run(UC_SORT_NAME + c, t, order, 1, NULL, 0);
                }
            }
            if (tab_lists(t) && menu_item(BARE_ID("sort_watched"), "Last watched", t->last_watched, open))
                ui_cmd(UC_SORT_WATCHED, t);
            menu_sep();
            if (menu_item(BARE_ID("sort_asc"), "Ascending", !t->last_watched && !tab_desc(t), open && !t->last_watched))
                ui_cmd(UC_SORT_ASC, t);
            if (menu_item(BARE_ID("sort_desc"), "Descending", t->last_watched || tab_desc(t), open && !t->last_watched))
                ui_cmd(UC_SORT_DESC, t);
            if (t->kind == LOC_DIR) {   /* Group by, as in Explorer's Sort menu */
                menu_sep();
                menu_label("Group by");
                static const char *groups[7] = { "(None)", "Name", "Type", "Date modified", "Size", "Rating", "Date taken" };
                for (int g = 0; g < 7; g++)
                    if (menu_item(BARE_IDI("group_by", g), groups[g], t->group == (GroupBy)g, open)) ui_cmd(UC_GROUP_NONE + g, t);
            }
        } else if (which == MENU_VIEW && t) {
            menu_label("Layout");
            if (menu_item(BARE_ID("view_details"), "Details", t->mode == VIEW_DETAILS, open)) ui_cmd(UC_VIEW_DETAILS, t);
            if (menu_item(BARE_ID("view_list"), "List", t->mode == VIEW_LIST, open)) ui_cmd(UC_VIEW_LIST, t);
            if (menu_item(BARE_ID("view_content"), "Content", t->mode == VIEW_CONTENT, open)) ui_cmd(UC_VIEW_CONTENT, t);
            if (menu_item(BARE_ID("view_tree"), "Tree", t->mode == VIEW_TREE, open)) ui_cmd(UC_VIEW_TREE, t);
            static const char *sizes[3] = { "Medium icons", "Large icons", "Extra large icons" };
            for (int k = 0; k < 3; k++)
                if (menu_item(BARE_IDI("view_icons", k), sizes[k], t->mode == VIEW_TILES && app.icon_size == k, open))
                    ui_cmd(UC_ICONS_MEDIUM + k, t);
            menu_sep();
            menu_label("Show");
            if (menu_item(BARE_ID("view_length"), "Video Length column", app.show_length, open)) ui_cmd(UC_SHOW_LENGTH, t);
            if (menu_item(BARE_ID("view_timeline"), "Git timeline", ui_timeline_on(), open)) ui_cmd(UC_TIMELINE, t);
            if (ui_timeline_in_repo(t) && menu_item(BARE_ID("view_timeline_open"), "Open the Git timeline", false, open)) {
                const char *arg[1] = { "open" };
                ui_cmd_run(UC_TIMELINE, t, arg, 1, NULL, 0);
                app.menu = MENU_NONE;
            }
            if (menu_item(BARE_ID("view_storage"), "Storage graph", ui_storage_on(), open)) ui_cmd(UC_STORAGE, t);
            if (menu_item(BARE_ID("view_side"), "Sidebar", app.sidebar, open)) ui_cmd(UC_SHOW_SIDEBAR, t);
            if (menu_item(BARE_ID("view_prev"), "Preview pane", app.preview, open)) ui_cmd(UC_SHOW_PREVIEW, t);
            if (menu_item(BARE_ID("view_details_pane"), "Details pane", app.details && !app.preview, open)) ui_cmd(UC_SHOW_DETAILS, t);
            if (menu_item(BARE_ID("view_split"), "Split view", app.split, open)) { ui_cmd(UC_SPLIT, t); app.menu = MENU_NONE; }
            if (tab_lists(t) && menu_item(BARE_ID("view_unfinished"), "Continue watching", t->continue_watching, open)) {
                ui_cmd(UC_SHOW_UNFINISHED, t);
                app.menu = MENU_NONE;
            }
            if (menu_item(BARE_ID("view_hidden"), "Hidden items", app.show_hidden, open)) ui_cmd(UC_SHOW_HIDDEN, t);
            if (menu_item(BARE_ID("view_ext"), "File name extensions", app.show_ext, open)) ui_cmd(UC_SHOW_EXT, t);
            if (menu_item(BARE_ID("view_boxes"), "Item check boxes", app.check_boxes, open)) ui_cmd(UC_CHECK_BOXES, t);
            if (t->kind == LOC_DIR) {
                /* the order, layout and column widths, kept for this folder, it and below, or everywhere; the
                 * tick shows where the view on screen comes from */
                menu_sep();
                char from[160];
                menu_label(views_source(t, from, sizeof from)[0] ? from : "Save view for");
                if (menu_item(BARE_ID("sv_folder"), "This folder", t->view_from == VIEW_FROM_FOLDER, open)) {
                    ui_cmd(UC_VIEWS_FOLDER, t); app.menu = MENU_NONE;
                }
                if (menu_item(BARE_ID("sv_subtree"), "This folder and subfolders", t->view_from == VIEW_FROM_SUBTREE, open)) {
                    ui_cmd(UC_VIEWS_SUBFOLDERS, t); app.menu = MENU_NONE;
                }
                if (menu_item(BARE_ID("sv_all"), "All folders", t->view_from == VIEW_FROM_ALL, open)) {
                    ui_cmd(UC_VIEWS_ALL, t); app.menu = MENU_NONE;
                }
                if (menu_item(BARE_ID("sv_inherit"), "Use inherited view", false, open && views_has_own(t))) {
                    ui_cmd(UC_VIEWS_INHERIT, t); app.menu = MENU_NONE;
                }
            }

        } else if (which == MENU_MORE && t) {
            if (menu_item(BARE_ID("more_settings"), "Settings\xE2\x80\xA6", false, open)) ui_cmd(UC_SETTINGS, t);
            if (menu_item(BARE_ID("clear_hist"), "Clear history\xE2\x80\xA6", false, open)) ui_cmd(UC_HISTORY_CLEAR, t);
            menu_sep();

            if (menu_item(BARE_ID("more_copy"), "Copy path", false, open && t->kind == LOC_DIR)) { ui_cmd(UC_COPY_PATH, t); app.menu = MENU_NONE; }
            if (ui_cmd_here(UC_PROMPT) && menu_item(BARE_ID("more_cmd"), "Open Command Prompt here", false, open && t->kind == LOC_DIR)) {
                ui_cmd(UC_PROMPT, t);
                app.menu = MENU_NONE;
            }
            if (menu_item(BARE_ID("more_all"), "Select all", false, open && tab_lists(t))) { ui_cmd(UC_SELECT_ALL, t); app.menu = MENU_NONE; }
            if (menu_item(BARE_ID("more_none"), "Select none", false, open && tab_lists(t))) { ui_cmd(UC_SELECT_NONE, t); app.menu = MENU_NONE; }
            menu_sep();
            /* folder sizes (ui_sizes.c) */
            const char *size_action = ui_sizes_action(t);
            if (menu_item(BARE_ID("more_size_calc"), size_action ? size_action : "Calculate now", false, open && size_action)) {
                ui_cmd(UC_SIZE_CALC, t);
                app.menu = MENU_NONE;
            }
            if (menu_item(BARE_ID("more_size_auto"), "Calculate folder sizes automatically", sizes_auto(), open))
                ui_cmd(UC_SIZE_AUTO, t);
        }
    }
}

/* ---- toast and review ---------------------------------------------------------------------------------- */

static void toast(void) {
    bool button = app.toast_undo || app.toast_review || app.toast_cmd;
    double life = app.toast_cmd ? 12.0 : button ? 6.0 : 2.4;   /* a question stays longer */
    bool shown = app.toast[0] && bare_time() - app.toast_at < life;
    if (!shown && bare_time() - app.toast_at > life + FADE_GONE) return;   /* faded: gone, so it takes no clicks */
    bare_row(.position = BARE_ABSOLUTE, .y = L.liquid ? 64.0f : 96.0f, .width = BARE_GROW, .justify = BARE_CENTER,
             .passthrough = true) {
        bare_row(.id = BARE_ID("toast"), .max_width = 640, .pad = { 10, 18, 10, 16 }, .gap = 10, .align = BARE_CENTER,
                 .radius = L.liquid ? 20.0f : 8.0f, .glass = L.liquid && shown ? L.glass_menu : (BareGlass){ 0 },
                 .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar, .border = 1, .border_color = L.edge,
                 .shadow = L.float_shadow, .opacity = shown ? 1.0f : BARE_ZERO,
                 .offset = { 0, shown ? 0.0f : -12.0f }, .scale = shown ? 1.0f : 0.92f,
                 .passthrough = !(shown && button), .animate = L.ui) {
            ui_icon(IC_INFO, 14, L.accent);
            bare_text(app.toast, .font = app.font, .size = L.font, .color = L.text, .shadow = L.text_shadow);
            if (app.toast_undo &&
                ui_button(BARE_ID("toast_undo"), 0, "Undo", shown, false).clicked) {
                app.toast_undo = false;
                app.toast_at = 0;
                ui_undo();
            }
            if (app.toast_review && ui_button(BARE_ID("toast_review"), 0, "Review", shown, false).clicked) {
                app.toast_review = false;
                app.toast_at = 0;
                ui_rules_review_first();
            }
            if (app.toast_cmd && ui_button(BARE_ID("toast_cmd"), 0, app.toast_cmd_label, shown, false).clicked) {
                int id = app.toast_cmd;
                app.toast_cmd = 0;
                app.toast_at = 0;
                ui_cmd(id, active_tab());
            }
        }
    }
}

static void review_sheet(void) {
    if (!app.review_open) return;
    Tab *t = active_tab();
    bare_stack(.id = BARE_ID("review_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
               .a11y = { .role = BARE_ROLE_DIALOG, .label = "Review commands" },
               .align = BARE_CENTER, .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110)) {
        bare_column(.id = BARE_ID("review"), .width = 560, .padding = 22, .gap = 12, .radius = L.liquid ? 26.0f : 8.0f,
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar,
                    .border = 1, .border_color = L.edge, .shadow = L.float_shadow, .animate = L.ui) {
            app.suggest_hovered = true;   /* keeps the address bar in edit mode behind the sheet */
            bare_row(.gap = 10, .align = BARE_CENTER) {
                ui_icon(IC_CMD, 18, L.accent);
                bare_text(app.review_text[0] == ':' ? "Run these commands?" : "Run this pasted command?", .font = app.font, .size = 17, .weight = BARE_SEMIBOLD,
                          .color = L.text, .shadow = L.text_shadow);
            }
            char where[ADDR_MAX * 3 + 96];
            if (app.review_text[0] == ':')
                snprintf(where, sizeof where, "They run one after another, in %s. Each one that changes files asks first.",
                         t && t->kind == LOC_DIR ? t->path_u8 : "no folder");
            else
                snprintf(where, sizeof where, "It came from the clipboard with more than one line. It runs in %s.",
                         t && t->kind == LOC_DIR ? t->path_u8 : "no folder");
            bare_text(where, .font = app.font, .size = L.font, .color = L.muted, .shadow = L.text_shadow);
            const BareBox box = { .padding = 10, .radius = 10, .color = { 0, 0, 0, 70 }, .border = 1, .border_color = L.field_border };
            bare_input(app.review_text, sizeof app.review_text, .id = BARE_ID("review_text"), .style = &box,
                       .multiline = true, .lines = 6, .read_only = true, .font = BARE_MONO, .size = 12,
                       .width = BARE_GROW);
            bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
                if (ui_button(BARE_ID("review_cancel"), 0, "Cancel", true, false).clicked ||
                    bare_key_pressed(BARE_KEY_ESCAPE)) {
                    app.review_open = false;
                    app.paste_review = false;
                }
                if (ui_button(BARE_ID("review_run"), IC_CMD, "Run", true, true).clicked) ui_review_run();
            }
        }
    }
}

/* ---- the light behind the glass ------------------------------------------------------------------------- */

static BareColor toward(BareColor a, BareColor b, float k) {
    return BARE_RGB((int)(a.r + (b.r - a.r) * k), (int)(a.g + (b.g - a.g) * k), (int)(a.b + (b.b - a.b) * k));
}

void ui_backdrop(void) {
    if (L.part[TP_BACKDROP] != 0 || app.opaque_glass) {
        if (L.part[TP_BACKDROP] == 2) return;   /* solid: the window colour */
        /* Liquid with Opaque glass: the window colour, with a little of the accent where the light comes from */
        BareColor sky_of[4] = { toward(L.window, L.accent, L.dark ? 0.07f : 0.07f), toward(L.window, L.hue[0], L.dark ? 0.05f : 0.04f),
                                toward(L.window, BARE_BLACK, L.dark ? 0.10f : 0.01f), toward(L.window, L.hue[5], L.dark ? 0.06f : 0.05f) };
        const BareColor *want = L.part[TP_BACKDROP] == 1 ? L.gradient : sky_of;
        static BareImage sky;
        static BareColor of[4];
        if (!sky || memcmp(of, want, sizeof of)) {   /* the four corners, mixed */
            static BareColor pixels[64][64];
            memcpy(of, want, sizeof of);
            for (int y = 0; y < 64; y++) for (int x = 0; x < 64; x++) {
                float w[4] = { (63.0f - x) * (63 - y), x * (63.0f - y), (63.0f - x) * y, (float)x * y }, r = 0, g = 0, b = 0;
                for (int i = 0; i < 4; i++) { r += of[i].r * w[i]; g += of[i].g * w[i]; b += of[i].b * w[i]; }
                pixels[y][x] = BARE_RGB((int)(r / 3969 + 0.5f), (int)(g / 3969 + 0.5f), (int)(b / 3969 + 0.5f));
            }
            if (sky) bare_image_update(sky, pixels);
            else sky = bare_image_from_pixels(64, 64, pixels);
        }
        bare_box(.position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW, .image = sky, .passthrough = true);
        return;
    }
    /* Until the desktop picture arrives (or where there is none): three soft lights in the accent's family. */
    BareColor a = L.accent;
    BareColor b = L.dark ? BARE_RGB(236, 72, 153) : BARE_RGB(255, 150, 200);
    BareColor c = L.dark ? BARE_RGB(45, 212, 191) : BARE_RGB(120, 210, 255);
    const BareColor col[3] = { a, b, c };
    const float at[3][2] = { { 0.18f, 0.25f }, { 0.82f, 0.72f }, { 0.55f, 0.05f } };
    const float size[3] = { 0.55f, 0.48f, 0.36f };
    BareVec2 w = app.win;
    float big = w.x > w.y ? w.x : w.y;
    bare_stack(.position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW, .passthrough = true) {
        for (int i = 0; i < 3; i++) {
            float d = size[i] * big;
            bare_box(.id = BARE_IDI("orb", i), .position = BARE_ABSOLUTE, .x = at[i][0] * w.x - d / 2,
                     .y = at[i][1] * w.y - d / 2, .width = d, .height = d, .radius = d / 2, .color = col[i],
                     .opacity = L.dark ? 0.55f : 0.5f, .shadow = { 0, 0, d * 0.45f, d * 0.1f, col[i] },
                     .passthrough = true);
        }
    }
}

/* ---- overlays ---------------------------------------------------------------------------------------------- */

void ui_overlays(void) {
    ui_timeline_overlay();   /* the marks of the Git timeline, its peek card and its menu: under the popups */
    ui_storage_overlay();    /* the card, the menus and the large view of the storage graph: over the marks of the Git strip */
    ui_address_popup();
    ui_search_menu();
    /* While a menu is open, a click anywhere else only closes it, as with the system's menus: it
     * lands on this catcher instead of selecting or opening what's under it. */
    if (app.menu && frame_no != menu_opened_frame) {
        if (bare_box(.id = BARE_ID("menu_catcher"), .position = BARE_ABSOLUTE, .width = BARE_GROW,
                     .height = BARE_GROW).clicked)
            app.menu = MENU_NONE;
    }
    for (int m = MENU_SORT; m <= MENU_MORE; m++) menu((Menu)m, m == MENU_MORE ? 250.0f : 220.0f);
    ui_quick_sheet();               /* Quick look, under the other sheets */
    review_sheet();
    ui_ops_sheet();
    ui_xfer_overlay();
    ui_arc_sheet();
    ui_remote_sheet();
    ui_history_sheet();
    ui_settings_sheet();
    ui_getplayer_sheet();
    ui_rename_sheet();
    ui_icons_sheet();
    ui_coder_sheet();
    ui_vedit_sheet();
    ui_download_sheet();
    ui_tools_sheet();
    ui_hashes_sheet();
    ui_props_sheet();
    ui_openalways_sheet();
    ui_persona_sheet();
    ui_ctx_overlay();
    if (!ui_props_open()) ui_sizes_overlay();
    ui_palette();
    ui_dnd_overlay();
    toast();
}
