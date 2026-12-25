/* ui_disks_watch.c: what Conqueror tells about the disks while the user does other work: a disk came or went, a drive is almost full, or a
 * health value became worse (docs/plans/m24-disk-suite.md, features 15, 16, 28 and 29). It also saves the history.
 *
 * A worker reads the list a few seconds after the start (This PC shows drives from it: ui_rodrives.c), after each change of the disks and each half hour. It asks for no rights. The switch
 * is `disks.messages` (Settings). Without it there are no messages, and the history goes on. */
#include "ui_disks_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "db.h"
#include "ui_commands.h"
#include "ui_rodrives.h"
#include "util.h"
#include "words.h"
#include "plat/plat_sync.h"

enum { FIRST_S = 3, EACH_S = 1800, KNOWN = 48 };

static struct {
    PlatLock lock;
    PlatThread *thread;
    DiskList *list;            /* from the worker */
    bool ready;
    DiskList *last;            /* the list before: a copy */
    uint32_t revision;
    double next;
    bool started;
    struct { char key[DISK_KEY_CAP]; DiskHealthPoint p; bool set; DiskHist *hist; DiskHealthPoint wait; bool waits; char name[128]; } disk[KNOWN];
    int n;
} W;

bool ui_disks_messages(void) { return db_get_bool("disks.messages", true); }
void ui_disks_set_messages(bool on) { db_set_bool("disks.messages", on); }

static void copy_free(DiskList *l) {
    if (!l) return;
    for (int i = 0; i < l->count; i++) free(l->disks[i].parts);
    free(l->disks);
    free(l);
}
static DiskList *copy_of(const DiskList *l) {
    DiskList *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    c->disks = calloc(l->count ? (size_t)l->count : 1, sizeof *c->disks);
    if (!c->disks) { free(c); return NULL; }
    for (int i = 0; i < l->count; i++) {
        const DiskInfo *d = &l->disks[i];
        c->disks[i] = *d;
        c->disks[i].parts = NULL;
        c->disks[i].n_parts = 0;
        c->count++;
        if (!d->n_parts) continue;
        c->disks[i].parts = malloc((size_t)d->n_parts * sizeof *d->parts);
        if (!c->disks[i].parts) { copy_free(c); return NULL; }
        memcpy(c->disks[i].parts, d->parts, (size_t)d->n_parts * sizeof *d->parts);
        c->disks[i].n_parts = d->n_parts;
    }
    return c;
}

static void say(const char *t, int cmd) {
    if (!ui_disks_messages() || ui_disks_shown()) return;       /* the view shows it already */
    app_toast("%s", t);
    app.toast_cmd = cmd;
    app.toast_cmd_label = "Show";
}

static void worse_text(char *out, size_t cap, const char *name, const DiskWorse *w) {
    switch (w->kind) {
    case DISK_WORSE_BAD_SECTORS: snprintf(out, cap, "%s has new bad sectors. Copy the files that you want to keep.", name); break;
    case DISK_WORSE_MEDIA_ERRORS: snprintf(out, cap, "%s has new read or write errors. Copy the files that you want to keep.", name); break;
    case DISK_WORSE_CABLE_ERRORS: snprintf(out, cap, "%s has new errors on its cable. Try a different cable or port.", name); break;
    case DISK_WORSE_WEAR: snprintf(out, cap, "%s used %d%% of its planned life.", name, (int)w->new_value); break;
    case DISK_WORSE_LIFE_LOW: snprintf(out, cap, "%s has %d%% of its planned life left.", name, (int)w->new_value); break;
    case DISK_WORSE_HOT: snprintf(out, cap, "%s is hot: %d \xC2\xB0" "C.", name, (int)w->new_value); break;
    default: snprintf(out, cap, w->new_value == DISK_HEALTH_FAILING ? "%s is failing. Copy the files that you want to keep." : "The health of %s became worse.", name); break;
    }
}
/* A value that a read does not give keeps its last one, so the next comparison is with the last known value. */
static void keep(int i, const DiskHealthPoint *p) {
    DiskHealthPoint q = *p, *o = &W.disk[i].p;
    if (W.disk[i].set) {
        if (q.level == DISK_HEALTH_NONE) q.level = o->level;
        if (q.wear_percent < 0) q.wear_percent = o->wear_percent;
        if (q.life_left_percent < 0) q.life_left_percent = o->life_left_percent;
        if (q.bad_sectors < 0) q.bad_sectors = o->bad_sectors;
        if (q.media_errors < 0) q.media_errors = o->media_errors;
        if (q.cable_errors < 0) q.cable_errors = o->cable_errors;
        if (q.celsius < 0) q.celsius = o->celsius;
    }
    *o = q;
    W.disk[i].set = true;
}
static void compare(int i, const DiskHealthPoint *p) {
    DiskWorse w[DISK_WORSE_KINDS];
    char t[320];
    int n = W.disk[i].set ? disk_health_worse(&W.disk[i].p, p, w, DISK_WORSE_KINDS) : 0;
    if (n) { worse_text(t, sizeof t, W.disk[i].name, &w[0]); say(t, UC_DISKS_HEALTH); }
    keep(i, p);
}

void dk_watch_health(const DiskInfo *d, const DiskHealthPoint *p) {
    char key[DISK_KEY_CAP];
    if (!disk_key(d, key, sizeof key)) return;
    disks_hist_health(d, p);
    int i = 0;
    while (i < W.n && strcmp(W.disk[i].key, key)) i++;
    if (i == W.n) {   /* the first time in this run: compare with the last saved point */
        if (W.n == KNOWN) return;
        W.n++;
        snprintf(W.disk[i].key, sizeof W.disk[i].key, "%s", key);
        disk_title(d, W.disk[i].name, sizeof W.disk[i].name);
        W.disk[i].wait = *p;
        W.disk[i].waits = true;
        W.disk[i].hist = disks_hist_ask(key, app_wake);
        if (!W.disk[i].hist) { W.disk[i].waits = false; compare(i, p); }
        return;
    }
    if (W.disk[i].waits) { W.disk[i].wait = *p; return; }
    compare(i, p);
}

static void points_of(const DiskList *l) {   /* the values that the system gives without rights */
    for (int i = 0; i < l->count; i++) {
        const DiskHealth *h = &l->disks[i].health;
        if (h->level == DISK_HEALTH_NONE && !h->detailed) continue;
        DiskHealthPoint p = { .level = h->level, .celsius = -1, .wear_percent = -1, .life_left_percent = -1, .hours = -1, .starts = -1, .bad_sectors = -1, .media_errors = -1,
                              .cable_errors = -1, .unsafe_stops = -1, .bytes_written = -1, .bytes_read = -1 };
        if (h->detailed) {
            p.celsius = h->celsius;
            p.wear_percent = h->wear_percent;
            p.hours = h->hours;
            p.bad_sectors = h->bad_sectors;
            p.media_errors = h->media_errors;
            p.unsafe_stops = h->unsafe_stops;
            p.bytes_written = h->bytes_written;
        }
        dk_watch_health(&l->disks[i], &p);
    }
}

void dk_watch_list(const DiskList *l) {
    DiskChange c[16];
    char name[400], size[32], t[600];
    if (!l) return;
    ui_rodrives_list(l);
    int n = disks_changes(W.last, l, c, countof(c));
    for (int i = n - 1; i >= 0; i--) {   /* one toast shows at a time: the first change is the last one that is set */
        disk_title(c[i].disk, name, sizeof name);
        if (c[i].kind == DISK_CHANGE_ARRIVED) { disk_size_text(c[i].disk->size, size, sizeof size); snprintf(t, sizeof t, "%s connected, %s.", name, size); }
        else if (c[i].kind == DISK_CHANGE_GONE) snprintf(t, sizeof t, "%s is gone.", name);
        else {
            disk_part_title(c[i].part, name, sizeof name);
            disk_size_text(c[i].part->free, size, sizeof size);
            snprintf(t, sizeof t, "%s is almost full: %s free.", name, size);
        }
        say(t, c[i].kind == DISK_CHANGE_FULL ? UC_CLEAN : UC_DISKS);
    }
    disks_hist_seen(l);
    points_of(l);
    copy_free(W.last);
    W.last = copy_of(l);
}

static uint32_t watch_worker(void *arg) {
    (void)arg;
    uint32_t err = 0;
    DiskList *l = plat_disks_read(&err);
    plat_lock(&W.lock);
    W.list = l;
    W.ready = true;
    plat_unlock(&W.lock);
    app_wake();
    return 0;
}

void dk_watch_frame(void) {
    if (dk_sample()) return;
    for (int i = 0; i < W.n; i++) {
        const DiskHistData *h = W.disk[i].hist ? disks_hist_take(W.disk[i].hist) : NULL;
        if (!h) continue;
        for (int k = 0; k < h->n_health; k++) {   /* the last known value of each kind, without the row that this run just saved */
            if (h->health[k].time + 1000 * 60 > db_now()) continue;
            keep(i, &h->health[k]);
        }
        disks_hist_free(W.disk[i].hist);
        W.disk[i].hist = NULL;
        W.disk[i].waits = false;
        compare(i, &W.disk[i].wait);
    }
    double now = bare_time();
    if (!W.started) { W.started = true; W.next = now + FIRST_S; W.revision = plat_disks_revision(); }
    if (W.thread) {
        plat_lock(&W.lock);
        bool ready = W.ready;
        W.ready = false;
        plat_unlock(&W.lock);
        if (!ready) return;
        plat_thread_join(W.thread, PLAT_FOREVER);
        plat_thread_free(W.thread);
        W.thread = NULL;
        if (W.list) { dk_watch_list(W.list); plat_disks_free(W.list); W.list = NULL; }
        return;
    }
    uint32_t r = plat_disks_revision();
    if (r != W.revision) { W.revision = r; if (W.next > now + 3) W.next = now + 3; }   /* a new disk needs some time for its volumes */
    if (now < W.next) { bare_wake_in((float)(W.next - now) + 0.05f); return; }
    W.next = now + EACH_S;
    if (ui_disks_shown()) return;       /* its own reads come here too */
    W.thread = plat_thread_start(watch_worker, NULL);
}

void dk_watch_quit(void) {
    for (int i = 0; i < W.n; i++) disks_hist_free(W.disk[i].hist);
    W.n = 0;
    copy_free(W.last);
    W.last = NULL;
    if (!W.thread) return;
    bool done = plat_thread_join(W.thread, 2000);
    plat_thread_free(W.thread);
    W.thread = NULL;
    if (done && W.list) plat_disks_free(W.list);
    W.list = NULL;
}
