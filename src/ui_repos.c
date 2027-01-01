/* ui_repos.c: the block "Repositories" on Home (see ui_repos.h). */
#include "ui_repos.h"
#include "db.h"
#include "gitlog.h"
#include "icons.h"
#include "repos.h"
#include "ui_commands.h"
#include "ui_git.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ROWS 6                  /* before Show all */
#define ROW_H 52

static struct {
    struct { uint32_t uid, nav; } seen[PANES_MAX];   /* the page of each pane in the last frame: a new one is an open of Home */
    uint32_t all_uid, all_nav;  /* this page shows all rows, also when the setting is off */
    int focus;                  /* more than 0: :repos waits for the first row to be drawn, then gives it the keys */
    double asked_at;            /* :repos asked for the list and no row came yet */
} H;

bool ui_repos_on(void) { return db_get_bool("home.repos", true); }
void ui_repos_set_on(bool on) { db_set_bool("home.repos", on); }

static void change_words(const RepoRow *r, char *out, int cap) {
    if (r->changes <= 0) out[0] = 0;
    else snprintf(out, (size_t)cap, r->changes == 1 ? "1 change" : "%d changes", r->changes);
}

static void repo_row(Tab *t, const RepoRow *r, int i, int count, float w) {
    BareId id = BARE_IDI("repo", (uint32_t)i + 100u * ui_pane);
    bool ring = ui_nav_page_ring(id);
    char path[PLAT_PATH_MAX * 3], changes[32], age[48], spoken[PLAT_PATH_MAX * 3 + 400];
    u8_for_view(path, sizeof path, r->root);
    change_words(r, changes, sizeof changes);
    gl_age(age, sizeof age, db_now() / 1000, r->at / 1000);
    snprintf(spoken, sizeof spoken, "%s%s%s%s%s, %s", r->branch, r->branch[0] ? ", " : "", changes, changes[0] ? ", " : "", age, path);
    bare_row(.id = id, .width = w, .height = ROW_H, .pad = { 0, 12, 0, 10 }, .gap = 12, .align = BARE_CENTER,
             .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = r->name, .value = spoken, .index = i + 1, .count = count, .focused = ring },
             .radius = L.r_control, .border = ring ? 2.0f : 0, .border_color = L.accent,
             .hover = { .color = L.hover }, .press = { .scale = L.liquid ? 0.99f : 0 }, .animate = L.fast) {
        BareState s = bare_this();
        NavState ns = ui_nav_page(id, s.rect);
        if (s.middle_clicked) app_new_tab(LOC_DIR, r->root, false);
        else if ((s.clicked || ns.activate) && bare_key_down(BARE_KEY_CTRL)) app_new_tab(LOC_DIR, r->root, true);
        else if (s.clicked || ns.activate) tab_go(t, LOC_DIR, r->root, NULL);
        else if (s.right_clicked || ns.menu) ui_ctx_repo(r->root);
        BareImage img = icons_for_folder(r->root, 32);
        if (img) bare_box(.width = 32, .height = 32, .image = img);
        else ui_icon(IC_FOLDER, 22, L.muted);
        bare_column(.width = BARE_GROW, .gap = 3) {
            bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
                bare_text(r->name, .font = app.font, .size = 13.5f, .weight = BARE_SEMIBOLD, .color = L.text, .nowrap = true,
                          .ellipsis = true, .shadow = L.text_shadow);
                if (r->branch[0])
                    bare_row(.height = 18, .max_width = w * 0.36f, .pad = { 0, 7, 0, 7 }, .align = BARE_CENTER, .radius = 9,
                             .color = L.accent_soft, .clip = true)
                        bare_text(r->branch, .font = app.font, .size = 11, .color = L.text, .nowrap = true, .ellipsis = true);
                bare_box(.width = BARE_GROW);
                bare_text(age, .font = app.display, .size = 11.5f, .color = L.faint, .nowrap = true, .shadow = L.text_shadow);
            }
            bare_row(.width = BARE_GROW, .gap = 6, .align = BARE_CENTER) {
                bare_row(.width = BARE_GROW, .clip = true)
                    bare_text(path, .font = app.font, .size = 11, .color = L.faint, .nowrap = true, .ellipsis = true,
                              .shadow = L.text_shadow);
                if (changes[0]) {
                    bare_box(.width = 7, .height = 7, .radius = 3.5f, .color = ui_git_color(r->state));
                    bare_text(changes, .font = app.font, .size = 11, .color = L.muted, .nowrap = true, .shadow = L.text_shadow);
                }
            }
        }
    }
}

void ui_repos_home(Tab *t, float w) {
    if (t->kind != LOC_HOME) return;
    bool all = H.all_uid == t->uid && H.all_nav == t->nav;
    if (!all && !ui_repos_on()) return;
    ui_git_tick();   /* finds git.exe when no folder was open yet */
    uint32_t pane = ui_pane;
    bool opened = H.seen[pane].uid != t->uid || H.seen[pane].nav != t->nav;
    H.seen[pane].uid = t->uid;
    H.seen[pane].nav = t->nav;
    const wchar_t *pins[MAX_PINS];
    int np = 0;
    for (int i = 0; i < app.pin_count && np < MAX_PINS; i++) pins[np++] = app.pins[i].path;
    repos_look(opened, all ? REPOS_SHOWN : ROWS, git_available(), pins, np);
    int n;
    const RepoRow *r = repos_rows(&n);
    if (H.asked_at > 0) {   /* :repos */
        if (n) H.asked_at = 0;
        else if (bare_time() - H.asked_at < 0.4 || !repos_settled()) bare_wake_in(0.1f);
        else {
            H.asked_at = 0;
            H.focus = 0;
            app_toast("No repositories yet. Open a folder that is in a Git repository.");
        }
    }
    if (!n) return;
    int rows = all || n <= ROWS ? n : ROWS;
    bool wide = w >= 820;
    float gap = wide ? 10.0f : 0, pad = L.liquid ? 6.0f : 0;
    float rw = wide ? (w - 2 * pad - gap) / 2 : w - 2 * pad;
    bare_column(.id = BARE_IDI("repos", ui_pane), .width = BARE_GROW, .gap = L.liquid ? 10.0f : 8.0f,
                .a11y = { .role = BARE_ROLE_LIST, .label = "Repositories" }) {
        bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
            bare_column(.width = BARE_GROW) ui_section(NULL, "Repositories");
            if (n > ROWS && !all) {
                char label[32];
                snprintf(label, sizeof label, "Show all (%d)", n);
                BareId id = BARE_IDI("repos_all", ui_pane);
                bool ring = ui_nav_page_ring(id);
                bare_row(.id = id, .height = 24, .pad = { 0, 10, 0, 10 }, .align = BARE_CENTER, .radius = L.r_chip,
                         .a11y = { .role = BARE_ROLE_BUTTON, .label = "Show all repositories", .focused = ring },
                         .border = ring ? 2.0f : 0, .border_color = L.accent, .hover = { .color = L.hover }, .animate = L.fast) {
                    if (bare_this().clicked || ui_nav_page(id, bare_this().rect).activate) {
                        H.all_uid = t->uid;
                        H.all_nav = t->nav;
                        bare_wake();
                    }
                    bare_text(label, .font = app.font, .size = 12, .color = L.muted, .nowrap = true, .shadow = L.text_shadow);
                }
            }
        }
        /* across, then down: the newest two are in the first line */
        bare_column(.width = BARE_GROW, .padding = pad, .gap = 2, .radius = L.liquid ? L.r_card : 0,
                    .color = L.liquid ? L.card : BARE_CLEAR, .border = L.liquid ? 1.0f : 0, .border_color = L.card_border) {
            int cols = wide ? 2 : 1;
            for (int i = 0; i < rows; i += cols)
                bare_row(.id = BARE_IDI("repo_line", (uint32_t)i + 100u * ui_pane), .gap = gap)
                    for (int c = 0; c < cols && i + c < rows; c++) repo_row(t, &r[i + c], i + c, rows, rw);
        }
    }
    if (H.focus) {
        /* A new row has no size in its first frame, and the keys know it one frame after it has one. */
        if (H.focus == 3) ui_nav_enter(NAV_PAGE + (int)ui_pane, BARE_IDI("repo", 100u * ui_pane));
        H.focus = H.focus < 3 ? H.focus + 1 : 0;
        bare_wake();
    }
}

bool ui_repos_show(Tab *t, const char *name) {
    if (name && name[0]) {
        const RepoRow *r = repos_find(name);
        if (!r) { app_toast("No repository in the list has the name \"%s\".", name); return false; }
        tab_go(t, LOC_DIR, r->root, NULL);
        return true;
    }
    if (t->kind != LOC_HOME) tab_go(t, LOC_HOME, NULL, NULL);
    H.all_uid = t->uid;
    H.all_nav = t->nav;
    H.focus = 1;
    H.asked_at = bare_time();
    app.nav_side = false;
    bare_wake();
    return true;
}

static void undo_remove(void *ctx) {
    repos_restore(ctx);
    free(ctx);
    bare_wake();
}

bool ui_repos_remove(const wchar_t *folder) {
    wchar_t root[REPOS_PATH];
    if (!repos_remove(folder, root, countof(root))) { app_toast("This folder isn't in the list of repositories."); return false; }
    char name[256];
    u8_for_view(name, sizeof name, path_leaf(root));
    app_toast("Removed %s from the list. Its files stay.", name);
    wchar_t *keep = w_dup(root);
    if (keep) {
        ui_undo_custom("the change of the list", undo_remove, free, keep);
        ui_undo_toast();
    }
    return true;
}
