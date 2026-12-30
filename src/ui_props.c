/* ui_props.c: Properties (type, size, dates, owner and permissions) and "Open with" (ui_props.h).
 *
 * The disk work runs on one worker thread at a time: to read the values, to change permissions, to read the list of
 * applications. A worker gives its result to the UI thread under the lock. The size of a folder comes from a second
 * thread that stops when the sheet closes. Each work has the number of its sheet, so a late result of a closed sheet
 * has no effect. */
#include "app.h"
#include "dirsize.h"
#include "ui_props.h"
#include "util.h"
#include "plat/plat_apps.h"
#include "plat/plat_file.h"
#include "plat/plat_shell.h"
#include "plat/plat_sync.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum Sheet { SH_NONE, SH_PROPS, SH_APPS } Sheet;
typedef enum What { W_LOAD, W_PERMS, W_APPS } What;

typedef struct Info {
    PlatPerms perms;                      /* of the first item */
    uint32_t same;                        /* the permission bits that are equal in all items */
    bool ok, own;                         /* own: the user can change all items */
    int files, folders;
    uint64_t bytes, disk;
    char mime[160], type[160], app[128];
    wchar_t target[ADDR_MAX];             /* of a link */
    bool broken;                          /* the target is not there */
} Info;

typedef struct Work {
    What what;
    uint32_t sheet;
    wchar_t **paths;
    int n;
    uint32_t mode, mask;
    bool deep;
    Info info;
    PlatApp *apps;
    int apps_n, apps_main;
    PlatErr err;
} Work;

typedef struct Scan {
    uint32_t sheet;
    wchar_t **paths;
    int n;
} Scan;

static PlatLock lock = PLAT_LOCK_INIT;
static Work *done;                        /* under the lock */
static int threads;                       /* workers and scans that run (under the lock) */
static PlatAtomic scan_stop;
static DirSize scan_now;                  /* under the lock */
static bool scan_runs, scan_ended;        /* under the lock */

static struct {
    Sheet open;
    uint32_t sheet;                       /* the number of this sheet */
    wchar_t **paths;
    int n;
    bool ready, busy, deep;
    bool scan;                            /* the size waits for the end of the scan of an earlier sheet */
    Info info;
    PlatErr err;
    PlatApp *apps;
    int apps_n, apps_main, cur;
    bool always;
    char find[96];
} S;

static wchar_t **copy_paths(const wchar_t *const *p, int n) {
    wchar_t **c = calloc((size_t)n, sizeof *c);
    for (int i = 0; c && i < n; i++)
        if (!(c[i] = _wcsdup(p[i]))) { while (i--) free(c[i]); free(c); c = NULL; }
    return c;
}
static void free_paths(wchar_t **p, int n) {
    for (int i = 0; p && i < n; i++) free(p[i]);
    free(p);
}
static void work_free(Work *w) {
    if (!w) return;
    free_paths(w->paths, w->n);
    free(w->apps);
    free(w);
}

/* ---- the worker ---- */

static void load(Work *w) {
    Info *o = &w->info;
    o->same = 0777;
    o->own = o->ok = true;
    for (int i = 0; i < w->n; i++) {
        PlatPerms p;
        PlatFileInfo fi;
        if (!plat_perms_get(w->paths[i], &p) || !plat_path_info(w->paths[i], true, &fi)) {
            w->err = plat_last_error();
            o->ok = false;
            return;
        }
        if (!i) o->perms = p;
        o->same &= ~(p.mode ^ o->perms.mode);
        o->own = o->own && p.own;
        if (p.folder && !p.link) o->folders++;
        else { o->files++; o->bytes += fi.size; }
        o->disk += p.on_disk;
    }
    if (w->n == 1) {
        plat_item_type(w->paths[0], o->mime, sizeof o->mime, o->type, sizeof o->type);
        if (o->perms.link) {
            PlatStat st;
            plat_shell_link_target(w->paths[0], o->target, ADDR_MAX);
            o->broken = !plat_stat(w->paths[0], &st);
        }
        PlatApp *a;
        if (plat_apps_for(o->mime, false, &a, NULL) > 0) snprintf(o->app, sizeof o->app, "%s", a[0].name);
        free(a);
    }
}

static unsigned worker(void *arg) {
    Work *w = arg;
    if (w->what == W_PERMS) {
        for (int i = 0; i < w->n; i++)
            if (!plat_perms_set(w->paths[i], w->mode, w->mask, w->deep) && !w->err) w->err = plat_last_error();
        PlatErr e = w->err;
        load(w);
        if (e) w->err = e;
    } else if (w->what == W_APPS) {
        plat_item_type(w->paths[0], w->info.mime, sizeof w->info.mime, w->info.type, sizeof w->info.type);
        w->apps_n = plat_apps_for(w->info.mime, true, &w->apps, &w->apps_main);
    } else load(w);
    plat_lock(&lock);
    Work *old = done;
    done = w;
    threads--;
    plat_unlock(&lock);
    work_free(old);
    app_wake();
    return 0;
}

static bool work(What what, uint32_t mode, uint32_t mask, bool deep) {
    Work *w = calloc(1, sizeof *w);
    if (!w || !(w->paths = copy_paths((const wchar_t *const *)S.paths, S.n))) { free(w); return false; }
    w->what = what;
    w->sheet = S.sheet;
    w->n = S.n;
    w->mode = mode;
    w->mask = mask;
    w->deep = deep;
    plat_lock(&lock);
    threads++;
    plat_unlock(&lock);
    if (!plat_thread_detach(worker, w)) {
        plat_lock(&lock);
        threads--;
        plat_unlock(&lock);
        work_free(w);
        return false;
    }
    S.busy = true;
    return true;
}

typedef struct Sum { DirSize before; uint32_t sheet; } Sum;
static void scan_show(const DirSize *d, void *user) {
    Sum *s = user;
    plat_lock(&lock);
    if (s->sheet == S.sheet) {
        scan_now.bytes = s->before.bytes + d->bytes;
        scan_now.files = s->before.files + d->files;
        scan_now.folders = s->before.folders + d->folders;
        scan_now.skipped = s->before.skipped + d->skipped;
    }
    plat_unlock(&lock);
    app_wake();
}
static unsigned scanner(void *arg) {
    Scan *s = arg;
    Sum sum = { .sheet = s->sheet };
    for (int i = 0; i < s->n && !plat_atomic_get(&scan_stop); i++) {
        DirSize d;
        if (dirsize_scan(s->paths[i], &scan_stop, scan_show, &sum, &d) == DIRSIZE_DENIED) d.skipped = 1;
        scan_show(&d, &sum);
        sum.before.bytes += d.bytes;
        sum.before.files += d.files;
        sum.before.folders += d.folders;
        sum.before.skipped += d.skipped;
    }
    plat_lock(&lock);
    scan_runs = false;
    scan_ended = !plat_atomic_get(&scan_stop);
    threads--;
    plat_unlock(&lock);
    free_paths(s->paths, s->n);
    free(s);
    app_wake();
    return 0;
}
/* False: the scan of an earlier sheet did not end yet. Its end wakes the app, and take tries again. */
static bool scan_start(void) {
    plat_lock(&lock);
    bool can = !scan_runs;
    scan_ended = false;
    memset(&scan_now, 0, sizeof scan_now);
    if (can) {
        scan_runs = true;
        threads++;
    }
    plat_unlock(&lock);
    if (!can) return false;
    plat_atomic_set(&scan_stop, 0);
    Scan *s = calloc(1, sizeof *s);
    if (s && (s->paths = calloc((size_t)S.n, sizeof *s->paths)) != NULL) {
        s->sheet = S.sheet;
        for (int i = 0; i < S.n; i++) {
            PlatFileInfo fi;
            if (plat_path_info(S.paths[i], false, &fi) && (fi.attrs & FS_ATTR_DIR) && (s->paths[s->n] = _wcsdup(S.paths[i])) != NULL) s->n++;
        }
        if (plat_thread_detach(scanner, s)) return true;
        free_paths(s->paths, s->n);
    }
    free(s);
    plat_lock(&lock);
    scan_runs = false;
    threads--;
    plat_unlock(&lock);
    return true;
}

/* ---- open and close ---- */

bool ui_props_open(void) { return S.open != SH_NONE; }

static void close_sheet(void) {
    plat_atomic_set(&scan_stop, 1);
    free_paths(S.paths, S.n);
    free(S.apps);
    uint32_t sheet = S.sheet;
    memset(&S, 0, sizeof S);
    S.sheet = sheet;
}

static bool open_sheet(Sheet kind, const wchar_t *const *paths, int n) {
    if (n <= 0) return false;
    close_sheet();
    if (!(S.paths = copy_paths(paths, n))) return false;
    S.n = n;
    plat_lock(&lock);
    S.sheet++;
    plat_unlock(&lock);
    S.open = kind;
    if (work(kind == SH_APPS ? W_APPS : W_LOAD, 0, 0, false)) return true;
    close_sheet();
    return false;
}
bool ui_props_run(const wchar_t *const *paths, int n) { return open_sheet(SH_PROPS, paths, n); }
bool ui_openwith_run(const wchar_t *const *paths, int n) { return open_sheet(SH_APPS, paths, n); }

void ui_props_quit(void) {
    close_sheet();
    for (int i = 0; i < 500; i++) {       /* a work that waits for a disk ends with the process */
        plat_lock(&lock);
        int n = threads;
        plat_unlock(&lock);
        if (!n) break;
        plat_sleep(10);
    }
    plat_lock(&lock);
    Work *w = done;
    done = NULL;
    plat_unlock(&lock);
    work_free(w);
}

static void take(void) {
    if (S.scan) S.scan = !scan_start();
    plat_lock(&lock);
    Work *w = done;
    done = NULL;
    plat_unlock(&lock);
    if (!w) return;
    if (w->sheet == S.sheet && S.open) {
        S.busy = false;
        S.err = w->err;
        S.info = w->info;
        if (w->what == W_APPS) {
            free(S.apps);
            S.apps = w->apps;
            S.apps_n = w->apps_n;
            S.apps_main = w->apps_main;
            w->apps = NULL;
        }
        if (!S.ready && S.open == SH_PROPS && w->info.folders) S.scan = !scan_start();
        S.ready = true;
    }
    work_free(w);
}

/* ---- drawing ---- */

static void text(const char *t, float size, BareColor c) {
    bare_text(t, .font = app.font, .size = size, .color = c, .shadow = L.text_shadow);
}
static void title(uint32_t icon, const char *t) {
    bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
        ui_icon(icon, 18, L.accent);
        bare_text(t, .font = app.font, .size = 17, .weight = BARE_SEMIBOLD, .color = L.text, .nowrap = true, .ellipsis = true,
                  .shadow = L.text_shadow);
    }
}
static void row(const char *k, const char *v) {
    if (!v || !v[0]) return;
    bare_row(.width = BARE_GROW, .gap = 12) {
        bare_column(.width = 110) { text(k, 12.5f, L.muted); }
        bare_column(.width = BARE_GROW) { text(v, 12.5f, L.text); }
    }
}
static void line(void) { bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline); }

/* on: 1 yes, 0 no, -1 different in the items. True when the user changed it. */
static bool check(BareId id, const char *label, const char *full, int on, bool can) {
    bool hit = false;
    bare_row(.id = id, .gap = 7, .align = BARE_CENTER, .pad = { 3, 6, 3, 3 }, .radius = L.liquid ? 8.0f : 3.0f, .opacity = can ? 1.0f : 0.55f,
             .hover = { .color = can ? L.hover : BARE_RGBA(0, 0, 0, 0) }, .focusable = can,
             .a11y = { .role = BARE_ROLE_CHECKBOX, .label = full, .checked = on > 0, .mixed = on < 0, .disabled = !can }) {
        BareState s = bare_this();
        hit = can && (s.clicked || (s.focused && bare_key_pressed(BARE_KEY_SPACE)));
        bare_stack(.width = 16, .height = 16, .radius = L.liquid ? 5.0f : 2.0f, .align = BARE_CENTER, .color = on > 0 ? L.accent : L.field,
                   .border = on > 0 ? 0.0f : 1.0f, .border_color = s.focused ? L.accent : L.field_border) {
            if (on > 0) ui_icon(IC_CHECK, 10, L.on_accent);
            else if (on < 0) bare_box(.width = 8, .height = 2, .color = L.muted);
        }
        if (label[0]) bare_text(label, .font = app.font, .size = 12, .color = L.text, .nowrap = true);
    }
    return hit;
}

static void permissions(void) {
    static const char *const who[] = { "Owner can", "Group can", "Others can" };
    const Info *o = &S.info;
    const char *what[] = { "Read", "Write", o->perms.folder ? "Open" : "Run" };
    if (S.n == 1) {
        row("Owner", o->perms.owner);
        row("Group", o->perms.group);
    }
    bool can = o->own && !S.busy;
    for (int w = 0; w < 3; w++) {
        bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_CENTER) {
            bare_column(.width = 110) { text(who[w], 12.5f, L.muted); }
            for (int b = 0; b < 3; b++) {
                uint32_t bit = 0400u >> (w * 3 + b);
                char full[64];
                snprintf(full, sizeof full, "%s: %s", who[w], what[b]);
                int on = !(o->same & bit) ? -1 : (o->perms.mode & bit) != 0;
                bare_column(.width = 84) {
                    if (check(BARE_IDI("props_bit", (uint32_t)(w * 3 + b)), what[b], full, on, can)) work(W_PERMS, on > 0 ? 0 : bit, bit, false);
                }
            }
        }
    }
    if (!o->own) text("Only the owner can change the permissions.", 12, L.muted);
    else if (o->folders && o->same == 0777) {
        bare_row(.width = BARE_GROW, .justify = BARE_END) {
            if (S.deep) {
                bare_column(.width = BARE_GROW) { text("Give these permissions to all items in the folder? You can't undo this.", 12, L.text); }
                if (ui_button(BARE_ID("props_deep_no"), 0, "Cancel", true, false).clicked) S.deep = false;
                if (ui_button(BARE_ID("props_deep_yes"), 0, "Change all", can, false).clicked) {
                    S.deep = false;
                    work(W_PERMS, o->perms.mode, 0777, true);
                }
            } else if (ui_button(BARE_ID("props_deep"), 0, "Use for all items in the folder", can, false).clicked) S.deep = true;
        }
    }
}

static void props_view(void) {
    const Info *o = &S.info;
    char t[NAME_MAX_U8 + 32], v[ADDR_MAX * 4], z[32], d[32];
    char *name = u8_dup_w(path_leaf(S.paths[0]));
    if (S.n == 1) snprintf(t, sizeof t, "%s", name && name[0] ? name : "/");
    else snprintf(t, sizeof t, "%d items", S.n);
    free(name);
    title(IC_INFO, t);
    if (!S.ready) { text("Reading\xE2\x80\xA6", 13, L.muted); return; }
    if (!o->ok) {
        text(S.err == PLAT_ERR_ACCESS_DENIED ? "You don't have permission to see this item." : "The item isn't there any more.", 13, L.muted);
        return;
    }
    if (S.n == 1) {
        if (o->type[0]) snprintf(v, sizeof v, "%s (%s)", o->type, o->mime);
        else snprintf(v, sizeof v, "%s", o->mime);
        if (o->perms.link) row("Type", "Link");
        row(o->perms.link ? "Target type" : "Type", o->broken ? "" : v);
        if (o->perms.link) {
            char *to = u8_dup_w(o->target);
            snprintf(v, sizeof v, "%s%s", to ? to : "", o->broken ? "  (not there)" : "");
            row("Target", v);
            free(to);
        }
        wchar_t up[ADDR_MAX];
        if (path_parent(S.paths[0], up, ADDR_MAX)) {
            char *u = u8_dup_w(up);
            row("Location", u);
            free(u);
        }
        if (!o->perms.folder) row("Opens with", o->app[0] ? o->app : "No app");
    }
    DirSize n;
    bool runs, ended;
    plat_lock(&lock);
    n = scan_now;
    runs = scan_runs;
    ended = scan_ended;
    plat_unlock(&lock);
    if (o->folders) {
        fmt_size(z, sizeof z, n.bytes + o->bytes);
        snprintf(v, sizeof v, "%s%s", z, runs || !ended ? "  (still counting)" : "");
        row("Size", v);
        snprintf(v, sizeof v, "%llu %s, %llu %s", (unsigned long long)n.files + (unsigned)o->files, n.files + (unsigned)o->files == 1 ? "file" : "files",
                 (unsigned long long)n.folders, n.folders == 1 ? "folder" : "folders");
        row("Contains", v);
        if (n.skipped) {
            snprintf(v, sizeof v, "%llu %s", (unsigned long long)n.skipped, n.skipped == 1 ? "folder" : "folders");
            row("Not read", v);
        }
    } else {
        fmt_size(z, sizeof z, o->bytes);
        fmt_size(d, sizeof d, o->disk);
        snprintf(v, sizeof v, o->bytes == 1 ? "%s (%llu byte), %s on the disk" : "%s (%llu bytes), %s on the disk", z,
                     (unsigned long long)o->bytes, d);
        row("Size", v);
    }
    if (S.n == 1) {
        line();
        if (o->perms.created) { fmt_time(v, 64, o->perms.created); row("Created", v); }
        fmt_time(v, 64, o->perms.modified);
        row("Modified", v);
        fmt_time(v, 64, o->perms.accessed);
        row("Opened", v);
    }
    line();
    permissions();
    if (S.err) text(S.err == PLAT_ERR_ACCESS_DENIED ? "Some permissions didn't change, because you don't own the item."
                                                    : "Some permissions didn't change.", 12, L.danger);
}

static bool shown(int i) {
    if (!S.find[0]) return true;
    size_t n = strlen(S.find);
    for (const char *p = S.apps[i].name; *p; p++) if (!_strnicmp(p, S.find, n)) return true;
    return false;
}
static void step(int by) {
    for (int i = S.cur + by; i >= 0 && i < S.apps_n; i += by) if (shown(i)) { S.cur = i; return; }
}
static void open_now(void) {
    if (S.cur < 0 || S.cur >= S.apps_n || !shown(S.cur)) return;
    PlatApp a = S.apps[S.cur];
    if (S.always && !plat_app_set_default(S.info.mime, a.id)) app_toast("Couldn't save the default app");
    if (!plat_app_open(a.id, (const wchar_t *const *)S.paths, S.n)) app_toast("Couldn't start %s", a.name);
    close_sheet();
}

static void apps_view(void) {
    char t[NAME_MAX_U8 + 32];
    char *name = u8_dup_w(path_leaf(S.paths[0]));
    snprintf(t, sizeof t, "Open %s with", S.n == 1 && name ? name : "the items");
    free(name);
    title(IC_OPEN, t);
    if (!S.ready) { text("Reading\xE2\x80\xA6", 13, L.muted); return; }
    if (!S.apps_n) { text("This system has no app that can open files.", 13, L.muted); return; }
    if (bare_key_pressed(BARE_KEY_DOWN)) step(1);
    if (bare_key_pressed(BARE_KEY_UP)) step(-1);
    BareBox box = { .padding = 8, .radius = L.liquid ? 10.0f : 4.0f, .color = L.field, .border = 1, .border_color = L.field_border };
    char before[sizeof S.find];
    snprintf(before, sizeof before, "%s", S.find);
    bare_input(S.find, sizeof S.find, .id = BARE_ID("apps_find"), .style = &box, .width = BARE_GROW, .caret = L.accent,
               .placeholder = "Find an app", .label = "Find an app");
    if (strcmp(before, S.find)) { S.cur = -1; step(1); }
    bool go = false;
    bare_column(.id = BARE_ID("apps_list"), .width = BARE_GROW, .height = 300, .scroll = BARE_SCROLL_Y, .gap = 1) {
        for (int i = 0; i < S.apps_n; i++) {
            if (!S.find[0] && i == 0 && S.apps_main) text("Apps for this type", 11.5f, L.faint);
            if (!S.find[0] && i == S.apps_main) text("Other apps", 11.5f, L.faint);
            if (!shown(i)) continue;
            bare_row(.id = BARE_IDI("apps_row", (uint32_t)i), .width = BARE_GROW, .height = 32, .gap = 10, .align = BARE_CENTER,
                     .pad = { 0, 10, 0, 10 }, .radius = L.liquid ? 9.0f : 4.0f, .color = i == S.cur ? L.sel : BARE_RGBA(0, 0, 0, 0),
                     .hover = { .color = i == S.cur ? L.sel : L.hover },
                     .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = S.apps[i].name, .selected = i == S.cur }) {
                BareState s = bare_this();
                if (s.clicked) S.cur = i;
                if (s.double_clicked) go = true;
                bare_text(S.apps[i].name, .font = app.font, .size = 13, .color = L.text, .nowrap = true, .ellipsis = true);
                if (i == 0 && S.apps_main) text("Default", 11.5f, L.muted);
            }
        }
    }
    if (check(BARE_ID("apps_always"), "Always use this app for this type", "Always use this app for this type", S.always, true)) S.always = !S.always;
    if (go || bare_key_pressed(BARE_KEY_ENTER)) open_now();
}

void ui_props_sheet(void) {
    take();
    if (!S.open) return;
    if (bare_key_pressed(BARE_KEY_ESCAPE)) {
        if (S.deep) S.deep = false;
        else { close_sheet(); return; }
    }
    bool props = S.open == SH_PROPS;
    bare_stack(.id = BARE_ID("props_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW, .align = BARE_CENTER,
               .a11y = { .role = BARE_ROLE_DIALOG, .label = props ? "Properties" : "Open with" }, .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110)) {
        bare_column(.id = BARE_ID("props_sheet"), .width = props ? 480.0f : 440.0f, .padding = 22, .gap = 10, .radius = L.liquid ? 26.0f : 8.0f,
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar, .border = 1,
                    .border_color = L.edge, .shadow = L.float_shadow, .animate = L.ui) {
            if (props) props_view();
            else apps_view();
            if (S.open) bare_row(.width = BARE_GROW, .justify = BARE_END, .gap = 8, .pad = { 6, 0, 0, 0 }) {
                if (props) {
                    if (ui_button(BARE_ID("props_close"), 0, "Close", true, true).clicked) close_sheet();
                } else {
                    bool cancel = ui_button(BARE_ID("apps_cancel"), 0, "Cancel", true, false).clicked;
                    if (ui_button(BARE_ID("apps_go"), 0, "Open", S.ready && S.apps_n > 0, true).clicked) open_now();
                    else if (cancel) close_sheet();
                }
            }
        }
    }
}
