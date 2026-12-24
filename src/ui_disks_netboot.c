/* ui_disks_netboot.c: "Start PCs over the network" (docs/plans/m24-disk-suite.md, feature 272): a server for the rescue system of a
 * rescue image and for one disk image. ConquerorRemote does the work (remote/src/netboot/); the model of its answers is
 * netboot_view.c, and the protocol is in docs/notes/netboot-protocol.md. The server runs only while this sheet is open. */
#include "ui_disks_int.h"

#ifdef _WIN32
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "netboot_view.h"
#include "remote.h"
#include "shell.h"
#include "ui_commands.h"
#include "util.h"
#include "plat/plat_sync.h"
#include "plat/plat_time.h"

#define text(...) dk_text(__VA_ARGS__)
#define para(...) dk_para(__VA_ARGS__)

enum { OP_ADAPTERS = 0, OP_START, OP_STATUS, OP_CODE, OP_STOP, OP_NONE = -1 };

/* The calls of ConquerorRemote block, so one worker makes them. lock guards all of W. */
static struct {
    PlatLock lock;
    PlatCond cond;
    PlatThread *thread;
    int want;                   /* the next request, OP_NONE: none */
    char a[64], b[2048], c[2048];
    bool poll;                  /* ask for the status each second */
    bool stop;                  /* stop the server, before all other requests */
    int done;                   /* the request of the answer, OP_NONE: the UI took it */
    char answer[8192];
    char error[300];
} W = { PLAT_LOCK_INIT, PLAT_COND_INIT, NULL, OP_NONE };

static struct {
    bool open, busy;
    NetbootAdapters adapters;
    NetbootStatus status;
    int adapter;
    char rescue[2048], image[2048], code[16], error[300];
} S;

static unsigned worker(void *arg) {
    static char a[64], b[2048], c[2048], out[8192];
    (void)arg;
    plat_lock(&W.lock);
    for (;;) {
        if (!W.stop && W.want == OP_NONE) plat_cond_wait(&W.cond, &W.lock, 1000);
        int op = W.stop ? OP_STOP : W.want;
        if (op == OP_NONE) {
            if (!W.poll || W.done != OP_NONE) continue;
            op = OP_STATUS;
        }
        if (op == OP_STOP) W.stop = false;
        else W.want = OP_NONE;
        memcpy(a, W.a, sizeof a);
        memcpy(b, W.b, sizeof b);
        memcpy(c, W.c, sizeof c);
        plat_unlock(&W.lock);
        RemoteError err = { 0 };
        out[0] = 0;
        int rc = remote_netboot(op, a, b, c, out, sizeof out, &err);
        plat_lock(&W.lock);
        if (op == OP_STOP || W.stop || W.want != OP_NONE) continue;      /* the user asked for something newer */
        W.done = op;
        snprintf(W.answer, sizeof W.answer, "%s", rc == REMOTE_OK ? out : "");
        snprintf(W.error, sizeof W.error, "%s", rc == REMOTE_OK ? "" : err.message);
        app_wake();
    }
    return 0;
}

static bool ask(int op, const char *a, const char *b, const char *c) {
    if (!W.thread) W.thread = plat_thread_start(worker, NULL);
    if (!W.thread) return false;
    plat_lock(&W.lock);
    W.done = OP_NONE;
    /* A stop has its own flag, so a later request can't take its place. */
    if (op == OP_STOP) W.stop = true, W.want = OP_NONE, W.poll = false;
    else W.want = op;
    snprintf(W.a, sizeof W.a, "%s", a);
    snprintf(W.b, sizeof W.b, "%s", b);
    snprintf(W.c, sizeof W.c, "%s", c);
    plat_cond_wake(&W.cond);
    plat_unlock(&W.lock);
    return true;
}

/* Takes the answer of the worker into S. */
static void take(void) {
    plat_lock(&W.lock);
    int op = W.done;
    if (op != OP_NONE) {
        W.done = OP_NONE;
        if (op != OP_STATUS) S.busy = false;
        if (W.error[0]) {
            snprintf(S.error, sizeof S.error, "%s", W.error);
            if (op == OP_STATUS) memset(&S.status, 0, sizeof S.status), W.poll = false;
        } else if (op == OP_ADAPTERS) {
            netboot_adapters(W.answer, &S.adapters);
            S.adapter = -1;
            for (int i = 0; i < S.adapters.n && S.adapter < 0; i++) if (S.adapters.a[i].usable) S.adapter = i;
        } else {
            netboot_status(W.answer, &S.status);
            W.poll = S.status.on;
            if (op != OP_STATUS) S.error[0] = 0;
            if (op == OP_CODE) S.code[0] = 0;
        }
    }
    plat_unlock(&W.lock);
}

static void close_sheet(void) {
    if (!dk_sample() && W.thread) ask(OP_STOP, "", "", "");
    memset(&S, 0, sizeof S);
}

static void pick(const wchar_t *title, char *out, size_t cap) {
    wchar_t **v = NULL;
    int n = shell_pick_files(NULL, title, &v);
    if (n > 0) u8_from_w(out, (int)cap, v[0], -1);
    for (int i = 0; i < n; i++) free(v[i]);
    free(v);
}

static void file_row(const char *id, const char *name, char *path, size_t cap, const wchar_t *title, const char *none, bool clear) {
    bare_column(.width = BARE_GROW, .gap = 5) {
        dk_label(name);
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            bare_row(.width = BARE_GROW, .clip = true) text(path[0] ? path : none, L.font, path[0] ? L.text : L.muted, false);
            if (clear && path[0] && ui_button(bare_id_index(id, 1), 0, "Remove", true, false).clicked) path[0] = 0;
            if (ui_button(bare_id(id), 0, "Choose" ELL, true, false).clicked) pick(title, path, cap);
        }
    }
}

static void form(void) {
    para("PCs on your network can start the Conqueror rescue system from this PC, without a stick. Each PC must start with UEFI and have the network start on.", L.text);
    dk_label("Network");
    bare_column(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Network" })
        for (int i = 0; i < S.adapters.n; i++) {
            const NetbootAdapter *a = &S.adapters.a[i];
            char note[120];
            snprintf(note, sizeof note, "%s%s", a->ip, a->usable ? "" : "  -  not a private network");
            if (dk_choice(BARE_IDI("dn_net", (uint32_t)i), 0xE839, a->name, note, i == S.adapter, a->usable)) S.adapter = i;
        }
    if (!S.busy && !S.adapters.n) para("This PC has no network connection.", L.muted);
    file_row("dn_rescue", "Rescue image", S.rescue, sizeof S.rescue, L"Choose the Conqueror rescue image", "Not chosen", false);
    file_row("dn_image", "Disk image for the PCs (optional)", S.image, sizeof S.image, L"Choose the disk image", "None", true);
    if (S.image[0]) para("An image can have private data. A PC gets it only after you enter the code that this PC shows.", L.muted);
    para("If Windows asks, let ConquerorRemote receive on private networks only. Your router stays as it is: this PC gives out no addresses.", L.muted);
}

static void running(void) {
    char line[300];
    snprintf(line, sizeof line, "The server is on at %s. Start a PC and choose the network start in its firmware menu.", S.status.ip);
    para(line, L.text);
    if (!S.status.n) para("No PC has asked yet.", L.muted);
    float most = app.win.y - 420;
    bare_column(.id = BARE_ID("dn_pcs"), .width = BARE_GROW, .gap = 3, .max_height = most < 120 ? 120 : most, .scroll = BARE_SCROLL_Y, .a11y = { .role = BARE_ROLE_LIST, .label = "PCs that asked" })
        for (int i = 0; i < S.status.n; i++) {
            const NetbootPc *p = &S.status.pc[i];
            char size[40] = "", name[200];
            if (p->sent) disk_size_text(p->sent, size, sizeof size);
            const char *who = p->ip[0] ? p->ip : p->mac;
            snprintf(name, sizeof name, "%s, %s %s", who, netboot_pc_text(p->state), size);
            bare_row(.id = BARE_IDI("dn_pc", (uint32_t)i), .width = BARE_GROW, .pad = { 6, 12, 6, 12 }, .gap = 10, .align = BARE_CENTER, .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = name, .index = i + 1, .count = S.status.n }) {
                bare_row(.width = 130, .clip = true) text(who, L.font, L.text, false);
                bare_row(.width = BARE_GROW, .clip = true) text(netboot_pc_text(p->state), L.font, p->state == NB_PC_ASK ? L.accent : L.muted, false);
                text(size, 12, L.muted, false);
            }
        }
    if (S.status.image[0]) {
        BareBox b = dk_field_box();
        bare_column(.width = BARE_GROW, .gap = 5) {
            dk_label("Code that the PC shows");
            bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
                bare_input(S.code, sizeof S.code, .id = BARE_ID("dn_code"), .style = &b, .width = 180, .caret = L.accent, .label = "Code that the PC shows");
                if (ui_button(BARE_ID("dn_allow"), 0, "Allow", netboot_code_ok(S.code) && !S.busy, false).clicked) { S.busy = true; ask(OP_CODE, S.code, "", ""); }
            }
        }
    }
}

void dk_netboot_sheet(bool esc) {
    bool close = false;
    if (!dk_sample()) take();
    if (esc && !S.status.on) { close_sheet(); return; }
    SHEET("dn_sheet", "Start PCs over the network", 620) {
        bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
            ui_icon(IC_PLAY, 18, L.accent);
            bare_row(.width = BARE_GROW, .clip = true) text("Start PCs over the network", 17, L.text, true);
            bare_row(.pad = { 4, 10, 4, 10 }, .radius = L.liquid ? 11.0f : 4.0f, .color = dk_alpha(L.warn, L.dark ? 40 : 50), .border = app.high_contrast ? 1.0f : 0, .border_color = L.warn)
                text("Experimental", 11.5f, L.text, true);
        }
        if (S.status.on) running(); else form();
        if (S.error[0]) bare_row(.width = BARE_GROW, .gap = 9) { ui_icon(IC_WARN, 14, L.danger); bare_row(.width = BARE_GROW) para(S.error, L.danger); }
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            bare_box(.width = BARE_GROW, .height = 1);
            if (S.status.on) {
                if (ui_button(BARE_ID("dn_stop"), 0, "Stop the server", true, false).clicked) close = true;
            } else {
                if (ui_button(BARE_ID("dn_close"), 0, "Close", true, false).clicked) close = true;
                bool ready = !S.busy && S.adapter >= 0 && S.adapter < S.adapters.n && S.rescue[0];
                if (dk_start_button(BARE_ID("dn_start"), S.busy ? "Wait" ELL : "Start the server", false, ready)) {
                    S.busy = true;
                    S.error[0] = 0;
                    ask(OP_START, S.adapters.a[S.adapter].ip, S.rescue, S.image);
                }
            }
        }
    }
    if (close) close_sheet();
}

bool dk_netboot_open(void) { return S.open; }

bool dk_netboot_cmd(int cmd) {
    if (cmd != UC_DISKS_NETBOOT) return false;
    if (S.open) return true;
    memset(&S, 0, sizeof S);
    S.open = true;
    S.adapter = -1;
    if (dk_sample()) {
        netboot_adapters("192.168.1.20\t1\tEthernet\n10.8.0.2\t0\tCafe Wi-Fi\n", &S.adapters);
        S.adapter = 0;
        if (cmd == UC_DISKS_NETBOOT && getenv("CONQUEROR_NETBOOT_ON")) {
            netboot_status("on\t192.168.1.20\t50412\tOffice_PC.cqimg\npc\t192.168.1.31\t3c:52:82:11:0a:41\tload\t48234496\npc\t192.168.1.32\t3c:52:82:11:0a:77\task\t0\n", &S.status);
        } else snprintf(S.rescue, sizeof S.rescue, "conqueror-rescue-x86_64.img");
    } else {
        S.busy = ask(OP_ADAPTERS, "", "", "");
        if (!S.busy) S.open = false;
    }
    return true;
}

void dk_netboot_tiles(float w, int cols) {
    (void)cols;
    bare_row(.width = BARE_GROW, .gap = 8)
        if (dk_tile(BARE_ID("dn_tile"), IC_PLAY, "Start PCs over the network", "The rescue system without a stick", NULL, false, w)) ui_cmd(UC_DISKS_NETBOOT, active_tab());
}
#else
bool dk_netboot_open(void) { return false; }
bool dk_netboot_cmd(int cmd) { (void)cmd; return false; }
void dk_netboot_sheet(bool esc) { (void)esc; }
void dk_netboot_tiles(float w, int cols) { (void)w; (void)cols; }
#endif
