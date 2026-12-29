/* ui_continue.c: Continue watching on Home (docs/plans/m23-media-library.md).
 *
 * The videos come from the watch history in memory (watch_unfinished). A worker finds each file (recheck.h), and a card shows
 * only after its file was found, so a drive that is not connected gives no card and no wait. The check runs again when
 * Home opens, when the history gets or loses a video, and when a drive comes or goes. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "db.h"
#include "libname.h"
#include "media.h"
#include "player.h"
#include "posters.h"
#include "recheck.h"
#include "rpath.h"
#include "ui_continue.h"
#include "ui_openalways.h"
#include "watch.h"
#include "plat/plat.h"
#include "plat/plat_ui.h"

#define CARD_MIN 196.0f
#define GAP 12.0f
/* Both panes of a split view can show Home. */
#define PID(name, i) BARE_IDI(name, (uint32_t)(i) * 2u + ui_pane)
#define CLOUD (PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_OPEN | PLAT_ATTR_RECALL_ON_DATA_ACCESS)

static struct {
    WatchItem item[RECHECK_MAX];
    int count;
    RecheckResult file[RECHECK_MAX];
    int files;
    uint32_t version;
    uint64_t revision, drives;
    struct { uint32_t tab, nav; bool all; } seen[2];   /* the visit of Home in each pane, and its "Show all" */
    bool started, again;               /* again: look at all of them again */
} H;

bool ui_continue_on(void) { return db_get_bool("home.continue", true); }
void ui_continue_set_on(bool on) { db_set_bool("home.continue", on); }

/* ---- shared ---------------------------------------------------------------------------------------------------- */

BareImage ui_video_picture(const wchar_t *path, uint64_t size, uint64_t mtime, uint32_t attrs, int width, int height) {
    char p[ADDR_MAX * 3];
    u8_from_w(p, sizeof p, path, -1);
    bool cloud = (attrs & CLOUD) != 0;
    BarePictureOptions options = { .width = width, .height = height, .still = true, .poster = true, .cached_only = cloud };
    BareImage img = bare_picture_(p, options);
    if (img || cloud || !bare_picture_failed(p, options)) return img;
    wchar_t poster[2048];
    if (posters_get(path, size, mtime, attrs, poster, countof(poster)) != POSTER_READY) return 0;
    char decoded[3 * countof(poster)];
    u8_from_w(decoded, sizeof decoded, poster, -1);
    return bare_picture(decoded, .width = width, .height = height, .still = true);
}

void ui_time_left(char *out, int cap, int64_t ms) {
    int64_t min = (ms + 59999) / 60000;
    if (min < 1) min = 1;
    if (min < 60) snprintf(out, (size_t)cap, "%d min left", (int)min);
    else if (min % 60) snprintf(out, (size_t)cap, "%d h %d min left", (int)(min / 60), (int)(min % 60));
    else snprintf(out, (size_t)cap, "%d h left", (int)(min / 60));
}

static void start(void) {
    if (H.started) return;
    H.started = true;
    recheck_set_wake(app_wake);
}

static bool resume_here;     /* Continue watching: only Conqueror's player goes on where the user stopped */

void ui_play_checked(const wchar_t *path) {
    resume_here = false;
    static WatchKey k;
    start();
    memset(&k, 0, sizeof k);
    if (wcslen(path) >= WATCH_PATH) return;
    wcscpy(k.path, path);
    if (!recheck_one(&k)) app_toast("The player couldn't start");
}

static void play_file(const WatchKey *k) {
    if (!resume_here && ui_openalways_start(k->path)) return;
    if (!player_is_audio(k->path)) { ui_ops_play_file(k, true, PLAYER_PREFERRED); return; }
    if (player_play(k->path, 0, PLAYER_PREFERRED) == PLAYER_STARTED) return;
    if (!plat_ui_shell_open(NULL, k->path, NULL, NULL, true)) app_toast("The player couldn't start");
}

void ui_continue_frame(void) {
    static WatchKey k;
    bool there;
    if (!H.started || !recheck_one_done(&k, &there)) return;
    if (there) { play_file(&k); return; }
    char name[NAME_MAX_U8];
    u8_for_view(name, sizeof name, path_leaf(k.path));
    app_toast("Couldn't find \"%s\". It may have moved, or its drive isn't connected.", name);
    H.again = true;
}

void ui_continue_quit(void) { recheck_stop(); }

/* ---- the list -------------------------------------------------------------------------------------------------- */

/* A number that changes when a drive comes or goes. */
static uint64_t drives_now(void) {
    static Drive d[DRIVES_MAX];
    uint64_t h = 1469598103934665603ull;
    for (int i = 0, n = shell_drives(d, DRIVES_MAX); i < n; i++) {
        for (const wchar_t *p = d[i].root; *p; p++) h = (h ^ (uint64_t)*p) * 1099511628211ull;
        h = (h ^ (uint64_t)d[i].ready) * 1099511628211ull;
    }
    return h;
}

/* The videos of the history, without the locations that a check would connect to. */
static int take(WatchItem *out) {
    static WatchItem all[RECHECK_MAX * 2];
    int n = 0;
    for (int i = 0, got = watch_unfinished(all, countof(all)); i < got && n < RECHECK_MAX; i++)
        if (!rpath_is_remote(all[i].key.path)) out[n++] = all[i];
    return n;
}

static bool same_files(const WatchItem *a, int an, const WatchItem *b, int bn) {
    if (an != bn) return false;
    for (int i = 0; i < an; i++) {
        bool found = false;   /* in any order: a video that plays goes to the front */
        for (int k = 0; k < bn && !found; k++)
            found = a[i].id == b[k].id && a[i].key.size == b[k].key.size && a[i].key.mtime == b[k].key.mtime &&
                    !wcscmp(a[i].key.path, b[k].key.path);
        if (!found) return false;
    }
    return true;
}

static void refresh(const Tab *t) {
    static WatchItem now[RECHECK_MAX];
    start();
    uint64_t revision = watch_revision(), drives = drives_now();
    int pane = ui_pane ? 1 : 0;        /* one visit for both panes would start a check in each frame */
    bool opened = H.again || t->uid != H.seen[pane].tab || t->nav != H.seen[pane].nav;
    if (opened && !H.again) H.seen[pane].all = false;
    if (opened || revision != H.revision || drives != H.drives) {
        int n = take(now);
        bool ask = opened || drives != H.drives || !same_files(now, n, H.item, H.count);
        memcpy(H.item, now, sizeof *now * (size_t)n);
        H.count = n;
        H.revision = revision;
        H.drives = drives;
        H.seen[pane].tab = t->uid;
        H.seen[pane].nav = t->nav;
        H.again = false;
        if (ask) recheck_ask(H.item, H.count);
    }
    uint32_t version = recheck_version();
    if (version != H.version) {
        H.version = version;
        H.files = recheck_results(H.file, RECHECK_MAX);
    }
}

static const RecheckResult *file_of(int64_t id) {
    for (int i = 0; i < H.files; i++)
        if (H.file[i].id == id) return H.file[i].state == RECHECK_THERE ? &H.file[i] : NULL;
    return NULL;
}

/* ---- the cards ------------------------------------------------------------------------------------------------- */

static void remove_video(const WatchItem *it, const char *name) {
    watch_hide(it->id);
    app_toast("Removed \"%s\" from Continue watching.", name);
    bare_wake();
}

/* A round button on the picture. */
static bool picture_button(BareId id, uint32_t glyph, const char *name) {
    bool clicked = false;
    bare_stack(.id = id, .width = 26, .height = 26, .radius = 13, .align = BARE_CENTER, .justify = BARE_CENTER,
               .color = BARE_RGBA(0, 0, 0, 170), .hover = { .color = BARE_RGBA(0, 0, 0, 225) }, .animate = L.fast,
               .a11y = { .role = BARE_ROLE_BUTTON, .label = name }) {
        clicked = bare_this().clicked;
        ui_icon(glyph, 10, BARE_RGB(255, 255, 255));
    }
    return clicked;
}

static void card(const WatchItem *it, const RecheckResult *f, int i, float w) {
    char path[ADDR_MAX * 3], name[NAME_MAX_U8], left[48] = "", spoken[96], button[NAME_MAX_U8 + 48];
    u8_for_view(path, sizeof path, f->key.path);
    libname_label(path, name, sizeof name);   /* the title that the Library shows, not "The.Glass.Harbor.2019.1080p" */
    WatchInfo info = it->info;
    int64_t length;
    if (info.duration_ms <= 0 && media_duration(f->key.path, f->key.size, f->key.mtime, f->attrs, &length)) info.duration_ms = length;
    float played = watch_fraction(&info);
    if (played >= 0) ui_time_left(left, sizeof left, info.duration_ms - info.position_ms);
    else watch_label(&info, left, sizeof left);
    snprintf(spoken, sizeof spoken, "%s", left);
    snprintf(button, sizeof button, "Remove \"%s\" from Continue watching", name);

    float h = floorf(w * 9 / 16);
    BareId id = PID("cont", it->id);
    bool ring = ui_nav_page_ring(id), gone = false;
    bare_column(.id = id, .width = w, .radius = L.liquid ? L.r_card : 6.0f, .color = L.card, .border = ring ? 2.0f : 1.0f,
                .border_color = ring ? L.accent : L.card_border, .clip = true, .hover = { .color = L.card_hover, .offset = { 0, L.liquid ? -1.5f : 0 } },
                .press = { .scale = L.liquid ? 0.985f : 0 }, .animate = L.ui,
                .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = name, .value = spoken, .focused = ring, .index = i + 1 }) {
        BareState s = bare_this();
        NavState ns = ui_nav_page(id, s.rect);
        bare_stack(.width = w, .height = h, .align = BARE_CENTER, .justify = BARE_CENTER, .color = L.track) {
            float k = bare_pixel_scale();
            BareImage img = ui_video_picture(f->key.path, f->key.size, f->key.mtime, f->attrs, (int)(w * k), (int)(h * k));
            if (img) bare_box(.width = w, .height = h, .image = img, .image_fit = BARE_FIT_COVER);
            else ui_icon(IC_VIDEO, 26, L.faint);
            if (s.hovered || ring)
                bare_stack(.width = 42, .height = 42, .radius = 21, .align = BARE_CENTER, .justify = BARE_CENTER,
                           .color = BARE_RGBA(0, 0, 0, 160), .passthrough = true) ui_icon(IC_PLAY, 17, BARE_RGB(255, 255, 255));
            if (played >= 0) {
                bare_box(.position = BARE_ABSOLUTE, .x = 0, .y = h - 4, .width = w, .height = 4, .color = BARE_RGBA(0, 0, 0, 130), .passthrough = true);
                bare_box(.position = BARE_ABSOLUTE, .x = 0, .y = h - 4, .width = w * played, .height = 4, .color = L.accent, .passthrough = true);
            }
            if (s.hovered || ring)
                bare_row(.position = BARE_ABSOLUTE, .x = w - 34, .y = 8)
                    gone = picture_button(PID("cont_x", it->id), IC_CLOSE, button);
        }
        bare_column(.width = BARE_GROW, .pad = { 9, 12, 11, 12 }, .gap = 2) {
            bare_text(name, .font = app.font, .size = 13, .weight = BARE_SEMIBOLD, .color = L.text, .nowrap = true, .ellipsis = true,
                      .shadow = L.text_shadow);
            bare_text(left, .font = app.font, .size = 11.5f, .color = L.muted, .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
        }
        if (ring && !app_sheet_open() && !app.menu && bare_key_pressed(BARE_KEY_DELETE)) gone = true;
        if (gone) remove_video(it, name);
        else if (s.clicked || ns.activate) { ui_play_checked(f->key.path); resume_here = true; }
        else if (s.right_clicked || ns.menu) ui_ctx_path(f->key.path, false);
    }
}

void ui_continue_home(Tab *t, float w) {
    if (!ui_continue_on() || watch_private()) { H.again = true; return; }
    refresh(t);
    bool *all = &H.seen[ui_pane ? 1 : 0].all;
    const RecheckResult *f[RECHECK_MAX];
    const WatchItem *it[RECHECK_MAX];
    int n = 0;
    for (int i = 0; i < H.count; i++)
        if ((f[n] = file_of(H.item[i].id)) != NULL) it[n++] = &H.item[i];
    if (!n) return;
    int cols = (int)((w + GAP) / (CARD_MIN + GAP));
    if (cols < 1) cols = 1;
    if (cols > 6) cols = 6;
    float cw = floorf((w - GAP * (float)(cols - 1)) / (float)cols);
    int shown = *all || n <= cols ? n : cols;
    bare_column(.width = BARE_GROW, .gap = GAP, .a11y = { .role = BARE_ROLE_LIST, .label = "Continue watching" }) {
        bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
            bare_column(.width = BARE_GROW) ui_section(NULL, "Continue watching");
            if (n > cols && ui_button(PID("cont_all", 0), 0, *all ? "Show less" : "Show all", true, false).clicked) *all = !*all;
        }
        for (int r = 0; r * cols < shown; r++)
            bare_row(.id = PID("cont_row", r), .gap = GAP)
                for (int c = 0; c < cols && r * cols + c < shown; c++) card(it[r * cols + c], f[r * cols + c], r * cols + c, cw);
    }
}
