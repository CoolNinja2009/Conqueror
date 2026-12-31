/* ui_about.c: see ui_about.h. The words are in docs/notes/about-wording.md. */
#include "ui_about.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "db.h"
#include "mediatools.h"
#include "posters.h"
#include "fs.h"
#include "plat/plat.h"
#include "plat/plat_launch.h"
#include "plat/plat_session.h"
#include "portable.h"
#include "ui_settings.h"
#include "update.h"
#include "util.h"

#ifndef CONQUEROR_UPDATE_REPO
#define CONQUEROR_UPDATE_REPO ""
#endif
#define DAY (20 * 3600)             /* "once a day", also for a PC that starts a little earlier each morning */
#define MEDIA_FIRST 2.0             /* the same for the video tools, which a user can need soon */
#define FIRST 20.0                  /* seconds after the start: the start itself needs the PC */

static struct {
    bool own;                       /* setup put this copy here, so setup can replace it */
    bool asked;                     /* the user asked in this run */
    bool install, relaunch;         /* "Restart and update" */
    double next;                    /* bare_time() of the next look at the clock */
    wchar_t folder[PLAT_PATH_MAX];  /* the setup programs */
} A;

static int64_t now_unix(void) { return (int64_t)(plat_time_now() / 10000000u) - 11644473600ll; }
static bool automatic(void) { return A.own && db_get_bool("update.auto", true); }

/* Setup can't replace a program that runs: another window of Conqueror, or the player. */
static bool other_runs(void) {
    wchar_t exe[PLAT_PATH_MAX], dir[PLAT_PATH_MAX], player[PLAT_PATH_MAX];
    if (plat_exe_path(exe, countof(exe)) <= 0) return false;
    if (plat_proc_other_runs(exe)) return true;
    return path_parent(exe, dir, countof(dir)) && path_join(player, countof(player), dir, L"ConquerorPlayer.exe") &&
           plat_proc_runs(player);
}

void ui_update_init(void) {
    wchar_t dir[PLAT_PATH_MAX];
    db_state_dir(dir, countof(dir));
    if (!path_join(A.folder, countof(A.folder), dir, L"updates")) return;
    UpdateConfig c = { .repo = CONQUEROR_UPDATE_REPO, .current = CONQUEROR_VERSION, .folder = A.folder, .wake = app_wake };
#ifdef CONQUEROR_DEV_TOOLS                  /* a test with its own server */
    static char api[300], root[300];
    wchar_t w[300];
    if (plat_env_get(L"CONQUEROR_UPDATE_API", w, countof(w)) > 0) u8_from_w(api, sizeof api, w, -1), c.api = api;
    if (plat_env_get(L"CONQUEROR_UPDATE_ROOT", w, countof(w)) > 0) u8_from_w(root, sizeof root, w, -1), c.root = root;
#endif
    update_init(&c);
    A.own = media_tools_installed();
    A.next = FIRST;
#ifdef CONQUEROR_DEV_TOOLS
    if (plat_env_get(L"CONQUEROR_UPDATE_TEST", w, countof(w)) > 0) update_start(true);     /* tools/test_update.py: only the download */
#endif
}

void ui_media_frame(void) {
    static int stage;               /* 0: before the first look */
    if (!media_tools_here()) return;
    if (!stage) {
        if (bare_time() < MEDIA_FIRST) { bare_wake_in((float)(MEDIA_FIRST - bare_time()) + 0.1f); return; }
        stage = 1;
        media_tools_start(false);
    }
    if (media_tools_arrived()) {
        fs_tools_on_path();
        posters_new_tools();
        bare_wake();
    }
}

void ui_update_check(void) {
    A.asked = true;
    update_start(A.own);
    ui_settings_open_about();
}

void ui_update_frame(void) {
    if (!CONQUEROR_UPDATE_REPO[0]) return;
    UpdateInfo i;
    update_get(&i);
    if (i.checked) {
        static int64_t saved;
        if (saved != i.checked) db_set_int("update.checked", saved = i.checked);
    }
    if (i.state == UPDATE_READY && automatic()) {
        char told[48] = "";
        db_get_text("update.told", told, sizeof told);
        if (strcmp(told, i.release.version)) {
            db_set_text("update.told", i.release.version);
            if (!A.asked) app_toast("Conqueror %s is ready. It installs when you close the window.", i.release.version);
        }
    }
    if (bare_time() < A.next) { bare_wake_in((float)(A.next - bare_time()) + 0.1f); return; }
    A.next = bare_time() + 3600;
    bare_wake_in(3600);
    if (!automatic()) return;
    int64_t age = now_unix() - db_get_int("update.checked", 0);        /* less than 0: the clock of the PC was wrong at that check */
    /* A setup program that waits needs its check in this window too: the last window to close installs it. */
    if (age > DAY || age < 0 || update_waits(A.folder, CONQUEROR_VERSION)) update_start(true);
}

bool ui_update_at_quit(void) {
    UpdateInfo i;
    update_get(&i);
    /* while another window or the player runs, setup stops without a message: the last window to close installs */
    bool go = (A.install || automatic()) && !plat_session_is_ending() && !(i.state == UPDATE_READY && other_runs()) &&
              update_install(A.relaunch);
    update_quit();
    return go;
}

/* ---- the page ----------------------------------------------------------------------------------------------- */

static void open_link(const char *below) {
    wchar_t w[400];
    char url[400];
    snprintf(url, sizeof url, "https://github.com/%s%s", CONQUEROR_UPDATE_REPO, below);
    w_from_u8(w, countof(w), url, -1);
    if (!plat_launch_open(w, NULL)) app_toast("Couldn't open the browser.");
}

static void open_licenses(void) {
    wchar_t exe[PLAT_PATH_MAX], dir[PLAT_PATH_MAX];
    wchar_t *name = plat_exe_path(exe, countof(exe)) > 0 ? wcsrchr(exe, PLAT_SEP) : NULL;
    PlatFileInfo f;
    if (name) *name = 0;
    if (name && path_join(dir, countof(dir), exe, L"licenses") && plat_path_info(dir, false, &f)) {
        app_new_tab(LOC_DIR, dir, true);
        ui_settings_close();
    }
    else open_link("/blob/master/THIRD_PARTIES.md");       /* a copy that setup did not make */
}

/* What the page says about updates, and its button. NULL: no button. */
static const char *update_text(const UpdateInfo *i, char *out, int cap) {
    char a[32], b[32];
    switch (i->state) {
    case UPDATE_CHECKING: snprintf(out, (size_t)cap, "Looking for a new version\xE2\x80\xA6"); return NULL;
    case UPDATE_CURRENT: snprintf(out, (size_t)cap, "You have the newest version."); return "Check again";
    case UPDATE_FOUND: snprintf(out, (size_t)cap, "Conqueror %s is available.", i->release.version); return A.own && i->release.setup[0] && i->release.sums[0] ? "Download" : "Open page";
    case UPDATE_LOADING:
        fmt_size(a, sizeof a, i->done);
        fmt_size(b, sizeof b, i->total);
        snprintf(out, (size_t)cap, i->total ? "Downloading Conqueror %s: %s of %s" : "Downloading Conqueror %s: %s", i->release.version, a, b);
        return NULL;
    case UPDATE_READY:
        snprintf(out, (size_t)cap, automatic() ? "Conqueror %s is ready. It installs when you close the window." : "Conqueror %s is ready to install.", i->release.version);
        return "Restart and update";
    case UPDATE_NO_ANSWER: snprintf(out, (size_t)cap, "Couldn't reach GitHub. Check your internet connection."); return "Try again";
    case UPDATE_NO_RELEASES: snprintf(out, (size_t)cap, "GitHub shows no releases of Conqueror right now."); return "Try again";
    case UPDATE_BAD_FILE: snprintf(out, (size_t)cap, "The download was damaged, so it was deleted."); return "Try again";
    default: break;
    }
    int64_t at = db_get_int("update.checked", 0), days = (now_unix() - at) / 86400;
    if (!at) snprintf(out, (size_t)cap, "Not checked yet.");
    else if (days < 1) snprintf(out, (size_t)cap, "Last checked today.");
    else snprintf(out, (size_t)cap, days == 1 ? "Last checked yesterday." : "Last checked %d days ago.", (int)days);
    return "Check now";
}

void ui_about_page(void) {
    ui_settings_heading("About");
    UI_SETTINGS_CARD() {
    bare_row(.width = BARE_GROW, .pad = { 14, 12, 14, 12 }, .gap = 14, .align = BARE_CENTER) {
        BareImage brand = shell_brand();
        if (brand) bare_box(.width = 44, .height = 44, .image = brand);
        bare_column(.width = BARE_GROW, .gap = 3) {
            bare_text("Conqueror " CONQUEROR_VERSION, .font = app.font_semibold, .size = 17, .color = L.text, .shadow = L.text_shadow);
            bare_text("A file manager for Windows and Linux, written in C.", .font = app.font, .size = 12, .color = L.muted, .shadow = L.text_shadow);
        }
        if (ui_button(BARE_ID("about_copy"), 0, "Copy version", true, false).clicked) {
            bare_set_clipboard("Conqueror " CONQUEROR_VERSION);
            app_toast("Version copied");
        }
    }
    }

    if (CONQUEROR_UPDATE_REPO[0]) {
        UpdateInfo i;
        update_get(&i);
        char text[200];
        const char *button = update_text(&i, text, sizeof text);
        ui_settings_heading("Updates");
        UI_SETTINGS_CARD() {
        if (ui_settings_action(BARE_ID("about_update"), "New versions", text, button)) {
            if (i.state == UPDATE_READY) {
                if (ui_coder_unsaved() > 0 || ui_vedit_dirty() || ui_vedit_exporting() || ui_disks_busy()) app_toast("Save or finish your work first.");
                else if (other_runs()) app_toast("Close the other Conqueror windows and the player first.");
                else {
                    A.install = A.relaunch = true;
                    bare_window_close();
                }
            } else if (i.state == UPDATE_FOUND && !(A.own && i.release.setup[0] && i.release.sums[0])) {
                char tag[80];
                snprintf(tag, sizeof tag, "/releases/tag/v%s", i.release.version);
                open_link(tag);
            } else {
                A.asked = true;
                update_start(A.own);
            }
        }
        if (A.own) {
            ui_settings_divider();
            if (ui_settings_toggle(BARE_ID("about_auto"), "Update automatically",
                                   "Checks GitHub once a day and installs a new version when you close Conqueror.", automatic(), true)) {
                bool on = !automatic();
                db_set_bool("update.auto", on);
                if (on) A.next = 0;
            }
        } else {
            ui_settings_divider();
#ifdef _WIN32
            ui_settings_action(BARE_ID("about_own"), "Update automatically", "This copy doesn't update itself, because setup didn't install it.", NULL);
#else
            ui_settings_action(BARE_ID("about_own"), "Update automatically", "The software center of your system installs updates.", NULL);
#endif
        }
        }
    }

    if (media_tools_here()) {
        char text[200];
        bool file;
        const char *button = media_tools_text(text, sizeof text, &file);
        ui_settings_heading("Video tools");
        UI_SETTINGS_CARD() {
        if (ui_settings_action(BARE_ID("about_media"), "ffmpeg and libmpv", text, button)) media_tools_start(true);
        if (file) {
            ui_settings_divider();
            if (ui_settings_action(BARE_ID("about_media_file"), "Use a file", "Download the packages on a different PC, and choose one here.", "Choose")) {
                wchar_t **v;
                int n = shell_pick_files(NULL, L"Choose a package", &v);
                if (n > 0) media_tools_use_file(v[0]);
                for (int i = 0; i < n; i++) free(v[i]);
                if (n > 0) free(v);
            }
        }
        }
    }

    ui_settings_heading("Project");
    UI_SETTINGS_CARD() {
    if (CONQUEROR_UPDATE_REPO[0]) {
        if (ui_settings_action(BARE_ID("about_source"), "Source code", "Conqueror is free software under the GNU AGPL, version 3.", "Open GitHub")) open_link("");
        ui_settings_divider();
        if (ui_settings_action(BARE_ID("about_bug"), "Found a bug?", "Say what you did and what happened. The version number helps.", "Report it")) open_link("/issues/new");
        ui_settings_divider();
    }
    if (ui_settings_action(BARE_ID("about_licenses"), "Licenses", "Bare, SDL, SQLite, 7-Zip, Tree-sitter and the other projects that Conqueror uses.", "Show"))
        open_licenses();
    }
}
