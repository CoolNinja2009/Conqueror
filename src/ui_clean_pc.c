/* ui_clean_pc.c: the pages Windows, Apps and Startup of the Clean screen (docs/plans/m16-clean-screen.md, "The other pages"). Windows only.
 *
 * Windows: the large items of Windows (winclean.h) with one prompt of Windows for each session, a sheet before each delete, and the disk files
 * of WSL and Docker, which this page only shows. Apps: the installed apps, the start of the own uninstaller, then a scan for what it left. Startup:
 * the switch of Task Manager for the apps of this user.
 *
 * One worker reads all lists. The frame draws with the lock held. In a hidden test and with CONQUEROR_PC_SAMPLE (developer tools) the lists
 * are made up, and no button changes the PC. */
#include "app.h"
#include "pcapps.h"
#include "plat/plat_file.h"
#include "plat/plat_launch.h"
#include "plat/plat_pcapps.h"
#include "plat/plat_ui.h"
#include "clean.h"
#include "ui_clean_pc.h"
#include "ui_commands.h"
#include "util.h"
#include "winclean.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IC_SHIELD 0xEA18u
#define DOT "  \xC2\xB7  "

typedef enum PcSheet { PS_NONE, PS_DELETE, PS_UNINSTALL, PS_LEFT } PcSheet;

static struct {
    PlatLock lock;                         /* the lists and the figures of the worker */
    PlatThread *th;
    PlatAtomic stop, done;
    bool again;                            /* read again when the worker ends */
    bool loaded;
    PcApp *apps;
    PcStart *starts;
    PcDisk *disks;
    int n_apps, n_starts, n_disks;
    uint64_t updates;                      /* the bytes of the downloads of Windows Update */
    bool updates_known, sizes_new;
    /* the window */
    PcSheet sheet;
    WcRun *wc;
    WcItem item;                           /* DELETE */
    PcSort sort;
    char find[128];
    PcApp pick;                            /* UNINSTALL, LEFT: a copy of id and name */
    char *gone_id, *gone_name;             /* the app whose uninstaller runs */
    PlatProc *proc;
    uint64_t asked, until, ended;          /* the last look at its entry, the end of the looks, and the end of its process (ms) */
    int gone;                              /* the looks one after the other that did not find the entry */
    bool closed;                           /* the screen is closed */
} P;

const char *clean_page_text(CleanPage p) {
    static const char *const t[CP_PAGES] = { "Files", "Windows", "Apps", "Startup" };
    return t[p];
}

/* ---- made-up data ---- */

#ifdef CONQUEROR_DEV_TOOLS
static bool sample(void) {
    PlatChar b[8];
    return plat_test_run() || plat_env_get(PL("CONQUEROR_PC_SAMPLE"), b, 8) > 0;
}

static void sample_read(PcApp **a, int *na, PcStart **s, int *ns, PcDisk **d, int *nd, uint64_t *updates) {
    static const struct { const char *name, *by; double gb; int days; } apps[] = {
        { "Blender 5.0", "Blender Foundation", 1.4, 210 }, { "Mail Assistant", "Contoso", 0.31, 0 }, { "Photo Studio", "Fabrikam", 6.2, 3 },
        { "Racing Game", "Northwind Games", 48.9, 95 }, { "Text Tools", "Contoso", 0.02, 1 }, { "Video Cutter", "Fabrikam", 0.9, 400 } };
    static const struct { const char *name, *command; PcStartKind kind; bool on; } starts[] = {
        { "Audio driver", "C:\\Program Files\\Audio\\panel.exe -s", PC_START_PC, true }, { "Chat", "C:\\Users\\Alex\\AppData\\Local\\Chat\\chat.exe --hidden", PC_START_USER, true },
        { "Cloud storage", "C:\\Program Files\\Cloud\\cloud.exe /background", PC_START_USER, false }, { "Notes", "C:\\Users\\Alex\\AppData\\Roaming\\Notes.lnk", PC_START_FOLDER, true } };
    int64_t now = (int64_t)(plat_time_now() / 10000000ull) - 11644473600ll;
    *na = 6; *ns = 4; *nd = 2;
    *a = calloc(6, sizeof **a);
    *s = calloc(4, sizeof **s);
    *d = calloc(2, sizeof **d);
    for (int i = 0; *a && i < 6; i++)
        (*a)[i] = (PcApp){ .id = _strdup(apps[i].name), .name = _strdup(apps[i].name), .version = _strdup("1.2"), .publisher = _strdup(apps[i].by), .folder = _strdup(""),
                           .uninstall = _strdup(""), .program = _strdup(""), .size = (uint64_t)(apps[i].gb * 1e9), .last_used = apps[i].days ? now - apps[i].days * 86400ll : 0 };
    for (int i = 0; *s && i < 4; i++)
        (*s)[i] = (PcStart){ .kind = starts[i].kind, .key = _strdup(starts[i].name), .name = _strdup(starts[i].name), .command = _strdup(starts[i].command), .on = starts[i].on,
                             .mine = starts[i].kind == PC_START_USER || starts[i].kind == PC_START_FOLDER };
    if (*d) {
        (*d)[0] = (PcDisk){ .name = _strdup("Ubuntu"), .path = _strdup("C:\\Users\\Alex\\AppData\\Local\\wsl\\Ubuntu\\ext4.vhdx"), .bytes = 38400000000ull };
        (*d)[1] = (PcDisk){ .docker = true, .name = _strdup("Docker Desktop"), .path = _strdup("C:\\Users\\Alex\\AppData\\Local\\Docker\\wsl\\disk\\docker_data.vhdx"), .bytes = 61200000000ull };
    }
    *updates = 1830000000ull;
}
#else
static bool sample(void) { return plat_test_run(); }   /* no change of the PC from a hidden test */
static void sample_read(PcApp **a, int *na, PcStart **s, int *ns, PcDisk **d, int *nd, uint64_t *updates) {
    (void)a; (void)na; (void)s; (void)ns; (void)d; (void)nd; (void)updates;
}
#endif

/* ---- the worker ---- */

static unsigned reader(void *arg) {
    (void)arg;
    PcApp *a = NULL;
    PcStart *s = NULL;
    PcDisk *d = NULL;
    int na = 0, ns = 0, nd = 0;
    uint64_t updates = 0;
    bool made = sample();
    if (made) sample_read(&a, &na, &s, &ns, &d, &nd, &updates);
    else { a = plat_pc_apps(&na); s = plat_pc_starts(&ns); d = plat_pc_disks(&nd); }
    pc_starts_sort(s, ns);
    plat_lock(&P.lock);
    for (int i = 0; i < na; i++)           /* the measured sizes of the last read stay until the new ones come */
        for (int j = 0; !a[i].size && j < P.n_apps; j++) if (!strcmp(a[i].id, P.apps[j].id)) a[i].size = P.apps[j].size;
    pc_apps_free(P.apps, P.n_apps);
    pc_starts_free(P.starts, P.n_starts);
    pc_disks_free(P.disks, P.n_disks);
    P.apps = a; P.n_apps = na;
    P.starts = s; P.n_starts = ns;
    P.disks = d; P.n_disks = nd;
    if (made) { P.updates = updates; P.updates_known = true; }
    P.loaded = P.sizes_new = true;
    plat_unlock(&P.lock);
    app_wake();
    if (!made) {
        uint64_t u = plat_pc_update_bytes(&P.stop);
        plat_lock(&P.lock);
        P.updates = u;
        P.updates_known = !plat_atomic_get(&P.stop);
        plat_unlock(&P.lock);
        app_wake();
    }
    /* the apps that do not tell their size. The main thread sorts the list, so each app is found again by its id */
    int want = 0;
    char **id = NULL, **dir = NULL;
    plat_lock(&P.lock);
    if (na && (id = calloc((size_t)na, sizeof *id)) != NULL && (dir = calloc((size_t)na, sizeof *dir)) != NULL)
        for (int i = 0; i < na; i++)
            if (!P.apps[i].size && P.apps[i].folder[0]) { id[want] = _strdup(P.apps[i].id); dir[want++] = _strdup(P.apps[i].folder); }
    plat_unlock(&P.lock);
    for (int k = 0; k < want; k++) {
        uint64_t b = id[k] && dir[k] && !plat_atomic_get(&P.stop) ? plat_pc_folder_bytes(dir[k], &P.stop) : 0;
        plat_lock(&P.lock);
        for (int i = 0; b && i < P.n_apps; i++) if (!strcmp(P.apps[i].id, id[k])) { P.apps[i].size = b; P.sizes_new = true; }
        plat_unlock(&P.lock);
        free(id[k]);
        free(dir[k]);
    }
    free(id);
    free(dir);
    plat_atomic_set(&P.done, 1);
    app_wake();
    return 0;
}

static void read_lists(void) {
    if (P.th) { P.again = true; return; }
    plat_atomic_set(&P.done, 0);
    P.th = plat_thread_start(reader, NULL);
}

/* ---- the end of an uninstall ---- */

static void watch_end(void) {
    free(P.gone_id);
    free(P.gone_name);
    P.gone_id = P.gone_name = NULL;
    if (P.proc) plat_proc_free(P.proc);
    P.proc = NULL;
    P.ended = 0;
    P.gone = 0;
}

/* The uninstaller is open, as far as Conqueror can tell. Many uninstallers start a copy of themselves and end, so the end of the process says
 * little. But one minute after it, the user can have canceled: then the buttons work again, and the looks go on. */
static bool watch_busy(void) { return P.gone_id && (!P.ended || plat_ticks_ms() - P.ended < 60000); }

static void pick_set(const char *id, const char *name) {
    free(P.pick.id);
    free(P.pick.name);
    P.pick.id = _strdup(id);
    P.pick.name = _strdup(name);
}

static void watch_frame(void) {
    if (!P.gone_id || P.sheet != PS_NONE) return;   /* an open sheet can show P.pick, which the end changes */
    uint64_t now = plat_ticks_ms();
    if (now - P.asked < 1000) { bare_wake_in(1.1f); return; }
    P.asked = now;
    if (!P.ended && P.proc && plat_proc_exit_code(P.proc, NULL)) P.ended = now;
    P.gone = plat_pc_app_there(P.gone_id) ? 0 : P.gone + 1;
    if (P.gone >= 3 && P.ended) {          /* an uninstaller can remove its entry first and work on, and an update writes a new entry */
        bool new_entry = plat_pc_name_there(P.gone_name);
        pick_set(P.gone_id, P.gone_name);
        watch_end();
        read_lists();
        if (new_entry || !P.pick.name || !ui_clean_shown()) return;
        if (clean_removed_ok(P.pick.name)) P.sheet = PS_LEFT;
        else app_toast("%s is uninstalled.", P.pick.name);
        return;
    }
    if (now > P.until) watch_end();
    else bare_wake_in(1.1f);
}

/* No idle program with administrator rights stays behind a closed screen. */
static void idle_end(void) {
    WcPoll w = { .state = WC_OFF };
    if (P.wc) wc_run_poll(P.wc, &w);
    if (w.state != WC_READY) return;
    wc_run_free(P.wc);
    P.wc = NULL;
}

void clean_pc_frame(void) {
    if (P.th && plat_atomic_get(&P.done)) {
        plat_thread_join(P.th, PLAT_FOREVER);
        plat_thread_free(P.th);
        P.th = NULL;
        if (P.again && !plat_atomic_get(&P.stop)) { P.again = false; read_lists(); }
    }
    watch_frame();
    if (P.closed && P.wc) idle_end();      /* a check or a delete ended after the screen closed */
}

void clean_pc_show(CleanPage p) {
    P.sheet = PS_NONE;
    P.closed = false;
    if (p != CP_FILES) read_lists();
}
void clean_pc_close(void) {
    P.sheet = PS_NONE;
    P.closed = true;
    idle_end();
}

void clean_pc_quit(void) {
    plat_atomic_set(&P.stop, 1);
    if (P.th) { plat_thread_join(P.th, PLAT_FOREVER); plat_thread_free(P.th); }
    watch_end();
    wc_run_free(P.wc);
    pc_apps_free(P.apps, P.n_apps);
    pc_starts_free(P.starts, P.n_starts);
    pc_disks_free(P.disks, P.n_disks);
    free(P.pick.id);
    free(P.pick.name);
    memset(&P, 0, sizeof P);
}

/* ---- drawing helpers (static copies, as ui_clean.c has) ---- */

static void line(const char *s, BareColor c, float size, bool strong) {
    bare_text(s, .font = app.font, .size = size, .weight = strong ? BARE_SEMIBOLD : BARE_REGULAR, .color = c, .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
}
static void para(const char *s, BareColor c, float size) {
    bare_text(s, .font = app.font, .size = size, .color = c, .shadow = L.text_shadow);
}
static void head(const char *s) {
    bare_row(.pad = { 12, 14, 2, 14 }, .a11y = { .role = BARE_ROLE_TEXT, .label = s }) { line(s, L.text, 14, true); }
}
static void sheet_title(uint32_t glyph, const char *s, BareColor c) {
    bare_row(.gap = 10, .align = BARE_CENTER) { ui_icon(glyph, 18, c); line(s, L.text, 17, true); }
}
#define SHEET(idv, lbl, w)                                                                                          \
    bare_stack(.id = BARE_ID(idv "_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,       \
               .a11y = { .role = BARE_ROLE_DIALOG, .label = (lbl) }, .align = BARE_CENTER,                          \
               .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110))                                                     \
        bare_column(.id = BARE_ID(idv), .width = (w), .padding = 22, .gap = 10, .radius = L.liquid ? 26.0f : 8.0f,   \
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },                                            \
                    .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar, .border = 1, .border_color = L.edge,      \
                    .shadow = L.float_shadow, .animate = L.ui)

static void open_url(const char *url) {
    if (sample()) { app_toast("%s", url); return; }
    wchar_t *w = w_dup_u8(url);
    if (!w || !plat_launch_open(w, NULL)) app_toast("Couldn't open the page.");
    free(w);
}

/* The folder of a file in a new tab, with the file selected. */
static void show_file(const char *path) {
    wchar_t *w = w_dup_u8(path), parent[ADDR_MAX];
    if (w && path_parent(w, parent, ADDR_MAX)) {
        char name[NAME_MAX_U8];
        u8_from_w(name, sizeof name, path_leaf(w), -1);
        app_new_tab(LOC_DIR, parent, true);
        Tab *t = active_tab();
        if (t) tab_select_soon(t, name);
    }
    free(w);
}

/* ---- the page Windows ---- */

static void windows_page(void) {
    WcPoll w = { .percent = -1 };
    if (P.wc) wc_run_poll(P.wc, &w);
#ifdef CONQUEROR_DEV_TOOLS
    static bool made_checked;
    if (sample() && made_checked) {
        w.state = WC_READY;
        w.info[WC_PREVIOUS] = (WcInfo){ .checked = true, .present = true, .bytes_known = true, .bytes = 24600000000ull };
        w.info[WC_DELIVERY] = (WcInfo){ .checked = true };
        w.info[WC_COMPONENTS] = (WcInfo){ .checked = true, .present = true, .bytes_known = true, .bytes = 2900000000ull, .recommended = true };
    }
#endif
    bool busy = w.state == WC_STARTING || w.state == WC_CHECKING || w.state == WC_CLEANING;
    bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_CENTER, .pad = { 6, 14, 4, 14 }) {
        ui_icon(IC_SHIELD, 16, L.accent);
        bare_column(.width = BARE_GROW, .gap = 2) {
            para("Only the tools of Windows delete these items, with administrator rights. They don't go to the " W_BIN ", so this can't be undone.", L.text, L.font);
            if (w.error[0]) para(w.error, L.warn, 12);
        }
        const char *b = w.state == WC_CHECKING || w.state == WC_STARTING ? "Checking" : w.info[0].checked ? "Check again" : "Check";
        if (ui_button(BARE_ID("cw_check"), IC_SHIELD, b, !busy, !w.info[0].checked).clicked) {
#ifdef CONQUEROR_DEV_TOOLS
            made_checked = sample();
#endif
            if (!sample()) {
                if (!P.wc) P.wc = wc_run_new(app_wake);
                if (P.wc) wc_run_check(P.wc, plat_ui_owner());
            }
        }
    }
    for (int i = 0; i < WC_ITEMS; i++) {
        const WcInfo *f = &w.info[i];
        char st[260], sz[32];
        BareColor c = L.muted;
        fmt_size(sz, sizeof sz, f->bytes);
        if (w.state == WC_CLEANING && w.item == (WcItem)i) {
            if (w.percent >= 0) snprintf(st, sizeof st, "Windows is deleting it: %.0f%%", w.percent);
            else snprintf(st, sizeof st, "Windows is deleting it");
            c = L.accent;
        } else if (f->error[0]) { snprintf(st, sizeof st, "%s", f->error); c = L.warn; }
        else if (f->cleaned) {
            fmt_size(sz, sizeof sz, f->freed);
            snprintf(st, sizeof st, "Deleted. Free space grew by %s.%s", sz, f->restart ? " Restart the PC to finish." : "");
        } else if (!f->checked) snprintf(st, sizeof st, "Not checked");
        else if (!f->present) snprintf(st, sizeof st, "Nothing to delete");
        else if (f->bytes_known && f->bytes) snprintf(st, sizeof st, i == WC_COMPONENTS ? "Up to %s" : "%s", sz);
        else snprintf(st, sizeof st, "Windows can clean this");
        bare_row(.id = BARE_IDI("cw_item", (uint32_t)i), .width = BARE_GROW, .gap = 12, .align = BARE_CENTER, .pad = { 8, 14, 8, 14 },
                 .a11y = { .role = BARE_ROLE_GROUP, .label = wc_title((WcItem)i), .help = st }) {
            bare_column(.width = BARE_GROW, .gap = 2) {
                line(wc_title((WcItem)i), L.text, L.font, true);
                para(wc_help((WcItem)i), L.muted, 12);
            }
            bare_row(.width = 230, .justify = BARE_END) { para(st, c, L.font); }
            if (ui_button_named(BARE_IDI("cw_delete", (uint32_t)i), IC_DELETE, "Delete\xE2\x80\xA6", wc_title((WcItem)i), w.state == WC_READY && f->present, false).clicked) {
                P.item = (WcItem)i;
                P.sheet = PS_DELETE;
            }
        }
    }
    plat_lock(&P.lock);
    bare_row(.id = BARE_ID("cw_updates"), .width = BARE_GROW, .gap = 12, .align = BARE_CENTER, .pad = { 8, 14, 8, 14 }) {
        char sz[32] = "";
        if (P.updates_known) fmt_size(sz, sizeof sz, P.updates);
        bare_column(.width = BARE_GROW, .gap = 2) {
            line("Windows Update downloads", L.text, L.font, true);
            para("Windows has no tool that deletes only these. The storage settings of Windows can clean old updates and temporary files.", L.muted, 12);
        }
        line(sz, L.muted, L.font, false);
        if (ui_button(BARE_ID("cw_sense"), IC_SETTINGS, "Open Storage Sense", true, false).clicked) open_url("ms-settings:storagesense");
    }
    char *show = NULL;
    const char *url = NULL;
    if (P.n_disks) head("Virtual disks of WSL and Docker");
    for (int i = 0; i < P.n_disks; i++) {
        const PcDisk *d = &P.disks[i];
        char sz[32];
        fmt_size(sz, sizeof sz, d->bytes);
        bare_row(.id = BARE_IDI("cw_disk", (uint32_t)i), .width = BARE_GROW, .gap = 12, .align = BARE_CENTER, .pad = { 8, 14, 8, 14 },
                 .a11y = { .role = BARE_ROLE_GROUP, .label = d->name, .help = sz }) {
            bare_column(.width = BARE_GROW, .gap = 2, .clip = true) {
                line(d->name, L.text, L.font, true);
                line(d->path, L.faint, 12, false);
                para(pc_disk_help(d->docker), L.muted, 12);
            }
            line(sz, L.text, L.font, false);
            if (ui_button_named(BARE_IDI("cw_show", (uint32_t)i), IC_FOLDER, "Show in folder", d->name, true, false).clicked) show = _strdup(d->path);
            if (ui_button_named(BARE_IDI("cw_help", (uint32_t)i), IC_LINK, "Instructions", d->name, true, false).clicked) url = pc_disk_url(d->docker);
        }
    }
    plat_unlock(&P.lock);
    if (show) show_file(show);
    if (url) open_url(url);
    free(show);
}

/* ---- the page Apps ---- */

static const char *const sort_text[PC_SORTS] = { "Size", "Name", "Longest unused" };

static void day_text(int64_t when, char *out, size_t cap) {
    int64_t now = (int64_t)(plat_time_now() / 10000000ull) - 11644473600ll, d = when ? (now - when) / 86400 : -1;
    if (!when) snprintf(out, cap, "Last use not known");
    else if (d < 1) snprintf(out, cap, "Used today");
    else if (d < 60) snprintf(out, cap, d == 1 ? "Used %d day ago" : "Used %d days ago", (int)d);
    else if (d < 730) snprintf(out, cap, "Used %d months ago", (int)(d / 30));
    else snprintf(out, cap, "Used %d years ago", (int)(d / 365));
}

static void apps_page(void) {
    plat_lock(&P.lock);
    if (P.sizes_new) { pc_apps_sort(P.apps, P.n_apps, P.sort); P.sizes_new = false; }
    int *at = malloc((size_t)(P.n_apps + 1) * sizeof *at), n = 0;
    uint64_t sum = 0;
    for (int i = 0; at && i < P.n_apps; i++) if (pc_app_matches(&P.apps[i], P.find)) { at[n++] = i; sum += P.apps[i].size; }
    char txt[200], sz[32];
    fmt_size(sz, sizeof sz, sum);
    if (watch_busy()) snprintf(txt, sizeof txt, "The uninstaller of %s is open.", P.gone_name);
    else if (!P.loaded) snprintf(txt, sizeof txt, "Reading the list");
    else snprintf(txt, sizeof txt, n == 1 ? "%d app, %s" : "%d apps, %s", n, sz);
    bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER, .pad = { 6, 14, 6, 14 }) {
        BareBox fb = { .padding = 8, .radius = L.liquid ? 12.0f : 4.0f, .color = L.field, .border = 1, .border_color = L.hairline };
        bare_row(.width = BARE_GROW, .align = BARE_CENTER) {
            bare_input(P.find, sizeof P.find, .id = BARE_ID("ca_find"), .style = &fb, .width = BARE_GROW, .caret = L.accent,
                       .placeholder = "Search the apps (Ctrl+F)", .label = "Search the apps");
        }
        line(txt, L.muted, 12, false);
        char b[64];
        snprintf(b, sizeof b, "Sort: %s", sort_text[P.sort]);
        if (ui_button(BARE_ID("ca_sort"), IC_SORT, b, true, false).clicked) { P.sort = (PcSort)((P.sort + 1) % PC_SORTS); P.sizes_new = true; }
    }
    bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
    int pick = -1;
    bare_column(.id = BARE_ID("ca_list"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .a11y = { .role = BARE_ROLE_LIST, .label = "Installed apps" }) {
        if (P.loaded && !n) bare_row(.padding = 24) { para(P.find[0] ? "No app has that name." : "No installed apps found.", L.muted, L.font); }
        bare_visible(k, n, 52) {
            const PcApp *a = &P.apps[at[k]];
            char sub[400], used[48], s2[32] = "";
            if (a->size) fmt_size(s2, sizeof s2, a->size);
            snprintf(sub, sizeof sub, "%s%s%s", a->publisher, a->publisher[0] && a->version[0] ? DOT : "", a->version);
            day_text(a->last_used, used, sizeof used);
            bare_row(.id = BARE_IDI("ca_row", (uint32_t)k), .width = BARE_GROW, .height = 52, .gap = 12, .align = BARE_CENTER, .pad = { 0, 14, 0, 14 }, .hover = { .color = L.hover },
                     .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = a->name, .help = used }) {
                bare_column(.width = BARE_GROW, .gap = 1, .clip = true) {
                    line(a->name, L.text, L.font, false);
                    line(sub, L.faint, 12, false);
                }
                bare_row(.width = 150) { line(used, L.muted, 12, false); }
                bare_row(.width = 80, .justify = BARE_END) { line(s2, L.text, L.font, false); }
                if (ui_button_named(BARE_IDI("ca_un", (uint32_t)k), IC_DELETE, "Uninstall\xE2\x80\xA6", a->name, !watch_busy(), false).clicked) pick = at[k];
            }
        }
    }
    if (pick >= 0) { pick_set(P.apps[pick].id, P.apps[pick].name); P.sheet = PS_UNINSTALL; }
    free(at);
    plat_unlock(&P.lock);
}

static void uninstall(void) {
    PcApp a = { 0 };
    uint32_t err = PLAT_ERR_FILE_NOT_FOUND;
    bool started = false;
    if (sample()) { app_toast("A test starts no uninstaller."); return; }
    plat_lock(&P.lock);
    for (int i = 0; P.pick.id && i < P.n_apps; i++)
        if (!strcmp(P.apps[i].id, P.pick.id)) { a = P.apps[i]; a.id = _strdup(a.id); a.name = _strdup(a.name); a.uninstall = _strdup(a.uninstall); }
    plat_unlock(&P.lock);
    if (a.id && a.name && a.uninstall) {   /* plat_pc_uninstall uses only these texts and msi */
        watch_end();                       /* an earlier uninstaller that the user canceled */
        P.proc = plat_pc_uninstall(&a, plat_ui_owner(), &err);
        if (P.proc) {
            P.gone_id = _strdup(a.id);
            P.gone_name = _strdup(a.name);
            P.asked = plat_ticks_ms();
            P.until = P.asked + 30ull * 60 * 1000;
            if (!P.gone_id || !P.gone_name) watch_end();
            started = true;
        }
    }
    if (!started && err == PLAT_ERR_CANCELLED) app_toast("The uninstall was canceled.");
    else if (!started && err == PLAT_ERR_FILE_NOT_FOUND) app_toast("Couldn't find the uninstaller of this app. Try Settings > Apps.");
    else if (!started) app_toast("The uninstaller didn't start (error %u).", err);
    free(a.id); free(a.name); free(a.uninstall);
}

/* ---- the page Startup ---- */

static void startup_page(void) {
    bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_CENTER, .pad = { 6, 14, 6, 14 }) {
        bare_column(.width = BARE_GROW) {
            para("These apps start when you sign in. A switch changes the same setting as Task Manager, and you can turn it on again at any time. "
                 "Windows Settings changes the apps that start for all users.", L.muted, 12);
        }
        if (ui_button(BARE_ID("cs_settings"), IC_SETTINGS, "Open Startup settings", true, false).clicked) open_url("ms-settings:startupapps");
    }
    bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
    plat_lock(&P.lock);
    int flip = -1;
    bare_column(.id = BARE_ID("cs_list"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .a11y = { .role = BARE_ROLE_LIST, .label = "Startup apps" }) {
        if (P.loaded && !P.n_starts) bare_row(.padding = 24) { para("No apps start when you sign in.", L.muted, L.font); }
        bare_visible(k, P.n_starts, 56) {
            const PcStart *s = &P.starts[k];
            bare_row(.id = BARE_IDI("cs_row", (uint32_t)k), .width = BARE_GROW, .height = 56, .gap = 12, .align = BARE_CENTER, .pad = { 0, 14, 0, 14 },
                     .hover = { .color = s->mine ? L.hover : BARE_CLEAR }, .focusable = s->mine,
                     .a11y = { .role = BARE_ROLE_CHECKBOX, .label = s->name, .help = pc_start_place(s->kind), .checked = s->on, .disabled = !s->mine }) {
                BareState st = bare_this();
                if (s->mine && (st.clicked || (st.focused && (bare_key_pressed(BARE_KEY_SPACE) || bare_key_pressed(BARE_KEY_ENTER))))) flip = k;
                bare_column(.width = BARE_GROW, .gap = 1, .clip = true, .passthrough = true) {
                    line(s->name, L.text, L.font, false);
                    line(s->command, L.faint, 12, false);
                }
                bare_row(.width = 190, .passthrough = true) { line(pc_start_place(s->kind), L.muted, 12, false); }
                bare_row(.width = 26, .passthrough = true) { line(s->on ? "On" : "Off", L.muted, 12, false); }
                bare_stack(.width = 40, .height = 22, .radius = 11, .color = s->on ? L.accent : L.track, .border = s->on ? 0.0f : 1.0f, .border_color = L.field_border,
                           .passthrough = true, .animate = L.fast, .opacity = s->mine ? 1.0f : 0.4f) {
                    bare_box(.position = BARE_ABSOLUTE, .x = s->on ? 21.0f : 3.0f, .y = 3, .width = 16, .height = 16, .radius = 8,
                             .color = s->on ? L.on_accent : L.muted, .passthrough = true, .animate = L.fast);
                }
            }
        }
    }
    if (flip >= 0) {
        PcStart *s = &P.starts[flip];
        uint32_t e = sample() ? 0 : plat_pc_start_set(s, !s->on);
        if (!e) s->on = !s->on;
        else if (e == PLAT_ERR_FILE_NOT_FOUND) { app_toast("%s isn't a startup app any more.", s->name); read_lists(); }
        else app_toast("Couldn't change %s (error %u).", s->name, e);
    }
    plat_unlock(&P.lock);
}

/* ---- the sheets ---- */

bool clean_pc_sheet_open(void) { return P.sheet != PS_NONE; }

void clean_pc_sheet(bool esc) {
    bool close = esc, go = false;
    char t[300];
    if (P.sheet == PS_DELETE) {
        snprintf(t, sizeof t, "Delete \"%s\"?", wc_title(P.item));
        SHEET("cw_sheet", "Delete a Windows item", 540) {
            sheet_title(IC_WARN, t, L.warn);
            para(wc_warning(P.item), L.text, L.font);
            char tool[200];
            snprintf(tool, sizeof tool, "Windows runs: %s", wc_tool_text(P.item));
            para(tool, L.faint, 12);
            bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
                if (ui_button(BARE_ID("cw_no"), 0, "Cancel", true, true).clicked) close = true;
                if (ui_button(BARE_ID("cw_yes"), IC_DELETE, "Delete permanently", true, false).clicked) go = close = true;
            }
        }
        if (go && sample()) app_toast("A test deletes nothing.");
        else if (go && (!P.wc || !wc_run_clean(P.wc, P.item))) app_toast("Check again first.");
    } else if (P.sheet == PS_UNINSTALL) {
        snprintf(t, sizeof t, "Uninstall %s?", P.pick.name);
        SHEET("ca_sheet", "Uninstall an app", 520) {
            sheet_title(IC_DELETE, t, L.accent);
            para("This opens the uninstaller of the app, and it decides what it removes. This can't be undone here. "
                 "When the app is gone, Clean can look for the files that it left.", L.text, L.font);
            bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
                if (ui_button(BARE_ID("ca_no"), 0, "Cancel", true, false).clicked) close = true;
                if (ui_button(BARE_ID("ca_yes"), IC_OPEN, "Open the uninstaller", true, true).clicked) go = close = true;
            }
        }
        if (go) uninstall();
    } else if (P.sheet == PS_LEFT) {
        snprintf(t, sizeof t, "%s is uninstalled", P.pick.name);
        SHEET("cl_left_sheet", "What the app left", 520) {
            sheet_title(IC_CHECK, t, L.accent);
            para("Clean can look for folders that it left. You see the list first, and nothing moves before you confirm it.", L.text, L.font);
            bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
                if (ui_button(BARE_ID("cl_left_no"), 0, "Not now", true, false).clicked) close = true;
                if (ui_button(BARE_ID("cl_left_yes"), IC_SEARCH, "Find what it left", true, true).clicked) go = close = true;
            }
        }
        if (go && !ui_clean_left(P.pick.name)) app_toast("A scan or a cleanup is running. Try again when it ends.");
    }
    if (close) P.sheet = PS_NONE;
}

bool clean_pc_keys(CleanPage p) {
    if (bare_key_pressed(BARE_KEY_F5)) { read_lists(); return true; }
    if (p == CP_APPS && bare_key_down(BARE_KEY_CTRL) && bare_key_pressed(BARE_KEY_F)) { bare_focus(BARE_ID("ca_find")); return true; }
    return false;
}

void clean_pc_body(CleanPage p) {
    bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
    if (p == CP_WINDOWS)
        bare_column(.id = BARE_ID("cw_page"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y) { windows_page(); }
    else if (p == CP_APPS) apps_page();
    else startup_page();
}
