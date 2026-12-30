/* ui_seeds.c: seeds in the window (docs/plans/m27-seeds.md; words: docs/notes/seeds-wording.md). This file has the state for all parts, the
 * jobs that this window follows, the marks and guards, and the view `:seeds`. ui_seeds_sheet.c has the sheets.
 *
 * The view shows in place of the folder of one tab, as the Games view does (ui_tools.c calls it). */
#include "ui_seeds.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#include "db.h"
#include "games.h"
#include "picker.h"
#include "seedpack.h"
#include "seedserve.h"
#include "ui_commands.h"
#include "ui_library.h"
#include "ui_safety.h"
#include "util.h"
#include "words.h"
#include "plat/plat_paths.h"
#include "plat/plat_time.h"

#ifdef _WIN32
#define HELPER L"ConquerorSeeds.exe"
#else
#define HELPER L"ConquerorSeeds"
#endif
#define ELL "\xE2\x80\xA6"
#define DOT "  \xC2\xB7  "
#define FOLLOWS 64
#define CARDS 3
#define SAFE_W 104.0f
#define USED_W 118.0f
#define SIZE_W 84.0f
#define FROM_W 190.0f
#define LARGE (64ull << 20)                /* such a seed needs a moment to open */

typedef enum Page { PAGE_ON, PAGE_BACK, PAGE_GONE, PAGE_LOG, PAGES } Page;
typedef enum Sort { SORT_SIZE, SORT_NAME, SORT_USED, SORT_SAFE, SORTS } Sort;
typedef enum Act { ACT_NONE, ACT_OPEN, ACT_FOLDER, ACT_BACK, ACT_CHECK, ACT_PACK, ACT_COPY, ACT_AGAIN, ACT_MAKE, ACT_FORGET } Act;

typedef struct Follow {
    int64_t group;
    double since;                          /* until the catalogue has the jobs, then 0 */
    SeedJobKind kind;
    char title[NAME_MAX_U8 + 32];
    bool keep_ids;
    void (*go)(void *ctx), (*drop)(void *ctx);
    void *ctx;
} Follow;

static struct {
    bool ready, can;
    wchar_t state[ADDR_MAX], exe[ADDR_MAX];
    const SeedView *v;
    uint32_t gen;                          /* changes with v */
    Follow follow[FOLLOWS];
    int nfollow;

    bool open, menu, loaded, stale;
    uint32_t tab, nav, order_gen;
    Page page;
    Sort sort;
    int only;                              /* a SeedHealth, or -1 */
    char filter[200];
    int *order, n, cap;
    int counts[PAGES];
    int64_t sel;
    int sel_show;
    float list_h, list_y, menu_x, menu_y;
    BareRect sel_rect;
    uint64_t frame, menu_frame;
} U = { .only = -1 };

static bool on_disk(const Seed *s) { return s->state == SEED_ON || s->state == SEED_SHRINKING; }

/* ---- the state ------------------------------------------------------------------------------------------------------------------------------ */

static void init(void) {
    if (U.ready) return;
    U.ready = true;
    wchar_t me[ADDR_MAX], dir[ADDR_MAX];
    db_state_dir(U.state, ADDR_MAX);
    if (picker_active() || !U.state[0]) return;
    if (!plat_exe_path(me, ADDR_MAX) || !path_parent(me, dir, ADDR_MAX) || !path_join(U.exe, ADDR_MAX, dir, HELPER) || plat_attrs(U.exe) == PLAT_ATTR_INVALID) return;
    U.can = true;
    seedview_start(U.state, U.exe, app_wake);
}

bool ui_seeds_available(void) { init(); return U.can; }
const wchar_t *sd_state_dir(void) { return U.state; }
const SeedView *sd_view(void) { return U.v; }

void ui_seeds_quit(void) {
    sd_sheet_quit();
    seedview_quit();
    for (int i = 0; i < U.nfollow; i++) if (U.follow[i].drop) U.follow[i].drop(U.follow[i].ctx);
    free(U.order);
    memset(&U, 0, sizeof U);
    U.ready = true;                        /* no new start */
}

/* ---- words ------------------------------------------------------------------------------------------------------------------------------------- */

void sd_text(const char *s, float size, BareColor c, bool strong) {
    char b[1024];
    bare_text(name_for_view(s, b, sizeof b), .font = app.font, .size = size, .weight = strong ? BARE_SEMIBOLD : BARE_REGULAR, .color = c,
              .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
}

static void leaf_text(char *out, int cap, const wchar_t *path) { u8_for_view(out, cap, path_leaf(path)); }

static void host_text(char *out, int cap, const wchar_t *url) {
    char u[ADDR_MAX];
    u8_from_w(u, sizeof u, url, -1);
    const char *h = strstr(u, "://");
    h = h ? h + 3 : u;
    if (!strncmp(h, "www.", 4)) h += 4;
    snprintf(out, (size_t)cap, "%.*s", (int)strcspn(h, "/?#"), h);
}

void sd_place_text(const SeedSrc *s, char *out, int cap) {
    wchar_t dir[ADDR_MAX];
    char t[ADDR_MAX];
    if (s->kind == SEED_LINK) { host_text(out, cap, s->place); return; }
    if (s->kind == SEED_ARCHIVE) { leaf_text(t, sizeof t, s->place); snprintf(out, (size_t)cap, "In %s", t); return; }
    if (!path_parent(s->place, dir, ADDR_MAX)) wcsncpy(dir, s->place, ADDR_MAX - 1);
    if (path_is_root(dir)) u8_for_view(t, sizeof t, dir);
    else leaf_text(t, sizeof t, dir);
    snprintf(out, (size_t)cap, "Copy in %s", t);
}

const char *sd_no_text(PlatSeedNo no) {
    switch (no) {
    case PLAT_SEED_YES: return "";
    case PLAT_SEED_NO_SYSTEM: return "This system can't hold seeds.";
    case PLAT_SEED_NO_FILE: return "It isn't an ordinary file.";
#ifdef _WIN32
    case PLAT_SEED_NO_DISK: return "Only NTFS drives in this PC can hold seeds.";
#else
    case PLAT_SEED_NO_DISK: return "This drive can't hold seeds.";
#endif
    case PLAT_SEED_NO_PLACE: return "Seeds can't be in this folder.";
    case PLAT_SEED_NO_CLOUD: return "It's in a cloud folder.";
    case PLAT_SEED_NO_LINKS: return "It has more than one name on the drive.";
    case PLAT_SEED_NO_ATTRS: return "It's read-only, encrypted or a system file.";
    case PLAT_SEED_IS_SEED: return "It's already a seed.";
    }
    return "";
}

void sd_fault_text(const SeedJob *j, char *out, int cap) {
    const char *s = "";
    switch (j->fault) {
    case FAULT_NONE: break;
    case FAULT_SYSTEM:
        if (j->error == PLAT_ERR_SEEDS_OTHER) { s = "Another copy of Conqueror has seeds in this folder. Use that copy here."; break; }
        snprintf(out, (size_t)cap, W_OS " couldn't do it (" W_ERR_TEXT ").", W_ERR_ARG(j->error)); return;
    case FAULT_PLACE: s = sd_no_text((PlatSeedNo)j->error); break;
    case FAULT_SMALL: s = "It's smaller than 1 MB."; break;
    case FAULT_NO_SOURCE: s = "No source has the same content."; break;
    case FAULT_NOT_SAME: s = "A source has different content."; break;
    case FAULT_IN_USE: s = "It's open in another app. Close it there, then try again."; break;
    case FAULT_IS_SOURCE: s = "Another seed needs it as its source."; break;
    case FAULT_NO_SPACE: s = "There isn't enough free space."; break;
    case FAULT_CHANGED: s = "It changed in the meantime."; break;
    case FAULT_PACKET: s = "The packet is damaged or isn't a seed packet."; break;
    case FAULT_MISSING: s = "It's no longer there."; break;
    case FAULT_EXISTS: s = "An item with that name is already there."; break;
    }
    snprintf(out, (size_t)cap, "%s", s);
}

BareColor sd_health_color(SeedHealth h) {
    return h == SEED_SAFE ? (L.dark ? BARE_RGBA(108, 203, 95, 255) : BARE_RGBA(16, 124, 16, 255)) : h == SEED_ONE ? L.warn : L.danger;
}
const char *sd_health_text(SeedHealth h) { return h == SEED_SAFE ? "Safe" : h == SEED_ONE ? "One source" : "At risk"; }

static void count_text(char *out, size_t cap, int n) { snprintf(out, cap, n == 1 ? "%d seed" : "%d seeds", n); }

/* ---- the jobs that this window follows ------------------------------------------------------------------------------------------------------------- */

typedef struct Ids { int n; int64_t id[1]; } Ids;

static void jobs_for(const Ids *l, SeedJobKind kind, const char *title) {
    SeedJob *j = calloc((size_t)(l->n ? l->n : 1), sizeof *j);
    for (int i = 0; j && i < l->n; i++) { j[i].kind = kind; j[i].seed = l->id[i]; }
    if (j && l->n) sd_follow(seedview_add(j, l->n), kind, title, false, NULL, NULL, NULL);
    free(j);
}
static void undo_shrink(void *ctx) { jobs_for(ctx, JOB_BACK, "the seeds"); free(ctx); }
static void undo_delete(void *ctx) { jobs_for(ctx, JOB_MAKE, "the seeds"); free(ctx); }
static void undo_delete_too(void *ctx, const wchar_t *const *back, int n) { (void)back; (void)n; jobs_for(ctx, JOB_MAKE, "the seeds"); }

void sd_follow(int64_t group, SeedJobKind kind, const char *title, bool keep_ids, void (*go)(void *ctx), void (*drop)(void *ctx), void *ctx) {
    if (!group || U.nfollow >= FOLLOWS) {
        if (drop) drop(ctx);
        app_toast("Couldn't start the change. Try again.");
        return;
    }
    Follow *f = &U.follow[U.nfollow++];
    *f = (Follow){ .group = group, .since = bare_time(), .kind = kind, .keep_ids = keep_ids, .go = go, .drop = drop, .ctx = ctx };
    snprintf(f->title, sizeof f->title, "%s", title);
}

static void over(const Follow *f, const SeedGroup *g) {
    char why[256] = "", size[32];
    const int ok = g->ended - g->failed - g->cancelled;
    if (g->bad) sd_fault_text(g->bad, why, sizeof why);
    if (f->go) {
        if (!g->failed && !g->cancelled) { f->go(f->ctx); return; }
        if (f->drop) f->drop(f->ctx);
        app_toast(g->failed ? "Couldn't bring back every seed, so nothing else was changed. %s" : "Canceled. Nothing else was changed.", why);
        return;
    }
    if (!g->failed && g->cancelled && !ok) { app_toast("Stopped."); return; }
    switch (f->kind) {
    case JOB_SHRINK: case JOB_AGAIN: {
        fmt_size(size, sizeof size, g->gained);
        if (!ok) app_toast(g->jobs == 1 ? "\"%s\" stays as it is. %s" : "No file became a seed. The first one: %s%s", g->jobs == 1 ? f->title : "", why);
        else if (g->failed) app_toast(g->failed == 1 ? "Freed %s. %d of %d files stays as it is. The reason: %s"
                                                     : "Freed %s. %d of %d files stay as they are. The first one: %s", size, g->failed, g->jobs, why);
        else if (ok == 1) app_toast("Freed %s. \"%s\" is a seed.", size, f->title);
        else app_toast("Freed %s. %d files are seeds.", size, ok);
        Ids *l = ok && f->keep_ids ? calloc(1, sizeof *l + (size_t)ok * sizeof l->id[0]) : NULL;
        for (int i = 0; l && i < U.v->njob && l->n < ok; i++)
            if (U.v->job[i].group == f->group && U.v->job[i].state == JOB_DONE && U.v->job[i].seed) l->id[l->n++] = U.v->job[i].seed;
        if (l) { ui_undo_custom("the seeds", undo_shrink, free, l); ui_undo_toast(); }
        break;
    }
    case JOB_BACK: case JOB_BACK_ALL:
        if (g->failed) app_toast(g->jobs == 1 && f->kind == JOB_BACK ? "Couldn't bring back \"%s\". %s" : "Some files didn't come back. %s%s", g->jobs == 1 && f->kind == JOB_BACK ? f->title : "", why);
        else if (g->jobs == 1 && f->kind == JOB_BACK) app_toast("\"%s\" is an ordinary file again.", f->title);
        else app_toast("The files are ordinary files again.");
        break;
    case JOB_CHECK:
        app_toast(g->failed ? "Some sources are missing or have different content. Look at the list." : "All sources have the right content.");
        break;
    case JOB_MAKE: app_toast(g->failed ? "Couldn't make the seed again. %s" : g->jobs == 1 ? "The seed is back." : "The seeds are back.", why); break;
    case JOB_PLANT:
        fmt_size(size, sizeof size, g->gained);
        if (g->failed) app_toast("Couldn't plant the packet. %s", why);
        else if (why[0]) app_toast("Planted %s of files. Some were left out. %s", size, why);
        else app_toast("Planted %s of files. Their content comes when you open them.", size);
        break;
    default: break;
    }
}

void ui_seeds_frame(void) {
    init();
    U.frame++;
    if (!U.can) return;
    const SeedView *v = seedview_now();
    if (v != U.v) { U.v = v; U.gen++; }
    for (int i = 0; i < U.nfollow;) {
        SeedGroup g;
        const bool known = seedview_group(U.v, U.follow[i].group, &g);
        if (known) U.follow[i].since = 0;
        const bool lost = !known && bare_time() - (U.follow[i].since > 0 ? U.follow[i].since : 0) > 20;   /* the disk took no job, or the job is gone */
        if (!lost && (!known || g.ended < g.jobs)) { if (!known) bare_wake_in(0.5f); i++; continue; }
        const Follow f = U.follow[i];
        U.follow[i] = U.follow[--U.nfollow];
        if (!lost) { over(&f, &g); continue; }                          /* it can add a new one */
        if (f.drop) f.drop(f.ctx);
        if (f.since > 0) app_toast("Couldn't start the change. Try again.");
    }
    SeedExport x;
    if (seedview_exported(&x)) {
        char name[NAME_MAX_U8];
        leaf_text(name, sizeof name, x.file);
        if (x.ok && x.written) {
            char left[80] = "";
            if (x.skipped) snprintf(left, sizeof left, x.skipped == 1 ? " %d has no link and was left out." : " %d have no link and were left out.", x.skipped);
            app_toast(x.written == 1 ? "Saved %s with %d file.%s" : "Saved %s with %d files.%s", name, x.written, left);
        }
        else if (x.skipped) app_toast("None of these seeds has a link, so another PC couldn't make them.");
        else app_toast("Couldn't save the packet (" W_ERR_TEXT ").", W_ERR_ARG(x.error));
    }
    sd_sheet_frame();
    const bool shown = ui_seeds_shown();
    seedview_shown(shown || sd_sheet_open());
    if (!U.open) return;
    Tab *t = app_tab_by_uid(U.tab);
    if (!t || t->nav != U.nav) U.open = U.menu = false;                 /* the tab went, or it opened another folder */
}

/* ---- for the lists and the menus --------------------------------------------------------------------------------------------------------------------- */

bool ui_seeds_covers(const wchar_t *dir) { return seedview_covers(U.v, dir); }

bool ui_seeds_has(const wchar_t *const *paths, int n) {
    if (!U.v || !(U.v->count[0] + U.v->count[1] + U.v->count[2])) return false;
    if (n > 64) n = 64;                                                  /* a menu needs no more */
    for (int i = 0; i < n; i++) if (seedview_at(U.v, paths[i], false)) return true;
    for (int k = 0; k < U.v->n; k++) {
        if (!on_disk(&U.v->seed[k])) continue;
        for (int i = 0; i < n; i++) if (seeds_below(U.v->seed[k].path, paths[i])) return true;
    }
    return false;
}

bool ui_seeds_links(const wchar_t *const *paths, int n) {
    for (int k = 0; U.v && k < U.v->n; k++) {
        const Seed *s = &U.v->seed[k];
        bool link = false;
        for (int i = 0; on_disk(s) && i < s->nsrc; i++) link |= s->src[i].kind == SEED_LINK;
        for (int i = 0; link && i < n && i < 64; i++) if (seeds_below(s->path, paths[i])) return true;
    }
    return false;
}

static const Seed *entry_seed(const Tab *t, const FsEntry *e) {
    wchar_t p[ADDR_MAX];
    if (!U.v || !U.v->n || !t || t->arc || t->remote || fs_is_dir(e)) return NULL;
    if (!(e->attrs & (FS_ATTR_OFFLINE | FS_ATTR_RECALL | PLAT_ATTR_RECALL_ON_OPEN))) return NULL;
    tab_entry_path(t, e, p, ADDR_MAX);
    return seedview_at(U.v, p, false);
}

bool ui_seeds_can(Tab *t) {
    if (!t || t->arc || t->remote || !ui_seeds_available()) return false;
    for (int i = 0, n = tab_count(t); i < n; i++) {
        const FsEntry *e = tab_at(t, i);
        if (tab_selected(t, e->id) && (fs_is_dir(e) || e->size >= SEEDS_MIN_SIZE) && !entry_seed(t, e)) return true;
    }
    return false;
}

bool ui_seeds_near(const wchar_t *dir) {
    if (ui_seeds_covers(dir)) return true;
    for (int i = 0; U.v && dir && i < U.v->nroot; i++) if (seeds_below(U.v->root[i], dir)) return true;
    return false;
}

bool ui_seeds_mark(const Tab *t, const FsEntry *e) {
    const Seed *s = entry_seed(t, e);
    if (!s) return false;
    const SeedHealth h = seed_health(s);
    bare_stack(.width = 14, .height = 14, .align = BARE_CENTER,
               .a11y = { .role = BARE_ROLE_IMAGE, .label = h == SEED_SAFE ? "Seed" : h == SEED_ONE ? "Seed with one source" : "Seed at risk" }) {
        ui_icon(IC_SEED, 12, sd_health_color(h));
    }
    return true;
}

bool ui_seeds_line(const wchar_t *path, char *out, int cap) {
    const Seed *s = seedview_at(U.v, path, false);
    if (!s) return false;
    char from[NAME_MAX_U8 + 40] = "";
    if (s->nsrc) sd_place_text(&s->src[0], from, sizeof from);
    if (!strncmp(from, "In ", 3) || !strncmp(from, "Copy in ", 8)) from[0] += 'a' - 'A';      /* "Seed, in Films.zip" */
    if (s->nsrc > 1) snprintf(out, (size_t)cap, "Seed, %s and %d more", from, s->nsrc - 1);
    else snprintf(out, (size_t)cap, s->nsrc ? "Seed, %s" : "Seed without a source%s", from);
    return true;
}

void ui_seeds_opens(const wchar_t *path) {
#ifdef _WIN32
    const Seed *s = seedview_at(U.v, path, false);                       /* the app waits for all bytes */
    if (!s || s->id.size < LARGE) return;
    char name[NAME_MAX_U8], size[32];
    leaf_text(name, sizeof name, path);
    fmt_size(size, sizeof size, s->id.size);
    app_toast("Bringing back \"%s\" (%s). It opens when it's all here.", name, size);
#else
    (void)path;                                                          /* the app gets each part at once */
#endif
}

bool ui_seeds_play_from(const wchar_t *path, wchar_t *out, int cap) {
    const Seed *s = seedview_at(U.v, path, false);
    for (int i = 0; s && i < s->nsrc; i++) {
        if (s->src[i].kind != SEED_COPY || s->src[i].state != SRC_OK || wcslen(s->src[i].place) >= (size_t)cap) continue;
        const uint32_t a = plat_attrs(s->src[i].place);
        if (a == PLAT_ATTR_INVALID || (a & PLAT_ATTR_DIRECTORY)) continue;
        wcscpy(out, s->src[i].place);
        return true;
    }
    return false;
}

/* ---- the guards for sources ------------------------------------------------------------------------------------------------------------------------------ */

int ui_seeds_lost(const wchar_t *const *paths, int n) {
    SeedUse u;
    return seedview_uses(U.v, paths, n, &u, NULL) ? u.lost : 0;
}
bool ui_seeds_needs(const wchar_t *const *paths, int n) { return ui_seeds_lost(paths, n) > 0; }

bool ui_seeds_uses(const wchar_t *path) {
    SeedUse u;
    return seedview_uses(U.v, &path, 1, &u, NULL);
}

bool ui_seeds_free_or_say(const wchar_t *const *paths, int n) {
    SeedUse u;
    if (seedview_uses(U.v, paths, n, &u, NULL) && u.lost > 0) {
        char name[NAME_MAX_U8], place[NAME_MAX_U8];
        leaf_text(name, sizeof name, u.first->path);
        leaf_text(place, sizeof place, u.place);
        app_toast("The seed \"%s\" needs \"%s\". Bring the seed back first, then try again.", name, place);
        return false;
    }
    ui_seeds_let_go(paths, n);
    return true;
}

void ui_seeds_changed(const wchar_t *const *paths, int n, bool for_good) {
    enum { MOST = 32 };
    SeedJob j[MOST];
    int k = 0;
    if (!U.v || !(U.v->count[0] + U.v->count[1] + U.v->count[2])) return;
    if (n > 256) k = MOST + 1;
    for (int i = 0; i < n && k <= MOST; i++) {
        if (!paths[i] || !seedview_touches(U.v, paths[i])) continue;
        if (k < MOST) j[k] = (SeedJob){ .kind = JOB_LOOK, .path = (wchar_t *)paths[i], .to = for_good ? (wchar_t *)paths[i] : NULL };
        k++;
    }
    if (k > MOST) { j[0] = (SeedJob){ .kind = JOB_LOOK }; k = 1; }          /* one look at all is less work */
    if (k) seedview_add(j, k);
}

void ui_seeds_let_go(const wchar_t *const *paths, int n) {
#ifdef _WIN32
    SeedUse u;
    if (!U.v || !U.v->opt.guard || n < 1) return;
    bool *used = calloc((size_t)n, sizeof *used);
    /* also for sources of seeds in the items: seedview_uses leaves these seeds out */
    if (used) {
        seedview_uses(U.v, paths, n, &u, used);
        if (!u.seeds && n <= 64) for (int i = 0; i < n; i++) used[i] |= seedview_touches(U.v, paths[i]);
    }
    int k = 0;
    for (int i = 0; used && i < n; i++) k += used[i];
    SeedJob *j = k ? calloc((size_t)k, sizeof *j) : NULL;
    int at = 0;
    for (int i = 0; j && i < n; i++) if (used[i]) j[at++] = (SeedJob){ .kind = JOB_LET_GO, .path = (wchar_t *)paths[i] };
    if (j) seedview_wait(seedview_add(j, k), 1500);                      /* some milliseconds, when the helper works */
    free(j);
    free(used);
#else
    (void)paths;                                                         /* this system has no lock that a move must wait for */
    (void)n;
#endif
}

void ui_seeds_moved(const wchar_t *from, const wchar_t *to) {
    if (!U.v || !from || !to || !seedview_touches(U.v, from)) return;
    seedview_add(&(SeedJob){ .kind = JOB_SEEN, .path = (wchar_t *)to, .to = (wchar_t *)from }, 1);
}

/* The seeds at the paths and, not with alone, below them. free() it */
static Ids *seeds_in(const wchar_t *const *paths, int n, bool alone) {
    Ids *l = U.v ? calloc(1, sizeof *l + (size_t)(U.v->n + 1) * sizeof l->id[0]) : NULL;
    for (int i = 0; l && i < U.v->n; i++) {
        const Seed *s = &U.v->seed[i];
        if (!on_disk(s)) continue;
        for (int k = 0; k < n; k++) if (alone ? !plat_path_cmp(s->path, paths[k]) : seeds_below(s->path, paths[k])) { l->id[l->n++] = (int64_t)s->id.seed; break; }
    }
    if (l && !l->n) { free(l); return NULL; }
    return l;
}

void *ui_seeds_before_delete(const wchar_t *const *paths, int n, bool bin) {
#ifndef _WIN32
    if (bin) return NULL;                                                /* the trash of this system takes seeds */
#endif
    return ui_seeds_has(paths, n) ? seeds_in(paths, n, bin) : NULL;
}
bool ui_seeds_not_in_bin(const wchar_t *const *paths, int n) {
    void *ctx = ui_seeds_before_delete(paths, n, true);
    free(ctx);
    return ctx != NULL;
}
bool ui_seeds_after_delete(void *ctx, const wchar_t *const *paths, const wchar_t *const *recycled, int n, const char *what) {
    if (!ctx) return false;
    for (int i = 0; recycled && i < n; i++) if (recycled[i]) return ui_undo_recycle_then(paths, recycled, n, what, undo_delete_too, free, ctx) > 0;
    ui_undo_custom(what, undo_delete, free, ctx);
    return true;
}

/* ---- the actions --------------------------------------------------------------------------------------------------------------------------------------------- */

static const Seed *seed_by_id(int64_t id) {
    for (int i = 0; id && U.v && i < U.v->n; i++) if ((int64_t)U.v->seed[i].id.seed == id) return &U.v->seed[i];
    return NULL;
}

static bool can_or_say(void) {
    if (ui_seeds_available()) return true;
    app_toast("A part of Conqueror is missing, so seeds aren't available. Install Conqueror again.");
    return false;
}

bool ui_seeds_back(const wchar_t *const *paths, int n) {
    if (!can_or_say()) return false;
    Ids *l = seeds_in(paths, n, false);
    if (!l) { app_toast("There are no seeds here."); return false; }
    char title[NAME_MAX_U8] = "";
    const Seed *s = seed_by_id(l->id[0]);
    if (l->n == 1 && s) leaf_text(title, sizeof title, s->path);
    else snprintf(title, sizeof title, l->n == 1 ? "%d file" : "%d files", l->n);
    jobs_for(l, JOB_BACK, title);
    free(l);
    return true;
}

bool ui_seeds_back_all(void) {
    if (!can_or_say()) return false;
    if (!U.v || !(U.v->count[0] + U.v->count[1] + U.v->count[2])) { app_toast("There are no seeds."); return false; }
    sd_follow(seedview_add(&(SeedJob){ .kind = JOB_BACK_ALL }, 1), JOB_BACK_ALL, "all seeds", false, NULL, NULL, NULL);
    return true;
}

bool ui_seeds_check(void) {
    if (!can_or_say()) return false;
    if (!U.v || !(U.v->count[0] + U.v->count[1] + U.v->count[2])) { app_toast("There are no seeds."); return false; }
    sd_follow(seedview_add(&(SeedJob){ .kind = JOB_CHECK }, 1), JOB_CHECK, "all sources", false, NULL, NULL, NULL);
    return true;
}

static bool pack_ids(const Ids *l, const wchar_t *folder, const wchar_t *base, const wchar_t *name) {
    wchar_t file[ADDR_MAX], leaf[400];
    for (int i = 1; i < 100; i++) {                                      /* never over a file that exists */
        if (i == 1) swprintf(leaf, countof(leaf), L"%.200ls" SEEDPACK_EXT, name);
        else swprintf(leaf, countof(leaf), L"%.200ls (%d)" SEEDPACK_EXT, name, i);
        if (!path_join(file, ADDR_MAX, folder, leaf)) return false;
        if (plat_attrs(file) == PLAT_ATTR_INVALID) { seedview_export(file, base, l->id, l->n); return true; }
    }
    return false;
}

bool ui_seeds_pack(const wchar_t *const *paths, int n, const wchar_t *folder) {
    wchar_t dir[ADDR_MAX];
    if (!can_or_say()) return false;
    Ids *l = n > 0 ? seeds_in(paths, n, false) : NULL;
    if (!l) { app_toast("Shrink the files first. A packet holds seeds that have a link."); return false; }
    if (!path_parent(paths[0], dir, ADDR_MAX)) wcsncpy(dir, paths[0], ADDR_MAX - 1);
    const uint32_t a = plat_attrs(paths[0]);
    const bool one = n == 1 && a != PLAT_ATTR_INVALID && (a & PLAT_ATTR_DIRECTORY);
    const wchar_t *named = n == 1 ? paths[0] : dir;                      /* the leaf of a drive has a separator, which no name can have */
    const bool ok = pack_ids(l, folder ? folder : dir, one ? paths[0] : dir, path_is_root(named) ? L"Seeds" : path_leaf(named));
    if (!ok) app_toast("Couldn't save the packet. Choose another folder.");
    free(l);
    return ok;
}

bool ui_seeds_is_packet(const wchar_t *path) {
    const size_t n = wcslen(path), k = wcslen(SEEDPACK_EXT);
    return n > k && !_wcsicmp(path + n - k, SEEDPACK_EXT);
}

/* ---- settings --------------------------------------------------------------------------------------------------------------------------------------------------- */

static SeedOptions options(void) { return U.v ? U.v->opt : (SeedOptions){ .again_days = 0, .guard = true }; }
int  ui_seeds_again_days(void) { return options().again_days; }
bool ui_seeds_guard(void) { return options().guard; }
void ui_seeds_set_again_days(int days) { SeedOptions o = options(); o.again_days = days; seedview_options(o); }
void ui_seeds_set_guard(bool on) { SeedOptions o = options(); o.guard = on; seedview_options(o); }

/* ---- the transfer panel -------------------------------------------------------------------------------------------------------------------------------------------- */

static bool shows(const SeedJob *j) {
    return j->state < JOB_DONE && j->kind != JOB_LET_GO && j->kind != JOB_SEEN && j->kind != JOB_FORGET && j->kind != JOB_LOOK && j->kind != JOB_MAKE;
}

bool ui_seeds_panel_wanted(void) {
    for (int i = 0; U.v && i < U.v->njob; i++) if (shows(&U.v->job[i])) return true;
    return false;
}

static void card(const SeedGroup *g, int64_t group, int k) {
    char title[NAME_MAX_U8 + 64], name[NAME_MAX_U8 + 32] = "", sub[200], done[32], total[32], pct[16];
    for (int i = 0; i < U.nfollow; i++) if (U.follow[i].group == group) snprintf(name, sizeof name, "%s", U.follow[i].title);
    if (!name[0] && g->works && g->works->path) leaf_text(name, sizeof name, g->works->path);
    if (!name[0]) snprintf(name, sizeof name, "seeds");
    const char *verb = g->kind == JOB_SHRINK || g->kind == JOB_AGAIN ? "Shrinking" : g->kind == JOB_CHECK ? "Checking" : g->kind == JOB_PLANT ? "Planting" : "Bringing back";
    snprintf(title, sizeof title, "%s %s", verb, name);
    const float part = g->total ? (float)((double)g->done / (double)g->total) : 0;
    fmt_size(done, sizeof done, g->done);
    fmt_size(total, sizeof total, g->total);
    if (!g->works) snprintf(sub, sizeof sub, "Waiting");
    else if (g->kind == JOB_PLANT) snprintf(sub, sizeof sub, g->total == 1 ? "%llu of %llu file" : "%llu of %llu files", (unsigned long long)g->done,
                                               (unsigned long long)g->total);
    else if (g->jobs > 1) snprintf(sub, sizeof sub, "%d of %d files" DOT "%s read", g->ended, g->jobs, done);
    else if (g->total) snprintf(sub, sizeof sub, "%s of %s", done, total);
    else snprintf(sub, sizeof sub, "Starting");
    bare_column(.id = BARE_IDI("seeds_card", k), .width = 380, .padding = 16, .gap = 9, .radius = L.liquid ? 20.0f : 8.0f,
                .a11y = { .role = BARE_ROLE_GROUP, .label = title }, .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },
                .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar, .border = 1, .border_color = L.hairline, .shadow = L.float_shadow, .animate = L.ui) {
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            ui_icon(IC_SEED, 14, L.accent);
            bare_row(.width = BARE_GROW, .clip = true) { sd_text(title, L.font, L.text, true); }
        }
        sd_text(sub, 12.5f, L.muted, false);
        /* the jobs that wait have no total yet, so a group counts its files */
        const float p = g->jobs > 1 ? ((float)g->ended + (g->works && g->works->total ? (float)((double)g->works->done / (double)g->works->total) : 0)) / (float)g->jobs : part;
        snprintf(pct, sizeof pct, "%d%%", (int)(p * 100));
        bare_row(.width = BARE_GROW, .height = 4, .radius = 2, .color = L.hairline,
                 .a11y = { .role = BARE_ROLE_PROGRESS, .label = title, .value = pct, .now = p * 100, .max = 100 }) {
            bare_box(.width = 348.0f * (p > 1 ? 1 : p), .height = 4, .radius = 2, .color = L.accent, .animate = L.fast);
        }
        bare_row(.width = BARE_GROW, .justify = BARE_END) {
            if (ui_button(BARE_IDI("seeds_stop", k), 0, "Stop", true, false).clicked) seedview_cancel(group);
        }
    }
}

void ui_seeds_panel(void) {
    int64_t shown[CARDS];
    int n = 0;
    for (int i = 0; U.v && i < U.v->njob && n < CARDS; i++) {
        const SeedJob *j = &U.v->job[i];
        bool again = !shows(j);
        for (int k = 0; k < n; k++) again |= shown[k] == j->group;
        if (again) continue;
        SeedGroup g;
        seedview_group(U.v, j->group, &g);
        shown[n++] = j->group;
        card(&g, j->group, n - 1);
    }
}

/* ---- open and close the view ------------------------------------------------------------------------------------------------------------------------------------------- */

bool ui_seeds_open(Tab *t) {
    if (!t || !can_or_say()) return false;
    if (!U.loaded) {
        U.loaded = true;
        const int64_t s = db_get_int("seeds.sort", SORT_SIZE);
        U.sort = s >= 0 && s < SORTS ? (Sort)s : SORT_SIZE;
    }
    if (t == active_tab()) app_show_files();                             /* each other full view would hide this one */
    ui_safety_close(t);
    ui_library_close(t);
    ui_clean_close(t);
    ui_games_close(t);
    U.open = true;
    U.tab = t->uid;
    U.nav = t->nav;
    U.menu = false;
    U.filter[0] = 0;
    U.page = PAGE_ON;
    U.only = -1;
    U.stale = true;
    app_end_edit();
    if (U.v && U.v->n) seedview_add(&(SeedJob){ .kind = JOB_LOOK }, 1);  /* are the sources still there? */
    return true;
}

bool ui_seeds_on(const Tab *t) { return U.open && t && t->uid == U.tab && t->nav == U.nav; }
void ui_seeds_close(const Tab *t) { if (ui_seeds_on(t)) U.open = U.menu = false; }
bool ui_seeds_shown(void) { return ui_seeds_on(active_tab()); }
bool ui_seeds_sheet_open(void) { return U.menu || sd_sheet_open(); }

/* ---- the list ------------------------------------------------------------------------------------------------------------------------------------------------------------- */

static Page page_of(const Seed *s) { return on_disk(s) ? PAGE_ON : s->state == SEED_BACK ? PAGE_BACK : PAGE_GONE; }
static uint64_t used_at(const Seed *s) { return s->asked ? s->asked : s->state == SEED_BACK ? s->back : s->made; }

static int by_sort(const void *a, const void *b) {
    const Seed *x = &U.v->seed[*(const int *)a], *y = &U.v->seed[*(const int *)b];
    int c = 0;
    switch (U.sort) {
    case SORT_NAME: break;
    case SORT_USED: c = used_at(x) < used_at(y) ? 1 : used_at(x) > used_at(y) ? -1 : 0; break;
    case SORT_SAFE: c = (int)seed_health(y) - (int)seed_health(x); break;
    default: c = x->id.size < y->id.size ? 1 : x->id.size > y->id.size ? -1 : 0; break;
    }
    if (!c) c = plat_path_cmp(path_leaf(x->path), path_leaf(y->path));
    return c ? c : x->id.seed < y->id.seed ? -1 : 1;
}

static bool has_text(const wchar_t *p, const wchar_t *find) {
    for (; *p; p++) {
        size_t k = 0;
        while (find[k] && towlower(p[k]) == towlower(find[k])) k++;
        if (!find[k]) return true;
    }
    return false;
}
static bool finds(const Seed *s) {
    wchar_t f[countof(U.filter)];
    if (!U.filter[0]) return true;
    w_from_u8(f, countof(f), U.filter, -1);
    if (has_text(s->path, f)) return true;
    for (int i = 0; i < s->nsrc; i++) if (has_text(s->src[i].place, f)) return true;
    return false;
}

static void make_order(void) {
    const int all = U.v ? U.v->n : 0;
    if (all > U.cap) {
        int *v = realloc(U.order, (size_t)all * sizeof *v);
        if (!v) return;
        U.order = v;
        U.cap = all;
    }
    U.n = 0;
    memset(U.counts, 0, sizeof U.counts);
    for (int i = 0; i < all; i++) {
        const Seed *s = &U.v->seed[i];
        if (s->state == SEED_FULL) continue;
        U.counts[page_of(s)]++;
        if (page_of(s) != U.page || (U.page == PAGE_ON && U.only >= 0 && (int)seed_health(s) != U.only) || !finds(s)) continue;
        U.order[U.n++] = i;
    }
    if (U.n > 1) qsort(U.order, (size_t)U.n, sizeof *U.order, by_sort);
    U.stale = false;
    U.order_gen = U.gen;
}

static void set_sort(Sort s) { U.sort = s; U.stale = true; db_set_int("seeds.sort", s); }

static bool can(const Seed *s, Act a) {
    switch (a) {
    case ACT_OPEN: case ACT_BACK: return on_disk(s) && !seed_lost(s);
    case ACT_CHECK: return on_disk(s);
    case ACT_FOLDER: case ACT_COPY: return s->state != SEED_GONE;
    case ACT_AGAIN: return s->state == SEED_BACK;
    case ACT_MAKE: return (s->state == SEED_GONE || seed_lost(s)) && s->nsrc;
    case ACT_FORGET: return s->state == SEED_BACK || s->state == SEED_GONE || seed_lost(s);
    case ACT_PACK:
        for (int i = 0; i < s->nsrc && on_disk(s); i++) if (s->src[i].kind == SEED_LINK) return true;
        return false;
    default: return false;
    }
}

static void act_run(const Seed *s, Act a) {
    if (!s || !a || !can(s, a)) return;
    char name[NAME_MAX_U8];
    wchar_t dir[ADDR_MAX];
    leaf_text(name, sizeof name, s->path);
    const SeedJobKind kind = a == ACT_BACK ? JOB_BACK : a == ACT_CHECK ? JOB_CHECK : a == ACT_AGAIN ? JOB_AGAIN : a == ACT_MAKE ? JOB_MAKE : JOB_FORGET;
    switch (a) {
    case ACT_BACK: case ACT_CHECK: case ACT_AGAIN: case ACT_MAKE:
        sd_follow(seedview_add(&(SeedJob){ .kind = kind, .seed = (int64_t)s->id.seed }, 1), kind, name, a == ACT_AGAIN, NULL, NULL, NULL);
        break;
    case ACT_FORGET: seedview_add(&(SeedJob){ .kind = JOB_FORGET, .seed = (int64_t)s->id.seed }, 1); break;
    case ACT_FOLDER:
        if (!path_parent(s->path, dir, ADDR_MAX) || plat_attrs(dir) == PLAT_ATTR_INVALID) { app_toast("That folder is gone."); break; }
        app_new_tab(LOC_DIR, dir, true);                                 /* the view stays in its tab */
        { char leaf[NAME_MAX_U8]; Tab *t = active_tab(); u8_from_w(leaf, sizeof leaf, path_leaf(s->path), -1); if (t) tab_select_soon(t, leaf); }
        break;
    case ACT_OPEN: {
        const wchar_t *p = s->path;
        Tab *t = active_tab();
        ui_seeds_opens(p);
        if (t) ui_cmd_on(UC_OPEN, t, &p, 1);
        break;
    }
    case ACT_COPY: { const wchar_t *p = s->path; Tab *t = active_tab(); if (t) ui_cmd_on(UC_COPY_PATH, t, &p, 1); break; }
    case ACT_PACK: { const wchar_t *p = s->path; ui_seeds_pack(&p, 1, NULL); break; }
    default: break;
    }
}

static void menu_open(const Seed *s, float x, float y) {
    U.sel = (int64_t)s->id.seed;
    U.menu = true;
    U.menu_x = x;
    U.menu_y = y;
    U.menu_frame = U.frame;
}

/* ---- the parts of the view --------------------------------------------------------------------------------------------------------------------------------------------------- */

static void title_bar(float w) {
    char sum[120] = "", size[32], count[32];
    const int n = U.v ? U.v->count[0] + U.v->count[1] + U.v->count[2] : 0;
    if (n) {
        fmt_size(size, sizeof size, U.v->bytes[0] + U.v->bytes[1] + U.v->bytes[2]);
        count_text(count, sizeof count, n);
        snprintf(sum, sizeof sum, "%s" DOT "%s freed", count, size);
    }
    bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER, .pad = { 8, 10, 4, 14 }) {
        ui_icon(IC_SEED, 18, L.accent);
        sd_text("Seeds", 16, L.text, true);
        if (w > 760) sd_text(sum, 12.5f, L.muted, false);
        bare_box(.width = BARE_GROW);
        if (U.v && U.v->n) {
            BareBox fb = { .padding = 7, .radius = L.liquid ? 12.0f : 4.0f, .color = L.field, .border = 1, .border_color = L.hairline };
            if (bare_input(U.filter, sizeof U.filter, .id = BARE_ID("sd_filter"), .style = &fb, .width = w > 760 ? 190.0f : 150.0f, .caret = L.accent,
                           .placeholder = "Search seeds", .label = "Search seeds").changed) U.stale = true;
        }
        if (ui_button_named(BARE_ID("sd_plant"), 0, "Plant" ELL, "Plant a seed packet", true, false).clicked) ui_seeds_plant(NULL);
        if (n && ui_button_named(BARE_ID("sd_check"), 0, "Check sources", "Read all sources and compare them with the seeds", true, false).clicked) ui_seeds_check();
        if (ui_icon_button(BARE_ID("sd_close"), IC_CLOSE, true, "Close (Esc)").clicked) U.open = false;
    }
}

/* The seeds by safety. A click shows only these. */
static void safety_bar(float w) {
    static const char *const help[3] = { "Two or more sources", "Keep the source of these files", "Their sources are missing or changed" };
    if (!U.v || U.page != PAGE_ON || !U.counts[PAGE_ON]) return;
    const float cw = floorf((w - 28 - 20) / 3);
    uint64_t all = U.v->bytes[0] + U.v->bytes[1] + U.v->bytes[2];
    bare_row(.width = BARE_GROW, .pad = { 4, 14, 6, 14 }, .gap = 10, .a11y = { .role = BARE_ROLE_GROUP, .label = "Safety" }) {
        for (int h = 0; h < 3; h++) {
            char size[32], count[32], line[80];
            const bool on = U.only == h;
            fmt_size(size, sizeof size, U.v->bytes[h]);
            count_text(count, sizeof count, U.v->count[h]);
            snprintf(line, sizeof line, "%s" DOT "%s", count, size);
            bare_column(.id = BARE_IDI("sd_safe", (uint32_t)h), .width = cw, .pad = { 10, 14, 11, 14 }, .gap = 6, .radius = L.liquid ? L.r_card : 6.0f,
                        .color = on ? L.accent_soft : L.card, .border = 1, .border_color = on ? L.accent : L.card_border,
                        .hover = { .color = on ? L.accent_soft : L.card_hover }, .animate = L.fast, .focusable = true,
                        .a11y = { .role = BARE_ROLE_CHECKBOX, .label = sd_health_text((SeedHealth)h), .value = line, .checked = on, .help = help[h] }) {
                if (bare_this().clicked) { U.only = on ? -1 : h; U.stale = true; }
                bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
                    bare_box(.width = 8, .height = 8, .radius = 4, .color = sd_health_color((SeedHealth)h));
                    sd_text(sd_health_text((SeedHealth)h), L.font, L.text, true);
                    if (w > 640) bare_row(.width = BARE_GROW, .clip = true) { sd_text(help[h], 12, L.muted, false); }
                }
                bare_row(.width = BARE_GROW, .height = 5, .radius = 2.5f, .color = L.track, .clip = true) {
                    if (all) bare_box(.width = (cw - 28) * (float)((double)U.v->bytes[h] / (double)all), .height = 5, .color = sd_health_color((SeedHealth)h));
                }
                sd_text(line, 12, L.muted, false);
            }
        }
    }
}

static void pages_bar(void) {
    static const char *const name[PAGES] = { "Seeds", "Brought back", "Deleted", "Activity" };
    bare_row(.width = BARE_GROW, .pad = { 2, 14, 4, 12 }, .gap = 4, .align = BARE_CENTER, .a11y = { .role = BARE_ROLE_TAB_LIST, .label = "Lists" }) {
        for (int i = 0; i < PAGES; i++) {
            char l[60];
            const bool on = (int)U.page == i;
            if (i == PAGE_LOG) snprintf(l, sizeof l, "%s", name[i]);
            else snprintf(l, sizeof l, "%s  %d", name[i], U.counts[i]);
            bare_row(.id = BARE_IDI("sd_page", (uint32_t)i), .height = 28, .pad = { 0, 12, 0, 12 }, .align = BARE_CENTER, .radius = L.liquid ? 14.0f : 4.0f,
                     .color = on ? L.accent_soft : BARE_CLEAR, .hover = { .color = on ? L.accent_soft : L.hover }, .animate = L.fast, .focusable = true,
                     .a11y = { .role = BARE_ROLE_TAB, .label = name[i], .selected = on }) {
                if (bare_this().clicked) { U.page = (Page)i; U.stale = true; U.menu = false; }
                sd_text(l, L.font, on ? L.accent : L.muted, on);
            }
        }
        bare_box(.width = BARE_GROW);
        if (U.page == PAGE_ON && U.counts[PAGE_ON] > 1 && ui_button(BARE_ID("sd_all"), 0, "Bring back all", true, false).clicked) ui_seeds_back_all();
    }
}

static void head_cell(const char *label, Sort sort, float w, bool right) {
    const bool on = U.sort == sort;
    bare_row(.id = BARE_IDI("sd_head", (uint32_t)sort), .width = w > 0 ? w : BARE_GROW, .height = 26, .gap = 4, .align = BARE_CENTER,
             .justify = right ? BARE_END : BARE_START, .radius = 4, .hover = { .color = L.hover }, .focusable = true,
             .a11y = { .role = BARE_ROLE_RADIO, .label = label, .checked = on, .help = "Sort the list" }) {
        if (bare_this().clicked) set_sort(sort);
        sd_text(label, 12, on ? L.accent : L.muted, on);
        if (on) ui_icon(sort == SORT_NAME ? IC_CHEVRON_U : IC_CHEVRON_D, 9, L.accent);
    }
}

typedef struct Cols { bool from, safe, used, acts; } Cols;

static void row(const Seed *s, int k, float row_h, Cols c, Act *act, const Seed **on) {
    char name[NAME_MAX_U8], dir8[ADDR_MAX * 3] = "", from[NAME_MAX_U8 + 48] = "No source", used[64], size[32], label[1400];
    wchar_t dir[ADDR_MAX];
    const bool sel = U.sel == (int64_t)s->id.seed;
    const SeedHealth h = seed_health(s);
    leaf_text(name, sizeof name, s->path);
    if (path_parent(s->path, dir, ADDR_MAX)) u8_for_view(dir8, sizeof dir8, dir);
    if (s->nsrc) sd_place_text(&s->src[0], from, sizeof from);
    if (s->nsrc > 1) { const size_t n = strlen(from); snprintf(from + n, sizeof from - n, "  +%d", s->nsrc - 1); }
    games_played_text(used, sizeof used, used_at(s), plat_time_now());
    fmt_size(size, sizeof size, s->id.size);
    const bool lost = seed_lost(s);                                      /* only Linux: nothing tells Conqueror that a seed moved */
    snprintf(label, sizeof label, "%s, %s, %s, %s, %s", name, dir8, from, lost ? "Not found" : on_disk(s) ? sd_health_text(h) : "", size);
    bare_row(.id = BARE_IDI("sd_row", (uint32_t)k), .width = BARE_GROW, .height = row_h, .pad = { 0, 14, 0, 12 }, .gap = 12, .align = BARE_CENTER,
             .radius = L.liquid ? 10.0f : 4.0f, .color = sel ? L.sel : BARE_CLEAR, .hover = { .color = sel ? L.sel_hover : L.hover },
             .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = label, .selected = sel, .index = k + 1, .count = U.n }) {
        const BareState st = bare_this();
        bool child = false;
        if (sel) U.sel_rect = st.rect;
        ui_icon(IC_SEED, 16, on_disk(s) && !lost ? sd_health_color(h) : L.faint);
        bare_column(.width = BARE_GROW, .gap = 2, .clip = true) {
            sd_text(name, L.font, L.text, true);
            sd_text(dir8, 12, L.muted, false);
        }
        if (c.acts) bare_row(.width = 68, .justify = BARE_END, .align = BARE_CENTER, .gap = 2) {
            if (st.hovered || sel) {
                Act a = ACT_NONE;
                const Act first = U.page == PAGE_BACK ? ACT_AGAIN : U.page == PAGE_GONE || lost ? ACT_MAKE : ACT_BACK;
                if (ui_icon_button(BARE_IDI("sd_act", (uint32_t)k), first == ACT_AGAIN ? IC_SEED : IC_UNDO, can(s, first),
                                   first == ACT_AGAIN ? "Shrink again" : first == ACT_MAKE ? "Make the seed again" : "Bring back").clicked) a = first;
                const BareState m = ui_icon_button(BARE_IDI("sd_more", (uint32_t)k), IC_MORE, true, "More");
                if (m.clicked) { menu_open(s, m.rect.x, m.rect.y + m.rect.h + 4); child = true; }
                if (a) { *act = a; *on = s; child = true; }
            }
        }
        if (c.from) bare_row(.width = FROM_W, .clip = true) { sd_text(from, L.font, s->nsrc ? L.muted : L.danger, false); }
        if (c.safe) bare_row(.width = SAFE_W, .gap = 7, .align = BARE_CENTER, .clip = true) {
            if (lost) sd_text("Not found", L.font, L.muted, false);
            else if (on_disk(s)) {
                bare_box(.width = 7, .height = 7, .radius = 3.5f, .color = sd_health_color(h));
                sd_text(sd_health_text(h), L.font, h == SEED_RISK ? L.danger : L.muted, false);
            }
        }
        if (c.used) bare_row(.width = USED_W, .clip = true) { sd_text(used, L.font, L.muted, false); }
        bare_row(.width = SIZE_W, .justify = BARE_END) { sd_text(size, L.font, L.text, false); }
        if (child) continue;
        if (st.clicked) U.sel = (int64_t)s->id.seed;
        if (st.double_clicked) { *act = ACT_FOLDER; *on = s; }           /* an open would bring the file back */
        if (st.right_clicked) { const BareVec2 m = bare_mouse(); menu_open(s, m.x, m.y); }
    }
}

static void empty(const char *title, const char *line) {
    bare_column(.width = BARE_GROW, .pad = { 64, 20, 0, 20 }, .gap = 8, .align = BARE_CENTER) {
        ui_icon(IC_SEED, 34, L.faint);
        sd_text(title, 15, L.text, true);
        if (line) bare_row(.width = 460, .justify = BARE_CENTER) {
            bare_text(line, .font = app.font, .size = L.font, .color = L.muted, .align = BARE_CENTER, .shadow = L.text_shadow);
        }
    }
}

static void event_row(const SeedEvent *e, int k) {
    char name[NAME_MAX_U8] = "", more[ADDR_MAX] = "", size[32], when[80], line[ADDR_MAX + NAME_MAX_U8 + 100];
    if (e->path) leaf_text(name, sizeof name, e->path);
    if (e->text) snprintf(more, sizeof more, "%s", e->text);
    fmt_size(size, sizeof size, e->bytes);
    fmt_time(when, sizeof when, e->when);
    BareColor c = L.muted;
    switch (e->what) {
    case EVENT_SHRUNK: c = sd_health_color(SEED_SAFE); snprintf(line, sizeof line, "\"%s\" became a seed and freed %s", name, size); break;
    case EVENT_CAME_BACK: snprintf(line, sizeof line, "\"%s\" came back", name); break;
    case EVENT_OPENED: c = L.accent; snprintf(line, sizeof line, "%s opened \"%s\"", more[0] ? more : "An app", name); break;
    case EVENT_FAILED: c = L.danger; snprintf(line, sizeof line, "\"%s\" couldn't come back", name); break;
    case EVENT_SOURCE_LOST: c = L.warn; snprintf(line, sizeof line, "\"%s\" lost a source: %s", name, more); break;
    case EVENT_MOVED: snprintf(line, sizeof line, "\"%s\" moved", name); break;
    case EVENT_DELETED: snprintf(line, sizeof line, "\"%s\" was deleted", name); break;
    case EVENT_PLANTED: c = sd_health_color(SEED_SAFE); snprintf(line, sizeof line, "Planted %s of files in \"%s\"", size, name); break;
    default: snprintf(line, sizeof line, "%s", name); break;
    }
    bare_row(.id = BARE_IDI("sd_event", (uint32_t)k), .width = BARE_GROW, .height = 32, .pad = { 0, 14, 0, 14 }, .gap = 12, .align = BARE_CENTER,
             .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = line, .value = when, .index = k + 1, .count = U.v->nevent }) {
        bare_box(.width = 7, .height = 7, .radius = 3.5f, .color = c);
        bare_row(.width = BARE_GROW, .clip = true) { sd_text(line, L.font, L.text, false); }
        sd_text(when, 12, L.muted, false);
    }
}

static void list_view(float w, Act *act, const Seed **on) {
    const Cols c = { .from = w > 640, .safe = w > 520 && U.page == PAGE_ON, .used = w > 860, .acts = w > 460 };
    const float row_h = L.compact ? 44.0f : 54.0f, side = L.liquid ? 6.0f : 4.0f;
    if (U.page != PAGE_LOG && U.n)
        bare_row(.width = BARE_GROW, .pad = { 0, side + 14, 2, side + 12 }, .gap = 12, .align = BARE_CENTER) {
            head_cell("Name", SORT_NAME, 0, false);
            if (c.from) bare_row(.width = FROM_W) { sd_text("Source", 12, L.muted, false); }
            if (c.safe) head_cell("Safety", SORT_SAFE, SAFE_W, false);
            if (c.used) head_cell("Last use", SORT_USED, USED_W, false);
            head_cell("Size", SORT_SIZE, SIZE_W, true);
        }
    bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
    bare_column(.id = BARE_IDI("sd_list", (uint32_t)U.page), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .pad = { 4, side, 8, side },
                .a11y = { .role = BARE_ROLE_LIST, .label = "Seeds" }) {
        const BareState ls = bare_this();
        U.list_h = ls.rect.h;
        U.list_y = ls.scroll.y;
        if (U.sel_show && U.list_h > row_h) {
            for (int k = 0; k < U.n; k++) {
                if ((int64_t)U.v->seed[U.order[k]].id.seed != U.sel) continue;
                const float y = 4 + (float)k * row_h;
                if (y < U.list_y) bare_scroll_to(BARE_IDI("sd_list", (uint32_t)U.page), -1, y - 4, true);
                else if (y + row_h > U.list_y + U.list_h) bare_scroll_to(BARE_IDI("sd_list", (uint32_t)U.page), -1, y + row_h - U.list_h + 8, true);
                break;
            }
            if (++U.sel_show > 5) U.sel_show = 0;
        }
        if (U.page == PAGE_LOG) {
            const int n = U.v ? U.v->nevent : 0;
            if (!n) empty("Nothing happened yet.", NULL);
            bare_visible(k, n, 32) { event_row(&U.v->event[k], k); }
        } else {
            if (!U.n && U.counts[U.page]) empty("No seeds match the search.", NULL);
            else if (!U.n && U.page == PAGE_ON)
                empty("No seeds yet", "A seed keeps the name and the size of a file but takes no space, because the same content is in an archive, in a copy or on the internet. "
                                      "Right-click a file or a folder and choose Shrink to seed.");
            else if (!U.n) empty(U.page == PAGE_BACK ? "No file came back." : "No deleted seeds.", NULL);
            bare_visible(k, U.n, row_h) { row(&U.v->seed[U.order[k]], k, row_h, c, act, on); }
        }
    }
}

static const char *src_state_text(const SeedSrc *s, char *out, int cap) {
    char when[64];
    switch (s->state) {
    case SRC_AWAY: return s->kind == SEED_LINK ? "The server doesn't answer" : "Not connected";
    case SRC_CHANGED: return "Changed since";
    case SRC_GONE: return "Missing";
    case SRC_BAD: return "Has different content";
    default: break;
    }
    if (!s->checked) return "Not checked yet";
    games_played_text(when, sizeof when, s->checked, plat_time_now());
    snprintf(out, (size_t)cap, "Checked: %s", when);
    return out;
}

/* The selected seed: its sources, who opened it, and the actions. */
static void details_bar(float w, Act *act, const Seed **on) {
    const Seed *s = seed_by_id(U.sel);
    if (!s || page_of(s) != U.page) return;
    char name[NAME_MAX_U8], line[NAME_MAX_U8 + 120] = "", when[64];
    leaf_text(name, sizeof name, s->path);
    if (s->opens) {
        games_played_text(when, sizeof when, s->asked, plat_time_now());
        snprintf(line, sizeof line, s->opens == 1 ? "Opened %u time, last by %s (%s)" : "Opened %u times, last by %s (%s)", s->opens, s->program && s->program[0] ? s->program : "an app", when);
    }
    bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
    bare_column(.id = BARE_ID("sd_details"), .width = BARE_GROW, .pad = { 9, 14, 11, 14 }, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = name }) {
        bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER, .clip = true) {
            sd_text(name, L.font, L.text, true);
            bare_row(.width = BARE_GROW, .clip = true) { sd_text(line, 12, L.muted, false); }
        }
        for (int i = 0; i < s->nsrc && i < 4; i++) {
            const SeedSrc *c = &s->src[i];
            char p[ADDR_MAX * 3], b[100];
            u8_for_view(p, sizeof p, c->place);
            if (c->kind == SEED_ARCHIVE && c->item) { const size_t n = strlen(p); snprintf(p + n, sizeof p - n, DOT); u8_for_view(p + strlen(p), (int)(sizeof p - strlen(p)), c->item); }
            bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
                ui_icon(c->kind == SEED_LINK ? IC_LINK : c->kind == SEED_ARCHIVE ? IC_ZIP : IC_COPY, 13, L.muted);
                bare_row(.width = BARE_GROW, .clip = true) { sd_text(p, 12.5f, L.text, false); }
                sd_text(src_state_text(c, b, sizeof b), 12, c->state == SRC_OK ? L.muted : c->state == SRC_AWAY ? L.warn : L.danger, false);
            }
        }
        if (on_disk(s) && seed_health(s) == SEED_RISK)
            bare_text("No source is ready, so this file can't come back now. Connect the drive or put the source back.", .font = app.font, .size = 12.5f, .color = L.danger, .shadow = L.text_shadow);
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER, .pad = { 2, 0, 0, 0 }) {
            static const struct { Act act; uint32_t glyph; const char *label; } b[] = {
                { ACT_BACK, IC_UNDO, "Bring back" }, { ACT_AGAIN, IC_SEED, "Shrink again" }, { ACT_MAKE, IC_UNDO, "Make again" }, { ACT_FOLDER, IC_FOLDER, "Open folder" },
                { ACT_CHECK, IC_CHECK, "Check sources" }, { ACT_PACK, IC_SHARE, "Save packet" }, { ACT_FORGET, IC_CLOSE, "Remove from list" } };
            int shown = 0;
            for (int i = 0; i < countof(b); i++) {
                if (!can(s, b[i].act) || (w < 640 && ++shown > 2)) continue;
                if (ui_button(BARE_IDI("sd_do", (uint32_t)i), b[i].glyph, b[i].label, true, i < 3).clicked) { *act = b[i].act; *on = s; }
            }
        }
    }
}

static void body(void) {
    if (U.stale || U.order_gen != U.gen) make_order();
    float w = bare_this().rect.w;
    if (w < 200) w = app.win.x - 300;
    Act act = ACT_NONE;
    const Seed *on = NULL;
    title_bar(w);
    if (U.v && U.v->restored)
        bare_row(.width = BARE_GROW, .pad = { 2, 14, 4, 14 }) { sd_text("The list was damaged, so this is its last backup. Check the sources.", 12.5f, L.warn, false); }
    if (U.v && U.v->n) { pages_bar(); if (U.stale) make_order(); }
    safety_bar(w);
    if (U.stale) make_order();                                           /* the search or the safety changed */
    list_view(w, &act, &on);
    details_bar(w, &act, &on);
    act_run(on, act);                                                    /* at the end: it can open a tab */
}

void ui_seeds_view(void) {
    if (!L.liquid) {
        bare_column(.id = BARE_ID("seeds_ws"), .width = BARE_GROW, .height = BARE_GROW, .color = L.panel, .a11y = { .role = BARE_ROLE_PANE, .label = "Seeds" }) { body(); }
        return;
    }
    bare_column(.id = BARE_ID("seeds_ws"), .width = BARE_GROW, .height = BARE_GROW, .radius = L.radius, .clip = true, .glass = L.glass_panel, .color = L.panel,
                .border = 1, .border_color = L.panel_edge, .shadow = L.panel_shadow, .animate = L.panel_anim, .pad = { 6, 4, 4, 4 },
                .a11y = { .role = BARE_ROLE_PANE, .label = "Seeds" }) { body(); }
}

/* ---- the keys ------------------------------------------------------------------------------------------------------------------------------------------------------------------- */

static void move(int step, bool edge) {
    int at = -1;
    if (!U.n) return;
    for (int k = 0; k < U.n; k++) if ((int64_t)U.v->seed[U.order[k]].id.seed == U.sel) at = k;
    int to = edge ? (step < 0 ? 0 : U.n - 1) : at < 0 ? 0 : at + step;
    if (to < 0) to = 0;
    if (to >= U.n) to = U.n - 1;
    U.sel = (int64_t)U.v->seed[U.order[to]].id.seed;
    U.sel_show = 1;
}

bool ui_seeds_keys(void) {
    if (!ui_seeds_shown() || U.menu || sd_sheet_open()) return false;
    const bool ctrl = bare_key_down(BARE_KEY_CTRL), shift = bare_key_down(BARE_KEY_SHIFT), typing = bare_focused() == BARE_ID("sd_filter");
    if (bare_key_pressed(BARE_KEY_ESCAPE)) {
        if (U.filter[0]) { U.filter[0] = 0; U.stale = true; }
        else if (typing) bare_focus(0);
        else U.open = false;
        return true;
    }
    if (bare_key_pressed(BARE_KEY_F5)) { seedview_add(&(SeedJob){ .kind = JOB_LOOK }, 1); return true; }
    if (ctrl && bare_key_pressed(BARE_KEY_F)) { bare_focus(BARE_ID("sd_filter")); return true; }
    if (U.stale || U.order_gen != U.gen) make_order();                   /* the order must be of this state */
    if (bare_key_pressed(BARE_KEY_DOWN)) { if (typing) bare_focus(0); move(1, false); return true; }
    if (typing) return true;
    int page = (int)(U.list_h / (L.compact ? 44 : 54)) - 1;
    if (page < 1) page = 1;
    if (bare_key_pressed(BARE_KEY_UP)) { move(-1, false); return true; }
    if (bare_key_pressed(BARE_KEY_PAGE_DOWN)) { move(page, false); return true; }
    if (bare_key_pressed(BARE_KEY_PAGE_UP)) { move(-page, false); return true; }
    if (bare_key_pressed(BARE_KEY_HOME)) { move(-1, true); return true; }
    if (bare_key_pressed(BARE_KEY_END)) { move(1, true); return true; }
    const Seed *s = seed_by_id(U.sel);
    if (!s) return false;
    if (bare_key_pressed(BARE_KEY_ENTER) && !bare_focused()) { act_run(s, ACT_FOLDER); return true; }
    if (ctrl && bare_key_pressed(BARE_KEY_C)) { act_run(s, ACT_COPY); return true; }
    if ((shift && bare_key_pressed(BARE_KEY_F10)) || ui_menu_key()) { menu_open(s, U.sel_rect.x + 60, U.sel_rect.y + U.sel_rect.h - 6); return true; }
    return false;
}

/* ---- the menu --------------------------------------------------------------------------------------------------------------------------------------------------------------------- */

static void menu(bool esc) {
    const Seed *s = seed_by_id(U.sel);
    if (esc || !s) { U.menu = false; return; }
    if (U.frame != U.menu_frame) {
        const BareState c = bare_box(.id = BARE_ID("sd_menu_catcher"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW);
        if (c.clicked || c.right_clicked) { U.menu = false; return; }
    }
    static const struct { Act act; const char *label; bool line; } rows[] = {
        { ACT_BACK, "Bring back" }, { ACT_AGAIN, "Shrink again" }, { ACT_MAKE, "Make the seed again" }, { ACT_OPEN, "Open", true }, { ACT_FOLDER, "Open folder" },
        { ACT_CHECK, "Check sources", true }, { ACT_PACK, "Save seed packet" }, { ACT_COPY, "Copy path" }, { ACT_FORGET, "Remove from list", true } };
    int n = 0, lines = 0;
    for (int i = 0; i < countof(rows); i++) if (can(s, rows[i].act)) { n++; lines += rows[i].line; }
    const float w = 230, h = (float)(n * 30 + lines + 12);
    float x = U.menu_x, y = U.menu_y;
    if (x > app.win.x - 8 - w) x = app.win.x - 8 - w;
    if (y > app.win.y - 8 - h) y = app.win.y - 8 - h;
    if (x < 8) x = 8;
    if (y < 8) y = 8;
    Act pick = ACT_NONE;
    bare_column(.id = BARE_ID("sd_menu"), .position = BARE_ABSOLUTE, .x = x, .y = y, .width = w, .padding = 6, .radius = L.liquid ? 18.0f : 8.0f,
                .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_CLEAR : L.bar, .border = 1, .border_color = L.edge,
                .shadow = L.float_shadow, .a11y = { .role = BARE_ROLE_MENU, .label = "Seed" }) {
        for (int i = 0; i < countof(rows); i++) {
            if (!can(s, rows[i].act)) continue;
            if (rows[i].line) bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline, .passthrough = true);
            bare_row(.id = BARE_IDI("sd_menu_row", (uint32_t)i), .width = BARE_GROW, .height = 30, .pad = { 0, 14, 0, 14 }, .align = BARE_CENTER,
                     .radius = L.liquid ? 10.0f : 4.0f, .hover = { .color = L.hover }, .animate = L.fast, .a11y = { .role = BARE_ROLE_MENU_ITEM, .label = rows[i].label }) {
                if (bare_this().clicked) pick = rows[i].act;
                sd_text(rows[i].label, L.font, L.text, false);
            }
        }
    }
    if (!pick) return;
    U.menu = false;
    act_run(s, pick);
}

void ui_seeds_sheet(void) {
    static bool was_down;
    const bool down = bare_key_down(BARE_KEY_ESCAPE), esc = down && !was_down;
    was_down = down;
    if (sd_sheet_open()) sd_sheet();
    else if (U.menu) menu(esc);
}
