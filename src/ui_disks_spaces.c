/* ui_disks_spaces.c: the sheet "Storage pools" (docs/plans/m24-disk-suite.md, feature 204). Windows only. The work with rights is the request `pool`
 * of the session (plat/win/disks_spaces.c). The words are in docs/notes/m24-disks-wording.md.
 *
 * Steps: Rights, Read, List, Form (a new pool, a new space, one more disk), Check, Confirm, Run. After a change, the list comes from Windows again. */
#include "ui_disks_int.h"

#ifdef _WIN32
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disks_hist.h"
#include "ui_commands.h"
#include "util.h"

#define text(...) dk_text(__VA_ARGS__)
#define para(...) dk_para(__VA_ARGS__)
#define EACH(x, list) for (const JsonNode *x = (list) ? (list)->child : NULL; x; x = x->next)

typedef enum Step { N_NONE = 0, N_RIGHTS, N_READ, N_LIST, N_FORM, N_CHECK, N_SURE, N_RUN } Step;
typedef enum Do { NEW_POOL = 0, NEW_SPACE, ADD_DISK, RETIRE, USE_AGAIN, REMOVE_DISK, REPAIR, DELETE_SPACE, DELETE_POOL } Do;
static const char *const words[] = { "new_pool", "new_space", "add_disk", "retire", "retire", "remove_disk", "repair", "delete_space", "delete_pool" };
static const char *const titles[] = { "New pool", "New space", "Add a disk", "Retire a disk", "Use a disk again", "Remove a disk", "Repair a space", "Delete a space", "Delete a pool" };
static const char *const goes[] = { "Erase and make pool", "Make space", "Erase and add", "Retire", "Use again", "Remove", "Repair", "Delete space", "Delete pool" };
static const char *const layouts[] = { "Simple", "Mirror", "Parity" };
enum { MOST = 32 };

static struct {
    Step step;
    DiskRead *have, *read;                                 /* have: the last list */
    DiskReadInfo i;
    Do what;
    char pool[300], pool_name[130], space[300], space_name[130], disk[300], disk_name[200];
    bool pick[MOST];                                       /* of the free disks */
    char name[101], size[24], plan[20], word[160], want[160], loss[1000], error[500], warn[24];
    int layout;                                            /* 0 simple, 1 mirror, 2 parity */
    uint64_t most;
    int64_t log;
    bool loses, focus;
} S;

static const char *str(const JsonNode *o, const char *k) { const char *s = json_get_str(o, k); return s ? s : ""; }
static bool yes(const JsonNode *o, const char *k) { const JsonNode *n = json_get(o, k); return n && n->type == JSON_TRUE; }
static const JsonNode *list_of(const char *key) { return S.have ? json_get(disk_read_result(S.have), key) : NULL; }
static void read_end(void) { disk_read_free(S.read); S.read = NULL; }
static void all_free(void) { read_end(); disk_read_free(S.have); memset(&S, 0, sizeof S); }
static void size_of(double bytes, char *out, int cap) { disk_size_text(bytes > 0 ? (uint64_t)bytes : 0, out, cap); }

static bool begin(const char *args) {
    read_end();
    S.read = dk_read("pool", NULL, NULL, args, true);
    if (!S.read) snprintf(S.error, sizeof S.error, "Couldn't start. Nothing changed.");
    return S.read != NULL;
}
static void list_go(void) { S.step = begin("{\"do\":\"list\"}") ? N_READ : N_LIST; }

/* ---- the texts ---------------------------------------------------------------------------------------------------------------- */

static const char *fail_text(const char *code, const char *message, bool ran) {
    static const struct { const char *check, *text; } all[] = {
        { "The running Windows uses this disk.", "Windows runs from this disk, so it can't go into a pool." },
        { "The running Windows uses this pool.", "Windows uses a space of this pool, so Conqueror doesn't change the pool." },
        { "The disks of the pool still have data of a space.", "The disks of this pool still have data of a space. Select Refresh, then look at the list." },
        { "The disk has partitions.", "This disk has partitions. Remove them first with Remove all partitions." },
        { "Another pool has this name.", "Another pool has this name. Enter another one." },
        { "Another space of the pool has this name.", "Another space of this pool has this name. Enter another one." },
        { "Parity needs three healthy disks in the pool.", "Parity needs three healthy disks in the pool." },
        { "A mirror needs two healthy disks in the pool.", "A mirror needs two healthy disks in the pool." },
        { "The pool has no room for a space of this kind.", "The pool has no room for a space of this kind." },
        { "The size is too small, or the pool has less room.", "Enter a size of 1 GB or more that fits in the pool." },
        { "Windows still works on a pool.", "Windows still repairs a pool. Wait until it ends." },
        { "A space of the pool isn't healthy. Repair it first.", "A space of this pool needs a repair first." },
        { "A space still has data on this disk. Repair the spaces first.", "A space still has data on this disk. Repair the spaces of the pool first." },
        { "The pool has a space. Delete the spaces first.", "This pool still has a space. Delete its spaces first." },
        { "The pool is read-only. Windows does this when too many of its disks are missing.", "This pool is read-only, because too many of its disks are missing. Connect them, then try again." },
    };
    for (int i = 0; i < countof(all); i++) if (!strcmp(all[i].check, message)) return all[i].text;
    if (!strcmp(code, "check")) return "Windows can't do this with this pool or disk now. Nothing changed.";
    if (!strcmp(code, "cancelled")) return "Nothing changed, because Windows didn't get your permission.";
    if (!strcmp(code, "identity") || !strcmp(code, "changed")) return "The pool or a disk changed in the meantime. Nothing was written. Look at the list and try again.";
    if (!strcmp(code, "busy")) return "Another disk job is running. Wait until it finishes.";
    if (!strcmp(code, "unsupported")) return "Storage pools aren't available on this PC.";
    if (!strcmp(code, "denied")) return "Windows didn't allow the change.";
    if (!strcmp(code, "in_use")) return "An app uses a file in this space. Close it, then try again.";
    return ran ? "Windows didn't complete the change. Look at the list before you use the pool." : "Windows doesn't show its storage pools.";
}
static const char *health(int h) { return h == 0 ? "OK" : h == 1 ? "Needs a repair" : h == 2 ? "Damaged" : "State not known"; }
static const char *layout_name(const char *s) { return !strcmp(s, "Mirror") ? "Mirror" : !strcmp(s, "Parity") ? "Parity" : "Simple"; }

static bool same_word(const char *a, const char *b) {
    while (*a == ' ') a++;
    size_t n = strlen(a), m = strlen(b);
    while (n && a[n - 1] == ' ') n--;
    if (!m || n != m) return false;
    for (size_t i = 0; i < n; i++) if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return false;
    return true;
}
/* "Samsung 870 EVO, 1 TB" */
static void disk_text(const JsonNode *d, char *out, size_t cap) {
    char size[32];
    size_of(json_get_num(d, "size", 0), size, sizeof size);
    snprintf(out, cap, "%s, %s", str(d, "name")[0] ? str(d, "name") : "Disk", size);
}
/* The end of the serial number, as for all other changes that erase a disk. */
static void word_of(const JsonNode *d) {
    const char *s = str(d, "serial");
    size_t n = strlen(s);
    if (n) snprintf(S.want, sizeof S.want, "%s", n > 4 ? s + n - 4 : s);
    else snprintf(S.want, sizeof S.want, "%s", str(d, "name"));
    if (!S.want[0]) snprintf(S.want, sizeof S.want, "erase");
}

/* ---- the steps ---------------------------------------------------------------------------------------------------------------- */

/* The size field in GB, also with a comma. 0: empty, all that fits. -1: not a size. */
static double size_gb(void) {
    char t[sizeof S.size], *end;
    snprintf(t, sizeof t, "%s", S.size);
    for (char *c = t; *c; c++) if (*c == ',') *c = '.';
    double v = strtod(t, &end);
    bool none = end == t;
    while (*end == ' ') end++;
    if (!none && (end[0] | 32) == 'g' && (end[1] | 32) == 'b') for (end += 2; *end == ' ';) end++;      /* "100 GB" */
    if (*end) return -1;
    return none ? 0 : v > 0 ? v : -1;
}

/* The request, for a plan and for its run. A malloc string. */
static char *request(bool apply) {
    size_t cap = 30000, n = 0;
    char *t = malloc(cap), *q[4] = { image_quote(S.pool), image_quote(S.space), image_quote(S.disk), image_quote(S.name) };
    bool ok = t && q[0] && q[1] && q[2] && q[3];
#define ADD(...) do { if (ok) { int k = snprintf(t + n, cap - n, __VA_ARGS__); ok = k >= 0 && (size_t)k < cap - n; if (ok) n += (size_t)k; } } while (0)
    ADD("{\"do\":\"%s\",\"step\":\"%s\"", words[S.what], apply ? "apply" : "plan");
    if (apply) ADD(",\"plan\":\"%s\"", S.plan);
    if (S.what != NEW_POOL) ADD(",\"pool\":%s", q[0]);
    if (S.what == NEW_POOL || S.what == NEW_SPACE) ADD(",\"name\":%s", q[3]);
    if (S.what == NEW_SPACE) {
        double gb = size_gb();
        ADD(",\"layout\":\"%s\",\"size\":%.0f", S.layout == 1 ? "mirror" : S.layout == 2 ? "parity" : "simple", gb > 8e6 ? 9007199254740991.0 : gb > 0 ? (double)(uint64_t)(gb * 1024) * 1048576.0 : 0);      /* the check refuses a size that is too large */
    }
    if (S.what == REPAIR || S.what == DELETE_SPACE) ADD(",\"space\":%s", q[1]);
    if (S.what >= RETIRE && S.what <= REMOVE_DISK) ADD(",\"disks\":[%s]", q[2]);
    if (S.what == RETIRE || S.what == USE_AGAIN) ADD(",\"on\":%s", S.what == RETIRE ? "true" : "false");
    if (S.what == NEW_POOL || S.what == ADD_DISK) {
        int i = 0, put = 0;
        ADD(",\"disks\":[");
        EACH(d, list_of("free")) {
            if (i < MOST && S.pick[i]) { char *one = image_quote(str(d, "id")); ok = ok && one; ADD("%s%s", put++ ? "," : "", one); free(one); }
            i++;
        }
        ADD("]");
    }
    ADD("}");
#undef ADD
    for (int i = 0; i < 4; i++) free(q[i]);
    if (!ok) { free(t); t = NULL; }
    return t;
}
static void send(bool apply) {
    char *t = request(apply);
    S.error[0] = 0;
    bool ok = t && begin(t);
    free(t);
    if (ok && apply) {
        char line[1200];
        snprintf(line, sizeof line, "%s%s%s%s%s", S.what == NEW_POOL || S.what == NEW_SPACE ? S.name : S.space_name[0] ? S.space_name : S.disk_name, S.loses ? "\n" : "", S.loses ? S.loss : "", S.what == NEW_SPACE ? "\n" : "", S.what == NEW_SPACE ? layouts[S.layout] : "");
        S.log = disks_hist_job_begin(S.what == NEW_POOL ? S.name : S.pool_name, titles[S.what], line);
    }
    if (ok) S.step = apply ? N_RUN : N_CHECK;
    else if (!S.error[0]) snprintf(S.error, sizeof S.error, "Couldn't start. Nothing changed.");
}
/* What goes away, and the word for it. */
static void sure_text(void) {
    size_t n = 0;
    int i = 0;
    S.want[0] = S.word[0] = S.loss[0] = 0;
    if (S.what == DELETE_SPACE) {
        snprintf(S.loss, sizeof S.loss, "All files in the space %s go away.", S.space_name);
        snprintf(S.want, sizeof S.want, "%s", S.space_name);
    } else {
        int all = 0;
        n = (size_t)snprintf(S.loss, sizeof S.loss, "Windows erases ");
        EACH(d, list_of("free")) {
            if (i < MOST && S.pick[i]) {
                char one[200];
                disk_text(d, one, sizeof one);
                if (!S.want[0]) word_of(d); else if (n < sizeof S.loss) n += (size_t)snprintf(S.loss + n, sizeof S.loss - n, " and ");
                if (n < sizeof S.loss) n += (size_t)snprintf(S.loss + n, sizeof S.loss - n, "%s", one);
                all++;
            }
            i++;
        }
        if (n + 1 < sizeof S.loss) snprintf(S.loss + n, sizeof S.loss - n, ".");
        else snprintf(S.loss, sizeof S.loss, "Windows erases these %d disks.", all);      /* a list without its end would hide a disk. The rows below have all of them */
    }
    S.focus = true;
}

void dk_pool_frame(void) {
    if (!S.read) return;
    disk_read_info(S.read, &S.i);
    if (S.i.state < DISK_READ_DONE) return;
    bool done = S.i.state == DISK_READ_DONE;
    const JsonNode *o = done ? disk_read_result(S.read) : NULL;
    if (S.step == N_READ) {
        if (done) { disk_read_free(S.have); S.have = S.read; S.read = NULL; }
        else snprintf(S.error, sizeof S.error, "%s", fail_text(S.i.code, S.i.message, false));
        S.step = N_LIST;
    } else if (S.step == N_CHECK) {
        bool form = S.what <= ADD_DISK;
        S.step = form ? N_FORM : N_LIST;
        if (done && strlen(str(o, "plan")) == 16) {
            snprintf(S.plan, sizeof S.plan, "%s", str(o, "plan"));
            snprintf(S.warn, sizeof S.warn, "%s", str(o, "warn"));
            S.loses = yes(o, "loses");
            S.most = (uint64_t)json_get_num(o, "most", 0);
            sure_text();
            S.step = N_SURE;
        } else snprintf(S.error, sizeof S.error, "%s", fail_text(S.i.code, S.i.message, false));
    } else {
        char error[sizeof S.error] = "";
        if (done) app_toast(S.what == REPAIR ? "Windows repairs %s." : S.what == NEW_SPACE ? "%s is ready. Set it up in Disks to use it." : "The storage pool changed.", S.what == NEW_SPACE ? S.name : S.space_name);
        else snprintf(error, sizeof error, "%s", fail_text(S.i.code, S.i.message, true));
        disks_hist_job_end(S.log, done ? "done" : "failed", error);
        S.log = 0;
        read_end();
        dk_refresh();
        list_go();                                         /* also after an error: a part of the change can be there */
        if (error[0]) snprintf(S.error, sizeof S.error, "%s", error);
        return;
    }
    read_end();
}

static void choose(Do what, const JsonNode *pool, const JsonNode *space, const JsonNode *disk) {
    S.what = what;
    S.error[0] = S.name[0] = S.size[0] = S.warn[0] = 0;
    S.layout = what == NEW_SPACE && json_get(pool, "disks") && json_get(pool, "disks")->count > 1 ? 1 : 0;
    memset(S.pick, 0, sizeof S.pick);
    snprintf(S.pool, sizeof S.pool, "%s", str(pool, "id"));
    snprintf(S.pool_name, sizeof S.pool_name, "%s", str(pool, "name"));
    snprintf(S.space, sizeof S.space, "%s", str(space, "id"));
    snprintf(S.space_name, sizeof S.space_name, "%s", str(space, "name"));
    snprintf(S.disk, sizeof S.disk, "%s", str(disk, "id"));
    if (disk) disk_text(disk, S.disk_name, sizeof S.disk_name);
    if (what == NEW_POOL) snprintf(S.name, sizeof S.name, "Storage pool");
    if (what == NEW_SPACE) snprintf(S.name, sizeof S.name, "Storage space");
    if (what <= ADD_DISK) { S.step = N_FORM; S.focus = true; }
    else send(false);
}

/* ---- the sheet ------------------------------------------------------------------------------------------------------------------ */

static struct { bool on; Do what; const JsonNode *pool, *space, *disk; } hit;      /* a click in the list; the list must not change while it is drawn */
static bool small(int *n, const char *s, const char *name, bool enabled) {
    char all[300];
    snprintf(all, sizeof all, "%s, %s", s, name);
    return dk_chip(BARE_IDI("np_b", (uint32_t)(*n)++), s, all, false, enabled, 0);
}
static void ask(Do what, const JsonNode *pool, const JsonNode *space, const JsonNode *disk) { hit.on = true; hit.what = what; hit.pool = pool; hit.space = space; hit.disk = disk; }

static void row_text(uint32_t glyph, const char *name, const char *note, bool good) {
    ui_icon(glyph, 14, good ? L.muted : L.warn);
    bare_column(.width = BARE_GROW, .gap = 1, .clip = true) { text(name, L.font, L.text, false); text(note, 12, good ? L.muted : L.warn, false); }
}
static void list_step(void) {
    const JsonNode *pools = list_of("pools"), *free_disks = list_of("free");
    int work = (int)json_get_num(S.have ? disk_read_result(S.have) : NULL, "work", -1), n = 0;
    float most = app.win.y > 520 ? app.win.y - 330 : 190;
    if (!pools) return;
    if (!pools->count) {
        para("This PC has no storage pool. A pool joins two or more disks. A space in it is a disk for your files, and it can keep each file on two disks.", L.text);
        para(free_disks && free_disks->count ? "Choose New pool to start." : "A new pool needs a disk without partitions. Connect one, or remove the partitions of a disk that you don't need.", L.muted);
    }
    if (work >= 0) { char t[80]; snprintf(t, sizeof t, "Windows works on a pool, %d%% done.", work); para(t, L.text); }
    bare_column(.id = BARE_ID("np_list"), .width = BARE_GROW, .max_height = most, .scroll = BARE_SCROLL_Y, .gap = 12) EACH(p, pools) {
        const JsonNode *disks = json_get(p, "disks"), *spaces = json_get(p, "spaces");
        char size[32], used[32], line[300];
        bool ro = yes(p, "read_only"), can = !ro;
        EACH(s, spaces) if (yes(s, "system")) can = false;      /* Conqueror doesn't change a pool that Windows uses */
        size_of(json_get_num(p, "size", 0), size, sizeof size);
        size_of(json_get_num(p, "used", 0), used, sizeof used);
        snprintf(line, sizeof line, "%s of %s in use%s%s%s%s", used, size, DOT, ro ? "Read-only, because disks are missing" : health((int)json_get_num(p, "health", 5)), can || ro ? "" : DOT, can || ro ? "" : "Windows uses it");
        bare_column(.width = BARE_GROW, .padding = 12, .gap = 8, .radius = L.liquid ? 14.0f : 4.0f, .color = L.field, .a11y = { .role = BARE_ROLE_GROUP, .label = str(p, "name") }) {
            bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
                bare_column(.width = BARE_GROW, .gap = 1, .clip = true) { text(str(p, "name"), 14.5f, L.text, true); text(line, 12, L.muted, false); }
                if (small(&n, "New space" ELL, str(p, "name"), can)) ask(NEW_SPACE, p, NULL, NULL);
                if (small(&n, "Add disk" ELL, str(p, "name"), can && free_disks && free_disks->count)) ask(ADD_DISK, p, NULL, NULL);
                if (spaces && !spaces->count && small(&n, "Delete" ELL, str(p, "name"), can)) ask(DELETE_POOL, p, NULL, NULL);
            }
            EACH(s, spaces) bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
                int h = (int)json_get_num(s, "health", 5), number = (int)json_get_num(s, "number", -1);
                char at[40] = "";
                size_of(json_get_num(s, "size", 0), size, sizeof size);
                if (number >= 0) snprintf(at, sizeof at, "%sDisk %d", DOT, number);
                snprintf(line, sizeof line, "%s%s%s%s%s%s", layout_name(str(s, "layout")), DOT, size, at, DOT, yes(s, "detached") ? "Not connected" : health(h));
                row_text(IC_DRIVE, str(s, "name"), line, h == 0);
                if (h != 0 && small(&n, "Repair" ELL, str(s, "name"), can)) ask(REPAIR, p, s, NULL);
                if (small(&n, "Delete" ELL, str(s, "name"), can && !yes(s, "system"))) ask(DELETE_SPACE, p, s, NULL);
            }
            EACH(d, disks) bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
                char name[200];
                int usage = (int)json_get_num(d, "usage", 0), h = (int)json_get_num(d, "health", 5);
                bool lost = yes(d, "lost");
                disk_text(d, name, sizeof name);
                size_of(json_get_num(d, "used", 0), used, sizeof used);
                snprintf(line, sizeof line, "%s in use%s%s", used, DOT, lost ? "Not connected" : usage == 4 ? "Retired" : health(h));
                row_text(0xEDA2, name, line, h == 0 && usage != 4 && !lost);
                if (usage == 4) {
                    if (small(&n, "Use again" ELL, name, can && !lost)) ask(USE_AGAIN, p, NULL, d);
                    if (small(&n, "Remove" ELL, name, can)) ask(REMOVE_DISK, p, NULL, d);
                } else if (small(&n, "Retire" ELL, name, can)) ask(RETIRE, p, NULL, d);
            }
        }
    }
}

static void field(const char *id, const char *name, char *buf, size_t cap, const char *hint, float w) {
    BareBox b = dk_field_box();
    bare_column(.width = w, .gap = 5) {
        dk_label(name);
        if (S.focus) { S.focus = false; bare_focus(bare_id(id)); }
        if (bare_input(buf, cap, .id = bare_id(id), .style = &b, .width = BARE_GROW, .caret = L.accent, .label = name, .placeholder = hint).changed) S.error[0] = 0;
    }
}
static bool form_ok(void) {
    int n = 0;
    for (int i = 0; i < MOST; i++) n += S.pick[i];
    return S.what == NEW_SPACE ? S.name[0] && size_gb() >= 0 : n > 0 && (S.what == ADD_DISK || S.name[0]);
}
static void form_step(void) {
    if (S.what != ADD_DISK) field("np_name", "Name", S.name, sizeof S.name, "", BARE_GROW);
    if (S.what == NEW_SPACE) {
        static const char *const about[] = { "Each file is on one disk. When a disk of the pool fails, all files in the space are lost.", "Each file is on two disks, so one disk can fail. It needs two disks and twice the room.",
                                             "One disk can fail, and it needs less room than a mirror. It writes more slowly, and it needs three disks." };
        dk_label("Kind");
        bare_row(.gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Kind" })
            for (int i = 0; i < 3; i++) if (dk_chip(BARE_IDI("np_kind", (uint32_t)i), layouts[i], layouts[i], S.layout == i, true, 0)) { S.layout = i; S.error[0] = 0; }
        para(about[S.layout], L.muted);
        field("np_size", "Size in GB", S.size, sizeof S.size, "All that fits", 200);
        return;
    }
    dk_label(S.what == NEW_POOL ? "Disks" : "Disk");
    int i = 0;
    EACH(d, list_of("free")) {
        char name[200], note[160];
        disk_text(d, name, sizeof name);
        snprintf(note, sizeof note, "Disk %d%s%s", (int)json_get_num(d, "number", -1), DOT, str(d, "serial"));
        if (i < MOST && dk_choice(BARE_IDI("np_disk", (uint32_t)i), 0xEDA2, name, note, S.pick[i], true)) {
            bool was = S.pick[i];
            if (S.what == ADD_DISK) memset(S.pick, 0, sizeof S.pick);
            S.pick[i] = !was;
            S.error[0] = 0;
        }
        i++;
    }
    para("Only disks without partitions are here. Conqueror and Windows erase what is on them.", L.muted);
}
static void sure_step(void) {
    char t[700] = "", size[32];
    if (S.loses) {
        dk_loss_box(S.loss, "Undo can't bring it back.");
        if (S.what != DELETE_SPACE) bare_column(.id = BARE_ID("np_gone"), .width = BARE_GROW, .max_height = 140, .scroll = BARE_SCROLL_Y, .gap = 4) {
            int i = 0;
            EACH(d, list_of("free")) {
                if (i < MOST && S.pick[i]) {
                    char one[200], row[400];
                    disk_text(d, one, sizeof one);
                    snprintf(row, sizeof row, "Disk %d%s%s%s%s", (int)json_get_num(d, "number", -1), DOT, one, str(d, "serial")[0] ? DOT : "", str(d, "serial"));
                    text(row, 12, L.muted, false);
                }
                i++;
            }
        }
        snprintf(t, sizeof t, S.what == DELETE_SPACE ? "Enter %s to confirm. It's the name of the space." : "Enter %s to confirm. It's the end of the serial number of the first disk.", S.want);
        para(t, L.text);
        BareBox b = dk_field_box();
        if (same_word(S.word, S.want)) b.border_color = L.good;
        if (S.focus) { S.focus = false; bare_focus(BARE_ID("np_word")); }
        bare_input(S.word, sizeof S.word, .id = BARE_ID("np_word"), .style = &b, .width = 260, .caret = L.accent, .label = t);
        return;
    }
    size_of(size_gb() > 0 ? size_gb() * 1073741824.0 : (double)S.most, size, sizeof size);
    switch (S.what) {
    case NEW_SPACE: snprintf(t, sizeof t, "Windows makes the space %s with %s in the pool %s. It shows as a new disk. Set it up in Disks to use it.", S.name, size, S.pool_name); break;
    case RETIRE: snprintf(t, sizeof t, "Windows writes nothing new to %s. Repair the spaces after this, and Windows moves the data to the other disks. Keep the disk connected until that ends. Then you can remove it.", S.disk_name); break;
    case USE_AGAIN: snprintf(t, sizeof t, "Windows uses %s for new data again.", S.disk_name); break;
    case REMOVE_DISK: snprintf(t, sizeof t, "%s leaves the pool %s. No space has data on it.", S.disk_name, S.pool_name); break;
    case REPAIR: snprintf(t, sizeof t, "Windows writes the missing copies of %s to the healthy disks of the pool. This can take hours, and you can use your files.", S.space_name); break;
    default: snprintf(t, sizeof t, "The pool %s has no space, so no files go away. Its disks are free after this.", S.pool_name); break;
    }
    para(t, L.text);
    if (!strcmp(S.warn, "no_copy")) para("A simple space keeps no second copy. When one disk of the pool fails, all its files are lost.", L.warn);
    if (!strcmp(S.warn, "room")) para("The other disks have too little room for the data of this disk. Add a disk to the pool first.", L.warn);
}

void dk_pool_sheet(bool esc) {
    Step now = S.step;
    bool close = false, back = false, go = false;
    const char *title = now == N_FORM || now == N_CHECK || now == N_SURE || now == N_RUN ? titles[S.what] : "Storage pools";
    if (esc) { if (now == N_FORM || now == N_SURE || now == N_CHECK) back = true; else if (now != N_RUN) close = true; }
    memset(&hit, 0, sizeof hit);
    SHEET("np_sheet", title, 640) {
        bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
            ui_icon(IC_TILES, 18, L.accent);
            bare_row(.width = BARE_GROW, .clip = true) text(title, 17, L.text, true);
            bare_row(.pad = { 4, 10, 4, 10 }, .radius = L.liquid ? 11.0f : 4.0f, .color = dk_alpha(L.warn, L.dark ? 40 : 50), .border = app.high_contrast ? 1.0f : 0, .border_color = L.warn)
                text("Experimental", 11.5f, L.text, true);
        }
        if (now == N_RIGHTS) {
            para("Windows can join disks into a storage pool. A space in the pool is a disk for your files, and it can keep each file on two disks.", L.text);
            para(T_ASK_RIGHTS, L.muted);
        } else if (now == N_READ || now == N_CHECK || now == N_RUN) dk_tank(0, now == N_READ ? "Reading the storage pools" : now == N_CHECK ? "Checking" : "Changing the pool", "", "");
        else if (now == N_LIST) list_step();
        else if (now == N_FORM) form_step();
        else sure_step();
        if (S.error[0] && (now == N_LIST || now == N_FORM || now == N_SURE)) bare_row(.width = BARE_GROW, .gap = 9) { ui_icon(IC_WARN, 14, L.danger); bare_row(.width = BARE_GROW) para(S.error, L.danger); }
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            if (now == N_LIST && S.have) {
                const JsonNode *f = list_of("free");
                if (ui_button(BARE_ID("np_new"), IC_ADD, "New pool" ELL, f && f->count, false).clicked) ask(NEW_POOL, NULL, NULL, NULL);
            }
            bare_box(.width = BARE_GROW, .height = 1);
            if (now == N_RIGHTS) {
                if (ui_button(BARE_ID("np_cancel"), 0, "Cancel", true, false).clicked) close = true;
                if (dk_start_button(BARE_ID("np_rights"), "Continue", false, true)) go = true;
            } else if (now == N_LIST) {
                if (ui_button(BARE_ID("np_again"), IC_REFRESH, "Refresh", true, false).clicked) go = true;
                if (ui_button(BARE_ID("np_close"), 0, "Close", true, true).clicked) close = true;
            } else if (now != N_RUN) {
                if (ui_button(BARE_ID("np_back"), 0, "Cancel", true, false).clicked) { if (now == N_READ) close = true; else back = true; }
                if (now == N_FORM && ui_button(BARE_ID("np_next"), 0, "Continue", form_ok(), true).clicked) go = true;
                if (now == N_SURE && dk_start_button(BARE_ID("np_go"), goes[S.what], S.loses, !S.loses || same_word(S.word, S.want))) go = true;
            }
        }
    }
    if (close) all_free();
    else if (back) { read_end(); S.step = N_LIST; S.error[0] = 0; }
    else if (hit.on) choose(hit.what, hit.pool, hit.space, hit.disk);
    else if (go && (now == N_RIGHTS || now == N_LIST)) { S.error[0] = 0; list_go(); }
    else if (go) send(now == N_SURE);
}

bool dk_pool_open(void) { return S.step != N_NONE; }
bool dk_pool_runs(void) { return S.step == N_RUN; }
bool dk_pool_cmd(int cmd) {
    if (cmd != UC_DISKS_SPACES) return false;
    if (S.step == N_RUN) return true;
    if (dk_change_open()) { app_toast("Another disk job is running. Wait until it finishes."); return true; }
    all_free();
    S.step = N_RIGHTS;
    if (dk_write_rights()) list_go();
    return true;
}
void dk_pool_quit(void) { all_free(); }                    /* a change of Windows goes on to its end: the helper waits for it */
#else
bool dk_pool_open(void) { return false; }
bool dk_pool_runs(void) { return false; }
bool dk_pool_cmd(int cmd) { (void)cmd; return false; }
void dk_pool_sheet(bool esc) { (void)esc; }
void dk_pool_frame(void) { }
void dk_pool_quit(void) { }
#endif
