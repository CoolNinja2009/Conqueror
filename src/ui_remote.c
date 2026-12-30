/* ui_remote.c: remote locations in the UI. remoteview.c connects the locations and lists their folders. This file
 * asks the user when a location waits for an answer: the sign-in sheet (a user name and a password) and the key
 * sheet (trust in the server's key). It also has the Connect to server sheet (:connect), the open of a remote file
 * (a copy in a temporary folder) and the Network section of the sidebar. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "addr.h"
#include "db.h"
#include "ops.h"
#include "remoteview.h"
#include "rpath.h"
#include "ui_commands.h"
#include "ui_net.h"
#include "ui_openalways.h"

#define MAX_RECENT 8
#define MAX_OPENS 8

static bool escape;   /* Esc went down this frame */

/* The sign-in sheet: shows while remoteview_asking() is a view in RV_ASK_AUTH. */
static struct {
    RemoteView *view;
    uint64_t gen;
    char user[256];
    char pw[512];
    bool save;
    bool focus;
} S;

/* The Connect to server sheet. */
static struct {
    bool open;
    bool focus;
    char url[1024];
    char error[256];
} C;

/* The locations for the sidebar: their URLs ("sftp://me@host"), the newest first. They stay after a restart
 * (state.db "remote.servers", one URL on each line). URLs have no passwords: Credential Manager keeps those. */
static char recent[MAX_RECENT][1024];
static int recent_count;

/* Remote files that download for an open: each opens when its copy is complete. */
static struct {
    OpsJob *job;
    wchar_t file[ADDR_MAX];
    char name[NAME_MAX_U8];
} opens[MAX_OPENS];

static uint32_t open_counter;

/* Phones and other devices (adb and MTP): a worker asks the process for them every few seconds. */
#define DEVICES_MS 4000
static struct {
    PlatThread *thread;
    PlatEvent *stop;
    PlatLock lock;
    char text[4096];   /* the last answer, under lock */
} D;

static unsigned devices_main(void *arg) {
    (void)arg;
    /* The first look waits a moment: the window opens first. */
    while (!plat_wait(D.stop, D.text[0] ? DEVICES_MS : 1500)) {
        char text[4096] = "";
        if (remote_devices(text, sizeof text, NULL) != REMOTE_OK) text[0] = 0;
        plat_lock(&D.lock);
        bool changed = strcmp(text, D.text) != 0;
        if (changed) snprintf(D.text, sizeof D.text, "%s", text);
        plat_unlock(&D.lock);
        if (changed) app_wake();
        if (!D.text[0]) plat_wait(D.stop, DEVICES_MS);
    }
    return 0;
}

static void save_recent(void) {
    char text[MAX_RECENT * 1024 + MAX_RECENT] = "";
    size_t n = 0;
    for (int i = 0; i < recent_count; i++) {
        int w = snprintf(text + n, sizeof text - n, "%s%s", i ? "\n" : "", recent[i]);
        if (w < 0 || (size_t)w >= sizeof text - n) break;
        n += (size_t)w;
    }
    db_set_text("remote.servers", text);
}

/* A location that the user removed from the list: tabs that show it do not add it again until no tab shows it. */
static char dropped[MAX_RECENT][1024];

static void forget_recent(int i) {
    if (i < 0 || i >= recent_count) return;
    int free_at = 0;
    while (free_at < MAX_RECENT - 1 && dropped[free_at][0]) free_at++;
    snprintf(dropped[free_at], sizeof dropped[0], "%s", recent[i]);
    for (int k = i; k + 1 < recent_count; k++) memcpy(recent[k], recent[k + 1], sizeof recent[k]);
    recent_count--;
    save_recent();
}

static void remember(const char *url) {
    int at = recent_count;
    for (int i = 0; i < recent_count; i++)
        if (strcmp(recent[i], url) == 0) at = i;
    if (at == recent_count && recent_count < MAX_RECENT) recent_count++;
    if (at >= MAX_RECENT) at = MAX_RECENT - 1;
    for (int i = at; i > 0; i--) memcpy(recent[i], recent[i - 1], sizeof recent[i]);
    snprintf(recent[0], sizeof recent[0], "%s", url);
    save_recent();
}

static void load_recent(void) {
    char text[MAX_RECENT * 1024 + MAX_RECENT];
    if (!db_get_text("remote.servers", text, sizeof text)) return;
    char *lines[MAX_RECENT];
    int n = 0;
    for (char *line = text, *next; line && *line && n < MAX_RECENT; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        wchar_t root[ADDR_MAX];
        if (strlen(line) < sizeof recent[0] && rpath_join(line, "/", root, countof(root))) lines[n++] = line;
    }
    for (int i = n - 1; i >= 0; i--) {   /* the oldest first, so the newest ends at the top */
        int at = recent_count < MAX_RECENT ? recent_count++ : MAX_RECENT - 1;
        for (int k = at; k > 0; k--) memcpy(recent[k], recent[k - 1], sizeof recent[k]);
        snprintf(recent[0], sizeof recent[0], "%s", lines[i]);
    }
}

/* ---- life ------------------------------------------------------------------------------------------------------ */

void ui_remote_init(void) {
    /* For tests and captures: a folder that test:// addresses open (the process refuses them without it). */
    const char *root = getenv("CONQUEROR_REMOTE_TEST_ROOT");
    if (root && root[0]) {
        wchar_t w[PLAT_PATH_MAX];
        w_from_u8(w, countof(w), root, -1);
        remote_configure(NULL, w);
        rpath_allow_test(true);
    }
    remoteview_init(app_wake);
    ui_net_init();
    if (!rpath_is_remote(L"test://x")) load_recent();   /* captures and tests start with an empty list */
    plat_lock_init(&D.lock);
    D.stop = plat_event_new(true, false);
    if (D.stop) D.thread = plat_thread_start(devices_main, NULL);
}

void ui_remote_quit(void) {
    for (int i = 0; i < MAX_OPENS; i++)
        if (opens[i].job) {
            ops_cancel(opens[i].job);
            ops_free(opens[i].job);
            opens[i].job = NULL;
        }
    plat_secure_zero(S.pw, sizeof S.pw);
    if (D.thread) plat_event_set(D.stop);
    remoteview_quit();   /* this ends the process, so a call of the devices thread returns */
    if (D.thread) {
        /* A call that began after the end of the process started a new one: end that one too. */
        while (!plat_thread_join(D.thread, 1000)) remote_quit();
        plat_thread_free(D.thread);
        D.thread = NULL;
    }
    if (D.stop) plat_event_free(D.stop);
    D.stop = NULL;
    remote_quit();
    ui_net_quit();
}

static void finish_opens(void) {
    for (int i = 0; i < MAX_OPENS; i++) {
        OpsResult r;
        if (!opens[i].job || !ops_finished(opens[i].job, &r)) continue;
        if (r.done == 1) {
            wchar_t err[512];
            if (!ui_openalways_start(opens[i].file) && !addr_open(opens[i].file, err, countof(err))) {
                char msg[600];
                u8_from_w(msg, sizeof msg, err, -1);
                app_toast("%s", msg);
            }
        } else if (!r.aborted) {
            app_toast("Couldn't download \"%s\" to open it.", opens[i].name);
        }
        ops_free(opens[i].job);
        opens[i].job = NULL;
    }
}

void ui_remote_update(void) {
    remoteview_update();
    ui_net_update();
    finish_opens();
    /* The sidebar lists each location that a tab showed. */
    bool dropped_shown[MAX_RECENT] = { 0 };
    for (int i = 0; i < app.tab_count; i++) {
        Tab *t = app.tabs[i];
        if (!t->remote || !t->path) continue;
        char url[1024], inner[ADDR_MAX];
        /* Devices have a list of their own (D). */
        if (!rpath_split(t->path, url, sizeof url, inner, sizeof inner)) continue;
        int gone = 0;
        while (gone < MAX_RECENT && !(dropped[gone][0] && strcmp(url, dropped[gone]) == 0)) gone++;
        if (gone < MAX_RECENT) {
            dropped_shown[gone] = true;
            continue;
        }
        if (strncmp(url, "adb://", 6) != 0 &&
            strncmp(url, "mtp://", 6) != 0 && strncmp(url, "peer://", 7) != 0 && (!recent_count || strcmp(recent[0], url) != 0)) {
            bool known = false;
            for (int k = 0; k < recent_count && !known; k++) known = strcmp(recent[k], url) == 0;
            if (!known) remember(url);
        }
    }
    for (int i = 0; i < MAX_RECENT; i++)
        if (!dropped_shown[i]) dropped[i][0] = 0;
    /* A new question from a location: the sheet starts empty, with the user name that the location suggests. */
    RemoteView *v = remoteview_asking();
    if (v && v->state == RV_ASK_AUTH && (S.view != v || S.gen != v->gen)) {
        S.view = v;
        S.gen = v->gen;
        snprintf(S.user, sizeof S.user, "%s", v->user);
        plat_secure_zero(S.pw, sizeof S.pw);
        S.save = true;
        S.focus = true;
    } else if (!v || v->state != RV_ASK_AUTH) {
        if (S.view) plat_secure_zero(S.pw, sizeof S.pw);
        S.view = NULL;
    }
}

bool ui_remote_sheet_open(void) { return C.open || remoteview_asking() != NULL || ui_net_sheet_open(); }

/* ---- connect --------------------------------------------------------------------------------------------------- */

/* Opens the location of text in a new tab. False, with why in err, when text is not a remote address. */
static bool connect_to(const char *text, char *err, int cap) {
    while (*text == ' ') text++;
    wchar_t w[ADDR_MAX], path[ADDR_MAX];
    w_from_u8(w, countof(w), text, -1);
    size_t n = wcslen(w);
    while (n > 0 && w[n - 1] == L' ') w[--n] = 0;
    if (!rpath_is_remote(w)) {
        snprintf(err, (size_t)cap, "Start the address with sftp://, ftp://, ftps://, dav://, davs://, s3:// or smb://.");
        return false;
    }
    if (!rpath_normalize(w, path, countof(path))) {
        snprintf(err, (size_t)cap, "The address is missing a server, bucket or share name.");
        return false;
    }
    char url[1024], inner[ADDR_MAX];
    if (rpath_split(path, url, sizeof url, inner, sizeof inner)) remember(url);
    app_end_edit();
    RemoteView *v = remoteview_of(path, false);   /* a location that failed or that the user canceled tries again */
    if (v && (v->state == RV_FAILED || v->cancelled)) remoteview_retry(v);
    app_new_tab(LOC_DIR, path, true);
    return true;
}

void ui_remote_connect(const char *args) {
    if (args && args[0]) {
        char err[256];
        if (!connect_to(args, err, sizeof err)) app_toast("%s", err);
        return;
    }
    memset(&C, 0, sizeof C);
    C.open = true;
    C.focus = true;
}

/* ---- open ------------------------------------------------------------------------------------------------------ */

void ui_remote_open_entry(Tab *t, const FsEntry *e) {
    if (!t || !t->path || !e || fs_is_dir(e)) return;
    int slot = -1;
    for (int i = 0; i < MAX_OPENS && slot < 0; i++)
        if (!opens[i].job) slot = i;
    if (slot < 0) { app_toast("Wait for the other downloads to finish first."); return; }
    wchar_t leaf[NAME_MAX_U8], src[ADDR_MAX], tmp[PLAT_PATH_MAX], dest[ADDR_MAX];
    w_from_u8(leaf, countof(leaf), e->name, -1);
    path_join(src, ADDR_MAX, t->path, leaf);
    plat_temp_dir(tmp, PLAT_PATH_MAX);
    /* A folder of this process that is new: another window must not replace a copy that the user saved. */
    PlatErr pe;
    int tries = 0;
    do {
        _snwprintf(dest, ADDR_MAX, L"%lsConqueror-open" PLAT_SEPW L"p%u" PLAT_SEPW L"r%08x", tmp,
                   (unsigned)plat_process_id(), ++open_counter);
        dest[ADDR_MAX - 1] = 0;
        pe = plat_make_dirs(dest);
    } while ((pe == PLAT_ERR_ALREADY_EXISTS || pe == PLAT_ERR_FILE_EXISTS) && ++tries < 1000);
    if (pe != PLAT_ERR_SUCCESS) {
        app_toast("Couldn't create a temporary folder to open the file.");
        return;
    }
    const wchar_t *paths[1] = { src }, *dirs[1] = { dest };
    OpsJob *j = ops_transfer(paths, dirs, NULL, 1, false, OPS_REPLACE, NULL, app_wake);
    if (!j) { app_toast("Couldn't start the download."); return; }
    opens[slot].job = j;
    path_join(opens[slot].file, ADDR_MAX, dest, leaf);
    snprintf(opens[slot].name, sizeof opens[slot].name, "%s", e->name);
    if (e->size > (4u << 20)) app_toast("Downloading \"%s\" to open it\xE2\x80\xA6", e->name);
}

/* ---- sheets ---------------------------------------------------------------------------------------------------- */

static void title_row(uint32_t glyph, const char *text, BareColor c) {
    bare_row(.gap = 10, .align = BARE_CENTER) {
        ui_icon(glyph, 18, c);
        bare_text(text, .font = app.font, .size = 17, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
    }
}

static void body(const char *text, BareColor c) {
    bare_text(text, .font = app.font, .size = L.font, .color = c, .shadow = L.text_shadow);
}

static void label(const char *text) {
    bare_text(text, .font = app.font, .size = 12.5f, .color = L.muted, .shadow = L.text_shadow);
}

static BareBox field_box(bool error) {
    return (BareBox){ .padding = 9, .radius = L.liquid ? 12.0f : 4.0f, .color = L.field, .border = 1,
                      .border_color = error ? L.danger : L.accent };
}

#define SHEET(idv, lbl, w)                                                                                          \
    bare_stack(.id = BARE_ID(idv "_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,       \
               .a11y = { .role = BARE_ROLE_DIALOG, .label = (lbl) }, .align = BARE_CENTER,                          \
               .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110))                                                     \
        bare_column(.id = BARE_ID(idv), .width = (w), .padding = 22, .gap = 12, .radius = L.liquid ? 26.0f : 8.0f,   \
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },                                            \
                    .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar, .border = 1, .border_color = L.edge,      \
                    .shadow = L.float_shadow, .animate = L.ui)

static void check_row(BareId id, const char *text, bool *on) {
    bare_row(.id = id, .gap = 8, .align = BARE_CENTER, .focusable = true, .radius = L.liquid ? 8.0f : 3.0f,
             .pad = { 3, 6, 3, 2 }, .hover = { .color = L.hover },
             .a11y = { .role = BARE_ROLE_CHECKBOX, .label = text, .checked = *on }, .animate = L.fast) {
        BareState st = bare_this();
        if (st.clicked) *on = !*on;
        bare_stack(.width = 16, .height = 16, .radius = 4, .align = BARE_CENTER, .border = 1,
                   .border_color = *on ? L.accent : L.hairline, .color = *on ? L.accent : BARE_CLEAR, .animate = L.fast) {
            if (*on) ui_icon(IC_CHECK, 10, BARE_RGBA(255, 255, 255, 255));
        }
        bare_text(text, .font = app.font, .size = L.font, .color = L.text, .shadow = L.text_shadow);
    }
}

static void sign_in_answer(bool give) {
    RemoteView *v = S.view;
    if (v) remoteview_sign_in(v, give ? S.user : NULL, give ? S.pw : NULL, S.save);
    plat_secure_zero(S.pw, sizeof S.pw);
    S.view = NULL;
}

static void sign_in_sheet(RemoteView *v) {
    if (escape) { sign_in_answer(false); return; }
    const char *who = v->display[0] ? v->display : v->url;
    const char *title = v->wrong ? "Wrong user name or password" : "Sign in";
    char line[800];
    if (v->wrong)
        snprintf(line, sizeof line, "%s refused the user name or the password. Check them and try again.", who);
    else
        snprintf(line, sizeof line, "%s asks for a user name and a password.", who);
    SHEET("rm_auth", title, 460) {
        title_row(IC_LOCK, title, v->wrong ? L.danger : L.accent);
        body(line, L.muted);
        label("User name");
        BareBox ub = field_box(false);
        BareState fu = bare_input(S.user, sizeof S.user, .id = BARE_ID("rm_auth_user"), .style = &ub, .width = BARE_GROW,
                                  .caret = L.accent, .label = "User name");
        label("Password");
        BareBox pb = field_box(v->wrong);
        if (S.focus) {
            S.focus = false;
            bare_focus(S.user[0] ? BARE_ID("rm_auth_pw") : BARE_ID("rm_auth_user"));
        }
        BareState fp = bare_input(S.pw, sizeof S.pw, .id = BARE_ID("rm_auth_pw"), .style = &pb, .width = BARE_GROW,
                                  .caret = L.accent, .password = true, .label = "Password");
        if (fu.submitted) bare_focus(BARE_ID("rm_auth_pw"));
        check_row(BARE_ID("rm_auth_save"), "Remember the password in " W_KEYS, &S.save);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            bool cancel = ui_button(BARE_ID("rm_auth_cancel"), 0, "Cancel", true, false).clicked;
            bool ok = ui_button(BARE_ID("rm_auth_ok"), 0, v->wrong ? "Try again" : "Sign in", S.user[0] != 0, true).clicked ||
                      (fp.submitted && S.user[0]);
            if (cancel) sign_in_answer(false);
            else if (ok) sign_in_answer(true);
        }
    }
}

static void trust_sheet(RemoteView *v) {
    if (escape) { remoteview_trust(v, false); return; }
    const char *who = v->display[0] ? v->display : v->url;
    char line[900];
    const char *title;
    if (v->changed) {
        title = "The server's key changed";
        snprintf(line, sizeof line,
                 "%s sent a different key than before. Another computer might be between you and the server. "
                 "Do not continue unless the server's administrator told you that the key changed.", who);
    } else {
        title = "Unknown server";
        snprintf(line, sizeof line,
                 "This is your first connection to %s. Compare this fingerprint with the one from the server's "
                 "administrator.", who);
    }
    SHEET("rm_key", title, 500) {
        title_row(IC_WARN, title, v->changed ? L.danger : L.accent);
        body(line, L.muted);
        bare_row(.width = BARE_GROW, .padding = 10, .radius = L.liquid ? 12.0f : 4.0f, .color = L.field, .border = 1,
                 .border_color = v->changed ? L.danger : L.hairline,
                 .a11y = { .role = BARE_ROLE_TEXT, .label = "Fingerprint", .value = v->fingerprint }) {
            bare_text(v->fingerprint, .font = app.font, .size = 12.5f, .color = L.text);
        }
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            /* A changed key: Cancel is the primary button, so Enter does not trust it. */
            bool cancel = ui_button(BARE_ID("rm_key_cancel"), 0, "Cancel", true, v->changed).clicked;
            bool ok = ui_button(BARE_ID("rm_key_ok"), 0, v->changed ? "Trust the new key" : "Trust and connect", true,
                                !v->changed).clicked;
            if (cancel) remoteview_trust(v, false);
            else if (ok) remoteview_trust(v, true);
        }
    }
}

static void connect_sheet(void) {
    if (escape) { C.open = false; return; }
    SHEET("rm_connect", "Connect to a server", 520) {
        title_row(IC_NETWORK, "Connect to a server", L.accent);
        body("Enter the server address, for example sftp://me@example.com, ftps://example.com, "
             "davs://example.com/files, s3://example.com:9000/bucket or smb://server/share.", L.muted);
        BareBox box = field_box(C.error[0] != 0);
        if (C.focus) { C.focus = false; bare_focus(BARE_ID("rm_connect_url")); }
        BareState f = bare_input(C.url, sizeof C.url, .id = BARE_ID("rm_connect_url"), .style = &box, .width = BARE_GROW,
                                 .caret = L.accent, .label = "Address", .placeholder = "sftp://user@server");
        if (f.changed) C.error[0] = 0;
        if (C.error[0]) body(C.error, L.danger);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            bool cancel = ui_button(BARE_ID("rm_connect_cancel"), 0, "Cancel", true, false).clicked;
            bool ok = ui_button(BARE_ID("rm_connect_ok"), 0, "Connect", C.url[0] != 0, true).clicked ||
                      (f.submitted && C.url[0]);
            if (cancel) C.open = false;
            else if (ok && connect_to(C.url, C.error, sizeof C.error)) C.open = false;
        }
    }
}

void ui_remote_sheet(void) {
    static bool escape_was_down;   /* a focused field takes Esc's press: the key going down is what counts */
    bool escape_down = bare_key_down(BARE_KEY_ESCAPE);
    escape = escape_down && !escape_was_down;
    escape_was_down = escape_down;
    RemoteView *v = remoteview_asking();
    if (ui_net_sheet_open()) ui_net_sheet();
    else if (v && v->state == RV_ASK_AUTH && S.view == v) sign_in_sheet(v);
    else if (v && v->state == RV_ASK_TRUST) trust_sheet(v);
    else if (C.open) connect_sheet();
}

/* ---- the sidebar ----------------------------------------------------------------------------------------------- */

/* One device of the Devices list: its address ("mtp://pixel-7/") and name. */
static void device_row(int i, const char *url, const char *name, const char *here, Tab *t) {
    char base[1024];
    snprintf(base, sizeof base, "%s", url);
    size_t n = strlen(base);
    if (n && base[n - 1] == '/') base[n - 1] = 0;
    wchar_t root[ADDR_MAX];
    if (!rpath_join(base, "/", root, countof(root))) return;
    bool sel = strcmp(here, base) == 0;
    bare_row(.id = BARE_IDI("side_device", (uint32_t)i), .width = BARE_GROW, .height = L.side_row_h,
             .pad = { 0, 10, 0, 26 }, .gap = 10, .align = BARE_CENTER, .radius = L.liquid ? L.r_control : 4,
             .color = sel ? L.accent_soft : BARE_CLEAR, .hover = { .color = L.hover }, .focusable = true,
             .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = name, .selected = sel }, .animate = L.fast) {
        if (bare_this().clicked && t) {
            app_end_edit();
            tab_go(t, LOC_DIR, root, NULL);
        }
        ui_icon(0xE8EA, 14, L.muted);   /* CellPhone */
        bare_row(.width = BARE_GROW, .clip = true) {
            bare_text(name, .font = app.font, .size = L.font, .color = L.text, .nowrap = true, .ellipsis = true,
                      .shadow = L.text_shadow);
        }
    }
}

void ui_remote_side(void) {
    ui_net_side();
    Tab *t = active_tab();
    char here[1024] = "", inner[ADDR_MAX];
    if (t && t->remote && t->path) rpath_split(t->path, here, sizeof here, inner, sizeof inner);
    char devs[4096];
    plat_lock(&D.lock);
    memcpy(devs, D.text, sizeof devs);
    plat_unlock(&D.lock);
    int di = 0;
    for (char *line = devs, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        char *tab = strchr(line, '\t');
        if (!tab) continue;
        *tab = 0;
        device_row(di++, line, tab[1] ? tab + 1 : line, here, t);
    }
    int go = -1, drop = -1;
    for (int i = 0; i < recent_count; i++) {
        wchar_t root[ADDR_MAX];
        if (!rpath_join(recent[i], "/", root, countof(root))) continue;
        RemoteView *v = remoteview_of(root, false);
        const char *name = v && v->display[0] ? v->display : recent[i];
        if (name == recent[i]) {
            const char *s = strstr(name, "://");
            if (s) name = s + 3;
        }
        bool sel = strcmp(here, recent[i]) == 0;
        bool bad = v && v->state == RV_FAILED;
        bare_row(.id = BARE_IDI("side_remote", (uint32_t)i), .width = BARE_GROW, .height = L.side_row_h,
                 .pad = { 0, 10, 0, 26 }, .gap = 10, .align = BARE_CENTER, .radius = L.liquid ? L.r_control : 4,
                 .color = sel ? L.accent_soft : BARE_CLEAR, .hover = { .color = L.hover }, .focusable = true,
                 .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = name, .selected = sel }, .animate = L.fast) {
            BareState rs = bare_this();
            if (rs.clicked) go = i;
            ui_icon(bad ? IC_WARN : IC_NETWORK, 14, bad ? L.danger : L.muted);
            bare_row(.width = BARE_GROW, .clip = true) {
                bare_text(name, .font = app.font, .size = L.font, .color = L.text, .nowrap = true, .ellipsis = true,
                          .shadow = L.text_shadow);
            }
            if (v && v->offline) bare_text("offline", .font = app.font, .size = 11, .color = L.faint, .nowrap = true);
            bare_stack(.id = BARE_IDI("side_remote_x", (uint32_t)i), .width = 20, .height = 20,
                       .radius = L.liquid ? 10.0f : 4.0f, .align = BARE_CENTER,
                       .a11y = { .role = BARE_ROLE_BUTTON, .label = "Remove from the sidebar" },
                       .opacity = rs.hovered ? 1.0f : BARE_ZERO, .hover = { .color = L.hover },
                       .press = { .scale = 0.85f }, .animate = L.fast) {
                if (bare_this().clicked) drop = i;
                ui_icon(IC_CLOSE, 9, L.muted);
            }
        }
    }
    if (drop >= 0) {
        forget_recent(drop);   /* the saved password stays: the location is only out of the list */
    } else if (go >= 0 && t) {
        wchar_t root[ADDR_MAX];
        if (rpath_join(recent[go], "/", root, countof(root))) {
            RemoteView *v = remoteview_of(root, false);
            app_end_edit();
            tab_go(t, LOC_DIR, root, NULL);
            if (v && (v->state == RV_FAILED || v->cancelled)) remoteview_retry(v);
        }
    }
    bare_row(.id = BARE_ID("side_connect"), .width = BARE_GROW, .height = L.side_row_h, .pad = { 0, 10, 0, 26 },
             .gap = 10, .align = BARE_CENTER, .radius = L.liquid ? L.r_control : 4, .hover = { .color = L.hover },
             .focusable = true, .a11y = { .role = BARE_ROLE_BUTTON, .label = "Connect to a server" }, .animate = L.fast) {
        if (bare_this().clicked) ui_cmd(UC_CONNECT, t);
        ui_icon(IC_ADD, 14, L.muted);
        bare_text("Connect to a server\xE2\x80\xA6", .font = app.font, .size = L.font, .color = L.muted, .nowrap = true,
                  .shadow = L.text_shadow);
    }
}
