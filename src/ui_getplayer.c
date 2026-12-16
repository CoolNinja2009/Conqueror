/* ui_getplayer.c: when Play finds no player. The video opens in Windows' default app at once, and a sheet offers mpv
 * or VLC in one click (winget, in a console window of its own so its progress and any question stay visible).
 * Conqueror finds either one once it's installed (player.c: App Paths, winget's Links folder, VLC's InstallDir), so
 * the next Play uses it. "Don't show this again" keeps the sheet away (the player.offer setting); the default app
 * still plays. Without winget, the button opens the player's download page. */
#include "app.h"
#include "db.h"

#include <shellapi.h>
#include <stdio.h>
#include <string.h>

typedef enum Stage { CLOSED, OFFER, INSTALLING, DONE, FAILED } Stage;

static struct {
    Stage stage;
    PlayerKind kind;          /* being installed */
    bool never;               /* the check box */
    bool hidden;              /* installing out of sight: the sheet comes back when it's done */
    HANDLE process;           /* winget */
    volatile LONG finished;   /* set by the waiting thread */
    DWORD exit_code;
} G;

static const char *name_of(PlayerKind k) { return k == PLAYER_VLC ? "VLC" : "mpv"; }

static bool offer_off(void) {
    char v[8];
    return db_get_text("player.offer", v, sizeof v) && !strcmp(v, "off");
}

bool ui_getplayer_open(void) { return G.stage != CLOSED && !G.hidden; }

void ui_getplayer_offer(const wchar_t *video) {
    HINSTANCE r = ShellExecuteW(NULL, L"open", video, NULL, NULL, SW_SHOWNORMAL);
    if ((INT_PTR)r <= 32) app_toast("No app here plays this video");
    if (offer_off() || G.stage == INSTALLING) return;   /* one install at a time */
    G.stage = OFFER;
    G.never = false;
}

static DWORD WINAPI wait_install(void *arg) {
    (void)arg;
    WaitForSingleObject(G.process, INFINITE);
    GetExitCodeProcess(G.process, &G.exit_code);
    InterlockedExchange(&G.finished, 1);
    bare_wake();
    return 0;
}

static void install(PlayerKind k) {
    wchar_t cmd[256];
    swprintf(cmd, 256, L"winget.exe install --exact --id %ls --source winget", k == PLAYER_VLC ? L"VideoLAN.VLC" : L"shinchiro.mpv");
    STARTUPINFOW si = { sizeof si };
    PROCESS_INFORMATION pi = { 0 };
    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NEW_CONSOLE, NULL, NULL, &si, &pi)) {
        /* no winget (older Windows, or App Installer removed): the download page */
        ShellExecuteW(NULL, L"open", k == PLAYER_VLC ? L"https://www.videolan.org/vlc/" : L"https://mpv.io/installation/", NULL, NULL,
                      SW_SHOWNORMAL);
        G.stage = CLOSED;
        return;
    }
    CloseHandle(pi.hThread);
    G.process = pi.hProcess;
    G.kind = k;
    G.finished = 0;
    HANDLE th = CreateThread(NULL, 0, wait_install, NULL, 0, NULL);
    if (th) CloseHandle(th);
    G.stage = INSTALLING;
    G.hidden = false;
}

static void finish(void) {
    if (G.stage != INSTALLING || !InterlockedCompareExchange(&G.finished, 0, 0)) return;
    CloseHandle(G.process);
    G.process = NULL;
    G.hidden = false;
    if (player_available(G.kind) || G.exit_code == 0) {
        /* the cache in player_available may still say no for up to 2 s; the next Play looks again */
        player_set_preferred(G.kind);
        G.stage = DONE;
    } else G.stage = FAILED;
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
    para("This video opened in Windows' default player. With mpv or VLC, Conqueror remembers where you stopped, marks "
         "what you've watched and resumes with one click. Install one and Conqueror connects to it by itself.",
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
        bool vlc = ui_button(BARE_ID("gp_vlc"), IC_DOWNLOAD, "Install VLC", true, false).clicked;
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
    char head[96], body[256];
    if (G.stage == INSTALLING) {
        snprintf(head, sizeof head, "Installing %s", name_of(G.kind));
        snprintf(body, sizeof body, "winget is installing %s in its own window. Answer it there if it asks anything; "
                 "Conqueror picks %s up when it's done.", name_of(G.kind), name_of(G.kind));
    } else if (G.stage == DONE) {
        snprintf(head, sizeof head, "%s is ready", name_of(G.kind));
        snprintf(body, sizeof body, "Play now opens videos in %s, and Conqueror keeps track of what you watch.", name_of(G.kind));
    } else {
        snprintf(head, sizeof head, "%s didn't install", name_of(G.kind));
        snprintf(body, sizeof body, "winget stopped before %s was installed (code %lu). Its window said why.", name_of(G.kind),
                 (unsigned long)G.exit_code);
    }
    bare_row(.gap = 10, .align = BARE_CENTER) {
        ui_icon(G.stage == DONE ? IC_CHECK : IC_DOWNLOAD, 18, L.accent);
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
                    .border_color = L.hairline, .shadow = L.float_shadow, .animate = L.ui) {
            if (G.stage == OFFER) offer_view();
            else status_view();
        }
    }
}
