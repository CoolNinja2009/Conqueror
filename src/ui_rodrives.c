/* ui_rodrives.c: the drives that Conqueror only reads, in the app (ui_rodrives.h). */
#include "ui_rodrives.h"

#include <stdio.h>
#include <string.h>

#include "clip.h"
#include "disks.h"
#include "icons.h"
#include "plat/plat_ui.h"
#include "remoteview.h"
#include "rpath.h"
#include "ui_disks_sample.h"
#include "util.h"

#define DOT "  \xC2\xB7  "
enum { HOLD_MS = 60000, HOLD_COPIED_MS = 600000 };

static RoDrive drives[RODRIVES_MAX];
static int count;
static uint32_t copied_seq;              /* the clipboard while it has files of such a drive */
static uint64_t copied_at;

/* ---- the state --------------------------------------------------------------------------------------------------- */

#ifdef CONQUEROR_DEV_TOOLS
static DiskRead *sample_reader(const char *op, const DiskInfo *d, const DiskPartInfo *p, const char *args, void *owner) {
    (void)owner;
    return disks_sample_read(op, d, p, args, NULL);
}
static bool sample_rights(void) { return !disks_sample_has("ask"); }
static void sample_start(void) {
    static bool did;
    if (did) return;
    did = true;
    uint32_t err;
    rodrives_reader(sample_reader, sample_rights);
    DiskList *l = disks_sample_list(&err);
    if (!l) return;
    ui_rodrives_list(l);
    disks_sample_free(l);
}
#endif

static bool shows(const Tab *t) { return t && t->kind == LOC_DIR && rpath_is_drive(t->path); }

void ui_rodrives_list(const DiskList *l) {
    if (!rodrives_set(l)) return;
    for (int i = 0; i < app.tab_count; i++) if (shows(app.tabs[i])) remoteview_refresh(app.tabs[i]->path);   /* the drive went or came back */
    if (shows(app.pane2)) remoteview_refresh(app.pane2->path);
}

void ui_rodrives_frame(void) {
#ifdef CONQUEROR_DEV_TOOLS
    if (disks_sample_on()) sample_start();
#endif
    count = rodrives_get(drives, RODRIVES_MAX);
    /* The rights stay while a tab shows such a drive, so the system asks one time. They end one minute after the last tab, or ten minutes
     * after the user copied files, so that a paste still works. */
    static uint64_t last;
    static bool held;
    bool now = shows(app.pane2);
    for (int i = 0; i < app.tab_count && !now; i++) now = shows(app.tabs[i]);
    bool copied = held && copied_at && clip_seq() == copied_seq && now_ms() - copied_at < HOLD_COPIED_MS;
    if (now || copied || (held && ui_xfer_busy())) last = now_ms();
    bool hold = now || (held && now_ms() - last < HOLD_MS);
    if (hold && !now) bare_wake_in(5);
    if (hold != held) disks_session_hold(held = hold);
}

int ui_rodrives(const RoDrive **out) { *out = drives; return count; }

void ui_rodrive_copied(const wchar_t *path) {
    copied_at = rpath_is_drive(path) ? now_ms() : 0;
    copied_seq = clip_seq();
}

static const RoDrive *drive_of(const wchar_t *path) {
    char url[1024], inner[ADDR_MAX * 3];
    if (!rpath_is_drive(path) || !rpath_split(path, url, sizeof url, inner, sizeof inner)) return NULL;
    for (int i = 0; i < count; i++) if (!strcmp(drives[i].url, url)) return &drives[i];
    return NULL;
}

void ui_rodrive_path(const RoDrive *d, wchar_t *out, int cap) {
    if (!rpath_join(d->url, "/", out, cap)) out[0] = 0;
}
BareImage ui_rodrive_icon(const RoDrive *d, float px) { return icons_object(d->removable ? "drive-usb" : "drive", px); }
void ui_rodrive_line(const RoDrive *d, char *out, size_t cap) {
    char size[32];
    fmt_size(size, sizeof size, d->size);
    snprintf(out, cap, "%s%s%s" DOT "Read-only", d->fs, d->fs[0] ? DOT : "", size);
}
bool ui_rodrive_name(const wchar_t *path, char *out, size_t cap) {
    const RoDrive *d = drive_of(path);
    if (!d) return false;
    snprintf(out, cap, "%s", d->name);
    return true;
}

void ui_rodrive_allow(const wchar_t *path) {
    if (!rpath_is_drive(path)) return;
#ifdef CONQUEROR_DEV_TOOLS
    if (disks_sample_on()) rodrives_allow(NULL); else
#endif
    if (!disks_have_rights()) rodrives_allow(plat_ui_owner());
    RemoteView *v = remoteview_of(path, false);
    if (v && (v->state == RV_FAILED || v->err.code == REMOTE_E_NEEDS_RIGHTS)) { v->err.code = 0; remoteview_retry(v); }
}

bool ui_rodrive_refuse(const wchar_t *path) {
    if (!rpath_is_drive(path)) return false;
    app_toast("This drive is read-only. Copy the files to another drive to change them.");
    return true;
}

bool ui_rodrive_closed(const wchar_t *path) {
    uint32_t loc, caps;
    char inner[ADDR_MAX * 3];
#ifdef CONQUEROR_DEV_TOOLS
    if (disks_sample_on()) return false;
#endif
    if (!rpath_is_drive(path) || (disks_have_rights() && remoteview_target(path, &loc, &caps, inner, sizeof inner))) return false;
    app_toast("Open the drive again, then copy its files.");
    return true;
}

bool ui_rodrive_failed(const wchar_t *path, const char **title, char *detail, size_t cap, bool *ask) {
    if (!rpath_is_drive(path)) return false;
    RemoteView *v = remoteview_of(path, false);
    int code = v ? v->err.code : 0;
    *ask = code == REMOTE_E_NEEDS_RIGHTS;
    if (*ask) {
        *title = "Open this drive?";
        snprintf(detail, cap, W_OS " can't open this drive, but Conqueror can read it. " W_OS " asks for administrator rights first.");
        return true;
    }
    if (code == REMOTE_E_OFFLINE || code == REMOTE_E_NO_LOCATION) {
        *title = "This drive isn't connected";
        snprintf(detail, cap, "Connect the drive, then try again.");
        return true;
    }
    if (code == REMOTE_E_NOT_FOUND) return false;            /* the usual card tells that a folder is gone */
    *title = "Couldn't open this drive";
    snprintf(detail, cap, "%s", v && v->err.message[0] ? v->err.message : "Conqueror couldn't read the drive.");
    return true;
}

/* ---- what the user sees ------------------------------------------------------------------------------------------ */

static void tag(void) {
    bare_row(.pad = { 2, 8, 2, 8 }, .radius = 8, .color = L.accent_soft) {
        bare_text("Read-only", .font = app.font, .size = 11, .color = L.text, .nowrap = true);
    }
}

void ui_rodrive_card(Tab *t, int i, float w, bool meter) {
    if (i < 0 || i >= count) return;
    const RoDrive *d = &drives[i];
    BareId id = BARE_IDI(meter ? "ro_meter" : "ro_card", (uint32_t)i + 100u * (uint32_t)ui_pane);
    bool ring = ui_nav_page_ring(id);
    char line[96], size[32];
    wchar_t path[128];
    ui_rodrive_line(d, line, sizeof line);
    fmt_size(size, sizeof size, d->size);
    ui_rodrive_path(d, path, countof(path));
    BareColor plain = meter ? BARE_CLEAR : L.glassy ? L.card : L.liquid ? BARE_RGBA(255, 255, 255, L.dark ? 8 : 50) : BARE_CLEAR;
    bare_row(.id = id, .width = meter ? BARE_GROW : w, .height = meter ? 60.0f : 84.0f, .pad = { 0, 14, 0, meter ? 12.0f : 14.0f }, .gap = meter ? 12.0f : 14.0f,
             .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = d->name, .value = line, .focused = ring }, .align = BARE_CENTER,
             .radius = meter ? L.r_control : L.liquid ? 20.0f : 6.0f, .glass = !meter && L.liquid && !L.glassy ? L.glass_knob : (BareGlass){ 0 },
             .color = plain, .border = ring ? 2.0f : meter ? 0.0f : 1.0f, .border_color = ring ? L.accent : L.liquid ? L.hairline : BARE_CLEAR,
             .hover = { .color = L.hover, .offset = { 0, !meter && L.liquid ? -2.0f : 0 } }, .press = { .scale = L.liquid ? 0.98f : 0 }, .animate = L.ui) {
        BareState s = bare_this();
        NavState ns = ui_nav_page(id, s.rect);
        bool one = meter || L.liquid, open = (one && s.clicked) || s.double_clicked || ns.activate;
        if (s.right_clicked || ns.menu) ui_ctx_path(path, true);
        if (s.middle_clicked || (open && bare_key_down(BARE_KEY_CTRL))) { ui_rodrive_allow(path); app_new_tab(LOC_DIR, path, false); }
        else if (open) { ui_rodrive_allow(path); tab_go(t, LOC_DIR, path, NULL); }
        float px = meter ? 34.0f : 48.0f;
        BareImage img = ui_rodrive_icon(d, px);
        if (img) bare_box(.width = px, .height = px, .image = img);
        else ui_icon(IC_DRIVE, meter ? 20.0f : 30.0f, L.muted);
        bare_column(.width = BARE_GROW, .gap = meter ? 1.0f : 6.0f) {
            bare_text(d->name, .font = app.font, .size = meter ? 13.5f : L.font + 0.5f, .weight = BARE_SEMIBOLD, .color = L.text, .nowrap = true, .ellipsis = true,
                      .shadow = L.text_shadow);
            snprintf(line, sizeof line, "%s%s%s", d->fs, d->fs[0] ? DOT : "", size);
            bare_text(line, .font = app.font, .size = 11.5f, .color = L.muted, .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
        }
        tag();
    }
}

void ui_rodrive_bar(Tab *t) {
    if (!shows(t)) return;
    const RoDrive *d = drive_of(t->path);
    RemoteView *v = remoteview_of(t->path, false);
    char text[480];
    if (!v || v->state != RV_READY || v->err.code == REMOTE_E_NEEDS_RIGHTS) return;       /* the card in the folder tells it */
    if (!d) snprintf(text, sizeof text, "This drive isn't connected.");
    else snprintf(text, sizeof text, "%s%sYou can open and copy files, but not change them.%s%s", d->fs, d->fs[0] ? DOT : "", d->note[0] ? " " : "", d->note);
    bare_row(.id = BARE_IDI("ro_bar", ui_pane), .width = BARE_GROW, .pad = { 6, 14, 4, 14 }, .gap = 10, .align = BARE_CENTER,
             .a11y = { .role = BARE_ROLE_GROUP, .label = "Read-only drive" }) {
        ui_icon(IC_LOCK, 12, L.accent);
        tag();
        bare_text(text, .font = app.font, .size = 12, .color = L.muted, .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
    }
}
