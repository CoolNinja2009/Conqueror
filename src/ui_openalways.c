/* ui_openalways.c: the sheet "Always open with" (ui_openalways.h, openwith.h). The first row takes the choice back. */
#include "app.h"
#include "openwith.h"
#include "picker.h"
#include "player.h"
#include "quick.h"
#include "ui_openalways.h"
#include "ui_seeds.h"
#include "util.h"
#include "plat/plat_openers.h"
#include "plat/plat_shell.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct {
    bool open, reveal;
    wchar_t path[ADDR_MAX];
    char ext[8];
    PlatOpener *apps;
    int n, cur;                     /* cur: -1 is the row Default */
    int saved;                      /* the row of the saved choice */
} S;

bool ui_openalways_open(void) { return S.open; }

static void close_sheet(void) {
    free(S.apps);
    memset(&S, 0, sizeof S);
}

bool ui_openalways_start(const wchar_t *path) {
    OpenChoice c;
    if (!_wcsnicmp(path, L"peer://", 7) || !openwith_get(path, &c) || !openwith_ts_ok(path)) return false;
    ui_seeds_opens(path);
    if (plat_opener_open(c.id, path)) return true;
    app_toast("Couldn't open it with %s. Choose another app in \"Always open with\".", c.name);
    return false;
}

/* Puts an app that the list does not have at its start. */
static bool put_first(const char *id, const char *name) {
    PlatOpener *v = realloc(S.apps, (size_t)(S.n + 1) * sizeof *v);
    if (!v) return false;
    S.apps = v;
    memmove(v + 1, v, (size_t)S.n * sizeof *v);
    memset(v, 0, sizeof *v);
    snprintf(v->id, sizeof v->id, "%s", id);
    snprintf(v->name, sizeof v->name, "%s", name);
    S.n++;
    return true;
}

static int find(const char *id) {
    for (int i = 0; i < S.n; i++) if (!_stricmp(S.apps[i].id, id)) return i;
    return -1;
}

bool ui_openalways_run(const wchar_t *path) {
    char ext[8];
    if (!path || wcslen(path) >= ADDR_MAX || !openwith_media(path, ext, sizeof ext) || !openwith_ts_ok(path)) {
        app_toast("Select a video, a song or a picture first");
        return false;
    }
    close_sheet();
    wcscpy(S.path, path);
    snprintf(S.ext, sizeof S.ext, "%s", ext);
    S.n = plat_openers(path, &S.apps);
    OpenChoice c;
    S.saved = -1;
    if (openwith_get(path, &c)) {
        S.saved = find(c.id);
        if (S.saved < 0 && put_first(c.id, c.name)) S.saved = 0;
    }
    S.cur = S.saved;
    S.reveal = S.saved > 0;
    S.open = true;
    return true;
}

/* Saves the selected row and opens the file with it. */
static void use(void) {
    wchar_t path[ADDR_MAX];
    wcscpy(path, S.path);
    bool chosen = S.cur >= 0 && S.cur < S.n;
    if (!chosen) {
        openwith_clear(path);
        app_toast("Conqueror opens .%s files the default way again.", S.ext);
    } else if (openwith_set(path, S.apps[S.cur].id, S.apps[S.cur].name)) {
        app_toast(".%s files now open with %s.", S.ext, S.apps[S.cur].name);
    } else {
        app_toast("Couldn't save the app.");
        return;
    }
    close_sheet();
    if (chosen) ui_openalways_start(path);
}

#ifdef _WIN32
static void browse(void) {
    static const PlatFileType types[] = { { L"Apps", L"*.exe" } };
    wchar_t exe[ADDR_MAX];
    char id[1024], name[128];
    if (!picker_one(NULL, false, L"Choose an app", types, 1, exe, ADDR_MAX)) return;
    if (!plat_shell_is_program(exe)) { app_toast("Select an app, such as vlc.exe."); return; }
    u8_from_w(id, sizeof id, exe, -1);
    u8_from_w(name, sizeof name, path_leaf(exe), -1);
    char *dot = strrchr(name, '.');
    if (dot) *dot = 0;
    int at = find(id);
    if (at < 0) {
        if (!put_first(id, name)) return;
        if (S.saved >= 0) S.saved++;
        at = 0;
    }
    S.cur = at;
    S.reveal = true;
}
#endif

static bool app_row(int i, const char *name, const char *note) {
    bool go = false;
    bool on = i == S.cur;
    bare_row(.id = BARE_IDI("oa_row", (uint32_t)(i + 1)), .width = BARE_GROW, .height = 32, .gap = 10, .align = BARE_CENTER,
             .pad = { 0, 10, 0, 10 }, .radius = L.liquid ? 9.0f : 4.0f, .color = on ? L.sel : BARE_RGBA(0, 0, 0, 0),
             .hover = { .color = on ? L.sel : L.hover },
             .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = name, .value = note, .selected = on }) {
        BareState s = bare_this();
        if (s.clicked) S.cur = i;
        if (s.double_clicked) { S.cur = i; go = true; }
        bare_text(name, .font = app.font, .size = 13, .color = L.text, .nowrap = true, .ellipsis = true);
        if (note) bare_text(note, .font = app.font, .size = 11.5f, .color = L.muted, .nowrap = true);
    }
    return go;
}

void ui_openalways_sheet(void) {
    if (!S.open) return;
    if (bare_key_pressed(BARE_KEY_ESCAPE)) { close_sheet(); return; }
    if (bare_key_pressed(BARE_KEY_DOWN) && S.cur < S.n - 1) { S.cur++; S.reveal = true; }
    if (bare_key_pressed(BARE_KEY_UP) && S.cur > -1) { S.cur--; S.reveal = true; }
    if (S.reveal) {                 /* a row is 33 high: keep it near the middle of the list */
        float y = (float)(S.cur + 1) * 33 - 124;
        bare_scroll_to(BARE_ID("oa_list"), -1, y > 0 ? y : 0, true);
        S.reveal = false;
    }
    bool go = false, cancel = false, more = false;
    char title[64];
    snprintf(title, sizeof title, "Always open .%s files with", S.ext);
    bare_stack(.id = BARE_ID("oa_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW, .align = BARE_CENTER,
               .a11y = { .role = BARE_ROLE_DIALOG, .label = title }, .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110)) {
        bare_column(.id = BARE_ID("oa_sheet"), .width = 460, .padding = 22, .gap = 10, .radius = L.liquid ? 26.0f : 8.0f,
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar, .border = 1,
                    .border_color = L.edge, .shadow = L.float_shadow, .animate = L.ui) {
            bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
                ui_icon(IC_OPEN, 18, L.accent);
                bare_text(title, .font = app.font, .size = 17, .weight = BARE_SEMIBOLD, .color = L.text, .nowrap = true, .shadow = L.text_shadow);
            }
            bare_text("This applies in Conqueror only. You can change it here at any time.", .font = app.font, .size = 12.5f, .color = L.muted,
                      .shadow = L.text_shadow);
            bare_column(.id = BARE_ID("oa_list"), .width = BARE_GROW, .height = 280, .scroll = BARE_SCROLL_Y, .gap = 1) {
                go |= app_row(-1, quick_is_image(S.path) ? "Default (the " W_OS " default app)" : "Default (the player in Conqueror)",
                              S.saved < 0 ? "Current" : NULL);
                for (int i = 0; i < S.n; i++) go |= app_row(i, S.apps[i].name, i == S.saved ? "Current" : NULL);
            }
            bare_row(.width = BARE_GROW, .gap = 8, .pad = { 6, 0, 0, 0 }, .align = BARE_CENTER) {
#ifdef _WIN32
                more = ui_button(BARE_ID("oa_more"), IC_FOLDER, "Choose another app\xE2\x80\xA6", true, false).clicked;
#endif
                bare_box(.width = BARE_GROW);
                cancel = ui_button(BARE_ID("oa_cancel"), 0, "Cancel", true, false).clicked;
                go |= ui_button(BARE_ID("oa_go"), 0, "Always open", true, true).clicked;
            }
        }
    }
    if (cancel) close_sheet();
    else if (go || (!more && bare_key_pressed(BARE_KEY_ENTER))) use();
#ifdef _WIN32
    else if (more) browse();
#endif
}
