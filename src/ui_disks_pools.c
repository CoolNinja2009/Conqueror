/* ui_disks_pools.c: "RAID and volumes" (docs/plans/m24-disk-suite.md, features 149 and 205 to 208): RAID with mdadm, volume groups of LVM, Btrfs,
 * the check of ZFS pools, and drives in a folder. Only Linux has it. A Windows build with sample data shows it for captures.
 * The model is disk_pools.c, the work is in disk/src/write/pools/. The words are in docs/notes/m24-disks-wording.md.
 *
 * Steps: Rights, Read, List, Form (name, disks, size), Check (the plan), Confirm, Run, End. */
#include "ui_disks_int.h"

#if defined(_WIN32) && !defined(CONQUEROR_DEV_TOOLS)

bool dk_pools_cmd(int cmd) { (void)cmd; return false; }
bool dk_pools_open(void) { return false; }
bool dk_pools_runs(void) { return false; }
void dk_pools_sheet(bool esc) { (void)esc; }
void dk_pools_frame(void) { }
void dk_pools_quit(void) { }

#else

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disk_pools.h"
#include "ui_commands.h"
#include "ui_disks_sample.h"
#include "util.h"
#include "plat/plat_sync.h"
#include "plat/plat_ui.h"

#define text(...) dk_text(__VA_ARGS__)
#define para(...) dk_para(__VA_ARGS__)

typedef enum Step { V_NONE = 0, V_RIGHTS, V_READ, V_LIST, V_FORM, V_CHECK, V_SURE, V_RUN, V_END } Step;
static struct {
    Step step;
    PoolList l, next;                       /* next: the list that a read in the background fills */
    PoolAsk a;
    int sel, member, pool;
    DiskRead *read, *look;                  /* look: the read in the background, while a copy or a check is in work */
    DiskReadInfo i;
    double looked;
    char size[24], typed[POOL_ASK_DISKS][160], word[160];
    char none[400], error[900], sure[1400], loss[2000], note[1300], end[1300];
    bool good, all;                         /* all: a new volume gets all the free space */
    int64_t log;
} S;

static void read_end(void) { if (S.read) disk_read_free(S.read); S.read = NULL; }
static void look_end(void) { if (S.look) disk_read_free(S.look); S.look = NULL; pool_free(&S.next); S.looked = bare_time(); }
static void all_free(void) { read_end(); look_end(); pool_free(&S.l); pool_ask_free(&S.a); memset(&S, 0, sizeof S); }

/* ---- sample data for captures ---- */

#ifdef CONQUEROR_DEV_TOOLS
static DiskRead *sample_read(const char *op, const char *args) {
    static const char *const state[] = {
        "{\"event\":\"row\",\"kind\":\"md\",\"dev\":\"md127\",\"name\":\"films\",\"uuid\":\"0a1b2c3d:11111111:22222222:33333333\",\"level\":\"raid5\",\"size\":8001427603456,\"disks\":3,\"degraded\":1,\"state\":\"clean\",\"action\":\"recover\",\"done\":3121000000,\"total\":7813900000,\"speed\":182000,"
        "\"members\":[{\"dev\":\"sdb1\",\"slot\":\"0\",\"state\":\"in_sync\",\"can_fail\":false},{\"dev\":\"sdc1\",\"slot\":\"1\",\"state\":\"in_sync\",\"can_fail\":false},{\"dev\":\"sdf1\",\"slot\":\"2\",\"state\":\"spare\",\"can_fail\":true}],\"system\":false,\"points\":[\"/mnt/films\"]}",
        "{\"event\":\"row\",\"kind\":\"vg\",\"uuid\":\"g1\",\"name\":\"store\",\"size\":1000200990720,\"free\":214748364800,\"extent\":4194304,\"missing\":0,\"disks\":[{\"dev\":\"/dev/sdd1\"},{\"dev\":\"/dev/sde\"}],\"system\":false}",
        "{\"event\":\"row\",\"kind\":\"lv\",\"uuid\":\"v1\",\"group\":\"g1\",\"name\":\"projects\",\"path\":\"/dev/store/projects\",\"size\":536870912000,\"fs\":\"ext4\",\"origin\":\"\",\"snapshot\":false,\"plain\":true,\"broken\":false,\"merging\":false,\"used\":null,\"snapshots\":0,\"points\":[]}",
        "{\"event\":\"row\",\"kind\":\"lv\",\"uuid\":\"v2\",\"group\":\"g1\",\"name\":\"photos\",\"path\":\"/dev/store/photos\",\"size\":214748364800,\"fs\":\"xfs\",\"origin\":\"\",\"snapshot\":false,\"plain\":false,\"broken\":false,\"merging\":false,\"used\":null,\"snapshots\":1,\"points\":[\"/mnt/photos\"]}",
        "{\"event\":\"row\",\"kind\":\"lv\",\"uuid\":\"v3\",\"group\":\"g1\",\"name\":\"before-edit\",\"path\":\"/dev/store/before-edit\",\"size\":21474836480,\"fs\":\"\",\"origin\":\"v2\",\"snapshot\":true,\"plain\":false,\"broken\":false,\"merging\":false,\"used\":12.5,\"snapshots\":0,\"points\":[]}",
        "{\"event\":\"row\",\"kind\":\"btrfs\",\"uuid\":\"f1\",\"label\":\"Family\",\"size\":2000398934016,\"devices\":[\"sdg1\"],\"points\":[\"/mnt/family\"],\"system\":false,\"scrub\":{\"state\":\"running\",\"percent\":64.2,\"errors\":\"\"},\"balance\":{\"state\":\"\",\"percent\":-1}}",
        "{\"event\":\"row\",\"kind\":\"sub\",\"fs\":\"f1\",\"sub\":256,\"parent\":5,\"uuid\":\"s1\",\"path\":\"documents\",\"snapshot\":false,\"read_only\":false,\"default\":false,\"points\":[]}",
        "{\"event\":\"row\",\"kind\":\"sub\",\"fs\":\"f1\",\"sub\":257,\"parent\":256,\"uuid\":\"s2\",\"path\":\"documents/.snapshots/monday\",\"snapshot\":true,\"read_only\":true,\"default\":false,\"points\":[]}",
        "{\"event\":\"row\",\"kind\":\"zpool\",\"name\":\"tank\",\"uuid\":\"42\",\"size\":4000787030016,\"used\":1650000000000,\"health\":\"ONLINE\",\"scrub\":{\"state\":\"done\",\"percent\":-1,\"errors\":\"\"}}",
        "{\"event\":\"row\",\"kind\":\"folder\",\"uuid\":\"1234-abcd\",\"folder\":\"/mnt/music\",\"fs\":\"ext4\",\"mounted\":true,\"here\":true}",
        "{\"event\":\"done\",\"tools\":{\"mdadm\":true,\"lvm\":true,\"btrfs\":true,\"zfs\":true,\"ext4\":true,\"xfs\":true},\"problems\":[]}",
    };
    static const char *const plan[] = { "{\"event\":\"done\",\"pool\":1,\"can_apply\":true,\"loses_data\":true,\"steps\":[],\"checks\":[{\"id\":\"sizes\",\"status\":\"warn\",\"detail\":\"The RAID uses only the size of the smallest disk on each disk.\"}]}" };
    static const char *const good[] = { "{\"event\":\"done\"}" };
    static const char *const empty[] = { "{\"event\":\"done\",\"tools\":{\"mdadm\":true,\"lvm\":false,\"btrfs\":true,\"zfs\":false,\"ext4\":true,\"xfs\":false},\"problems\":[]}" };
    (void)args;
    if (!strcmp(op, "pool_state")) return disks_sample_has("empty") ? disk_read_canned(empty, 1, 1, app_wake) : disk_read_canned(state, countof(state), 1, app_wake);
    return disk_read_canned(!strcmp(op, "pool_plan") ? plan : good, 1, 200, app_wake);
}
#endif
static DiskRead *begin(const char *op, const char *args) {
#ifdef CONQUEROR_DEV_TOOLS
    if (dk_sample()) return sample_read(op, args);
#endif
    return disk_read_start(op, NULL, NULL, args, true, plat_ui_owner(), app_wake);
}

/* ---- the work ---- */

static void list_go(void) {
    look_end();
    read_end();
    S.none[0] = S.error[0] = 0;
    S.read = begin("pool_state", NULL);
    S.step = S.read ? V_READ : V_LIST;
    if (!S.read) snprintf(S.none, sizeof S.none, "The volumes couldn't be read.");
}
static void rows_take(DiskRead *r, PoolList *l) { for (JsonNode *o; (o = disk_read_row(r)) != NULL; json_free(o)) pool_row(l, o); }
/* The new list in the place of the old one. The selected item stays selected. */
static void list_take(PoolList *l) {
    PoolItem old = { .kind = POOL_KINDS };
    if (S.sel >= 0 && S.sel < S.l.n) old = S.l.v[S.sel];
    pool_free(&S.l);
    S.l = *l;
    memset(l, 0, sizeof *l);
    int at = old.kind == POOL_KINDS ? -1 : pool_find(&S.l, old.kind, old.id, old.sub);
    if (at < 0 || S.l.v[at].n_m != old.n_m) S.member = -1;
    S.sel = at < 0 && S.l.n ? 0 : at;
}
static void size_set(void) {
    char t[24];
    snprintf(t, sizeof t, "%.2f", (double)S.a.size / 1e9);
    char *dot = strchr(t, '.');
    for (size_t n = strlen(t); dot && n && (t[n - 1] == '0' || t[n - 1] == '.'); n--) { bool end = t[n - 1] == '.'; t[n - 1] = 0; if (end) break; }
    snprintf(S.size, sizeof S.size, "%s", t);
}
static bool size_read(void) {
    char t[24], *end;
    snprintf(t, sizeof t, "%s", S.size);
    for (char *c = t; *c; c++) if (*c == ',') *c = '.';
    double v = strtod(t, &end);
    while (*end == ' ') end++;
    if (end == t || *end || !(v > 0) || v > 1e9) return false;
    S.a.size = (uint64_t)(v * 1e9) / 1048576 * 1048576;
    return true;
}
static void check_go(void) {
    S.error[0] = S.note[0] = S.word[0] = 0;
    memset(S.typed, 0, sizeof S.typed);
    if (pool_need(S.a.what) & POOL_NEED_SIZE) {
        if (S.a.what == POOL_NEW_VOLUME && S.all) S.a.size = 0;
        else if (!size_read()) { snprintf(S.error, sizeof S.error, "Enter the size in GB, for example 20."); return; }
    }
    if (pool_wrong(&S.a, S.error, sizeof S.error)) return;
    char *args = pool_ask_json(&S.a);
    pool_ask_text(&S.a, S.sure, sizeof S.sure);
    pool_loss_text(&S.a, S.loss, sizeof S.loss);
    look_end();
    read_end();
    S.read = args ? begin("pool_plan", args) : NULL;
    free(args);
    if (S.read) S.step = V_CHECK; else snprintf(S.error, sizeof S.error, "Couldn't start. Nothing changed.");
}
static void change(PoolDo what) {
    if (pool_no(what, &S.l, what == POOL_IN_FOLDER && S.sel >= 0 && !pool_fits(what, &S.l.v[S.sel]) ? -1 : S.sel, S.member)) return;
    look_end();
    S.error[0] = 0;
    pool_ask_start(&S.a, what, &S.l, S.sel, S.member);
    S.all = what == POOL_NEW_VOLUME;
    size_set();
    if (what == POOL_NEW_VOLUME) snprintf(S.size, sizeof S.size, "20");
    if (pool_need(what)) S.step = V_FORM; else check_go();
}
/* "Open a drive in a folder" without a selected item. */
static void folder_new(void) {
    look_end();
    S.error[0] = 0;
    pool_ask_start(&S.a, POOL_IN_FOLDER, &S.l, -1, -1);
    S.step = V_FORM;
}
static void run(void) {
    char args[40], line[3600];
    snprintf(args, sizeof args, "{\"pool\":%d}", S.pool);
    S.read = begin("pool_apply", args);
    if (!S.read) { snprintf(S.error, sizeof S.error, "Couldn't start. Nothing changed."); return; }
    snprintf(line, sizeof line, "%s%s%s", S.sure, S.loss[0] ? "\n" : "", S.loss);
    S.log = disks_hist_job_begin("RAID and volumes", pool_verb(S.a.what), line);
    S.step = V_RUN;
}

static void look_frame(void) {
    if (S.look) {
        DiskReadInfo i;
        rows_take(S.look, &S.next);
        disk_read_info(S.look, &i);
        if (i.state < DISK_READ_DONE) return;
        rows_take(S.look, &S.next);
        if (i.state == DISK_READ_DONE && pool_done(&S.next, disk_read_result(S.look))) list_take(&S.next);      /* "busy" and other errors: the old list stays */
        look_end();
    } else if (S.step == V_LIST && !dk_sample() && pool_works(&S.l)) {
        if (bare_time() - S.looked > 3) { pool_free(&S.next); S.look = begin("pool_state", NULL); S.looked = bare_time(); }
        else bare_wake_in(0.5f);
    }
}
void dk_pools_frame(void) {
    if (S.step == V_NONE) return;
    if (!S.read) { look_frame(); return; }
    memset(&S.i, 0, sizeof S.i);
    if (S.step == V_READ) rows_take(S.read, &S.next);
    disk_read_info(S.read, &S.i);
    if (S.i.state < DISK_READ_DONE) return;
    bool done = S.i.state == DISK_READ_DONE;
    char why[900];
    pool_fail_text(S.i.code, S.i.message, S.i.check, why, sizeof why);
    if (S.step == V_READ) {
        rows_take(S.read, &S.next);
        if (done && pool_done(&S.next, disk_read_result(S.read))) list_take(&S.next);
        else { pool_free(&S.next); pool_free(&S.l); snprintf(S.none, sizeof S.none, "%.390s", why); }
        S.looked = bare_time();
        S.step = V_LIST;
    } else if (S.step == V_CHECK) {
        bool can = done && pool_plan_text(disk_read_result(S.read), &S.pool, S.note, sizeof S.note);
        S.step = can ? V_SURE : pool_need(S.a.what) ? V_FORM : V_LIST;
        if (!can) snprintf(S.error, sizeof S.error, "%s", done ? S.note : why);
    } else {
        S.good = done;
        if (done) pool_end_text(&S.a, disk_read_result(S.read), S.end, sizeof S.end); else snprintf(S.end, sizeof S.end, "%s", why);
        disks_hist_job_end(S.log, done ? "done" : "failed", S.end);
        S.log = 0;
        S.step = V_END;
        bare_announce(S.end, false);
        dk_refresh();
    }
    read_end();
}

/* ---- the sheet ---- */

static void bar(float f) {
    static float w = 300;
    bare_row(.width = BARE_GROW, .height = 4, .radius = 2, .color = L.field) {
        if (bare_this().rect.w > 0) w = bare_this().rect.w;
        bare_box(.width = w * f, .height = 4, .radius = 2, .color = L.accent);
    }
}
static const char *heading(PoolKind k) {
    static const char *const t[POOL_KINDS] = { "RAID", "Volume groups (LVM)", "", "Btrfs drives", "", "ZFS pools", "Drives in a folder" };
    return t[k];
}
static void item_row(int i) {
    const PoolItem *p = &S.l.v[i];
    char title[400], line[700], name[1200];
    bool on = i == S.sel, child = p->kind == POOL_LV || p->kind == POOL_SUB, bad = p->degraded || p->missing || p->broken || (p->kind == POOL_ZFS && strcmp(p->level, "ONLINE"));
    float part = pool_part(p);
    BareState st = { 0 };
    pool_title(p, title, sizeof title);
    pool_line(p, line, sizeof line);
    snprintf(name, sizeof name, "%s, %s", title, line);
    bare_row(.id = BARE_IDI("dv_row", (uint32_t)i), .width = BARE_GROW, .pad = { 7, 12, 7, child ? 34.0f : 12.0f }, .gap = 10, .align = BARE_CENTER, .radius = L.liquid ? 12.0f : 4.0f, .color = on ? L.sel : BARE_CLEAR,
             .hover = { .color = on ? L.sel : L.hover }, .focusable = true, .focus = { .border_color = L.accent }, .border = 1, .border_color = BARE_CLEAR, .animate = L.fast,
             .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = name, .selected = on, .index = i + 1, .count = S.l.n }) {
        st = bare_this();
        ui_icon(p->snapshot ? IC_HISTORY : p->kind == POOL_FOLDER || p->kind == POOL_SUB ? IC_FOLDER : p->kind == POOL_LV ? IC_DRIVE : IC_TILES, 15, bad ? L.warn : on ? L.accent : L.muted);
        bare_column(.width = BARE_GROW, .gap = 2, .clip = true) {
            text(title, L.font, L.text, !child);
            text(line, 12, bad ? L.warn : L.muted, false);
            if (part >= 0) bare_row(.width = BARE_GROW, .pad = { 4, 0, 2, 0 }) bar(part);
        }
    }
    if (st.clicked || (st.focused && (bare_key_pressed(BARE_KEY_SPACE) || bare_key_pressed(BARE_KEY_ENTER)))) { if (S.sel != i) S.member = -1; S.sel = i; }
}
static const char *member_state(const PoolMember *m) {
    if (strstr(m->state, "faulty")) return "Failed";
    if (strstr(m->state, "in_sync")) return "Good";
    if (strstr(m->state, "spare")) return m->slot[0] && strcmp(m->slot, "none") ? "Gets a copy" : "Waits";
    return m->state;
}
static void members_row(const PoolItem *p) {
    dk_label("Disks of this RAID");
    bare_column(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Disks of this RAID" }) for (int k = 0; k < p->n_m;) bare_row(.gap = 6) for (int c = 0; c < 4 && k < p->n_m; c++, k++) {
        char t[160];
        snprintf(t, sizeof t, "%s" DOT "%s", p->m[k].dev, member_state(&p->m[k]));
        if (dk_chip(BARE_IDI("dv_member", (uint32_t)k), t, t, S.member == k, true, 0)) S.member = k;
    }
}
static void list_step(int *go) {
    const PoolItem *p = S.sel >= 0 && S.sel < S.l.n ? &S.l.v[S.sel] : NULL;
    if (S.none[0]) { bare_row(.width = BARE_GROW, .gap = 9) { ui_icon(IC_INFO, 14, L.muted); bare_row(.width = BARE_GROW) para(S.none, L.text); } return; }
    if (!S.l.n) para("This PC has no RAID and no volume group. A RAID with copies keeps your files when one disk fails. A volume group makes one large space of more than one disk.", L.text);
    if (S.l.problems[0]) bare_row(.width = BARE_GROW, .gap = 9) { ui_icon(IC_WARN, 14, L.warn); bare_row(.width = BARE_GROW) para(S.l.problems, L.muted); }
    float most = app.win.y - 470;
    if (S.l.n) bare_column(.id = BARE_ID("dv_list"), .width = BARE_GROW, .gap = 3, .max_height = most < 160 ? 160 : most, .scroll = BARE_SCROLL_Y, .a11y = { .role = BARE_ROLE_LIST, .label = "RAID and volumes" })
        for (int i = 0; i < S.l.n; i++) {
            const char *h = heading(S.l.v[i].kind);
            if (h[0] && (!i || strcmp(h, heading(S.l.v[i - 1].kind))) && (S.l.v[i].kind != POOL_VG || !i || S.l.v[i - 1].kind == POOL_MD) && (S.l.v[i].kind != POOL_BTRFS || !i || S.l.v[i - 1].kind != POOL_SUB))
                bare_row(.pad = { i ? 8.0f : 0, 0, 2, 4 }) text(h, 12, L.muted, true);
            item_row(i);
        }
    if (p && p->kind == POOL_MD) members_row(p);
    if (p) {
        const char *hint = NULL;
        int act[POOL_DOS], n = 0;
        for (int w = 0; w < POOL_DOS; w++) if (pool_fits((PoolDo)w, p)) act[n++] = w;
        if (n) bare_row(.width = BARE_GROW, .gap = 6) for (int k = 0; k < n; k++) {
            char t[80];
            int w = act[k];
            const char *no = pool_no((PoolDo)w, &S.l, S.sel, S.member);
            snprintf(t, sizeof t, "%s%s", pool_verb((PoolDo)w), pool_need((PoolDo)w) ? ELL : "");
            if (ui_button(BARE_IDI("dv_do", (uint32_t)w), 0, t, no == NULL, false).clicked) *go = w;
            if (no && !hint) hint = no;
        }
        if (hint) { char t[300]; snprintf(t, sizeof t, "%s.", hint); dk_label(t); }
    }
    bare_box(.width = BARE_GROW, .height = 1, .color = L.edge);
    bare_row(.width = BARE_GROW, .gap = 6) {
        if (ui_button(BARE_ID("dv_raid"), 0, "New RAID" ELL, S.l.tool[POOL_T_MDADM], false).clicked) *go = POOL_NEW_RAID;
        if (ui_button(BARE_ID("dv_group"), 0, "New volume group" ELL, S.l.tool[POOL_T_LVM], false).clicked) *go = POOL_NEW_GROUP;
        if (ui_button(BARE_ID("dv_folder"), 0, "Open a drive in a folder" ELL, true, false).clicked) *go = -2;
    }
    if (!S.l.tool[POOL_T_MDADM]) dk_label("For RAID, install the package mdadm.");
    if (!S.l.tool[POOL_T_LVM]) dk_label("For volume groups, install the package lvm2.");
}
static void field(const char *id, const char *name, char *buf, size_t cap, float w) {
    BareBox b = dk_field_box();
    bare_column(.width = w > 0 ? w : BARE_GROW, .gap = 5) {
        dk_label(name);
        bare_input(buf, cap, .id = bare_id(id), .style = &b, .width = BARE_GROW, .caret = L.accent, .label = name);
    }
}
static void levels(void) {
    static const struct { int level; const char *line; } t[] = {
        { 1, "Each disk has all files. One good disk is enough." },
        { 5, "One disk can fail. It needs three disks or more, and the space of one disk is for safety." },
        { 6, "Two disks can fail. It needs four disks or more, and the space of two disks is for safety." },
        { 10, "Fast and safe: pairs of disks with the same files. It needs four disks or more, and half of the space is for safety." },
        { 0, "Fast, with the space of all disks, but one failed disk destroys all files." },
    };
    dk_label("Kind of RAID");
    bare_row(.gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Kind of RAID" }) for (int i = 0; i < countof(t); i++) {
        char s[24];
        snprintf(s, sizeof s, "RAID %d", t[i].level);
        if (dk_chip(BARE_IDI("dv_level", (uint32_t)i), s, s, S.a.level == t[i].level, true, 0)) S.a.level = t[i].level;
    }
    for (int i = 0; i < countof(t); i++) if (S.a.level == t[i].level) para(t[i].line, t[i].level ? L.muted : L.warn);
}
static void disks_choose(void) {
    const DiskList *l = dk_list();
    bool folder = S.a.what == POOL_IN_FOLDER, one = (pool_need(S.a.what) & POOL_NEED_ONE) != 0;
    float most = app.win.y - 520;
    const char *name = folder ? "Drive" : one ? "Disk" : "Disks";
    dk_label(name);
    bare_column(.id = BARE_ID("dv_disks"), .width = BARE_GROW, .gap = 6, .max_height = most < 130 ? 130 : most, .scroll = BARE_SCROLL_Y, .a11y = { .role = BARE_ROLE_GROUP, .label = name })
        for (int i = 0; l && i < l->count; i++) for (int k = -1; k < l->disks[i].n_parts; k++) {
            const DiskInfo *d = &l->disks[i];
            char t[200], z[32], note[300], title[200];
            if (!pool_disk_shown(d, k) || (folder && k < 0)) continue;
            const char *no = pool_disk_no(d, k, S.a.what);
            if (!no && disk_queue_is(dk_planned(), d)) no = "It has planned changes";
            disk_title(d, title, sizeof title);
            disk_size_text(k < 0 ? d->size : d->parts[k].length, z, sizeof z);
            if (k < 0) snprintf(t, sizeof t, "%s", title); else disk_part_title(&d->parts[k], t, sizeof t);
            snprintf(note, sizeof note, "%s%s%s", z, k < 0 ? DOT "All of the disk" : "", k < 0 ? "" : DOT);
            if (k >= 0) snprintf(note + strlen(note), sizeof note - strlen(note), "On %s", title);
            if (no) dk_join(note, sizeof note, no);
            if (dk_choice(BARE_IDI("dv_disk", (uint32_t)(i * 200 + k + 1)), k < 0 ? IC_TILES : IC_DRIVE, t, note, pool_ask_has(&S.a, d, k), no == NULL)) pool_ask_disk(&S.a, d, k);
        }
    if (!folder) dk_label(one ? "All files on this disk go away." : "All files on these disks go away. Each disk can be there one time.");
}
static void file_systems(void) {
    static const struct { const char *fs, *name; int tool; } t[] = { { "ext4", "ext4", POOL_T_EXT4 }, { "xfs", "XFS", POOL_T_XFS }, { "btrfs", "Btrfs", POOL_T_BTRFS }, { "", "None", -1 } };
    dk_label("File system");
    bare_row(.gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "File system" }) for (int i = 0; i < countof(t); i++)
        if (dk_chip(BARE_IDI("dv_fs", (uint32_t)i), t[i].name, t[i].name, !strcmp(S.a.fs, t[i].fs), t[i].tool < 0 || S.l.tool[t[i].tool], 0)) snprintf(S.a.fs, sizeof S.a.fs, "%s", t[i].fs);
    if (S.a.what == POOL_NEW_VOLUME && strcmp(S.a.fs, "ext4")) dk_label("Conqueror can make only ext4 volumes smaller later.");
}
static void size_choose(void) {
    int g = S.a.item.kind == POOL_VG ? pool_find(&S.l, POOL_VG, S.a.item.id, 0) : pool_find(&S.l, POOL_VG, S.a.item.of, 0);
    char t[200], z[32], now[32];
    if (S.a.what == POOL_NEW_VOLUME) dk_check(BARE_ID("dv_all"), "Use all the free space", &S.all);
    if (S.a.what != POOL_NEW_VOLUME || !S.all) field("dv_size", S.a.what == POOL_SNAP ? "Space for changes in GB" : "New size in GB", S.size, sizeof S.size, 180);
    if (g < 0) return;
    disk_size_text(S.l.v[g].free, z, sizeof z);
    disk_size_text(S.a.item.size, now, sizeof now);
    if (S.a.what == POOL_SHRINK) snprintf(t, sizeof t, "It has %s now.", now);
    else if (S.a.what == POOL_GROW) snprintf(t, sizeof t, "It has %s now. The group has %s free.", now, z);
    else snprintf(t, sizeof t, "The group has %s free.", z);
    dk_label(t);
}
static void folder_choose(void) {
    bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_END) {
        field("dv_path", "Empty folder", S.a.folder, sizeof S.a.folder, 0);
        if (ui_button(BARE_ID("dv_pick"), 0, "Choose" ELL, true, false).clicked) {
            wchar_t w[ADDR_MAX] = L"";
            char *u = shell_pick_folder(L"/mnt", w, ADDR_MAX) ? u8_dup_w(w) : NULL;
            if (u) snprintf(S.a.folder, sizeof S.a.folder, "%s", u);
            free(u);
        }
    }
}
static void usages(void) {
    static const struct { int u; const char *name; } t[] = { { 10, "Almost empty blocks" }, { 50, "Half full blocks" }, { 100, "All data" } };
    dk_label("What moves");
    bare_row(.gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "What moves" }) for (int i = 0; i < countof(t); i++)
        if (dk_chip(BARE_IDI("dv_usage", (uint32_t)i), t[i].name, t[i].name, S.a.usage == t[i].u, true, 0)) S.a.usage = t[i].u;
    dk_label("Use this when Linux tells that a Btrfs drive is full but it isn't, or after you add a disk.");
}
static void form_step(void) {
    int need = pool_need(S.a.what);
    if (need & POOL_NEED_NAME) field("dv_name", "Name", S.a.name, 31, 0);
    if (need & POOL_NEED_LEVEL) levels();
    if ((need & POOL_NEED_DISKS) && (S.a.what != POOL_IN_FOLDER || S.a.item.kind == POOL_KINDS)) disks_choose();
    if (need & POOL_NEED_SIZE) size_choose();
    if (need & POOL_NEED_FS) file_systems();
    if (need & POOL_NEED_FOLDER) folder_choose();
    if (need & POOL_NEED_USAGE) usages();
    if (S.a.what == POOL_SNAP_SUB) dk_check(BARE_ID("dv_fixed"), "Read-only, so nobody changes it", &S.a.read_only);
}

/* A user types a word before files go away: the end of the serial number of each disk, or the name of the volume. */
static void own_word(char *out, size_t cap) { pool_word(&S.a, out, cap); }
static bool words_ok(void) {
    char w[160];
    if (!pool_loses(S.a.what)) return true;
    for (int i = 0; i < S.a.n; i++) if (!disk_confirm_ok(S.a.d[i].disk, S.typed[i])) return false;
    own_word(w, sizeof w);
    return S.a.n > 0 || (w[0] && !strcmp(w, S.word));
}
static void sure_step(void) {
    if (S.loss[0] && pool_loses(S.a.what)) dk_loss_box(S.loss, "");
    para(S.sure, L.text);
    if (S.note[0]) bare_row(.width = BARE_GROW, .gap = 9) { ui_icon(IC_WARN, 14, L.warn); bare_row(.width = BARE_GROW) para(S.note, L.text); }
    if (!pool_loses(S.a.what)) return;
    for (int i = 0; i < S.a.n; i++) dk_word_field(BARE_IDI("dv_word", (uint32_t)i), S.a.d[i].disk, S.typed[i], sizeof S.typed[i]);
    if (!S.a.n) {
        char w[160], t[260];
        BareBox b = dk_field_box();
        own_word(w, sizeof w);
        snprintf(t, sizeof t, "Enter %s to confirm.", w);
        if (words_ok()) b.border_color = L.good;
        para(t, L.text);
        bare_input(S.word, sizeof S.word, .id = BARE_ID("dv_own"), .style = &b, .width = 260, .caret = L.accent, .label = t);
    }
}

void dk_pools_sheet(bool esc) {
    Step now = S.step;
    bool form = now == V_FORM || now == V_CHECK || now == V_SURE || now == V_RUN || now == V_END, close = false, start = false;
    int go = -1;
    const char *title = form ? pool_verb(S.a.what) : "RAID and volumes";
    if (esc) { if (now == V_FORM || now == V_SURE) { S.step = now = V_LIST; form = false; title = "RAID and volumes"; S.error[0] = 0; } else if (now != V_RUN) { all_free(); return; } }
    SHEET("dv_sheet", title, 720) {
        bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
            ui_icon(IC_TILES, 18, L.accent);
            bare_row(.width = BARE_GROW, .clip = true) text(title, 17, L.text, true);
            bare_row(.pad = { 4, 10, 4, 10 }, .radius = L.liquid ? 11.0f : 4.0f, .color = dk_alpha(L.warn, L.dark ? 40 : 50), .border = app.high_contrast ? 1.0f : 0, .border_color = L.warn)
                text("Experimental", 11.5f, L.text, true);
        }
        if (now == V_RIGHTS) {
            para("Here you see the RAIDs, volume groups, Btrfs drives and ZFS pools of this PC, and you can make and change them.", L.text);
            para(T_ASK_RIGHTS, L.muted);
        } else if (now == V_READ || now == V_CHECK) dk_tank(0, now == V_READ ? "Reading the volumes" : "Checking", "", "");
        else if (now == V_RUN) {
            char t[64] = "";
            if (S.i.total > 1) snprintf(t, sizeof t, "Step %llu of %llu", (unsigned long long)S.i.done + 1, (unsigned long long)S.i.total);
            dk_tank(S.i.total ? (float)S.i.done / (float)S.i.total : 0, "Working. Don't turn off the PC", "", t);
        } else if (now == V_LIST) list_step(&go);
        else if (now == V_FORM) form_step();
        else if (now == V_SURE) sure_step();
        else bare_row(.width = BARE_GROW, .gap = 10) { ui_icon(S.good ? IC_CHECK : IC_WARN, 16, S.good ? L.good : L.warn); bare_row(.width = BARE_GROW) para(S.end, L.text); }
        if (S.error[0] && (now == V_LIST || now == V_FORM || now == V_SURE)) bare_row(.width = BARE_GROW, .gap = 9) { ui_icon(IC_WARN, 14, L.danger); bare_row(.width = BARE_GROW) para(S.error, L.danger); }
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            bare_box(.width = BARE_GROW, .height = 1);
            if (now == V_RIGHTS) {
                if (ui_button(BARE_ID("dv_cancel"), 0, "Cancel", true, false).clicked) close = true;
                if (dk_start_button(BARE_ID("dv_go"), "Continue", false, true)) list_go();
            } else if (now == V_LIST) {
                if (ui_button(BARE_ID("dv_again"), IC_REFRESH, "Read again", true, false).clicked) list_go();
                if (ui_button(BARE_ID("dv_close"), 0, "Close", true, true).clicked) close = true;
            } else if (now == V_FORM || now == V_SURE) {
                if (ui_button(BARE_ID("dv_cancel"), 0, now == V_SURE && pool_need(S.a.what) ? "Back" : "Cancel", true, false).clicked) { S.step = now == V_SURE && pool_need(S.a.what) ? V_FORM : V_LIST; S.error[0] = 0; }
                if (now == V_FORM && ui_button(BARE_ID("dv_next"), 0, "Continue", true, true).clicked) check_go();
                if (now == V_SURE && dk_start_button(BARE_ID("dv_start"), pool_verb(S.a.what), pool_loses(S.a.what), words_ok())) start = true;
            } else if (now == V_END) {
                if (ui_button(BARE_ID("dv_done"), 0, "Done", true, true).clicked) list_go();
            } else if (now != V_RUN && ui_button(BARE_ID("dv_stop"), 0, "Cancel", true, false).clicked) close = true;
        }
    }
    if (start && words_ok()) run();
    if (go == -2) folder_new();
    else if (go >= 0) change((PoolDo)go);
    if (close) all_free();
}

/* ---- for the view and the commands ---- */

bool dk_pools_open(void) { return S.step != V_NONE; }
bool dk_pools_runs(void) { return S.step == V_RUN; }
bool dk_pools_cmd(int cmd) {
    if (cmd != UC_DISKS_VOLUMES) return false;
#ifdef _WIN32
    if (!dk_sample()) { app_toast("This works only on Linux."); return true; }
#endif
    if (S.step == V_RUN) return true;
    if (dk_change_open()) { app_toast("Another disk job is running. Wait until it finishes."); return true; }
    all_free();
    S.sel = S.member = -1;
    S.step = V_RIGHTS;
    if (dk_write_rights()) list_go();
    return true;
}
void dk_pools_quit(void) {
    for (int k = 0; S.step == V_RUN && S.read && k < 500; k++) { DiskReadInfo i; disk_read_info(S.read, &i); if (i.state >= DISK_READ_DONE) break; plat_sleep(20); }
    all_free();
}

#endif
