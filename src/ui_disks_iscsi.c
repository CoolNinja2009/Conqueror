/* ui_disks_iscsi.c: the sheet "Network disks (iSCSI)" (docs/plans/m24-disk-suite.md, feature 210). The work with rights is the request `iscsi` of the
 * session: plat/win/disks_iscsi.c on Windows, disk/src/write/iscsi.rs on Linux. The words are in docs/notes/m24-disks-wording.md.
 *
 * The password of a server is only in this sheet and in its one request. Both go to zero after the use. */
#include "ui_disks_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disks_hist.h"
#include "ui_commands.h"
#include "util.h"

#define text(...) dk_text(__VA_ARGS__)
#define para(...) dk_para(__VA_ARGS__)
#define EACH(x, list) for (const JsonNode *x = (list) ? (list)->child : NULL; x; x = x->next)

typedef enum Step { I_NONE = 0, I_RIGHTS, I_WORK, I_LIST, I_CONNECT, I_SURE } Step;
typedef enum Work { K_LIST = 0, K_FIND, K_FORGET, K_CONNECT, K_DISCONNECT } Work;
static const char *const words[] = { "list", "find", "forget", "connect", "disconnect" };

static struct {
    Step step;
    Work work;
    DiskRead *have, *read;                                 /* have: the last list */
    DiskReadInfo i;
    char server[280], address[256], target[228], user[224], pass[64], error[400];
    int port;
    int64_t log;
    bool start, chap, focus;
} S;

static void wipe(void *p, size_t n) { volatile char *v = p; while (n--) *v++ = 0; }
static const char *str(const JsonNode *o, const char *k) { const char *s = json_get_str(o, k); return s ? s : ""; }
static bool yes(const JsonNode *o, const char *k) { const JsonNode *n = json_get(o, k); return n && n->type == JSON_TRUE; }
static const JsonNode *list_of(const char *key) { return S.have ? json_get(disk_read_result(S.have), key) : NULL; }
static void read_end(void) { disk_read_free(S.read); S.read = NULL; }
static void all_free(void) { read_end(); disk_read_free(S.have); wipe(&S, sizeof S); }

static void send(Work k) {
    char *q[4] = { image_quote(S.address), image_quote(S.target), image_quote(S.user), image_quote(S.pass) }, *t = malloc(4000);
    int n = 0;
    S.error[0] = 0;
    read_end();
    if (t && q[0] && q[1] && q[2] && q[3]) {
        n = snprintf(t, 4000, "{\"do\":\"%s\"", words[k]);
        if (k == K_FIND || k == K_FORGET || k == K_CONNECT) n += snprintf(t + n, 4000 - (size_t)n, ",\"address\":%s,\"port\":%d", q[0], S.port);
        if (k == K_CONNECT || k == K_DISCONNECT) n += snprintf(t + n, 4000 - (size_t)n, ",\"target\":%s", q[1]);
        if (k == K_CONNECT) n += snprintf(t + n, 4000 - (size_t)n, ",\"start\":%s", S.start ? "true" : "false");
        if (k == K_CONNECT && S.chap) n += snprintf(t + n, 4000 - (size_t)n, ",\"user\":%s,\"secret\":%s", q[2], q[3]);
        snprintf(t + n, 4000 - (size_t)n, "}");
        S.read = dk_read("iscsi", NULL, NULL, t, true);
    }
    if (t) wipe(t, 4000);
    free(t);
    for (int i = 0; i < 4; i++) { if (q[i]) wipe(q[i], strlen(q[i])); free(q[i]); }
    S.work = k;
    if (S.read && k >= K_CONNECT) S.log = disks_hist_job_begin(S.target, k == K_CONNECT ? "Connect a network disk" : "Disconnect a network disk", S.address);      /* no name and no password */
    if (S.read) S.step = I_WORK;
    else snprintf(S.error, sizeof S.error, "Couldn't start. Nothing changed.");
}

static const char *fail_text(void) {
    const char *c = S.i.code;
    if (!strcmp(c, "password")) return "The server didn't accept the sign-in. Check the name and the password.";
    if (!strcmp(c, "weak")) return "The password needs 12 to 16 letters, digits or signs.";
    if (!strcmp(c, "network")) return "The server didn't answer. Check the address, and that the server is on.";
    if (!strcmp(c, "changed")) return "The list changed in the meantime. Search the server again.";
    if (!strcmp(c, "in_use")) return "An app uses a file on this disk. Close it, then try again.";
    if (!strcmp(c, "system")) return "The running system uses this disk, so it stays connected.";
    if (!strcmp(c, "cancelled")) return "Nothing changed, because the system didn't get your permission.";
    if (!strcmp(c, "busy")) return "Another disk job is running. Wait until it finishes.";
    if (!strcmp(c, "denied")) return "The system didn't allow the change.";
    if (!strcmp(c, "protocol")) return "Enter a name or an address, for example nas.local or 192.168.1.20.";
#ifdef _WIN32
    if (!strcmp(c, "service")) return "The iSCSI service of Windows doesn't start.";
    if (!strcmp(c, "unsupported")) return "Network disks aren't available on this PC.";
#else
    if (!strcmp(c, "service")) return "The iSCSI service (iscsid) doesn't run. Start it, then try again.";
    if (!strcmp(c, "unsupported")) return "Install open-iscsi to use network disks.";
#endif
    return "The system didn't take the change.";
}

void dk_net_frame(void) {
    if (!S.read) return;
    disk_read_info(S.read, &S.i);
    if (S.i.state < DISK_READ_DONE) return;
    bool done = S.i.state == DISK_READ_DONE;
    S.step = I_LIST;
    if (done) {
        const JsonNode *all = json_get(disk_read_result(S.read), "targets");
        if (S.work == K_CONNECT) app_toast("The disk is connected. It shows in Disks.");
        if (S.work == K_DISCONNECT) app_toast("The disk is disconnected.");
        if (S.work == K_FIND && all && !all->count) snprintf(S.error, sizeof S.error, "The server has no disk for this PC.");
        disk_read_free(S.have);
        S.have = S.read;
        S.read = NULL;
    } else {
        snprintf(S.error, sizeof S.error, "%s", fail_text());
        if (S.work == K_CONNECT) { S.step = I_CONNECT; S.focus = true; }
        read_end();
    }
    if (S.log) disks_hist_job_end(S.log, done ? "done" : "failed", S.error);
    S.log = 0;
    if (done || S.work != K_CONNECT) wipe(S.pass, sizeof S.pass);
    if (S.work >= K_CONNECT) dk_refresh();
    if (!done && S.work == K_DISCONNECT && dk_write_rights()) {                       /* a part of the change can be there: the disk doesn't connect at each start any more */
        char error[sizeof S.error];
        snprintf(error, sizeof error, "%s", S.error);
        send(K_LIST);
        snprintf(S.error, sizeof S.error, "%s", error);
    }
}

/* "nas.local", "192.168.1.20:3260", "[fe80::1]:3260" */
static bool server_read(void) {
    char t[sizeof S.server];
    const char *s = S.server;
    while (*s == ' ') s++;
    snprintf(t, sizeof t, "%s", s);
    for (size_t n = strlen(t); n && t[n - 1] == ' '; n--) t[n - 1] = 0;
    char *host = t, *port = NULL, *end = strchr(t, ']');
    if (t[0] == '[' && end) { host = t + 1; *end = 0; if (end[1] == ':') port = end + 2; }
    else if (strchr(t, ':') && strchr(t, ':') == strrchr(t, ':')) { port = strchr(t, ':'); *port++ = 0; }
    int n = port ? atoi(port) : 3260;
    if (!host[0] || strlen(host) >= sizeof S.address || n < 1 || n > 65535) return false;
    snprintf(S.address, sizeof S.address, "%s", host);
    S.port = n;
    return true;
}
static void search(void) {
    if (server_read()) send(K_FIND);
    else snprintf(S.error, sizeof S.error, "Enter a name or an address, for example nas.local or 192.168.1.20.");
}

static bool field(const char *id, const char *name, char *buf, size_t cap, const char *hint, bool hide) {
    bool sent = false;
    BareBox b = dk_field_box();
    bare_column(.width = BARE_GROW, .gap = 5) {
        dk_label(name);
        if (S.focus) { S.focus = false; bare_focus(bare_id(id)); }
        BareState f = bare_input(buf, cap, .id = bare_id(id), .style = &b, .width = BARE_GROW, .caret = L.accent, .label = name, .placeholder = hint, .password = hide);
        if (f.changed) S.error[0] = 0;
        sent = f.submitted;
    }
    return sent;
}
/* The part of the name that a person gave: "iqn.2005-10.org.nas:photos" gives "photos". */
static const char *short_name(const char *s) { const char *c = strrchr(s, ':'); return c && c[1] ? c + 1 : s; }

static Work list_step(const JsonNode **on) {
    Work hit = K_LIST;
    const JsonNode *targets = list_of("targets");
    float most = app.win.y > 520 ? app.win.y - 360 : 160;
    int i = 0;
    bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_END) {
        if (field("ni_server", "Server", S.server, sizeof S.server, "nas.local", false)) hit = K_FIND;
        if (ui_button(BARE_ID("ni_find"), 0, "Search", S.server[0] != 0, true).clicked) hit = K_FIND;
    }
    if (!targets || !targets->count) para("A server or a NAS can give this PC a disk over the network. Search a server to see its disks.", L.muted);
    bare_column(.id = BARE_ID("ni_list"), .width = BARE_GROW, .max_height = most, .scroll = BARE_SCROLL_Y, .gap = 6) EACH(t, targets) {
        const char *name = str(t, "name");
        const JsonNode *disks = json_get(t, "disks");
        bool linked = yes(t, "connected");
        char line[500], more[200] = "";
        if (disks && disks->count) {
            char size[32];
            disk_size_text((uint64_t)json_get_num(json_at(disks, 0), "size", 0), size, sizeof size);
            if (disks->count > 1) snprintf(more, sizeof more, "%s%d disks", DOT, disks->count);
            else snprintf(more, sizeof more, "%s%s", DOT, size);
        }
        snprintf(line, sizeof line, "%s%s%s%s%s", linked ? "Connected" : "Not connected", more, yes(t, "start") ? DOT "At each start" : "", str(t, "address")[0] ? DOT : "", str(t, "address"));
        bare_row(.width = BARE_GROW, .padding = 10, .gap = 10, .align = BARE_CENTER, .radius = L.liquid ? 12.0f : 4.0f, .color = L.field, .a11y = { .role = BARE_ROLE_GROUP, .label = name }) {
            ui_icon(IC_DRIVE, 15, linked ? L.accent : L.muted);
            bare_column(.width = BARE_GROW, .gap = 1, .clip = true) { text(short_name(name), L.font, L.text, true); text(line, 12, L.muted, false); text(name, 11.5f, L.faint, false); }
            char all[300];
            snprintf(all, sizeof all, "%s, %s", linked ? "Disconnect" : "Connect", short_name(name));
            if (dk_chip(BARE_IDI("ni_t", (uint32_t)i), linked ? "Disconnect" ELL : "Connect" ELL, all, false, !linked || !yes(t, "system"), 0)) { hit = linked ? K_DISCONNECT : K_CONNECT; *on = t; }
        }
        i++;
    }
    i = 0;
    EACH(p, list_of("portals")) if (i < 6) bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
        char line[340];
        snprintf(line, sizeof line, "Server %s", str(p, "address"));
        bare_row(.width = BARE_GROW, .clip = true) text(line, 12, L.muted, false);
        if (dk_chip(BARE_IDI("ni_p", (uint32_t)i), "Remove from the list", line, false, true, 0)) { hit = K_FORGET; *on = p; }
        i++;
    }
    return hit;
}

void dk_net_sheet(bool esc) {
    Step now = S.step;
    Work hit = K_LIST;
    const JsonNode *on = NULL;
    bool close = false, back = false, go = false, writes = now == I_WORK && S.work >= K_CONNECT;
    const char *title = now == I_CONNECT ? "Connect a disk" : now == I_SURE ? "Disconnect a disk" : "Network disks (iSCSI)";
    if (esc) { if (now == I_CONNECT || now == I_SURE) back = true; else if (!writes) close = true; }
    SHEET("ni_sheet", title, 600) {
        bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
            ui_icon(IC_LINK, 18, L.accent);
            bare_row(.width = BARE_GROW, .clip = true) text(title, 17, L.text, true);
            bare_row(.pad = { 4, 10, 4, 10 }, .radius = L.liquid ? 11.0f : 4.0f, .color = dk_alpha(L.warn, L.dark ? 40 : 50), .border = app.high_contrast ? 1.0f : 0, .border_color = L.warn)
                text("Experimental", 11.5f, L.text, true);
        }
        if (now == I_RIGHTS) {
            para("A server or a NAS can give this PC a disk over the network. The PC uses it as its own disk, so you can set it up, format it and make backups to it.", L.text);
            para(T_ASK_RIGHTS, L.muted);
        } else if (now == I_WORK) dk_tank(0, S.work == K_LIST ? "Reading the network disks" : S.work == K_FIND ? "Searching" : S.work == K_CONNECT ? "Connecting" : S.work == K_DISCONNECT ? "Disconnecting" : "Saving", "", "");
        else if (now == I_LIST) hit = list_step(&on);
        else if (now == I_CONNECT) {
            para(short_name(S.target), L.text);
            dk_check(BARE_ID("ni_start"), "Connect it at each start of the PC", &S.start);
            bool was = S.chap;
            dk_check(BARE_ID("ni_chap"), "The server asks for a password (CHAP)", &S.chap);
            if (S.chap && !was) S.focus = true;
            if (S.chap) {
                field("ni_user", "Name", S.user, sizeof S.user, "", false);
                if (field("ni_pass", "Password", S.pass, sizeof S.pass, "", true)) go = true;
                if (S.start) para("The system keeps this password, so it can connect the disk at each start. Conqueror doesn't save it.", L.muted);
            }
            para("Connect a disk to only one PC at a time. Two PCs that write to one disk damage its files.", L.warn);
        } else {
            char t[500];
            snprintf(t, sizeof t, "Close the files on %s first. A file that an app writes now can be damaged.", short_name(S.target));
            para(t, L.text);
            para("The files stay on the server. The disk doesn't connect at the next start.", L.muted);
        }
        if (S.error[0] && now != I_WORK) bare_row(.width = BARE_GROW, .gap = 9) { ui_icon(IC_WARN, 14, L.danger); bare_row(.width = BARE_GROW) para(S.error, L.danger); }
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            bare_box(.width = BARE_GROW, .height = 1);
            if (now == I_RIGHTS) {
                if (ui_button(BARE_ID("ni_cancel"), 0, "Cancel", true, false).clicked) close = true;
                if (dk_start_button(BARE_ID("ni_rights"), "Continue", false, true)) go = true;
            } else if (now == I_LIST) { if (ui_button(BARE_ID("ni_close"), 0, "Close", true, false).clicked) close = true; }
            else if (now == I_CONNECT || now == I_SURE) {
                bool full = now == I_SURE || !S.chap || (S.user[0] && S.pass[0]);
                if (ui_button(BARE_ID("ni_back"), 0, "Cancel", true, false).clicked) back = true;
                if (dk_start_button(BARE_ID("ni_go"), now == I_SURE ? "Disconnect" : "Connect", false, full)) go = true;
                go = go && full;
            } else if (!writes && ui_button(BARE_ID("ni_stop"), 0, "Cancel", true, false).clicked) close = true;
        }
    }
    if (close) all_free();
    else if (back) { S.step = I_LIST; S.error[0] = 0; wipe(S.pass, sizeof S.pass); }
    else if (go) send(now == I_RIGHTS ? K_LIST : now == I_SURE ? K_DISCONNECT : K_CONNECT);
    else if (hit == K_FIND) search();
    else if (hit == K_FORGET) { snprintf(S.address, sizeof S.address, "%s", str(on, "address")); S.port = (int)json_get_num(on, "port", 3260); send(K_FORGET); }
    else if (hit == K_CONNECT || hit == K_DISCONNECT) {
        snprintf(S.target, sizeof S.target, "%s", str(on, "name"));
        snprintf(S.address, sizeof S.address, "%s", str(on, "address"));
        S.port = (int)json_get_num(on, "port", 3260);
        S.start = S.chap = false;
        S.error[0] = S.user[0] = 0;
        S.step = hit == K_CONNECT ? I_CONNECT : I_SURE;
    }
}

bool dk_net_open(void) { return S.step != I_NONE; }
bool dk_net_runs(void) { return S.step == I_WORK && S.work >= K_CONNECT; }
bool dk_net_cmd(int cmd) {
    if (cmd != UC_DISKS_ISCSI) return false;
    if (dk_net_runs()) return true;
    if (dk_change_open()) { app_toast("Another disk job is running. Wait until it finishes."); return true; }
    all_free();
    S.step = I_RIGHTS;
    S.focus = true;
    if (dk_write_rights()) send(K_LIST);
    return true;
}
void dk_net_quit(void) { all_free(); }
