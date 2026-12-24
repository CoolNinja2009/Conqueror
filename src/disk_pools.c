/* disk_pools.c: the model of RAID, volume groups, Btrfs, ZFS and drives in a folder (disk_pools.h). */
#include "disk_pools.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disk_images.h"

#define MIB (1024ull * 1024)
#define DOT "  \xC2\xB7  "

static bool is_true(const JsonNode *o, const char *k) { const JsonNode *x = json_get(o, k); return x && x->type == JSON_TRUE; }
static void copy_str(char *out, size_t cap, const JsonNode *o, const char *k) { const char *s = json_get_str(o, k); snprintf(out, cap, "%s", s ? s : ""); }
static uint64_t num(const JsonNode *o, const char *k) { double d = json_get_num(o, k, 0); return d > 0 && d < 9.0e18 ? (uint64_t)d : 0; }

/* ---- the list ---- */

void pool_free(PoolList *l) { free(l->v); memset(l, 0, sizeof *l); }

void pool_row(PoolList *l, const JsonNode *o) {
    static const char *const kinds[POOL_KINDS] = { "md", "vg", "lv", "btrfs", "sub", "zpool", "folder" };
    const char *kind = json_get_str(o, "kind");
    int k = 0;
    while (k < POOL_KINDS && (!kind || strcmp(kind, kinds[k]))) k++;
    if (k == POOL_KINDS) return;
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 16;
        PoolItem *v = realloc(l->v, (size_t)cap * sizeof *v);
        if (!v) return;
        l->v = v;
        l->cap = cap;
    }
    PoolItem *i = &l->v[l->n++];
    memset(i, 0, sizeof *i);
    i->kind = (PoolKind)k;
    copy_str(i->id, sizeof i->id, o, "uuid");
    copy_str(i->of, sizeof i->of, o, k == POOL_LV ? "group" : k == POOL_SUB ? "fs" : "");
    copy_str(i->name, sizeof i->name, o, k == POOL_BTRFS ? "label" : k == POOL_SUB ? "path" : k == POOL_FOLDER ? "folder" : "name");
    copy_str(i->dev, sizeof i->dev, o, k == POOL_LV ? "path" : "dev");
    copy_str(i->level, sizeof i->level, o, k == POOL_ZFS ? "health" : "level");
    copy_str(i->fs, sizeof i->fs, o, k == POOL_SUB ? "" : "fs");
    copy_str(i->origin, sizeof i->origin, o, "origin");
    copy_str(i->action, sizeof i->action, o, "action");
    i->size = num(o, "size");
    i->free = num(o, "free");
    i->used = k == POOL_ZFS ? num(o, "used") : 0;
    i->done = num(o, "done");
    i->total = num(o, "total");
    i->speed = num(o, "speed");
    i->sub = num(o, "sub");
    i->parent = num(o, "parent");
    i->degraded = (int)num(o, "degraded");
    i->missing = (int)num(o, "missing");
    i->snapshots = (int)num(o, "snapshots");
    i->system = is_true(o, "system");
    i->snapshot = is_true(o, "snapshot");
    i->plain = is_true(o, "plain");
    i->broken = is_true(o, "broken");
    i->merging = is_true(o, "merging");
    i->read_only = is_true(o, "read_only");
    i->standard = is_true(o, "default");
    i->mounted = is_true(o, "mounted");
    i->here = is_true(o, "here");
    i->percent = k == POOL_LV ? json_get_num(o, "used", -1) : -1;
    const JsonNode *p = json_get(o, "points"), *s = json_get(o, "scrub"), *b = json_get(o, "balance"), *m = json_get(o, k == POOL_VG ? "disks" : k == POOL_BTRFS ? "devices" : "members");
    if (p && p->type == JSON_ARRAY) {
        const char *first = json_str(json_at(p, 0));
        i->n_points = p->count;
        snprintf(i->point, sizeof i->point, "%s", first ? first : "");
    }
    if (s) { copy_str(i->scrub, sizeof i->scrub, s, "state"); i->percent = json_get_num(s, "percent", -1); const char *e = json_get_str(s, "errors"); i->errors = e && *e; }
    if (b) { copy_str(i->balance, sizeof i->balance, b, "state"); i->balance_percent = json_get_num(b, "percent", -1); }
    if (m && m->type == JSON_ARRAY) for (const JsonNode *x = m->child; x && i->n_m < POOL_MEMBERS; x = x->next) {
        PoolMember *q = &i->m[i->n_m++];
        if (json_str(x)) { snprintf(q->dev, sizeof q->dev, "%s", json_str(x)); continue; }
        copy_str(q->dev, sizeof q->dev, x, "dev");
        copy_str(q->slot, sizeof q->slot, x, "slot");
        copy_str(q->state, sizeof q->state, x, "state");
        q->can_fail = is_true(x, "can_fail");
    }
    i->disks = k == POOL_MD ? (int)num(o, "disks") : i->n_m;
}

bool pool_done(PoolList *l, const JsonNode *done) {
    static const char *const tools[POOL_TOOLS] = { "mdadm", "lvm", "btrfs", "zfs", "ext4", "xfs" };
    static const PoolKind order[] = { POOL_MD, POOL_VG, POOL_BTRFS, POOL_ZFS, POOL_FOLDER };
    const JsonNode *t = json_get(done, "tools"), *p = json_get(done, "problems");
    for (int i = 0; i < POOL_TOOLS; i++) l->tool[i] = is_true(t, tools[i]);
    l->problems[0] = 0;
    for (const JsonNode *x = p && p->type == JSON_ARRAY ? p->child : NULL; x; x = x->next) {
        size_t n = strlen(l->problems);
        if (json_str(x)) snprintf(l->problems + n, sizeof l->problems - n, "%s%s", n ? "\n" : "", json_str(x));
    }
    PoolItem *v = l->n ? malloc((size_t)l->n * sizeof *v) : NULL;
    int n = 0;
    if (!v) return done != NULL;
    for (int k = 0; k < 5; k++) for (int i = 0; i < l->n; i++) {
        if (l->v[i].kind != order[k]) continue;
        v[n++] = l->v[i];
        PoolKind child = order[k] == POOL_VG ? POOL_LV : order[k] == POOL_BTRFS ? POOL_SUB : POOL_KINDS;
        for (int c = 0; c < l->n; c++) if (l->v[c].kind == child && !strcmp(l->v[c].of, l->v[i].id) && n < l->n) v[n++] = l->v[c];
    }
    free(l->v);
    l->v = v;
    l->cap = l->n;
    l->n = n;
    return done != NULL;
}
int pool_find(const PoolList *l, PoolKind kind, const char *id, uint64_t sub) {
    for (int i = 0; i < l->n; i++) if (l->v[i].kind == kind && !strcmp(l->v[i].id, id) && (kind != POOL_SUB || l->v[i].sub == sub)) return i;
    return -1;
}

static bool copies(const PoolItem *i) { return i->kind == POOL_MD && i->action[0] && strcmp(i->action, "idle") && strcmp(i->action, "frozen"); }
static bool scrubs(const PoolItem *i) { return !strcmp(i->scrub, "running") || !strcmp(i->scrub, "copies"); }
bool pool_works(const PoolList *l) {
    for (int i = 0; i < l->n; i++) if (copies(&l->v[i]) || scrubs(&l->v[i]) || !strcmp(l->v[i].balance, "running") || l->v[i].merging) return true;
    return false;
}
static float percent(double p) { return p < 0 ? -1 : p > 100 ? 1 : (float)(p / 100); }
float pool_part(const PoolItem *i) {
    if (copies(i)) return i->total ? percent(100.0 * (double)i->done / (double)i->total) : 0;
    if (scrubs(i)) return i->percent < 0 ? 0 : percent(i->percent);
    if (!strcmp(i->balance, "running")) return i->balance_percent < 0 ? 0 : percent(i->balance_percent);
    return -1;
}

static void join(char *out, size_t cap, const char *fmt, ...) {
    char s[400];
    va_list v;
    va_start(v, fmt);
    vsnprintf(s, sizeof s, fmt, v);
    va_end(v);
    size_t n = strlen(out);
    if (s[0]) snprintf(out + n, cap - n, "%s%s", n ? DOT : "", s);
}
static const char *plural(uint64_t n) { return n == 1 ? "" : "s"; }

void pool_title(const PoolItem *i, char *out, size_t cap) {
    if (i->kind == POOL_MD && !strncmp(i->level, "raid", 4)) snprintf(out, cap, "%s (RAID %s)", i->name[0] ? i->name : i->dev, i->level + 4);
    else snprintf(out, cap, "%s", i->name[0] ? i->name : i->kind == POOL_BTRFS ? "Btrfs drive without a name" : i->dev[0] ? i->dev : i->id);
}
void pool_line(const PoolItem *i, char *out, size_t cap) {
    char z[32], f[32];
    out[0] = 0;
    if (i->size) disk_size_text(i->size, z, sizeof z); else z[0] = 0;
    if (i->kind == POOL_MD) {
        join(out, cap, "%s", z);
        join(out, cap, "%d disk%s", i->disks, plural((uint64_t)i->disks));
        if (i->degraded) join(out, cap, "%d disk%s missing", i->degraded, plural((uint64_t)i->degraded));
        if (copies(i)) {
            const char *a = !strcmp(i->action, "check") || !strcmp(i->action, "repair") ? "Checks its copies" : "Copies data";
            uint64_t left = i->speed && i->total > i->done ? (i->total - i->done) / 2 / i->speed : 0;      /* sectors of 512 bytes */
            join(out, cap, i->total ? "%s, %.0f%%" : "%s", a, i->total ? 100.0 * (double)i->done / (double)i->total : 0.0);
            if (left >= 3600) join(out, cap, "About %llu h left", (unsigned long long)((left + 1800) / 3600));
            else if (left) join(out, cap, "About %llu min left", (unsigned long long)(left / 60 + 1));
        } else join(out, cap, "%s", i->degraded ? "" : "Complete");
    } else if (i->kind == POOL_VG) {
        disk_size_text(i->free, f, sizeof f);
        join(out, cap, "%s", z);
        join(out, cap, "%s free", f);
        join(out, cap, "%d disk%s", i->disks, plural((uint64_t)i->disks));
        if (i->missing) join(out, cap, "%d disk%s missing", i->missing, plural((uint64_t)i->missing));
    } else if (i->kind == POOL_LV) {
        join(out, cap, "%s", z);
        if (i->snapshot) {
            join(out, cap, "Snapshot");
            if (i->merging) join(out, cap, "Goes back");
            else if (i->broken) join(out, cap, "Full, so it lost its data");
            else if (i->percent >= 0) join(out, cap, "%.0f%% used", i->percent);
        } else join(out, cap, "%s", i->fs[0] ? i->fs : "No file system");
        if (i->snapshots) join(out, cap, "%d snapshot%s", i->snapshots, plural((uint64_t)i->snapshots));
    } else if (i->kind == POOL_SUB) {
        join(out, cap, i->snapshot ? "Snapshot" : "Subvolume");
        if (i->read_only) join(out, cap, "Read-only");
        if (i->standard) join(out, cap, "Opens by default");
    } else if (i->kind == POOL_FOLDER) {
        join(out, cap, "%s", i->fs);
        join(out, cap, i->mounted ? "Open" : i->here ? "Not open" : "The drive isn't connected");
    } else {
        static const char *const health[][2] = { { "ONLINE", "Good" }, { "DEGRADED", "A disk is missing or failed" }, { "FAULTED", "Failed" }, { "OFFLINE", "Off" }, { "UNAVAIL", "Disks are missing" }, { "SUSPENDED", "Stopped after errors" } };
        join(out, cap, "%s", z);
        if (i->kind == POOL_ZFS) {
            const char *h = i->level;
            for (int k = 0; k < 6; k++) if (!strcmp(h, health[k][0])) h = health[k][1];
            disk_size_text(i->used, f, sizeof f);
            join(out, cap, "%s used", f);
            join(out, cap, "%s", h);
        } else join(out, cap, "%d disk%s", i->disks, plural((uint64_t)i->disks));
        if (scrubs(i)) join(out, cap, i->percent < 0 ? "%s" : "%s, %.0f%%", !strcmp(i->scrub, "copies") ? "Copies data" : "Check runs", i->percent);
        else if (!strcmp(i->scrub, "done")) join(out, cap, i->errors ? "The last check found errors" : "The last check found no errors");
        else if (!strcmp(i->scrub, "stopped")) join(out, cap, "The last check stopped");
        if (!strcmp(i->balance, "running")) join(out, cap, i->balance_percent < 0 ? "Balance runs" : "Balance runs, %.0f%%", i->balance_percent);
        else if (!strcmp(i->balance, "paused")) join(out, cap, "Balance is paused");
    }
    if (i->point[0]) { if (i->n_points > 1) join(out, cap, "Open in %s and %d more", i->point, i->n_points - 1); else join(out, cap, "Open in %s", i->point); }
    if (i->system) join(out, cap, "This system runs on it");
}

/* ---- the actions ---- */

static const struct { const char *op, *verb; int kinds; int need; bool loses; } acts[POOL_DOS] = {
    [POOL_NEW_RAID]     = { "md_create", "New RAID", 0, POOL_NEED_NAME | POOL_NEED_LEVEL | POOL_NEED_DISKS | POOL_NEED_FS, true },
    [POOL_ADD_DISK]     = { "md_add", "Add a disk", 1 << POOL_MD, POOL_NEED_DISKS | POOL_NEED_ONE, true },
    [POOL_FAIL]         = { "md_fail", "Mark as failed", 1 << POOL_MD, 0, false },
    [POOL_TAKE]         = { "md_remove", "Remove disk", 1 << POOL_MD, 0, false },
    [POOL_NEW_GROUP]    = { "vg_create", "New volume group", 0, POOL_NEED_NAME | POOL_NEED_DISKS, true },
    [POOL_GROUP_DISK]   = { "vg_add", "Add a disk", 1 << POOL_VG, POOL_NEED_DISKS | POOL_NEED_ONE, true },
    [POOL_DROP_GROUP]   = { "vg_remove", "Remove group", 1 << POOL_VG, 0, false },
    [POOL_NEW_VOLUME]   = { "lv_create", "New volume", 1 << POOL_VG, POOL_NEED_NAME | POOL_NEED_SIZE | POOL_NEED_FS, false },
    [POOL_GROW]         = { "lv_grow", "Make larger", 1 << POOL_LV, POOL_NEED_SIZE, false },
    [POOL_SHRINK]       = { "lv_shrink", "Make smaller", 1 << POOL_LV, POOL_NEED_SIZE, false },
    [POOL_SNAP]         = { "lv_snapshot", "New snapshot", 1 << POOL_LV, POOL_NEED_NAME | POOL_NEED_SIZE, false },
    [POOL_MERGE]        = { "lv_merge", "Go back to it", 1 << POOL_LV, 0, true },
    [POOL_DROP_VOLUME]  = { "lv_remove", "Remove", 1 << POOL_LV, 0, true },
    [POOL_NEW_SUB]      = { "sub_create", "New subvolume", 1 << POOL_BTRFS | 1 << POOL_SUB, POOL_NEED_NAME, false },
    [POOL_SNAP_SUB]     = { "sub_snapshot", "New snapshot", 1 << POOL_BTRFS | 1 << POOL_SUB, POOL_NEED_NAME, false },
    [POOL_DROP_SUB]     = { "sub_delete", "Delete", 1 << POOL_SUB, 0, true },
    [POOL_SCRUB]        = { "scrub_start", "Check all data", 1 << POOL_BTRFS, 0, false },
    [POOL_SCRUB_STOP]   = { "scrub_stop", "Stop the check", 1 << POOL_BTRFS, 0, false },
    [POOL_BALANCE]      = { "balance_start", "Balance", 1 << POOL_BTRFS, POOL_NEED_USAGE, false },
    [POOL_BALANCE_STOP] = { "balance_stop", "Stop the balance", 1 << POOL_BTRFS, 0, false },
    [POOL_ZFS_SCRUB]    = { "zfs_scrub", "Check all data", 1 << POOL_ZFS, 0, false },
    [POOL_ZFS_STOP]     = { "zfs_stop", "Stop the check", 1 << POOL_ZFS, 0, false },
    [POOL_IN_FOLDER]    = { "folder_add", "Open in a folder", 1 << POOL_MD | 1 << POOL_LV, POOL_NEED_FOLDER | POOL_NEED_DISKS | POOL_NEED_ONE, false },
    [POOL_OUT_FOLDER]   = { "folder_remove", "Remove from the folder", 1 << POOL_FOLDER, 0, false },
};
const char *pool_verb(PoolDo what) { return acts[what].verb; }
bool pool_loses(PoolDo what) { return acts[what].loses; }
int pool_need(PoolDo what) { return acts[what].need; }
bool pool_fits(PoolDo what, const PoolItem *i) {
    if (!acts[what].kinds) return false;
    if (!(acts[what].kinds >> i->kind & 1)) return false;
    if (what == POOL_MERGE) return i->snapshot;
    if (what == POOL_SHRINK || what == POOL_SNAP) return !i->snapshot;
    if (what == POOL_IN_FOLDER) return !i->snapshot && i->fs[0] != 0;
    if (what == POOL_SCRUB || what == POOL_ZFS_SCRUB) return !scrubs(i);
    if (what == POOL_SCRUB_STOP || what == POOL_ZFS_STOP) return scrubs(i) && strcmp(i->scrub, "copies");
    if (what == POOL_BALANCE) return !i->balance[0];
    if (what == POOL_BALANCE_STOP) return i->balance[0] != 0;
    return true;
}
static const char *tool_no(PoolDo what, const PoolList *l) {
    const char *op = acts[what].op;
    if (!strncmp(op, "md_", 3)) return l->tool[POOL_T_MDADM] ? NULL : "Install the package mdadm first";
    if (op[1] == 'g' || op[0] == 'l') return l->tool[POOL_T_LVM] ? NULL : "Install the package lvm2 first";
    if (op[0] == 's' || op[0] == 'b') return l->tool[POOL_T_BTRFS] ? NULL : "Install the package btrfs-progs first";
    return NULL;
}
const char *pool_no(PoolDo what, const PoolList *l, int sel, int member) {
    const char *t = tool_no(what, l);
    if (t) return t;
    if (what == POOL_NEW_RAID || what == POOL_NEW_GROUP || (what == POOL_IN_FOLDER && sel < 0)) return NULL;
    if (sel < 0 || sel >= l->n || !pool_fits(what, &l->v[sel])) return "Select an entry first";
    const PoolItem *i = &l->v[sel];
    bool md = i->kind == POOL_MD, lv = i->kind == POOL_LV;
    int up = lv ? pool_find(l, POOL_VG, i->of, 0) : -1;
    const PoolItem *g = up >= 0 ? &l->v[up] : i;
    if ((lv || i->kind == POOL_VG) && g->system) return "This system runs on this group";
    /* a failed disk of the RAID that the system runs on can go, and a new one can come */
    if (md && i->system && (what == POOL_IN_FOLDER || (what == POOL_FAIL && member >= 0 && member < i->n_m && strstr(i->m[member].state, "in_sync")))) return "This system runs on this RAID";
    if ((lv || i->kind == POOL_VG) && what != POOL_IN_FOLDER && g->missing) return "A disk of the group is missing";
    switch (what) {
    case POOL_ADD_DISK: return !strcmp(i->level, "raid0") || !strcmp(i->level, "linear") ? "This RAID has no copy of its data" : NULL;
    case POOL_FAIL: case POOL_TAKE: {
        if (member < 0 || member >= i->n_m) return "Select a disk of the RAID first";
        const PoolMember *m = &i->m[member];
        bool bad = strstr(m->state, "faulty") != NULL;
        if (what == POOL_FAIL) return bad ? "It's marked already" : !m->can_fail ? copies(i) ? "Wait until the copy is complete" : "The RAID needs this disk" : NULL;
        return bad || !strcmp(m->state, "spare") ? NULL : "Mark it as failed first";
    }
    case POOL_DROP_GROUP: for (int k = 0; k < l->n; k++) if (l->v[k].kind == POOL_LV && !strcmp(l->v[k].of, i->id)) return "Remove its volumes first"; return NULL;
    case POOL_NEW_VOLUME: return i->free ? NULL : "The group has no free space";
    case POOL_GROW: return !g->free ? "The group has no free space" : !i->plain && !i->snapshot ? "Conqueror can't change this kind of volume" : i->snapshots ? "Remove its snapshots first" : NULL;
    case POOL_SHRINK: return i->snapshots ? "Remove its snapshots first" : !i->plain ? "Conqueror can't change this kind of volume" : strcmp(i->fs, "ext4") ? "Only ext4 can get smaller" : NULL;
    case POOL_SNAP: return !g->free ? "The group has no free space" : NULL;
    case POOL_MERGE: return i->merging ? "It goes back already" : i->broken ? "The snapshot lost its data" : NULL;
    case POOL_DROP_VOLUME: return i->snapshots ? "Remove its snapshots first" : i->merging ? "It goes back now" : NULL;
    case POOL_NEW_SUB: case POOL_SNAP_SUB: case POOL_SCRUB: case POOL_BALANCE: {
        int f = i->kind == POOL_SUB ? pool_find(l, POOL_BTRFS, i->of, 0) : sel;
        return f >= 0 && l->v[f].n_points ? NULL : "Open the drive first";
    }
    case POOL_DROP_SUB:
        if (i->standard) return "The drive opens this subvolume by default";
        if (i->n_points) return "It's open as a folder of the system";
        for (int k = 0; k < l->n; k++) if (l->v[k].kind == POOL_SUB && !strcmp(l->v[k].of, i->of) && l->v[k].parent == i->sub) return "Delete the subvolumes in it first";
        return NULL;
    case POOL_IN_FOLDER: return i->n_points ? "It's open already" : NULL;
    default: return NULL;
    }
}

/* ---- the request ---- */

void pool_ask_free(PoolAsk *a) { for (int i = 0; i < a->n; i++) disk_info_free(a->d[i].disk); memset(a, 0, sizeof *a); }
void pool_ask_start(PoolAsk *a, PoolDo what, const PoolList *l, int sel, int member) {
    pool_ask_free(a);
    a->what = what;
    a->member = member;
    if (sel >= 0 && sel < l->n && acts[what].kinds) a->item = l->v[sel];
    else a->item.kind = POOL_KINDS;
    a->level = 1;
    a->usage = 50;
    a->read_only = true;
    if (acts[what].need & POOL_NEED_FS) snprintf(a->fs, sizeof a->fs, "%s", l->tool[POOL_T_EXT4] ? "ext4" : "");
    if (what == POOL_SHRINK || what == POOL_GROW) a->size = a->item.size;
    if (what == POOL_SNAP) {                        /* a tenth of the volume, if there is space */
        int g = pool_find(l, POOL_VG, a->item.of, 0);
        uint64_t most = g >= 0 ? l->v[g].free : 0;
        a->size = a->item.size / 10 / MIB * MIB;
        if (a->size < 256 * MIB) a->size = 256 * MIB;
        if (a->size > most) a->size = most;
    }
}

bool pool_ask_has(const PoolAsk *a, const DiskInfo *d, int part) {
    for (int i = 0; i < a->n; i++) if (a->d[i].part == part && !strcmp(a->d[i].disk->path, d->path)) return true;
    return false;
}
bool pool_ask_disk(PoolAsk *a, const DiskInfo *d, int part) {
    bool one = (acts[a->what].need & POOL_NEED_ONE) != 0, had = pool_ask_has(a, d, part);
    for (int i = 0; i < a->n; i++) if (one || !strcmp(a->d[i].disk->path, d->path)) {      /* one member on each disk */
        disk_info_free(a->d[i].disk);
        memmove(&a->d[i], &a->d[i + 1], (size_t)(a->n - i - 1) * sizeof *a->d);
        a->n--;
        i--;
    }
    if (had) return true;
    if (a->n == POOL_ASK_DISKS) return false;
    DiskInfo *copy = disk_info_copy(d);
    if (!copy) return false;
    a->d[a->n++] = (PoolDisk){ copy, part };
    return true;
}
bool pool_disk_shown(const DiskInfo *d, int part) {
    if (d->error || !d->size) return false;
    if (part < 0) return true;
    return d->parts[part].kind == DISK_PART_DATA && d->parts[part].length >= 256 * MIB;
}
const char *pool_disk_no(const DiskInfo *d, int part, PoolDo what) {
    const DiskPartInfo *p = part >= 0 ? &d->parts[part] : NULL;
    if (what == POOL_IN_FOLDER) {
        if (p ? p->system : d->system) return "This system uses it";
        if (p && p->locked) return "It's locked";
        if (p && p->encrypted) return "It's encrypted";
        if (p && p->mount[0]) return "It's open already";
        return p && !p->fs[0] ? "It has no file system" : NULL;
    }
    if (d->system) return "This system runs on it";
    if (d->read_only) return "Read-only";
    if (d->style == DISK_OTHER) return "Conqueror can't read its layout";
    if (!d->serial[0] && !d->guid[0]) return "It has no serial number";
    if (d->size < 256 * MIB) return "Too small";
    return NULL;
}

static int least_disks(int level) { return level == 5 || level == 10 ? level == 5 ? 3 : 4 : level == 6 ? 4 : 2; }
static bool name_ok(const char *s) {
    size_t n = strlen(s);
    if (!n || n > 30 || !isalnum((unsigned char)s[0])) return false;
    for (; *s; s++) if (!isalnum((unsigned char)*s) && *s != '_' && *s != '-') return false;
    return true;
}
bool pool_wrong(const PoolAsk *a, char *why, size_t cap) {
    int need = acts[a->what].need;
    const PoolItem *i = &a->item;
    why[0] = 0;
    if ((need & POOL_NEED_NAME) && !name_ok(a->name)) snprintf(why, cap, a->name[0] ? "Use only letters without accents, digits, - and _ in the name. It starts with a letter or a digit and has 30 characters or fewer." : "Enter a name first.");
    else if ((need & POOL_NEED_LEVEL) && a->n < least_disks(a->level)) snprintf(why, cap, "RAID %d needs %d disks or more.", a->level, least_disks(a->level));
    else if ((need & POOL_NEED_LEVEL) && a->level == 10 && a->n % 2) snprintf(why, cap, "RAID 10 needs an even number of disks.");
    else if ((need & POOL_NEED_DISKS) && !a->n && i->kind == POOL_KINDS) snprintf(why, cap, "Choose a disk first.");
    else if ((need & POOL_NEED_DISKS) && !a->n && a->what != POOL_IN_FOLDER) snprintf(why, cap, "Choose a disk first.");
    else if ((need & POOL_NEED_FOLDER) && a->folder[0] != '/') snprintf(why, cap, "Choose an empty folder first.");
    else if (a->what == POOL_GROW && a->size <= i->size) snprintf(why, cap, "Enter a size that is larger than now.");
    else if (a->what == POOL_SHRINK && (a->size < 16 * MIB || a->size >= i->size)) snprintf(why, cap, "Enter a size that is smaller than now, and 16 MB or more.");
    else if (a->what == POOL_SNAP && a->size < 16 * MIB) snprintf(why, cap, "A snapshot needs 16 MB or more.");
    else if (a->what == POOL_NEW_VOLUME && a->size && a->size < 16 * MIB) snprintf(why, cap, "A volume needs 16 MB or more.");
    else if ((need & POOL_NEED_USAGE) && (a->usage < 1 || a->usage > 100)) snprintf(why, cap, "Choose how much moves first.");
    return why[0] != 0;
}

typedef struct Buf { char *s; size_t n, cap; bool bad; } Buf;
static void add(Buf *b, const char *fmt, ...) {
    va_list v;
    va_start(v, fmt);
    int k = vsnprintf(NULL, 0, fmt, v);
    va_end(v);
    if (k < 0 || b->bad) { b->bad = true; return; }
    if (b->n + (size_t)k + 1 > b->cap) {
        size_t cap = (b->n + (size_t)k + 1) * 2;
        char *s = realloc(b->s, cap);
        if (!s) { b->bad = true; return; }
        b->s = s;
        b->cap = cap;
    }
    va_start(v, fmt);
    vsnprintf(b->s + b->n, (size_t)k + 1, fmt, v);
    va_end(v);
    b->n += (size_t)k;
}
static void add_str(Buf *b, const char *key, const char *s) {
    char *q = image_quote(s);
    if (q) add(b, ",\"%s\":%s", key, q); else b->bad = true;
    free(q);
}
static void add_disk(Buf *b, const PoolDisk *d) {       /* the members of an object, without its brackets */
    char *j = disk_ref_json(d->disk);
    if (!j) { b->bad = true; return; }
    add(b, "\"disk\":%s", j);
    free(j);
    if (d->part < 0) add(b, ",\"part\":null");
    else {
        const DiskPartInfo *p = &d->disk->parts[d->part];
        add(b, ",\"part\":{\"number\":%d,\"start\":%llu,\"length\":%llu}", p->number, (unsigned long long)p->start, (unsigned long long)p->length);
    }
}
char *pool_ask_json(const PoolAsk *a) {
    Buf b = { 0 };
    const PoolItem *i = &a->item;
    int need = acts[a->what].need;
    add(&b, "{\"op\":\"%s\"", acts[a->what].op);
    switch (a->what) {
    case POOL_ADD_DISK: add_str(&b, "array", i->id); break;
    case POOL_FAIL: case POOL_TAKE:
        if (a->member < 0 || a->member >= i->n_m) b.bad = true;
        else { add_str(&b, "array", i->id); add_str(&b, "device", i->m[a->member].dev); add_str(&b, "slot", i->m[a->member].slot); }
        break;
    case POOL_GROUP_DISK: case POOL_DROP_GROUP: case POOL_NEW_VOLUME: add_str(&b, "group", i->id); break;
    case POOL_GROW: case POOL_SHRINK: case POOL_SNAP: case POOL_MERGE: case POOL_DROP_VOLUME: add_str(&b, "volume", i->id); break;
    case POOL_NEW_SUB: case POOL_SNAP_SUB: case POOL_DROP_SUB:
        add_str(&b, "fs", i->kind == POOL_SUB ? i->of : i->id);
        add(&b, ",\"sub\":%llu", (unsigned long long)(i->kind == POOL_SUB ? i->sub : 5));      /* 5: the top of the file system */
        if (a->what == POOL_DROP_SUB) add_str(&b, "uuid", i->id);
        if (a->what == POOL_SNAP_SUB) add(&b, ",\"read_only\":%s", a->read_only ? "true" : "false");
        break;
    case POOL_SCRUB: case POOL_SCRUB_STOP: case POOL_BALANCE: case POOL_BALANCE_STOP: add_str(&b, "fs", i->id); break;
    case POOL_ZFS_SCRUB: case POOL_ZFS_STOP: add_str(&b, "pool", i->id); break;
    case POOL_IN_FOLDER:
        if (a->n) { add(&b, ","); add_disk(&b, &a->d[0]); } else add_str(&b, i->kind == POOL_MD ? "array" : "volume", i->id);
        add_str(&b, "folder", a->folder);
        break;
    case POOL_OUT_FOLDER: add_str(&b, "folder", i->name); add_str(&b, "uuid", i->id); break;
    default: break;
    }
    if (need & POOL_NEED_NAME) add_str(&b, "name", a->name);
    if (need & POOL_NEED_LEVEL) add(&b, ",\"level\":%d", a->level);
    if (need & POOL_NEED_SIZE) add(&b, ",\"size\":%llu", (unsigned long long)a->size);
    if ((need & POOL_NEED_FS) && a->fs[0]) add_str(&b, "fs", a->fs);
    if (need & POOL_NEED_USAGE) add(&b, ",\"usage\":%d", a->usage);
    if ((need & POOL_NEED_DISKS) && a->what != POOL_IN_FOLDER) {
        add(&b, ",\"members\":[");
        for (int k = 0; k < a->n; k++) { add(&b, k ? ",{" : "{"); add_disk(&b, &a->d[k]); add(&b, "}"); }
        add(&b, "]");
    }
    add(&b, "}");
    if (b.bad) { free(b.s); return NULL; }
    return b.s;
}

/* ---- texts ---- */

void pool_word(const PoolAsk *a, char *out, size_t cap) {
    const char *s = a->item.name, *cut = strrchr(s, '/');
    snprintf(out, cap, "%s", a->what == POOL_DROP_SUB && cut ? cut + 1 : s);
}
static void disk_name(const PoolDisk *d, char *out, size_t cap) {
    char t[160], p[200];
    disk_title(d->disk, t, sizeof t);
    if (d->part < 0) { snprintf(out, cap, "%s", t); return; }
    disk_part_title(&d->disk->parts[d->part], p, sizeof p);
    snprintf(out, cap, "%s on %s", p, t);
}
void pool_loss_text(const PoolAsk *a, char *out, size_t cap) {
    const PoolItem *i = &a->item;
    out[0] = 0;
    if (a->what == POOL_MERGE) snprintf(out, cap, "The volume goes back to the state of this snapshot. All that changed after it goes away, and the snapshot too.");
    else if (a->what == POOL_DROP_VOLUME) snprintf(out, cap, i->snapshot ? "The snapshot %s goes away. The volume keeps its files." : "All files on the volume %s go away.", i->name);
    else if (a->what == POOL_DROP_SUB) snprintf(out, cap, "All files in %s go away. They don't go to the Trash.", i->name);
    else if (a->n) {
        size_t n = (size_t)snprintf(out, cap, "All files on these disks go away:");
        for (int k = 0; k < a->n && n < cap; k++) {
            char t[400];
            disk_name(&a->d[k], t, sizeof t);
            n += (size_t)snprintf(out + n, cap - n, "%s %s", k ? "," : "", t);
        }
        if (n < cap) snprintf(out + n, cap - n, ".");
    }
}
void pool_ask_text(const PoolAsk *a, char *out, size_t cap) {
    char z[32] = "", old[32] = "", t[400] = "";
    const PoolItem *i = &a->item;
    pool_title(i, t, sizeof t);
    if (a->size) disk_size_text(a->size, z, sizeof z); else snprintf(z, sizeof z, "all the free space");
    if (i->size) disk_size_text(i->size, old, sizeof old);
    out[0] = 0;
    switch (a->what) {
    case POOL_NEW_RAID: snprintf(out, cap, "%s becomes a RAID %d of %d disks%s%s.%s", a->name, a->level, a->n, a->fs[0] ? " with " : "", a->fs, a->level ? " You can use it at once, while the disks copy in the background." : ""); break;
    case POOL_ADD_DISK: snprintf(out, cap, i->degraded ? "%s gets a new disk, and the RAID copies its data to it." : "%s gets one more disk. It waits until another disk fails.", t); break;
    case POOL_FAIL: snprintf(out, cap, "%s stops the use of /dev/%s. Then the RAID has one copy less until you add a disk.", t, i->m[a->member].dev); break;
    case POOL_TAKE: snprintf(out, cap, "/dev/%s goes out of %s. Then you can disconnect it.", i->m[a->member].dev, t); break;
    case POOL_NEW_GROUP: snprintf(out, cap, "%d disk%s become%s the volume group %s. Then you can make volumes in it.", a->n, plural((uint64_t)a->n), a->n == 1 ? "s" : "", a->name); break;
    case POOL_GROUP_DISK: snprintf(out, cap, "The volume group %s gets the space of one more disk.", t); break;
    case POOL_DROP_GROUP: snprintf(out, cap, "The empty volume group %s goes away. Its disks are free for other uses.", t); break;
    case POOL_NEW_VOLUME: snprintf(out, cap, "%s gets the volume %s with %s%s%s.", t, a->name, z, a->fs[0] ? " and " : "", a->fs); break;
    case POOL_GROW: snprintf(out, cap, "%s grows from %s to %s. Its files stay.", t, old, z); break;
    case POOL_SHRINK: snprintf(out, cap, "%s gets smaller, from %s to %s. Conqueror closes the volume, checks its files, makes the file system smaller and then the volume. Its files stay, but a backup is a good idea.", t, old, z); break;
    case POOL_SNAP: snprintf(out, cap, "The snapshot %s keeps %s as it is now. It has %s for changes. When they are full, the snapshot is lost, but not the volume.", a->name, t, z); break;
    case POOL_MERGE: snprintf(out, cap, "The volume of %s closes and goes back.", t); break;
    case POOL_DROP_VOLUME: snprintf(out, cap, "%s closes, and its space goes back to the group.", t); break;
    case POOL_NEW_SUB: snprintf(out, cap, "%s gets the subvolume %s.", i->kind == POOL_SUB ? t : "The drive", a->name); break;
    case POOL_SNAP_SUB: snprintf(out, cap, "A %ssnapshot of %s is made as %s in its folder .snapshots. It needs no space until files change.", a->read_only ? "read-only " : "", i->kind == POOL_SUB ? t : "the drive", a->name); break;
    case POOL_DROP_SUB: snprintf(out, cap, "Conqueror deletes %s.", t); break;
    case POOL_SCRUB: case POOL_ZFS_SCRUB: snprintf(out, cap, "Linux reads all data on %s and repairs it from another copy where there is one. It takes hours on a large drive, and you can use the drive in the meantime.", t); break;
    case POOL_SCRUB_STOP: case POOL_ZFS_STOP: snprintf(out, cap, "The check of %s stops. No data changes.", t); break;
    case POOL_BALANCE:
        if (a->usage == 100) snprintf(out, cap, "Linux writes all data on %s again and spreads it over the disks. It can take many hours.", t);
        else snprintf(out, cap, "Linux moves the data of blocks on %s that are less than %d%% full, so their space is free again.", t, a->usage);
        break;
    case POOL_BALANCE_STOP: snprintf(out, cap, "The balance of %s stops after the block in work. What it moved stays.", t); break;
    case POOL_IN_FOLDER: if (a->n) disk_name(&a->d[0], t, sizeof t); snprintf(out, cap, "%s opens in the folder %s, now and at each start. Conqueror saves the old /etc/fstab first. The PC also starts when the drive isn't there.", t, a->folder); break;
    case POOL_OUT_FOLDER: snprintf(out, cap, "The drive in %s closes and doesn't open there at the next start. Its files stay on the drive.", i->name); break;
    default: break;
    }
}
bool pool_plan_text(const JsonNode *done, int *pool, char *out, size_t cap) {
    const JsonNode *c = json_get(done, "checks");
    bool can = is_true(done, "can_apply") && json_get_num(done, "pool", 0) > 0;
    size_t n = 0;
    out[0] = 0;
    *pool = can ? (int)json_get_num(done, "pool", 0) : 0;
    for (const JsonNode *x = c && c->type == JSON_ARRAY ? c->child : NULL; x && n < cap; x = x->next) {
        const char *s = json_get_str(x, "status"), *t = json_get_str(x, "detail");
        if (!s || !t || strcmp(s, can ? "warn" : "fail")) continue;
        n += (size_t)snprintf(out + n, cap - n, "%s%s", n ? "\n" : "", t);
    }
    if (!can && !out[0]) snprintf(out, cap, "Conqueror can't do this here. Nothing changed.");
    return can;
}
void pool_end_text(const PoolAsk *a, const JsonNode *done, char *out, size_t cap) {
    const PoolItem *i = &a->item;
    const char *saved = json_get_str(done, "saved");
    switch (a->what) {
    case POOL_NEW_RAID: snprintf(out, cap, a->fs[0] ? "The RAID %s is ready. Select it in the list to open it in a folder." : "The RAID %s is ready. It has no file system yet.", a->name); break;
    case POOL_ADD_DISK: snprintf(out, cap, "The disk is in the RAID."); break;
    case POOL_FAIL: snprintf(out, cap, "The RAID doesn't use this disk anymore. Remove it next."); break;
    case POOL_TAKE: snprintf(out, cap, "The disk is out of the RAID."); break;
    case POOL_NEW_GROUP: snprintf(out, cap, "The volume group %s is ready. Make a volume in it next.", a->name); break;
    case POOL_GROUP_DISK: snprintf(out, cap, "The volume group has more space now."); break;
    case POOL_DROP_GROUP: snprintf(out, cap, "The volume group is gone."); break;
    case POOL_NEW_VOLUME: snprintf(out, cap, "The volume %s is ready.", a->name); break;
    case POOL_GROW: snprintf(out, cap, "The volume is larger now."); break;
    case POOL_SHRINK: snprintf(out, cap, "The volume is smaller now. It's closed, so open it again to use it."); break;
    case POOL_SNAP: case POOL_SNAP_SUB: snprintf(out, cap, "The snapshot %s is ready.", a->name); break;
    case POOL_MERGE: snprintf(out, cap, "The volume goes back to the snapshot. It's closed, so open it again to use it."); break;
    case POOL_DROP_VOLUME: snprintf(out, cap, i->snapshot ? "The snapshot is gone." : "The volume is gone."); break;
    case POOL_NEW_SUB: snprintf(out, cap, "The subvolume %s is ready.", a->name); break;
    case POOL_DROP_SUB: snprintf(out, cap, "The %s is gone. Linux frees its space in the background.", i->snapshot ? "snapshot" : "subvolume"); break;
    case POOL_SCRUB: case POOL_ZFS_SCRUB: snprintf(out, cap, "The check runs in the background, also after you close Conqueror."); break;
    case POOL_BALANCE: snprintf(out, cap, "The balance runs in the background, also after you close Conqueror."); break;
    case POOL_SCRUB_STOP: case POOL_ZFS_STOP: snprintf(out, cap, "The check stopped."); break;
    case POOL_BALANCE_STOP: snprintf(out, cap, "The balance stopped."); break;
    case POOL_IN_FOLDER: snprintf(out, cap, "The drive is open in %s.%s%s", a->folder, saved ? " The old /etc/fstab is in " : "", saved ? saved : ""); break;
    case POOL_OUT_FOLDER: snprintf(out, cap, "The drive is out of the folder.%s%s", saved ? " The old /etc/fstab is in " : "", saved ? saved : ""); break;
    default: out[0] = 0; break;
    }
}
void pool_fail_text(const char *code, const char *message, const char *check, char *out, size_t cap) {
    static const struct { const char *code, *text; } t[] = {
        { "cancelled", "You didn't give the rights. Nothing changed." },
        { "busy", "Another disk job is running. Wait until it finishes." },
        { "unsupported", "This works only on Linux." },
        { "engine", "A program of Linux failed." },
        { "protocol", "Conqueror and its disk program don't fit together. Install Conqueror again." },
    };
    const char *s = NULL;
    bool said = message && *message && check && *check;      /* a step of the run: its program told why */
    for (int k = 0; k < (int)(sizeof t / sizeof *t); k++) if (code && !strcmp(code, t[k].code)) s = t[k].text;
    if (code && !strcmp(code, "unsupported") && message && *message) s = NULL;      /* for example a program that isn't installed */
    if (!s || said) s = message && *message ? message : "It didn't work.";
    snprintf(out, cap, "%s%s", s, check && !strcmp(check, "later") ? " A part of the work is done. Look at the list to see the state now." : check && !strcmp(check, "first") ? " Nothing changed." : "");
}
