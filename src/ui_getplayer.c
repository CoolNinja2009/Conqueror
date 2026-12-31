/* ui_getplayer.c: when Play finds no player. The video opens in Windows' default app at once, and a sheet offers mpv
 * or VLC in one click (winget, in a console window of its own so its progress and any question stay visible).
 * Conqueror finds either one once it's installed (player.c: App Paths, winget's Links folder, VLC's InstallDir), so
 * the next Play uses it. "Don't show this again" keeps the sheet away (the player.offer setting); the default app
 * still plays. Without winget, the button opens the player's download page. */
#include "plat/plat_launch.h"
#include "app.h"
#include "plat/plat_ui.h"
#include "db.h"
#include "mediatools.h"

#include <stdio.h>
#include <string.h>

typedef enum Stage { CLOSED, COMING, OFFER, INSTALLING, DONE, FAILED } Stage;

static struct {
    Stage stage;
    PlayerKind kind;          /* being installed */
    bool never;               /* the check box */
    bool hidden;              /* installing out of sight: the sheet comes back when it's done */
    PlatProc *process;        /* winget */
    PlatAtomic finished;      /* set by the waiting thread */
    uint32_t exit_code;
} G;

static const char *name_of(PlayerKind k) { return k == PLAYER_VLC ? "VLC" : "mpv"; }

static bool offer_off(void) {
    char v[8];
    return db_get_text("player.offer", v, sizeof v) && !strcmp(v, "off");
}

bool ui_getplayer_open(void) { return G.stage != CLOSED && !G.hidden; }

void ui_getplayer_offer(const wchar_t *video) {
    if (!plat_ui_shell_open(L"open", video, NULL, NULL, false)) app_toast("No app on this PC can play this video.");
    if (G.stage == INSTALLING) return;                  /* one install at a time */
    if (offer_off()) return;
    char wait[300];
    if (media_tools_waiting(true, wait, sizeof wait) && !media_tools_failed()) { G.stage = COMING; return; }     /* Conqueror's own player gets its library */
    G.stage = OFFER;
    G.never = false;
}

static unsigned wait_install(void *arg) {
    (void)arg;
    plat_wait(G.process, PLAT_FOREVER);
    plat_proc_exit_code(G.process, &G.exit_code);
    plat_atomic_set(&G.finished, 1);
    bare_wake();
    return 0;
}

static void install(PlayerKind k) {
    wchar_t cmd[256];
    PlatProcSpec spec = { .cmdline = cmd, .flags = PLAT_PROC_NEW_CONSOLE };
    PlatProc *proc = plat_launch_install_command(k == PLAYER_VLC ? PLAT_TOOL_VLC : PLAT_TOOL_MPV, cmd, 256) ? plat_proc_start(&spec) : NULL;
    if (!proc) {
        /* no installer (older Windows, or App Installer removed): the download page */
        plat_ui_shell_open(L"open", k == PLAYER_VLC ? L"https://www.videolan.org/vlc/" : L"https://mpv.io/installation/",
                           NULL, NULL, false);
        G.stage = CLOSED;
        return;
    }
    G.process = proc;
    G.kind = k;
    G.finished = 0;
    plat_thread_detach(wait_install, NULL);
    G.stage = INSTALLING;
    G.hidden = false;
}

static void finish(void) {
    if (G.stage != INSTALLING || !plat_atomic_get(&G.finished)) return;
    plat_proc_free(G.process);
    G.process = NULL;
    G.hidden = false;
    if (player_available(G.kind) || G.exit_code == 0) {
        /* the cache in player_available may still say no for up to 2 s; the next Play looks again */
        player_set_preferred(G.kind);
        G.stage = DONE;
    } else G.stage = FAILED;
#ifndef _WIN32
    /* many terminals end at once while their window stays: say "ready" only when the player is there */
    if (G.stage == DONE && !player_available(G.kind)) G.stage = CLOSED;
#endif
}

static void para(const char *text, BareColor c) {
    bare_text(text, .font = app.font, .size = 13, .color = c, .shadow = L.text_shadow);
}

static void offer_view(void) {
    bare_row(.gap = 10, .align = BARE_CENTER) {
        ui_icon(IC_VIDEO, 18, L.accent);
        bare_text("Play videos with Conqueror", .font = app.font, .size = 17, .weight = BARE_SEMIBOLD, .color = L.text,
                  .shadow = L.text_shadow);
    }
    para("This video opened in " W_DEFAULT_PLAYER ". With " W_PLAYERS ", Conqueror remembers where you stopped and "
         "marks what you've watched. Install " W_ONE_PLAYER ", and Conqueror uses it automatically.",
         L.muted);
    bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
        bare_row(.id = BARE_ID("gp_never"), .gap = 8, .align = BARE_CENTER, .pad = { 2, 6, 2, 2 }, .radius = L.liquid ? 8.0f : 3.0f,
                 .hover = { .color = L.hover }, .animate = L.fast) {
            if (bare_this().clicked) G.never = !G.never;
            bare_stack(.width = 16, .height = 16, .radius = L.liquid ? 5.0f : 2.0f, .align = BARE_CENTER,
                       .color = G.never ? L.accent : L.field, .border = G.never ? 0.0f : 1.0f, .border_color = L.field_border) {
                if (G.never) ui_icon(IC_CHECK, 10, L.on_accent);
            }
            bare_text("Don't show this again", .font = app.font, .size = 13, .color = L.text, .nowrap = true);
        }
        bare_box(.width = BARE_GROW);
        bool close = ui_button(BARE_ID("gp_close"), 0, "Not now", true, false).clicked;
        bool vlc = player_has_vlc() && ui_button(BARE_ID("gp_vlc"), IC_DOWNLOAD, "Install VLC", true, false).clicked;
        bool mpv = ui_button(BARE_ID("gp_mpv"), IC_DOWNLOAD, "Install mpv", true, true).clicked;
        if (close || vlc || mpv) {
            if (G.never) db_set_text("player.offer", "off");
            G.stage = CLOSED;
        }
        if (vlc) install(PLAYER_VLC);
        else if (mpv) install(PLAYER_MPV);
    }
}

static void status_view(void) {
    char head[96], body[400];
    bool done = G.stage == DONE;
    if (G.stage == COMING) {
        bool wait = media_tools_waiting(true, body, sizeof body);
        done = !wait;
        snprintf(head, sizeof head, wait ? "The player isn't ready yet" : "The player is ready");
        if (!wait) snprintf(body, sizeof body, "Videos now open in Conqueror Player.");
    } else if (G.stage == INSTALLING) {
        snprintf(head, sizeof head, "Installing %s", name_of(G.kind));
        snprintf(body, sizeof body, W_INSTALLER " is installing %s in its own window. Answer any questions there. "
                 "Conqueror starts to use %s when it's done.", name_of(G.kind), name_of(G.kind));
    } else if (G.stage == DONE) {
        snprintf(head, sizeof head, "%s is ready", name_of(G.kind));
        snprintf(body, sizeof body, "Videos now open in %s, and Conqueror keeps track of what you watch.", name_of(G.kind));
    } else {
        snprintf(head, sizeof head, "%s didn't install", name_of(G.kind));
        snprintf(body, sizeof body, W_INSTALLER " stopped before it installed %s (code %lu).", name_of(G.kind),
                 (unsigned long)G.exit_code);
    }
    bare_row(.gap = 10, .align = BARE_CENTER) {
        ui_icon(done ? IC_CHECK : IC_DOWNLOAD, 18, L.accent);
        bare_text(head, .font = app.font, .size = 17, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
    }
    para(body, L.muted);
    bare_row(.width = BARE_GROW, .justify = BARE_END) {
        if (ui_button(BARE_ID("gp_ok"), 0, G.stage == INSTALLING ? "Hide" : "OK", true, G.stage != INSTALLING).clicked)
        {
            if (G.stage == INSTALLING) G.hidden = true;
            else G.stage = CLOSED;
        }
    }
}

void ui_getplayer_sheet(void) {
    finish();
    if (!ui_getplayer_open()) return;
    if (bare_key_pressed(BARE_KEY_ESCAPE)) {
        if (G.stage == INSTALLING) G.hidden = true;
        else G.stage = CLOSED;
        return;
    }
    bare_stack(.id = BARE_ID("gp_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW, .align = BARE_CENTER,
               .a11y = { .role = BARE_ROLE_DIALOG, .label = "Get a player" },
               .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110)) {
        bare_column(.id = BARE_ID("gp_sheet"), .width = 520, .padding = 22, .gap = 12, .radius = L.liquid ? 26.0f : 8.0f,
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar, .border = 1,
                    .border_color = L.edge, .shadow = L.float_shadow, .animate = L.ui) {
            if (G.stage == OFFER) offer_view();
            else status_view();
        }
    }
}
