/* disks_spaces.c: storage pools of Windows (Storage Spaces), the request `pool` (docs/notes/disks-read-protocol.md). ConquerorAdmin.exe only.
 *
 * Each change has a plan first. The plan has a hash of all that it depends on: the pool with its disks and spaces, and the disks of the request.
 * The change reads all of it again, and it does nothing when the hash is another one. A disk goes into a pool only when it has no partition, and
 * a disk leaves a pool only when no space has a byte on it. Conqueror never changes a pool that has a part of the running Windows.
 *
 * A value that Windows does not give is never the good one: a disk without IsBoot counts as a disk of Windows, and a pool without spaces must
 * also have no disk with data of a space. */
#include "win.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disks_wmi.h"

#define GIB (1ull << 30)

/* ---- the request ------------------------------------------------------------------------------------------------------------ */

/* An ID of Windows: letters that need no care in a text. */
static bool id_of(const JsonNode *n, char *out, size_t cap) {
    const char *s = json_str(n);
    if (!s || !*s || strlen(s) >= cap) return false;
    for (const char *p = s; *p; p++) if ((unsigned char)*p < 0x20 || (unsigned char)*p > 0x7E) return false;
    snprintf(out, cap, "%s", s);
    return true;
}
static bool name_of(const char *s) {
    size_t n = s ? strlen(s) : 0;
    if (!n || n > 100 || s[0] == ' ' || s[n - 1] == ' ') return false;
    for (const char *p = s; *p; p++) if ((unsigned char)*p < 0x20 || strchr("\"\\/:*?<>|%", *p)) return false;
    return true;
}

bool wd_pool_read(const JsonNode *a, WdPool *p, WdErr *e) {
    static const struct { const char *word; WdPoolDo what; const char *keys; } all[] = {
        { "list", WD_POOL_LIST, "" }, { "new_pool", WD_POOL_NEW, " name disks " }, { "new_space", WD_POOL_SPACE, " pool name layout size " }, { "add_disk", WD_POOL_ADD, " pool disks " },
        { "retire", WD_POOL_RETIRE, " pool disks on " }, { "remove_disk", WD_POOL_REMOVE, " pool disks " }, { "repair", WD_POOL_REPAIR, " pool space " },
        { "delete_space", WD_POOL_DROP_SPACE, " pool space " }, { "delete_pool", WD_POOL_DROP, " pool " },
    };
    const char *word = json_get_str(a, "do"), *step = json_get_str(a, "step"), *plan = json_get_str(a, "plan"), *name = json_get_str(a, "name"), *layout = json_get_str(a, "layout");
    const JsonNode *disks = json_get(a, "disks"), *on = json_get(a, "on");
    int k = -1;
    memset(p, 0, sizeof *p);
    for (int i = 0; word && i < (int)(sizeof all / sizeof *all); i++) if (!strcmp(all[i].word, word)) k = i;
    if (k < 0) return wd_fail(e, "protocol", "The request isn't known.");
    p->what = all[k].what;
    for (const JsonNode *x = a->child; x; x = x->next) {
        char key[40];
        snprintf(key, sizeof key, " %s ", x->key ? x->key : "");
        if (!strcmp(key, " do ") || (p->what != WD_POOL_LIST && (!strcmp(key, " step ") || !strcmp(key, " plan ")))) continue;
        if (!strstr(all[k].keys, key)) return wd_fail(e, "protocol", "The request has an unknown member.");
    }
    if (p->what == WD_POOL_LIST) return true;
    p->apply = step && !strcmp(step, "apply");
    if (!step || (!p->apply && strcmp(step, "plan")) || p->apply != (plan != NULL) || (plan && (strlen(plan) != 16 || plan[strspn(plan, "0123456789abcdef")]))) return wd_fail(e, "protocol", "The step isn't valid.");
    if (plan) snprintf(p->plan, sizeof p->plan, "%s", plan);
    if (strstr(all[k].keys, " pool ") && !id_of(json_get(a, "pool"), p->pool, sizeof p->pool)) return wd_fail(e, "protocol", "The pool isn't valid.");
    if (strstr(all[k].keys, " space ") && !id_of(json_get(a, "space"), p->space, sizeof p->space)) return wd_fail(e, "protocol", "The space isn't valid.");
    if (strstr(all[k].keys, " name ")) {
        if (!name_of(name)) return wd_fail(e, "protocol", "The name isn't valid.");
        snprintf(p->name, sizeof p->name, "%s", name);
    }
    if (strstr(all[k].keys, " disks ")) {
        if (!disks || disks->type != JSON_ARRAY || disks->count < 1 || disks->count > (p->what == WD_POOL_NEW ? WD_POOL_DISKS : 1)) return wd_fail(e, "protocol", "The request has no disk, or too many.");
        for (const JsonNode *d = disks->child; d; d = d->next) {
            if (!id_of(d, p->disk[p->n_disks], sizeof p->disk[0])) return wd_fail(e, "protocol", "The disk isn't valid.");
            for (int i = 0; i < p->n_disks; i++) if (!strcmp(p->disk[i], p->disk[p->n_disks])) return wd_fail(e, "protocol", "A disk is there two times.");
            p->n_disks++;
        }
    }
    if (p->what == WD_POOL_RETIRE) {
        if (!on || (on->type != JSON_TRUE && on->type != JSON_FALSE)) return wd_fail(e, "protocol", "The value isn't valid.");
        p->on = on->type == JSON_TRUE;
    }
    if (p->what == WD_POOL_SPACE) {
        double size = json_get_num(a, "size", -1);
        if (!layout || (strcmp(layout, "simple") && strcmp(layout, "mirror") && strcmp(layout, "parity"))) return wd_fail(e, "protocol", "The layout isn't valid.");
        if (size < 0 || size > 9007199254740991.0 || size != (double)(uint64_t)size) return wd_fail(e, "protocol", "The size isn't valid.");
        snprintf(p->layout, sizeof p->layout, "%s", layout);
        p->size = (uint64_t)size;
    }
    return true;
}

/* ---- what Windows has ---------------------------------------------------------------------------------------------------------- */

enum { LISTS = 9 };
typedef struct Now { JsonNode *sys, *pools, *disks, *spaces, *win, *in, *on, *of, *jobs; } Now;      /* in: pool and space, on: space and disk, of: pool and disk */

static const char *str(const JsonNode *o, const char *key) { const char *s = json_get_str(o, key); return s ? s : ""; }
static bool yes(const JsonNode *o, const char *key) { const JsonNode *n = json_get(o, key); return n && n->type == JSON_TRUE; }
static bool not_no(const JsonNode *o, const char *key) { const JsonNode *n = json_get(o, key); return !n || n->type != JSON_FALSE; }      /* also when Windows doesn't tell it */
static int num(const JsonNode *o, const char *key) { return (int)json_get_num(o, key, -1); }
static double state_of(const JsonNode *o) { return json_num(json_at(json_get(o, "OperationalStatus"), 0), 0); }

static void drop(Now *n) {
    JsonNode **all[] = { &n->sys, &n->pools, &n->disks, &n->spaces, &n->win, &n->in, &n->on, &n->of, &n->jobs };
    for (int i = 0; i < LISTS; i++) { json_free(*all[i]); *all[i] = NULL; }
}
static bool look(WdWmi *w, Now *n, WdErr *e) {
    const struct { JsonNode **to; const char *cls, *props; } all[] = {
        { &n->sys, "MSFT_StorageSubSystem", "Model,SupportsStoragePoolCreation" },
        { &n->pools, "MSFT_StoragePool", "UniqueId,FriendlyName,Size,AllocatedSize,HealthStatus,OperationalStatus,IsPrimordial,IsReadOnly,IsClustered" },
        { &n->disks, "MSFT_PhysicalDisk", "UniqueId,FriendlyName,SerialNumber,Size,AllocatedSize,VirtualDiskFootprint,DeviceId,CanPool,Usage,HealthStatus,OperationalStatus,MediaType,StoragePoolUniqueId" },
        { &n->spaces, "MSFT_VirtualDisk", "UniqueId,FriendlyName,ResiliencySettingName,Size,FootprintOnPool,HealthStatus,OperationalStatus" },
        { &n->win, "MSFT_Disk", "UniqueId,Number,IsBoot,IsSystem,NumberOfPartitions" },
        { &n->in, "MSFT_StoragePoolToVirtualDisk", "StoragePool,VirtualDisk" },
        { &n->on, "MSFT_VirtualDiskToPhysicalDisk", "VirtualDisk,PhysicalDisk" },
        { &n->of, "MSFT_StoragePoolToPhysicalDisk", "StoragePool,PhysicalDisk" },
        { &n->jobs, "MSFT_StorageJob", "Name,JobState,PercentComplete" },
    };
    memset(n, 0, sizeof *n);
    for (int i = 0; i < LISTS; i++) {
        uint32_t err = 0;
        *all[i].to = w->rows(w, all[i].cls, all[i].props, &err);
        if (!*all[i].to) { drop(n); return wd_fail(e, "engine", "Windows doesn't list its %s (0x%08x).", all[i].cls + 5, err); }      /* no decision on a part of the state */
    }
    return true;
}
#define EACH(x, list) for (const JsonNode *x = (list)->child; x; x = x->next)
/* A change needs to know which space is in which pool, and which disk has data of a space. */
static bool whole(const Now *n, WdErr *e) {
    if (!wd_wmi_linked(n->in, "StoragePool", n->pools) || !wd_wmi_linked(n->in, "VirtualDisk", n->spaces) || !wd_wmi_linked(n->on, "VirtualDisk", n->spaces) || !wd_wmi_linked(n->on, "PhysicalDisk", n->disks) ||
        !wd_wmi_linked(n->of, "StoragePool", n->pools) || !wd_wmi_linked(n->of, "PhysicalDisk", n->disks))
        return wd_fail(e, "engine", "The lists of Windows don't agree. Nothing was written.");
    EACH(s, n->spaces) {
        int pools = 0;
        EACH(x, n->in) pools += wd_wmi_same(str(x, "VirtualDisk"), str(s, "path"));
        if (!pools) return wd_fail(e, "engine", "Windows shows a space without its pool. Nothing was written.");
    }
    return true;
}

/* The one object with this ID. Two of them: none, because nobody knows which one the user means. */
static const JsonNode *one(const JsonNode *list, const char *id) {
    const JsonNode *found = NULL;
    EACH(x, list) if (!strcmp(str(x, "UniqueId"), id)) { if (found) return NULL; found = x; }
    return found && *str(found, "path") ? found : NULL;
}
/* Not each Windows gives StoragePoolUniqueId, so the list of links counts too. */
static bool in_pool(const Now *n, const JsonNode *disk, const JsonNode *pool) {
    if (*str(pool, "UniqueId") && !strcmp(str(disk, "StoragePoolUniqueId"), str(pool, "UniqueId"))) return true;
    EACH(x, n->of) if (wd_wmi_same(str(x, "StoragePool"), str(pool, "path")) && wd_wmi_same(str(x, "PhysicalDisk"), str(disk, "path"))) return true;
    return false;
}
static bool space_in(const Now *n, const JsonNode *space, const JsonNode *pool) {
    EACH(x, n->in) if (wd_wmi_same(str(x, "StoragePool"), str(pool, "path")) && wd_wmi_same(str(x, "VirtualDisk"), str(space, "path"))) return true;
    return false;
}
/* DeviceId is a text with the number of the disk. A space and its disk have one ID. -1: Windows has no such disk now. */
static int number_of(const JsonNode *disk) {
    const char *s = str(disk, "DeviceId");
    return *s && strlen(s) < 5 && !s[strspn(s, "0123456789")] ? atoi(s) : -1;
}
static const JsonNode *win_disk(const Now *n, int number, const char *id) {
    EACH(x, n->win) if (number >= 0 ? num(x, "Number") == number : *id && !strcmp(str(x, "UniqueId"), id)) return x;
    return NULL;
}
static const DiskInfo *known(const DiskList *l, int number) {
    for (int i = 0; l && i < l->count; i++) if (l->disks[i].number == number) return &l->disks[i];
    return NULL;
}
static bool is_windows(const DiskList *l, const JsonNode *win) {
    const DiskInfo *d = known(l, num(win, "Number"));
    return not_no(win, "IsBoot") || not_no(win, "IsSystem") || (d && d->system);
}

static bool refuse(WdErr *e, const char *check, const char *text) {
    wd_fail(e, "check", "%s", text);
    snprintf(e->check, sizeof e->check, "%s", check);
    return false;
}

/* This disk can go into a pool: Windows permits it, and all that Conqueror sees says that it is empty. */
static bool is_free(const Now *n, const DiskList *l, const JsonNode *disk, WdErr *e) {
    int number = number_of(disk);
    const JsonNode *win = number >= 0 ? win_disk(n, number, "") : NULL;
    const DiskInfo *d = known(l, number);
    if (!win || !d || d->error) return refuse(e, "unknown", "Windows doesn't show this disk in its list of disks.");
    if (is_windows(l, win)) return refuse(e, "system", "The running Windows uses this disk.");
    if (num(win, "NumberOfPartitions") != 0 || d->n_parts) return refuse(e, "partitions", "The disk has partitions.");
    if (d->read_only || d->health.level == DISK_HEALTH_FAILING || num(disk, "HealthStatus") != 0) return refuse(e, "health", "The disk is read-only, or it isn't healthy.");
    if (!yes(disk, "CanPool")) return refuse(e, "can_pool", "Windows can't use this disk in a pool.");
    if ((uint64_t)json_get_num(disk, "Size", 0) != d->size) return refuse(e, "unknown", "Two lists of Windows show different sizes for this disk.");
    return true;
}

/* ---- the plan ------------------------------------------------------------------------------------------------------------------- */

static void mix(uint64_t *h, const char *s) {
    for (;; s++) { *h = (*h ^ (unsigned char)*s) * 1099511628211ull; if (!*s) return; }
}
static void mix_path(uint64_t *h, const char *s) {                        /* the case of a path can change */
    char t[4000];
    snprintf(t, sizeof t, "%s", s);
    _strlwr(t);
    mix(h, t);
}
static void mix_num(uint64_t *h, double v) { char t[40]; snprintf(t, sizeof t, "%.0f", v); mix(h, t); }
static void mix_disk(uint64_t *h, const Now *n, const JsonNode *d) {
    const JsonNode *win = win_disk(n, number_of(d), "");
    mix_path(h, str(d, "path")); mix(h, str(d, "UniqueId")); mix(h, str(d, "SerialNumber")); mix(h, str(d, "DeviceId")); mix(h, str(d, "StoragePoolUniqueId"));
    mix_num(h, json_get_num(d, "Size", 0)); mix_num(h, num(d, "Usage")); mix_num(h, num(d, "HealthStatus")); mix_num(h, win ? num(win, "NumberOfPartitions") : -1);
}
/* Sums, because Windows can give its objects in another order each time. */
static void hash_of(const WdPool *p, const Now *n, const JsonNode *pool, char out[20]) {
    uint64_t h = 14695981039346656037ull, sum = 0;
    mix_num(&h, p->what); mix(&h, p->pool); mix(&h, p->space); mix(&h, p->name); mix(&h, p->layout); mix_num(&h, (double)p->size); mix_num(&h, p->on);
    for (int i = 0; i < p->n_disks; i++) { const JsonNode *d = one(n->disks, p->disk[i]); mix(&h, p->disk[i]); if (d) mix_disk(&h, n, d); }
    if (pool) {
        mix_path(&h, str(pool, "path")); mix(&h, str(pool, "FriendlyName")); mix_num(&h, num(pool, "HealthStatus")); mix_num(&h, yes(pool, "IsReadOnly"));
        EACH(d, n->disks) if (in_pool(n, d, pool)) { uint64_t k = 14695981039346656037ull; mix_disk(&k, n, d); sum += k; }
        EACH(s, n->spaces) if (space_in(n, s, pool)) {
            uint64_t k = 14695981039346656037ull;
            mix_path(&k, str(s, "path")); mix(&k, str(s, "FriendlyName")); mix(&k, str(s, "ResiliencySettingName")); mix_num(&k, json_get_num(s, "Size", 0)); mix_num(&k, num(s, "HealthStatus"));
            sum += k * 3;
        }
    }
    snprintf(out, 20, "%016llx", (unsigned long long)(h ^ (sum * 31)));
}

/* The method of Windows for this change, with its values. */
typedef struct Step { const char *path, *method; WdBuf args; bool loses; char warn[60]; uint64_t most; } Step;

static void paths(WdBuf *b, const WdPool *p, const Now *n) {
    wd_put(b, "\"PhysicalDisks\":[");
    for (int i = 0; i < p->n_disks; i++) { if (i) wd_put(b, ","); wd_str(b, str(one(n->disks, p->disk[i]), "path"), 4000); }
    wd_put(b, "]");
}
static const char *setting(const char *layout) { return !strcmp(layout, "mirror") ? "Mirror" : !strcmp(layout, "parity") ? "Parity" : "Simple"; }

static bool examine(WdWmi *w, const DiskList *l, const WdPool *p, const Now *n, const JsonNode **out_pool, Step *s, WdErr *e) {
    const JsonNode *pool = NULL, *space = NULL, *disk = NULL;
    int usable = 0, spaces = 0, sick = 0, here = 0;
    WdBuf *b = &s->args;
    if (p->pool[0]) {
        pool = one(n->pools, p->pool);
        if (!pool || yes(pool, "IsPrimordial")) return wd_fail(e, "identity", "The pool isn't there anymore.");
        if (not_no(pool, "IsClustered")) return refuse(e, "cluster", "A cluster of servers uses this pool.");
        if (not_no(pool, "IsReadOnly")) return refuse(e, "read_only", "The pool is read-only. Windows does this when too many of its disks are missing.");
        EACH(d, n->disks) if (in_pool(n, d, pool) && num(d, "Usage") == 1 && num(d, "HealthStatus") == 0) usable++;
        EACH(v, n->spaces) if (space_in(n, v, pool)) {
            const JsonNode *win = win_disk(n, -1, str(v, "UniqueId"));
            if (win && is_windows(l, win)) return refuse(e, "system", "The running Windows uses this pool.");
            spaces++;
            sick += num(v, "HealthStatus") != 0;
        }
    }
    if (p->space[0]) {
        space = one(n->spaces, p->space);
        if (!space || !space_in(n, space, pool)) return wd_fail(e, "identity", "The space isn't in this pool anymore.");
    }
    for (int i = 0; i < p->n_disks; i++) {
        disk = one(n->disks, p->disk[i]);
        if (!disk) return wd_fail(e, "identity", "A disk of the request isn't connected.");
        if (p->what == WD_POOL_NEW || p->what == WD_POOL_ADD) { if (!is_free(n, l, disk, e)) return false; }
        else if (!in_pool(n, disk, pool)) return wd_fail(e, "identity", "The disk isn't in this pool anymore.");
    }
    *out_pool = pool;
    s->path = pool ? str(pool, "path") : "";
    wd_put(b, "{");
    switch (p->what) {
    case WD_POOL_NEW: {
        const JsonNode *sys = NULL;
        int count = 0;
        EACH(x, n->sys) if (!strcmp(str(x, "Model"), "Windows Storage") && yes(x, "SupportsStoragePoolCreation")) { sys = x; count++; }
        if (count != 1) return wd_fail(e, "unsupported", "This Windows can't make a storage pool.");
        EACH(x, n->pools) if (!strcmp(str(x, "FriendlyName"), p->name)) return refuse(e, "name", "Another pool has this name.");
        s->path = str(sys, "path");
        s->method = "CreateStoragePool";
        s->loses = true;                              /* a disk without partitions can have data that Windows doesn't know */
        wd_put(b, "\"FriendlyName\":");
        wd_str(b, p->name, 400);
        wd_put(b, ",");
        paths(b, p, n);
        wd_put(b, ",");
        break;
    }
    case WD_POOL_ADD:
        s->method = "AddPhysicalDisk";
        s->loses = true;
        paths(b, p, n);
        wd_put(b, ",\"Usage\":1,");
        break;
    case WD_POOL_SPACE: {
        int least = !strcmp(p->layout, "mirror") ? 2 : !strcmp(p->layout, "parity") ? 3 : 1;
        if (usable < least) return refuse(e, "count", least == 3 ? "Parity needs three healthy disks in the pool." : least == 2 ? "A mirror needs two healthy disks in the pool." : "The pool has no healthy disk.");
        EACH(v, n->spaces) if (space_in(n, v, pool) && !strcmp(str(v, "FriendlyName"), p->name)) return refuse(e, "name", "Another space of the pool has this name.");
        char ask[80];
        JsonNode *back = NULL;
        snprintf(ask, sizeof ask, "{\"ResiliencySettingName\":\"%s\"}", setting(p->layout));
        uint32_t r = w->call(w, str(pool, "path"), "GetSupportedSize", ask, &back);      /* it only reads */
        s->most = (uint64_t)json_get_num(back, "VirtualDiskSizeMax", 0);
        json_free(back);
        if (r || s->most < GIB) return refuse(e, "room", "The pool has no room for a space of this kind.");
        if (p->size && (p->size < GIB || p->size > s->most)) return refuse(e, "size", "The size is too small, or the pool has less room.");
        if (least == 1) snprintf(s->warn, sizeof s->warn, "no_copy");
        s->method = "CreateVirtualDisk";
        wd_put(b, "\"FriendlyName\":");
        wd_str(b, p->name, 400);
        wd_put(b, ",\"ResiliencySettingName\":\"%s\",\"ProvisioningType\":2,", setting(p->layout));      /* fixed: the space never has less room than it says */
        if (p->size) wd_put(b, "\"Size\":%llu,", (unsigned long long)p->size); else wd_put(b, "\"UseMaximumSize\":true,");
        break;
    }
    case WD_POOL_RETIRE:
        if (p->on == (num(disk, "Usage") == 4)) return wd_fail(e, "changed", "The disk has this state already.");
        if (!p->on && num(disk, "HealthStatus") != 0) return refuse(e, "health", "The disk isn't healthy.");
        if (p->on) {
            double room = 0;
            EACH(d, n->disks) if (d != disk && in_pool(n, d, pool) && num(d, "Usage") == 1 && num(d, "HealthStatus") == 0) room += json_get_num(d, "Size", 0) - json_get_num(d, "AllocatedSize", 0);
            if (room < json_get_num(disk, "VirtualDiskFootprint", 0)) snprintf(s->warn, sizeof s->warn, "room");      /* add a disk first, or the repair can't end */
        }
        s->path = str(disk, "path");
        s->method = "SetUsage";
        wd_put(b, "\"Usage\":%d}", p->on ? 4 : 1);
        return true;
    case WD_POOL_REMOVE:
        if (num(disk, "Usage") != 4) return refuse(e, "retire", "Retire the disk first.");
        EACH(x, n->jobs) if (num(x, "JobState") < 7) return refuse(e, "job", "Windows still works on a pool.");
        if (sick) return refuse(e, "repair", "A space of the pool isn't healthy. Repair it first.");
        EACH(x, n->on) if (wd_wmi_same(str(x, "PhysicalDisk"), str(disk, "path"))) return refuse(e, "data", "A space still has data on this disk. Repair the spaces first.");
        if (json_get_num(disk, "VirtualDiskFootprint", 1) != 0) return refuse(e, "data", "A space still has data on this disk. Repair the spaces first.");
        s->method = "RemovePhysicalDisk";
        paths(b, p, n);
        wd_put(b, ",");
        break;
    case WD_POOL_REPAIR:
        s->path = str(space, "path");
        s->method = "Repair";
        wd_put(b, "\"RunAsJob\":true}");              /* it can work for hours. The list shows its progress */
        return true;
    case WD_POOL_DROP_SPACE: {
        const JsonNode *win = win_disk(n, -1, str(space, "UniqueId"));
        if (win ? !known(l, num(win, "Number")) : state_of(space) != 0xD002) return refuse(e, "unknown", "Windows doesn't show the disk of this space.");      /* detached: it has no disk */
        s->path = str(space, "path");
        s->method = "DeleteObject";
        s->loses = true;
        break;
    }
    case WD_POOL_DROP:
        if (spaces) return refuse(e, "spaces", "The pool has a space. Delete the spaces first.");
        /* the list of the spaces can be late. The disks know it too */
        EACH(d, n->disks) if (in_pool(n, d, pool)) {
            here++;
            if (json_get_num(d, "VirtualDiskFootprint", 1) != 0) return refuse(e, "data", "The disks of the pool still have data of a space.");
        }
        if (!here) return refuse(e, "unknown", "Windows doesn't show the disks of this pool.");
        s->method = "DeleteObject";
        break;
    default: return wd_fail(e, "protocol", "The request isn't known.");
    }
    wd_put(b, "\"RunAsJob\":false}");
    return true;
}

/* ---- the answer ----------------------------------------------------------------------------------------------------------------- */

static void put_disk(WdBuf *b, const JsonNode *d, bool first) {
    wd_put(b, "%s{\"id\":", first ? "" : ",");
    wd_str(b, str(d, "UniqueId"), 299);
    wd_put(b, ",\"name\":");
    wd_str(b, str(d, "FriendlyName"), 100);
    wd_put(b, ",\"serial\":");
    wd_str(b, str(d, "SerialNumber"), 60);
    wd_put(b, ",\"number\":%d,\"size\":%.0f,\"used\":%.0f,\"usage\":%d,\"health\":%d,\"lost\":%s,\"media\":%d}", number_of(d), json_get_num(d, "Size", 0), json_get_num(d, "VirtualDiskFootprint", 0), num(d, "Usage"), num(d, "HealthStatus"),
           state_of(d) == 12 || state_of(d) == 13 ? "true" : "false", num(d, "MediaType"));      /* no contact, or a lost connection */
}
static void put_list(WdBuf *b, const Now *n, const DiskList *l) {
    bool first = true;
    wd_put(b, ",\"pools\":[");
    EACH(p, n->pools) {
        if (yes(p, "IsPrimordial")) continue;
        wd_put(b, "%s{\"id\":", first ? "" : ",");
        first = false;
        wd_str(b, str(p, "UniqueId"), 299);
        wd_put(b, ",\"name\":");
        wd_str(b, str(p, "FriendlyName"), 120);
        wd_put(b, ",\"size\":%.0f,\"used\":%.0f,\"health\":%d,\"read_only\":%s,\"disks\":[", json_get_num(p, "Size", 0), json_get_num(p, "AllocatedSize", 0), num(p, "HealthStatus"), yes(p, "IsReadOnly") ? "true" : "false");
        bool start = true;
        EACH(d, n->disks) if (in_pool(n, d, p)) { put_disk(b, d, start); start = false; }
        wd_put(b, "],\"spaces\":[");
        start = true;
        EACH(s, n->spaces) if (space_in(n, s, p)) {
            const JsonNode *win = win_disk(n, -1, str(s, "UniqueId"));
            wd_put(b, "%s{\"id\":", start ? "" : ",");
            start = false;
            wd_str(b, str(s, "UniqueId"), 299);
            wd_put(b, ",\"name\":");
            wd_str(b, str(s, "FriendlyName"), 120);
            wd_put(b, ",\"layout\":");
            wd_str(b, str(s, "ResiliencySettingName"), 20);
            wd_put(b, ",\"size\":%.0f,\"used\":%.0f,\"health\":%d,\"detached\":%s,\"number\":%d,\"system\":%s}", json_get_num(s, "Size", 0), json_get_num(s, "FootprintOnPool", 0), num(s, "HealthStatus"),
                   state_of(s) == 0xD002 ? "true" : "false", win ? num(win, "Number") : -1, win && is_windows(l, win) ? "true" : "false");
        }
        wd_put(b, "]}");
    }
    wd_put(b, "],\"free\":[");
    first = true;
    EACH(d, n->disks) { WdErr no = { 0 }; if (yes(d, "CanPool") && is_free(n, l, d, &no)) { put_disk(b, d, first); first = false; } }
    int work = -1;
    EACH(x, n->jobs) if (num(x, "JobState") < 7) work = num(x, "PercentComplete");      /* 7: completed; above it: ended in another way */
    wd_put(b, "],\"work\":%d", work);
}

static const char *reason(uint32_t r) {
    switch (r) {
    case 1: return "Windows can't do this with this pool.";
    case 5: return "Windows didn't accept the values.";
    case 6: return "A program uses it.";
    case 40001: case 0x80041003: return "Windows refused the access.";
    case 4097: case 40000: case 40002: case 48004: case 51001: return "The pool has too little room, or too few disks.";
    case 48006: case 48011: case 50001: case 50003: return "The pool or a space isn't healthy enough for it.";
    case 51004: return "The disk is still in use.";
    case 51007: return "The pool needs its last disks.";
    default: return "Windows didn't take the change.";
    }
}

bool wd_pool_work(WdWmi *w, const DiskList *l, const WdPool *p, WdBuf *out, WdErr *e) {
    Now n;
    if (!look(w, &n, e)) return false;
    if (p->what == WD_POOL_LIST) { put_list(out, &n, l); drop(&n); return true; }
    Step s = { 0 };
    const JsonNode *pool = NULL;
    char hash[20] = "";
    bool ok = whole(&n, e) && examine(w, l, p, &n, &pool, &s, e);
    if (ok) hash_of(p, &n, pool, hash);
    if (ok && s.args.bad) ok = wd_fail(e, "engine", "Not enough memory.");
    if (ok && p->apply && strcmp(hash, p->plan)) ok = wd_fail(e, "changed", "The pool or a disk changed after the plan. Nothing was written.");
    if (ok && !p->apply) wd_put(out, ",\"plan\":\"%s\",\"loses\":%s,\"warn\":\"%s\",\"most\":%llu", hash, s.loses ? "true" : "false", s.warn, (unsigned long long)s.most);
    else if (ok) {
        uint32_t r = w->call(w, s.path, s.method, s.args.s, NULL);
        if (r && r != 4096) ok = wd_fail(e, r == 40001 || r == 0x80041003 ? "denied" : r == 6 ? "in_use" : "engine", "%s (%s, %u)", reason(r), s.method, r);
        else wd_put(out, ",\"runs\":%s", r ? "true" : "false");
    }
    wd_buf_free(&s.args);
    drop(&n);
    return ok;
}
