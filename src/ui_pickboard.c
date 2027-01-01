/* ui_pickboard.c: the board of the Open dialog. Ctrl+V, a click or a drop puts copied files on it, and Open gives them to the app.
 *
 * It takes files, their paths as text ("Copy as path"), and files that another program gives only as data (an e-mail
 * attachment). No other text and no picture. The last action of the user decides: a file selected in the list or a typed
 * name empties the board (ui_picker.c). */
#include "picker.h"
#include "clip.h"
#include "clipboard_files.h"
#include "ui_pics.h"
#include "plat/plat.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BOARD_W 212.0f
#define BOARD_H 86.0f
#define THUMB   58.0f
enum { JOBS = 8, STACK = 3, DROPS = 11 };

typedef struct Item {
    wchar_t *path;
    char name[NAME_MAX_U8];
    uint64_t size, mtime;
    uint32_t attrs;
    bool other;                   /* not a type that the app asks for */
} Item;

static struct {
    Item *v;
    int n, cap;
    ClipboardFiles *jobs[JOBS];   /* files of other programs. A finished job keeps them on the disk */
    int n_jobs;
    bool reading;                 /* the last job is in work */
    int from;                     /* the first item of the last paste: the items from here land */
    double landed;                /* when, or 0 */
    bool push;                    /* the liquid gets a push in the next frame */
} B;

bool picker_board_on(void) { return picker.mode == PICK_OPEN || picker.mode == PICK_MANY; }
int picker_board_count(void) { return B.n; }
const wchar_t *picker_board_path(int i) { return B.v[i].path; }

void picker_board_name(char *out, int cap) {
    if (B.n == 1) snprintf(out, (size_t)cap, "%s", B.v[0].name);
    else snprintf(out, (size_t)cap, "%d files", B.n);
}

static void free_jobs(void) {
    int kept = 0;
    for (int i = 0; i < B.n_jobs; i++) {
        uint32_t err;
        if (clipboard_stage_done(B.jobs[i], &err)) clipboard_stage_free(B.jobs[i]);
        else { clipboard_stage_cancel(B.jobs[i]); B.jobs[kept++] = B.jobs[i]; }
    }
    B.n_jobs = kept;
}

static void drop_items(void) {
    for (int i = 0; i < B.n; i++) free(B.v[i].path);
    B.n = 0;
    B.landed = 0;
}

void picker_board_clear(void) {
    if (!B.n && !B.reading) return;
    drop_items();
    B.reading = false;
    free_jobs();
}

void picker_board_end(void) {
    if (picker.done && picker.result == 0) return;   /* the app reads the files now */
    picker_board_clear();
}

/* The app names the types that it wants. A file of a different type can still go to it, as with a typed name. */
static bool other_type(const wchar_t *leaf) {
    const Picker *p = &picker;
    if (p->pipe) {
        for (int i = 0; i < p->req.n_types; i++) {
            wchar_t *spec = p->req.types[i].spec ? w_dup_u8(p->req.types[i].spec) : NULL;
            bool fits = !spec || plat_shell_matches(leaf, spec);
            free(spec);
            if (fits) return false;
        }
        return p->req.n_types > 0;
    }
    return p->pattern[0] && !plat_shell_matches(leaf, p->pattern);
}

static bool push_item(const wchar_t *path) {
    PlatStat st;
    if (!plat_stat(path, &st) || (st.attrs & PLAT_ATTR_DIRECTORY)) return false;
    for (int i = 0; i < B.n; i++) if (!plat_path_cmp(B.v[i].path, path)) return true;
    if (B.n == B.cap) {
        int cap = B.cap ? B.cap * 2 : 16;
        Item *v = realloc(B.v, (size_t)cap * sizeof *v);
        if (!v) return false;
        B.v = v;
        B.cap = cap;
    }
    Item *it = &B.v[B.n];
    *it = (Item){ .path = w_dup(path), .size = st.size, .mtime = st.written, .attrs = st.attrs,
                  .other = other_type(path_leaf(path)) };
    if (!it->path) return false;
    u8_from_w(it->name, sizeof it->name, path_leaf(path), -1);
    B.n++;
    return true;
}

static bool put(Tab *t, const wchar_t *const *paths, int n) {
    Picker *p = &picker;
    int files = 0, folder = -1;
    for (int i = 0; i < n; i++) {
        uint32_t a = plat_attrs(paths[i]);
        if (a == PLAT_ATTR_INVALID) continue;
        if (a & PLAT_ATTR_DIRECTORY) folder = i;
        else files++;
    }
    if (!files) {
        if (folder >= 0 && n == 1) { tab_go(t, LOC_DIR, paths[folder], NULL); return true; }   /* as a typed folder */
        p->error = folder >= 0 ? "Choose files, not folders." : "File not found. Copy it again, then paste.";
        return false;
    }
    bool many = (p->options & PO_MANY) != 0;
    if (!many && files > 1) { p->error = "Choose just one item."; return false; }
    if (!many) drop_items();
    int from = B.n;
    for (int i = 0; i < n; i++) push_item(paths[i]);
    if (!B.n) { p->error = "File not found. Copy it again, then paste."; return false; }
    if (folder >= 0) app_toast("Added the files. Folders can't go on the board.");
    B.from = from < B.n ? from : 0;      /* the same file again: it lands again */
    B.landed = bare_time();
    B.push = true;
    tab_select_none(t);
    app.nav_side = false;                /* the next Enter is for Open */
    p->edited = false;
    p->error = NULL;
    p->replace[0] = 0;
    p->name[0] = 0;
    bare_focus(0);
    bare_wake();
    return true;
}

/* Text that is only paths of files, one on each line, as "Copy as path" gives. */
static int text_paths(const wchar_t *text, wchar_t ***out) {
    wchar_t *copy = w_dup(text), **v = NULL;
    int n = 0;
    bool ok = copy != NULL;
    for (wchar_t *s = copy, *next; ok && s && *s; s = next) {
        size_t len = wcscspn(s, L"\r\n");
        next = s + len + wcsspn(s + len, L"\r\n");
        s[len] = 0;
        while (*s == L' ' || *s == L'"') s++;
        for (len = wcslen(s); len && (s[len - 1] == L' ' || s[len - 1] == L'"'); ) s[--len] = 0;
        if (!*s) continue;
        wchar_t **more = plat_is_abs(s) && len < ADDR_MAX && plat_attrs(s) != PLAT_ATTR_INVALID ? realloc(v, (size_t)(n + 1) * sizeof *v) : NULL;
        if (more) v = more;
        ok = more && (v[n] = w_dup(s)) != NULL;
        if (ok) n++;
    }
    free(copy);
    if (!ok) { clip_free_list(v, n); v = NULL; n = 0; }
    *out = v;
    return n;
}

/* ---- paste and drop ------------------------------------------------------------------------------------------------- */

void picker_board_files(Tab *t, const wchar_t *const *paths, int n) { put(t, paths, n); }

static bool job_room(void) {
    if (!B.reading && B.n_jobs < JOBS) return true;
    picker.error = "Wait for the files of the other app, then try again.";
    return false;
}

static void job_start(ClipboardFiles *job) {
    if (!job) { picker.error = "Couldn't read the files from the other app."; return; }
    B.jobs[B.n_jobs++] = job;
    B.reading = true;
    picker.error = NULL;
    bare_wake_in(0.05f);
}

void picker_board_data(PlatClipData *data) { if (job_room()) job_start(clipboard_stage_files(data, app_wake)); }

void picker_board_paste(Tab *t) {
    wchar_t **list;
    int n = clip_get_files(&list, NULL, NULL);
    if (!n && clipboard_has_virtual_files()) { if (job_room()) job_start(clipboard_stage_paste(app_wake)); return; }
    if (!n) {
        wchar_t *text = clip_text_copy(NULL);
        n = text ? text_paths(text, &list) : 0;
        free(text);
    }
    if (n) put(t, (const wchar_t *const *)list, n);
    else picker.error = "The clipboard has no file. Copy a file, then paste.";
    clip_free_list(list, n);
}

/* Each frame: the files of another program are here. */
static void job_frame(Tab *t) {
    if (!B.reading) return;
    ClipboardFiles *job = B.jobs[B.n_jobs - 1];
    uint32_t err = 0;
    if (!clipboard_stage_done(job, &err)) { bare_wake_in(0.1f); return; }
    B.reading = false;
    int n = 0;
    const wchar_t *const *paths = clipboard_stage_paths(job, &n);
    if (!n || !put(t, paths, n)) {
        if (!n) picker.error = "Couldn't read the files from the other app.";
        clipboard_stage_free(job);
        B.n_jobs--;
    }
}

/* ---- the board ------------------------------------------------------------------------------------------------------- */

/* From 0 to 1 with one small bounce. */
static float settle(float s) { return s <= 0 ? 0 : 1 - expf(-9.0f * s) * cosf(16.0f * s); }
static float clamp01(float x) { return x < 0 ? 0 : x > 1 ? 1 : x; }

static void picture(const Item *it) {
    FsEntry e = { .name = it->name, .key = (const uint8_t *)"", .size = it->size, .mtime = it->mtime, .attrs = it->attrs,
                  .name_len = (uint16_t)strlen(it->name) };
    const char *dot = strrchr(it->name, '.');
    e.ext = dot && dot != it->name ? (uint16_t)(dot + 1 - it->name) : e.name_len;
    BareImage img = 0;
    int px = ((int)(THUMB * bare_pixel_scale()) + 63) / 64 * 64;
    if (ui_pic_class_shows(it->name + e.ext)) ui_file_picture(it->path, it->size, it->mtime, it->attrs, px, px, &img);
    bare_stack(.width = THUMB, .height = THUMB, .radius = L.liquid ? 12.0f : 5.0f, .color = L.sheet ? L.panel : L.bar, .border = 1,
               .border_color = L.edge, .align = BARE_CENTER, .justify = BARE_CENTER, .passthrough = true, .image = img,
               .image_fit = BARE_FIT_COVER, .shadow = BARE_SHADOW_SMALL) {
        if (!img) {
            BareImage icon = shell_big_icon(&e);
            if (icon) bare_box(.width = 38, .height = 38, .image = icon, .passthrough = true);
            else ui_icon(IC_DOC, 24, L.muted);
        }
    }
}

/* The last items of the board, one behind the other. s: the time since they landed, or -1 at rest. */
static void stack_of_items(float s) {
    int shown = B.n < STACK ? B.n : STACK;
    float step = 6, side = THUMB + step * (float)(shown - 1);
    bare_stack(.width = side, .height = THUMB, .passthrough = true) {
        for (int k = 0; k < shown; k++) {      /* the newest is in front, at the left */
            int i = B.n - shown + k;
            float in = 1, fade = 1, x = step * (float)(shown - 1 - k);
            if (s >= 0 && i >= B.from) {
                float own = s - 0.07f * (float)(i - (B.from > B.n - shown ? B.from : B.n - shown));
                in = settle(own);
                fade = clamp01(own / 0.1f);
            }
            float depth = 1 - 0.08f * (float)(shown - 1 - k);
            bare_stack(.id = BARE_IDI("pick_board_item", (uint32_t)i), .position = BARE_ABSOLUTE, .x = x, .y = 0, .width = THUMB,
                       .height = THUMB, .scale = depth * (0.3f + 0.7f * in), .offset = { 0, -34.0f * (1 - in) },
                       .opacity = fade > 0.01f ? fade : 0.01f, .passthrough = true) picture(&B.v[i]);
        }
    }
}

/* A ring that grows out of the board, and drops that jump from the place where the item fell. */
static void splash(float s) {
    float u = (s - 0.09f) / 0.55f;
    if (u <= 0 || u >= 1) return;
    float out = 1 - (1 - u) * (1 - u) * (1 - u);
    bare_box(.position = BARE_ABSOLUTE, .x = 0, .y = 0, .width = BOARD_W, .height = BOARD_H, .radius = L.liquid ? 18.0f : 6.0f,
             .border = 2, .border_color = L.accent, .opacity = 0.75f * (1 - u) + 0.01f, .scale = 1 + 0.1f * out, .passthrough = true);
    for (int i = 0; i < DROPS; i++) {
        float a = 3.14159f * (0.06f + 0.88f * (float)i / (DROPS - 1)), speed = 62.0f + 26.0f * (float)((i * 7) % 5) / 4;
        float size = (3.5f + (float)((i * 5) % 4)) * (1 - 0.6f * u);
        float x = 14 + THUMB / 2 + cosf(a) * speed * out, y = BOARD_H / 2 + 6 - sinf(a) * speed * out + 46 * u * u;
        bare_box(.position = BARE_ABSOLUTE, .x = x - size / 2, .y = y - size / 2, .width = size, .height = size, .radius = size / 2,
                 .color = L.accent, .opacity = (1 - u) * 0.9f + 0.01f, .passthrough = true);
    }
}

void picker_board_draw(Tab *t) {
    static UiVessel vessel;
    job_frame(t);
    BareId id = BARE_ID("pick_board");
    bool drag = ui_dnd_pointer(NULL), hot = ui_dnd_hot(id), calm = app.reduced_motion;
    float s = -1, hit = 0;
    if (B.landed && !calm) {
        s = (float)(bare_time() - B.landed);
        if (s > 1.1f) { B.landed = 0; s = -1; }
        else {
            float h = s - 0.09f;
            if (h > 0) hit = 0.05f * expf(-9 * h) * sinf(20 * h);   /* the board gives way under the item */
            bare_wake_in(0);
        }
    }
    BareGlass g = { 0 };
    if (L.glassy) {
        g = L.glass_side;
        ui_vessel(&vessel, &g, B.n ? 1.0f : hot ? 0.3f : 0, L.accent, 0.3f, B.push);
    }
    B.push = false;
    bool ready = !B.n && !B.reading && (clip_has_files() || clipboard_has_virtual_files());
    bool paste = false;
    char label[NAME_MAX_U8 + 32] = "";
    if (B.n) picker_board_name(label, NAME_MAX_U8);
    else snprintf(label, sizeof label, "%s", B.reading ? "Getting the files" : hot ? "Drop to choose" : drag ? "Drop here" : ready ? "Paste the copied file" : "Paste or drop a file");
    bare_stack(.width = BOARD_W, .height = BOARD_H, .scale = 1 - hit) {
        bare_row(.id = id, .width = BOARD_W, .height = BOARD_H, .pad = { 0, 10, 0, 14 }, .gap = 12, .align = BARE_CENTER,
                 .radius = L.liquid ? 18.0f : 6.0f, .glass = g, .color = hot ? L.hover : L.glassy ? BARE_CLEAR : L.field, .border = hot ? 2.0f : 1.0f,
                 .border_color = drag ? L.accent : L.hairline, .scale = hot ? 1.03f : 1.0f, .animate = L.ui, .focusable = true,
                 .hover = { .color = B.n ? BARE_CLEAR : L.hover }, .focus = { .border_color = L.accent },
                 .a11y = { .role = BARE_ROLE_BUTTON, .label = label, .help = "Puts the clipboard here, for the app to open." }) {
            BareState me = bare_this();
            ui_dnd_board_zone(id, me.rect);
            paste = !B.n && (me.clicked || (me.focused && bare_key_pressed(BARE_KEY_ENTER)));
            if (me.clicked && me.focused) bare_focus(0);
            if (B.n) {
                char size[64];
                uint64_t bytes = 0;
                bool other = false;
                for (int i = 0; i < B.n; i++) { bytes += B.v[i].size; other = other || B.v[i].other; }
                fmt_size(size, sizeof size, bytes);
                float words = s < 0 ? 1 : clamp01((s - 0.12f) / 0.2f);
                stack_of_items(s);
                bare_column(.width = BARE_GROW, .gap = 2, .pad = { 0, 18, 0, 0 }, .opacity = words + 0.01f, .offset = { 10 * (1 - words), 0 }, .passthrough = true) {
                    bare_text(label, .font = app.font, .size = 13, .weight = BARE_SEMIBOLD, .color = L.text, .max_lines = 2, .ellipsis = true);
                    bare_text(other ? "Other file type" : size, .font = app.font, .size = 12, .color = other ? L.warn : L.muted, .nowrap = true, .ellipsis = true);
                }
            } else {
                bare_stack(.width = 34, .height = 40, .align = BARE_CENTER, .justify = BARE_CENTER, .passthrough = true,
                           .offset = { 0, hot ? 4.0f : 0 }, .scale = hot ? 1.15f : 1.0f, .animate = L.ui)
                    ui_icon(hot ? IC_DOWNLOAD : IC_PASTE, 24, drag || ready ? L.accent : L.muted);
                bare_column(.width = BARE_GROW, .gap = 2, .passthrough = true) {
                    bare_text(label, .font = app.font, .size = 13, .weight = BARE_SEMIBOLD, .color = L.text, .max_lines = 2);
                    if (!drag && !B.reading) bare_text("Ctrl+V", .font = app.font, .size = 12, .color = L.muted, .nowrap = true);
                }
            }
        }
        if (B.n) bare_stack(.position = BARE_ABSOLUTE, .x = BOARD_W - L.btn - 2, .y = 2, .width = L.btn, .height = L.btn)
            if (ui_icon_button(BARE_ID("pick_board_x"), IC_CLOSE, true, "Remove from the board").clicked) {
                picker_board_clear();
                picker.name[0] = 0;
                picker.error = NULL;
            }
        if (s >= 0) splash(s);
    }
    if (paste && !B.reading) picker_board_paste(t);
}
