/* disks_iscsi.c: disks of a server in the network (iSCSI), the request `iscsi` (docs/notes/disks-read-protocol.md). ConquerorAdmin.exe only.
 *
 * The initiator of Windows does the work. A CHAP password goes only to its method Connect. No answer, no error text and no log has it. The disk
 * of a server becomes a usual disk of the PC, so the disconnect looks first if the running Windows uses it. */
#include "win.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disks_wmi.h"

/* ---- the request ------------------------------------------------------------------------------------------------------------ */

static bool letters(const char *s, const char *more) {
    for (; *s; s++) if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || strchr(more, *s))) return false;
    return true;
}
static bool address_ok(const char *s) {      /* a name, an IPv4 address or an IPv6 address */
    size_t n = s ? strlen(s) : 0;
    if (!n || n > 253 || s[0] == '-' || s[0] == '.' || s[n - 1] == '-') return false;
    return strchr(s, ':') ? n < 46 && !s[strspn(s, "0123456789abcdefABCDEF:.")] : letters(s, "-.");
}
static bool target_ok(const char *s) {
    size_t n = s ? strlen(s) : 0;
    return n > 4 && n <= 223 && (!strncmp(s, "iqn.", 4) || !strncmp(s, "eui.", 4) || !strncmp(s, "naa.", 4)) && letters(s, "-.:");
}

bool wd_net_read(const JsonNode *a, WdNet *n, WdErr *e) {
    static const struct { const char *word; WdNetDo what; const char *keys; } all[] = {
        { "list", WD_NET_LIST, "" }, { "find", WD_NET_FIND, " address port " }, { "forget", WD_NET_FORGET, " address port " },
        { "connect", WD_NET_CONNECT, " address port target user secret start " }, { "disconnect", WD_NET_DISCONNECT, " target " },
    };
    const char *word = json_get_str(a, "do"), *address = json_get_str(a, "address"), *target = json_get_str(a, "target"), *user = json_get_str(a, "user"), *secret = json_get_str(a, "secret");
    const JsonNode *start = json_get(a, "start");
    int k = -1;
    memset(n, 0, sizeof *n);
    for (int i = 0; word && i < (int)(sizeof all / sizeof *all); i++) if (!strcmp(all[i].word, word)) k = i;
    if (k < 0) return wd_fail(e, "protocol", "The request isn't known.");
    n->what = all[k].what;
    for (const JsonNode *x = a->child; x; x = x->next) {
        char key[40];
        snprintf(key, sizeof key, " %s ", x->key ? x->key : "");
        if (strcmp(key, " do ") && !strstr(all[k].keys, key)) return wd_fail(e, "protocol", "The request has an unknown member.");
    }
    if (strstr(all[k].keys, " address ")) {
        double port = json_get_num(a, "port", 3260);
        if (!address_ok(address)) return wd_fail(e, "protocol", "The address isn't valid.");
        if (port < 1 || port > 65535 || port != (int)port) return wd_fail(e, "protocol", "The port isn't valid.");
        snprintf(n->address, sizeof n->address, "%s", address);
        n->port = (int)port;
    }
    if (strstr(all[k].keys, " target ")) {
        if (!target_ok(target)) return wd_fail(e, "protocol", "The name of the target isn't valid.");
        snprintf(n->target, sizeof n->target, "%s", target);
    }
    if ((json_get(a, "user") || json_get(a, "secret")) && (!user || !secret || !*user || strlen(user) >= sizeof n->user)) return wd_fail(e, "protocol", "The sign-in isn't complete.");
    if (secret) {
        size_t len = strlen(secret);                                /* the rule of the initiator of Windows */
        if (len < 12 || len > 16) return wd_fail(e, "weak", "A CHAP password has 12 to 16 characters.");
        for (const char *p = secret; *p; p++) if ((unsigned char)*p < 0x20 || (unsigned char)*p > 0x7E) return wd_fail(e, "weak", "A CHAP password has only letters, digits and signs of ASCII.");
        for (const char *p = user; *p; p++) if ((unsigned char)*p < 0x20) return wd_fail(e, "protocol", "The name isn't valid.");
        snprintf(n->user, sizeof n->user, "%s", user);
        snprintf(n->secret, sizeof n->secret, "%s", secret);
    }
    if (start && start->type != JSON_TRUE && start->type != JSON_FALSE) return wd_fail(e, "protocol", "The value isn't valid.");
    n->start = start && start->type == JSON_TRUE;
    return true;
}

/* ---- the work ------------------------------------------------------------------------------------------------------------------ */

#define EACH(x, list) for (const JsonNode *x = (list) ? (list)->child : NULL; x; x = x->next)
static const char *str(const JsonNode *o, const char *key) { const char *s = json_get_str(o, key); return s ? s : ""; }
static bool yes(const JsonNode *o, const char *key) { const JsonNode *n = json_get(o, key); return n && n->type == JSON_TRUE; }
static bool not_no(const JsonNode *o, const char *key) { const JsonNode *n = json_get(o, key); return !n || n->type != JSON_FALSE; }      /* also when Windows doesn't tell it */
static int num(const JsonNode *o, const char *key) { return (int)json_get_num(o, key, -1); }

typedef struct Now { JsonNode *portals, *targets, *sessions, *used, *win, *via; } Now;
static void drop(Now *n) {
    JsonNode **all[] = { &n->portals, &n->targets, &n->sessions, &n->used, &n->win, &n->via };
    for (int i = 0; i < 6; i++) { json_free(*all[i]); *all[i] = NULL; }
}
static bool failed(WdErr *e, const char *what, uint32_t r) {
    switch (r) {
    case 0xEFFF0009: case 0xEFFF000A: case 0xEFFF0028: case 0xEFFF002A: case 0xEFFF0034: return wd_fail(e, "password", "The server refused the sign-in (0x%08x).", r);
    case 0xEFFF0048: case 0xAFFF0048: case 0xEFFF004A: case 0xEFFF004B: case 0xEFFF004C: return wd_fail(e, "weak", "Windows didn't accept this password (0x%08x).", r);
    case 0xEFFF0003: case 0xEFFF0013: case 0xEFFF0023: case 0xEFFF0024: case 0xEFFF0043: case 0xEFFF0047: return wd_fail(e, "network", "The server didn't answer (0x%08x).", r);
    case 0xEFFF000B: case 0xEFFF000C: case 0xEFFF0029: return wd_fail(e, "changed", "The server doesn't have this disk anymore (0x%08x).", r);
    case 0xEFFF0015: case 0xEFFF0016: case 0xEFFF003F: return wd_fail(e, "changed", "The disk is connected already (0x%08x).", r);
    case 0xEFFF001F: case 0xEFFF0040: return wd_fail(e, "in_use", "A program uses the disk (0x%08x).", r);
    case 0x80041003: case 0x80070005: return wd_fail(e, "denied", "Windows refused the access.");
    default: return wd_fail(e, "engine", "%s failed (0x%08x).", what, r);
    }
}
static bool look(WdWmi *w, Now *n, WdErr *e) {
    const struct { JsonNode **to; const char *cls, *props; } all[] = {
        { &n->portals, "MSFT_iSCSITargetPortal", "TargetPortalAddress,TargetPortalPortNumber" },
        { &n->targets, "MSFT_iSCSITarget", "NodeAddress,IsConnected" },
        { &n->sessions, "MSFT_iSCSISession", "SessionIdentifier,TargetNodeAddress,IsConnected,IsPersistent" },
        { &n->used, "MSFT_iSCSISessionToDisk", "iSCSISession,Disk" },
        { &n->win, "MSFT_Disk", "Number,Size,IsBoot,IsSystem,BusType" },
        { &n->via, "MSFT_iSCSITargetToiSCSITargetPortal", "iSCSITarget,iSCSITargetPortal" },
    };
    memset(n, 0, sizeof *n);
    for (int i = 0; i < 6; i++) {
        uint32_t err = 0;
        *all[i].to = w->rows(w, all[i].cls, all[i].props, &err);
        if (!*all[i].to) { drop(n); return failed(e, "The list of the network disks", err); }
    }
    return true;
}
static const JsonNode *target_of(const Now *n, const char *name) {
    EACH(t, n->targets) if (!_stricmp(str(t, "NodeAddress"), name)) return t;
    return NULL;
}
static const JsonNode *portal_of(const Now *n, const char *address, int port) {
    EACH(p, n->portals) if (!_stricmp(str(p, "TargetPortalAddress"), address) && num(p, "TargetPortalPortNumber") == port) return p;
    return NULL;
}
/* The next disk of Windows that this session gives, after `last` (NULL: the first). */
static const JsonNode *disk_of(const Now *n, const JsonNode *session, const JsonNode *last) {
    bool after = !last;
    EACH(u, n->used) if (wd_wmi_same(str(u, "iSCSISession"), str(session, "path"))) EACH(d, n->win) if (wd_wmi_same(str(u, "Disk"), str(d, "path"))) {
        if (after) return d;
        after = d == last;
    }
    return NULL;
}
static bool of_target(const JsonNode *session, const char *name) { return !_stricmp(str(session, "TargetNodeAddress"), name); }

static void put_list(WdBuf *b, const Now *n, const DiskList *l) {
    bool first = true;
    wd_put(b, ",\"service\":true,\"portals\":[");
    EACH(p, n->portals) {
        wd_put(b, "%s{\"address\":", first ? "" : ",");
        first = false;
        wd_str(b, str(p, "TargetPortalAddress"), 253);
        wd_put(b, ",\"port\":%d}", num(p, "TargetPortalPortNumber"));
    }
    wd_put(b, "],\"targets\":[");
    first = true;
    EACH(t, n->targets) {
        const JsonNode *portal = NULL;
        bool start = false, one = true, system = false;
        EACH(v, n->via) if (!portal && wd_wmi_same(str(v, "iSCSITarget"), str(t, "path"))) EACH(p, n->portals) if (wd_wmi_same(str(v, "iSCSITargetPortal"), str(p, "path"))) portal = p;
        wd_put(b, "%s{\"name\":", first ? "" : ",");
        first = false;
        wd_str(b, str(t, "NodeAddress"), 223);
        wd_put(b, ",\"address\":");
        wd_str(b, str(portal, "TargetPortalAddress"), 253);
        wd_put(b, ",\"port\":%d,\"connected\":%s,\"disks\":[", portal ? num(portal, "TargetPortalPortNumber") : 0, yes(t, "IsConnected") ? "true" : "false");
        EACH(s, n->sessions) if (of_target(s, str(t, "NodeAddress"))) {
            start = start || yes(s, "IsPersistent");
            for (const JsonNode *d = disk_of(n, s, NULL); d; d = disk_of(n, s, d)) {
                wd_put(b, "%s{\"number\":%d,\"size\":%.0f}", one ? "" : ",", num(d, "Number"), json_get_num(d, "Size", 0));
                one = false;
                system = system || not_no(d, "IsBoot") || not_no(d, "IsSystem");
                for (int i = 0; l && i < l->count; i++) system = system || (l->disks[i].number == num(d, "Number") && l->disks[i].system);
            }
        }
        wd_put(b, "],\"start\":%s,\"system\":%s}", start ? "true" : "false", system ? "true" : "false");
    }
    wd_put(b, "]");
}

static bool answer(WdWmi *w, const DiskList *l, WdBuf *out, WdErr *e) {
    Now n;
    if (!look(w, &n, e)) return false;
    put_list(out, &n, l);
    drop(&n);
    return true;
}
/* The addresses of the server give the list of its targets. */
static bool find(WdWmi *w, const WdNet *k, WdErr *e) {
    Now n;
    if (!look(w, &n, e)) return false;
    const JsonNode *p = portal_of(&n, k->address, k->port);
    WdBuf b = { 0 };
    wd_put(&b, "{\"TargetPortalAddress\":\"%s\",\"TargetPortalPortNumber\":%d}", k->address, k->port);
    uint32_t r = b.bad ? 0x8007000E : p ? w->call(w, str(p, "path"), "Update", b.s, NULL) : w->call(w, "MSFT_iSCSITargetPortal", "New", b.s, NULL);
    wd_buf_free(&b);
    drop(&n);
    return !r || failed(e, "The search", r);
}
static bool forget(WdWmi *w, const WdNet *k, WdErr *e) {
    Now n;
    if (!look(w, &n, e)) return false;
    const JsonNode *p = portal_of(&n, k->address, k->port);
    WdBuf b = { 0 };
    wd_put(&b, "{\"TargetPortalAddress\":\"%s\",\"TargetPortalPortNumber\":%d}", k->address, k->port);
    uint32_t r = !p || b.bad ? 0 : w->call(w, str(p, "path"), "Remove", b.s, NULL);
    wd_buf_free(&b);
    bool ok = p ? !r || failed(e, "The remove of the server", r) : wd_fail(e, "changed", "The server isn't in the list anymore.");
    drop(&n);
    return ok;
}
static bool connect_to(WdWmi *w, const WdNet *k, WdErr *e) {
    Now n;
    if (!look(w, &n, e)) return false;
    const JsonNode *t = target_of(&n, k->target);
    bool ok = !t ? wd_fail(e, "changed", "The server doesn't show this disk anymore.") : yes(t, "IsConnected") ? wd_fail(e, "changed", "The disk is connected already.") : true;
    drop(&n);
    if (!ok) return false;
    WdBuf b = { 0 };
    wd_put(&b, "{\"NodeAddress\":\"%s\",\"TargetPortalAddress\":\"%s\",\"TargetPortalPortNumber\":%d,\"IsPersistent\":%s,\"AuthenticationType\":\"%s\"", k->target, k->address, k->port, k->start ? "true" : "false", k->secret[0] ? "ONEWAYCHAP" : "NONE");
    if (k->secret[0]) {
        wd_put(&b, ",\"ChapUsername\":");
        wd_str(&b, k->user, sizeof k->user);
        wd_put(&b, ",\"ChapSecret\":");
        wd_str(&b, k->secret, sizeof k->secret);
    }
    wd_put(&b, "}");
    uint32_t r = b.bad ? 0x8007000E : w->call(w, "MSFT_iSCSITarget", "Connect", b.s, NULL);
    wd_buf_free(&b);                                            /* it goes to zero first */
    return !r || failed(e, "The connection", r);
}
static bool disconnect(WdWmi *w, const DiskList *l, const WdNet *k, WdErr *e) {
    Now n;
    if (!look(w, &n, e)) return false;
    const JsonNode *t = target_of(&n, k->target);
    bool ok = t && yes(t, "IsConnected") ? true : wd_fail(e, "changed", "The disk isn't connected anymore."), was = false;
    if (ok && (!wd_wmi_linked(n.used, "iSCSISession", n.sessions) || !wd_wmi_linked(n.used, "Disk", n.win))) ok = wd_fail(e, "engine", "The lists of Windows don't agree. Nothing changed.");
    /* a session without a disk, and a disk of a server without a session: the list of links is late, so nobody knows which disk goes away */
    EACH(s, n.sessions) if (ok && of_target(s, k->target) && !disk_of(&n, s, NULL)) EACH(d, n.win) {
        bool linked = num(d, "BusType") != 9;
        EACH(u, n.used) linked = linked || wd_wmi_same(str(u, "Disk"), str(d, "path"));
        if (ok && !linked) ok = wd_fail(e, "engine", "The lists of Windows don't agree. Nothing changed.");
    }
    EACH(s, n.sessions) if (ok && of_target(s, k->target)) for (const JsonNode *d = disk_of(&n, s, NULL); ok && d; d = disk_of(&n, s, d)) {
        bool here = false, system = not_no(d, "IsBoot") || not_no(d, "IsSystem");
        for (int i = 0; l && i < l->count; i++) if (l->disks[i].number == num(d, "Number")) { here = true; system = system || l->disks[i].system; }
        if (system) ok = wd_fail(e, "system", "The running Windows uses this disk.");
        else if (!here) ok = wd_fail(e, "changed", "Two lists of Windows show different disks. Try again.");
    }
    /* Windows keeps a connection of each start until it is removed from its list, so that goes first */
    EACH(s, n.sessions) if (ok && of_target(s, k->target) && yes(s, "IsPersistent")) {
        uint32_t r = w->call(w, str(s, "path"), "Unregister", "{}", NULL);
        ok = !r || failed(e, "The change of the connection", r);
        was = was || ok;
    }
    if (ok) {
        uint32_t r = w->call(w, str(t, "path"), "Disconnect", "{}", NULL);
        ok = !r || failed(e, "The disconnect", r);
        if (!ok && was) snprintf(e->check, sizeof e->check, "start");      /* it stays now, and it does not come again after a restart */
    }
    drop(&n);
    return ok;
}

bool wd_net_work(WdWmi *w, const DiskList *l, WdNet *k, WdBuf *out, WdErr *e) {
    bool ok = true;
    if (w->service(w, 0) != 1) {
        if (k->what == WD_NET_LIST) { wd_put(out, ",\"service\":false,\"portals\":[],\"targets\":[]"); return true; }      /* a look starts nothing */
        uint32_t r = w->service(w, 1);
        if (r) ok = wd_fail(e, "service", "The iSCSI service of Windows doesn't start (Win32 error %u).", r);
    }
    if (ok && k->what == WD_NET_FIND) ok = find(w, k, e);
    if (ok && k->what == WD_NET_FORGET) ok = forget(w, k, e);
    if (ok && k->what == WD_NET_CONNECT) {
        /* without the service at each start, Windows would not connect the disk again */
        uint32_t r = k->start ? w->service(w, 2) : 0;
        ok = !r ? connect_to(w, k, e) : wd_fail(e, "service", "The iSCSI service of Windows can't start with the PC (Win32 error %u).", r);
    }
    if (ok && k->what == WD_NET_DISCONNECT) ok = disconnect(w, l, k, e);
    SecureZeroMemory(k->secret, sizeof k->secret);
    return ok && answer(w, l, out, e);
}
