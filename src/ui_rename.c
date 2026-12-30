/* ui_rename.c: renaming several items at once (F2 with more than one selected). A sheet takes a new name with
 * # for numbers, find and replace, and a change of case, and shows every item before and after as it's typed,
 * with the ones that can't be renamed and why. Nothing changes until Rename. Engine: rename.c. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app.h"
#include "ui_seeds.h"
#include "icons.h"
#include "rename.h"

#define FIELD 256

static struct {
    bool open, focus;
    uint32_t tab;
    wchar_t **paths;
    bool *folder;               /* for each path */
    int n;
    char name[FIELD], find[FIELD], repl[FIELD], start[16];
    bool match_case, include_ext;
    RenameCase casing;
    char sig[FIELD * 3 + 64];   /* the inputs the plan was made from */
    wchar_t **out;
    RenameIssue *issue;
    int ok, same, bad;
} R;

static void plan_free(void) {
    for (int i = 0; R.out && i < R.n; i++) free(R.out[i]);
    free(R.out);
    free(R.issue);
    R.out = NULL;
    R.issue = NULL;
}

static void close_sheet(void) {
    plan_free();
    for (int i = 0; R.paths && i < R.n; i++) free(R.paths[i]);
    free(R.paths);
    free(R.folder);
    memset(&R, 0, sizeof R);
}

bool ui_rename_open_now(void) { return R.open; }

void ui_rename_open(Tab *t) {
    if (!t) return;
    wchar_t **list;
    int n = ui_xfer_selection(t, &list);
    if (n < 2) {
        for (int i = 0; i < n; i++) free(list[i]);
        free(list);
        return;
    }
    close_sheet();
    R.open = true;
    R.focus = true;
    R.tab = t->uid;
    R.paths = list;
    R.n = n;
    /* the folder flags, in the order of ui_xfer_selection: a remote path cannot be asked */
    R.folder = calloc((size_t)n, sizeof *R.folder);
    for (int i = 0, k = 0; R.folder && i < tab_count(t) && k < n; i++) {
        const FsEntry *e = tab_at(t, i);
        if (t->sel.count ? !tab_selected(t, e->id) : e->id != t->focus) continue;
        wchar_t p[ADDR_MAX];
        tab_entry_path(t, e, p, ADDR_MAX);
        if (p[0]) R.folder[k++] = fs_is_dir(e);
    }
    snprintf(R.start, sizeof R.start, "1");
    app.menu = MENU_NONE;
}

static void replan(void) {
    char sig[sizeof R.sig];
    snprintf(sig, sizeof sig, "%s\x1f%s\x1f%s\x1f%s\x1f%d%d%d", R.name, R.find, R.repl, R.start, R.match_case,
             R.include_ext, (int)R.casing);
    if (R.out && !strcmp(sig, R.sig)) return;
    snprintf(R.sig, sizeof R.sig, "%s", sig);
    plan_free();
    R.out = calloc((size_t)R.n, sizeof *R.out);
    R.issue = calloc((size_t)R.n, sizeof *R.issue);
    if (!R.out || !R.issue) { plan_free(); return; }
    wchar_t name[FIELD], find[FIELD], repl[FIELD];
    w_from_u8(name, FIELD, R.name, -1);
    w_from_u8(find, FIELD, R.find, -1);
    w_from_u8(repl, FIELD, R.repl, -1);
    RenameRule rule = { .name = name, .start = atoi(R.start), .find = find, .replace = repl,
                        .match_case = R.match_case, .include_ext = R.include_ext, .change_case = R.casing };
    R.ok = rename_plan((const wchar_t *const *)R.paths, R.n, R.folder, &rule, R.out, R.issue);
    R.same = R.bad = 0;
    for (int i = 0; i < R.n; i++) {
        if (R.issue[i] == RENAME_SAME) R.same++;
        else if (R.issue[i] != RENAME_OK) R.bad++;
    }
}

static const char *issue_text(RenameIssue k) {
    switch (k) {
    case RENAME_SAME: return "Stays the same";
    case RENAME_INVALID: return W_OS " doesn't allow this name";
    case RENAME_DUPLICATE: return "Another item would get this name";
    case RENAME_TAKEN: return "An item there already has this name";
    default: return "";
    }
}

static const char *error_text(uint32_t e) {
    switch (e) {
    case PLAT_ERR_SHARING_VIOLATION:
    case PLAT_ERR_LOCK_VIOLATION: return "it's open in another app";
    case PLAT_ERR_ACCESS_DENIED: return "you don't have permission";
    case PLAT_ERR_ALREADY_EXISTS:
    case PLAT_ERR_FILE_EXISTS: return "the name is already taken";
    case PLAT_ERR_FILE_NOT_FOUND:
    case PLAT_ERR_PATH_NOT_FOUND: return "it was moved or deleted";
    case PLAT_ERR_WRITE_PROTECT: return "the drive is read-only";
    default: return W_OS " refused";
    }
}

static void apply(void) {
    const wchar_t **names = calloc((size_t)R.n, sizeof *names);
    uint32_t *errs = calloc((size_t)R.n, sizeof *errs);
    wchar_t **now = calloc((size_t)R.n, sizeof *now);
    if (!names || !errs || !now) { free(names); free(errs); free(now); app_toast("Couldn't start. Nothing was renamed."); return; }
    int asked = 0;
    for (int i = 0; i < R.n; i++)
        if (R.issue[i] == RENAME_OK) { names[i] = R.out[i]; asked++; }
    ui_seeds_let_go((const wchar_t *const *)R.paths, R.n);
    int done = rename_apply((const wchar_t *const *)R.paths, names, R.n, errs, now);

    icons_moved_many((const wchar_t *const *)R.paths, (const wchar_t *const *)now, R.n);   /* a folder keeps the icon it was given */
    ui_xfer_tags_moved((const wchar_t *const *)R.paths, (const wchar_t *const *)now, R.n);

    /* Undo: the ones that changed, with their old names */
    const wchar_t **moved = calloc((size_t)(done ? done : 1), sizeof *moved);
    const wchar_t **olds = calloc((size_t)(done ? done : 1), sizeof *olds);
    int k = 0, first_err = -1;
    for (int i = 0; i < R.n; i++) {
        if (names[i] && !errs[i] && moved && olds && k < done) {
            moved[k] = now[i];
            olds[k] = path_leaf(R.paths[i]);
            ui_seeds_moved(R.paths[i], now[i]);
            k++;
        }
        if (names[i] && errs[i] && first_err < 0) first_err = i;
    }
    uint32_t mark = ui_undo_mark();
    if (k) ui_undo_renames(moved, olds, k);
    if (done == asked) app_toast(done == 1 ? "Renamed 1 item" : "Renamed %d items", done);
    else if (first_err >= 0) {
        char name[NAME_MAX_U8];
        u8_from_w(name, sizeof name, path_leaf(R.paths[first_err]), -1);
        app_toast("Renamed %d of %d. \"%s\" wasn't renamed because %s.", done, asked, name, error_text(errs[first_err]));
    }
    if (ui_undo_mark() != mark) {   /* remote items have no record */
        app.toast_undo = true;
        bare_wake_in(6.2f);
    }
    Tab *rt = app_tab_by_uid(R.tab);
    if (rt) tab_reload(rt, true);
    for (int i = 0; i < R.n; i++) free(now[i]);
    free(now);
    free(names);
    free(errs);
    free(moved);
    free(olds);
}

static BareBox field_box(void) {
    return (BareBox){ .padding = 8, .radius = L.liquid ? 10.0f : 4.0f, .color = L.field, .border = 1,
                      .border_color = L.field_border };
}

static void label(const char *text) {
    bare_text(text, .font = app.font, .size = L.font - 1, .color = L.muted, .nowrap = true, .shadow = L.text_shadow);
}

/* true when Enter was pressed in it (the field keeps Enter from bare_key_pressed) */
static bool field(const char *id_label, BareId id, char *buf, int cap, const char *placeholder, float width) {
    bool enter = false;
    bare_column(.width = width > 0 ? width : BARE_GROW, .gap = 4) {
        label(id_label);
        BareBox box = field_box();
        enter = bare_input(buf, cap, .id = id, .style = &box, .width = BARE_GROW, .caret = L.accent,
                           .placeholder = placeholder, .label = id_label).submitted;
    }
    return enter;
}

static bool chip(BareId id, const char *text, bool on) {
    return ui_button(id, on ? IC_CHECK : 0, text, true, on).clicked;
}

static void preview(void) {
    float rh = 26;
    float h = R.n * rh + 12;
    if (h > 260) h = 260;
    bare_column(.id = BARE_ID("ren_preview"), .width = BARE_GROW, .height = h, .scroll = BARE_SCROLL_Y, .padding = 6,
                .a11y = { .role = BARE_ROLE_LIST, .label = "New names" },
                .radius = L.liquid ? 12.0f : 4.0f, .color = L.field, .border = 1, .border_color = L.hairline) {
        bare_visible(i, R.n, rh) {
            char before[NAME_MAX_U8], after[NAME_MAX_U8];
            u8_from_w(before, sizeof before, path_leaf(R.paths[i]), -1);
            if (R.out && R.out[i]) u8_from_w(after, sizeof after, R.out[i], -1);
            else after[0] = 0;
            RenameIssue k = R.issue ? R.issue[i] : RENAME_SAME;
            bool bad = k != RENAME_OK && k != RENAME_SAME;
            char spoken[NAME_MAX_U8 * 2 + 64];
            snprintf(spoken, sizeof spoken, "%s, %s%s%s", before, k == RENAME_SAME ? "stays the same" : after,
                     k != RENAME_OK && k != RENAME_SAME ? ", " : "", k != RENAME_OK && k != RENAME_SAME ? issue_text(k) : "");
            bare_row(.id = BARE_IDI("ren_row", (uint32_t)i), .width = BARE_GROW, .height = rh, .gap = 8,
                     .align = BARE_CENTER, .pad = { 0, 6, 0, 6 },
                     .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = spoken, .index = i + 1, .count = R.n }) {
                bare_row(.width = BARE_PERCENT(42), .clip = true) {
                    bare_text(before, .font = app.font, .size = 12.5f, .color = L.muted, .nowrap = true, .ellipsis = true);
                }
                ui_icon(IC_CHEVRON_R, 10, L.faint);
                bare_row(.width = BARE_GROW, .clip = true, .gap = 8, .align = BARE_CENTER) {
                    bare_text(after, .font = app.font, .size = 12.5f, .nowrap = true, .ellipsis = true,
                              .color = bad ? L.danger : k == RENAME_SAME ? L.faint : L.text,
                              .weight = k == RENAME_OK ? BARE_SEMIBOLD : BARE_REGULAR);
                    if (k != RENAME_OK)
                        bare_text(issue_text(k), .font = app.font, .size = 11.5f, .nowrap = true,
                                  .color = bad ? L.danger : L.faint);
                }
            }
        }
    }
}

void ui_rename_sheet(void) {
    if (!R.open) return;
    bool tab_there = app_tab_by_uid(R.tab) != NULL;
    if (!tab_there || bare_key_pressed(BARE_KEY_ESCAPE)) { close_sheet(); return; }
    if (R.focus) {
        R.focus = false;
        bare_focus(BARE_ID("ren_name"));
    }
    replan();
    char title[64], summary[160];
    snprintf(title, sizeof title, "Rename %d items", R.n);
    if (!R.ok) snprintf(summary, sizeof summary, R.bad ? "Nothing can be renamed. Check the names marked below."
                                                       : "Enter a new name, or text to find and replace, to preview.");
    else if (!R.same && !R.bad) snprintf(summary, sizeof summary, "All %d will be renamed.", R.ok);
    else snprintf(summary, sizeof summary, "%d will be renamed.%s%s", R.ok, R.same ? " Some stay the same." : "",
                  R.bad ? " The marked ones can't be." : "");

    bare_stack(.id = BARE_ID("ren_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
               .a11y = { .role = BARE_ROLE_DIALOG, .label = "Rename items" },
               .align = BARE_CENTER, .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110)) {
        bare_column(.id = BARE_ID("ren_sheet"), .width = 600, .padding = 22, .gap = 12, .radius = L.liquid ? 26.0f : 8.0f,
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_CLEAR : L.bar,
                    .border = 1, .border_color = L.edge, .shadow = L.float_shadow, .animate = L.ui) {
            bare_row(.gap = 10, .align = BARE_CENTER) {
                ui_icon(IC_RENAME, 18, L.accent);
                bare_text(title, .font = app.font, .size = 17, .weight = BARE_SEMIBOLD, .color = L.text,
                          .shadow = L.text_shadow);
            }
            bare_text("Check the old and new names before you rename.", .font = app.font, .size = L.font, .color = L.muted,
                      .shadow = L.text_shadow);
            bool enter = false;
            bare_row(.width = BARE_GROW, .gap = 10) {
                enter |= field("New name (# for a number)", BARE_ID("ren_name"), R.name, sizeof R.name, "Keep each name", 0);
                enter |= field("Start at", BARE_ID("ren_start"), R.start, sizeof R.start, "1", 80);
            }
            bare_row(.width = BARE_GROW, .gap = 10) {
                enter |= field("Find", BARE_ID("ren_find"), R.find, sizeof R.find, "", 0);
                enter |= field("Replace with", BARE_ID("ren_repl"), R.repl, sizeof R.repl, "", 0);
            }
            bare_row(.width = BARE_GROW, .gap = 6, .align = BARE_CENTER) {
                if (chip(BARE_ID("ren_mc"), "Match case", R.match_case)) R.match_case = !R.match_case;
                if (chip(BARE_ID("ren_ext"), "Include extension", R.include_ext)) R.include_ext = !R.include_ext;
                bare_box(.width = BARE_GROW);
                static const char *cases[] = { "Keep case", "lower", "UPPER", "Title" };
                for (int c = 0; c < 4; c++)
                    if (chip(BARE_IDI("ren_case", (uint32_t)c), cases[c], (int)R.casing == c)) R.casing = (RenameCase)c;
            }
            preview();
            bare_text(summary, .font = app.font, .size = L.font, .color = R.bad ? L.text : L.muted, .shadow = L.text_shadow);
            bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
                bool cancel = ui_button(BARE_ID("ren_cancel"), 0, "Cancel", true, false).clicked;
                bool go = ui_button(BARE_ID("ren_ok"), 0, "Rename", R.ok > 0, true).clicked ||
                          ((enter || bare_key_pressed(BARE_KEY_ENTER)) && R.ok > 0);
                if (cancel) close_sheet();
                else if (go) { apply(); close_sheet(); }
            }
        }
    }
}
