/* ui_vedit_sheets.c: the sheets of the video editor: Export, Close and Stop (see ui_vedit.h, and docs/plans/m13-export.md,
 * section 2.6). */
#include "plat/plat_text.h"
#include "ui_vedit.h"
#include "ui_commands.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const T_ORIGINAL = "The original file doesn't change.";
static const char *const T_REPLACE_NOTE = "The original goes to the " W_BIN ". Undo puts it back.";
static const char *const T_STOP_TITLE = "Stop the export?";
static const char *const T_STOP_BODY = "An export is running. If you close the window, it stops and no file is made.";

/* The export sheet. */
static struct {
    int what;                       /* VeditOut */
    int height;                     /* 0: as the video */
    int fps;                        /* 0: as the video */
    int sound;                      /* VeditSound */
    bool encode;
    bool replace;                   /* Where: Replace the original */
    int preset;
    char size_mb[16];
    char name[512];
    bool name_edited;
    char folder[NAME_MAX_U8];
    char estimate[64];
    char ext_note[96];              /* "The name ends in {ext}, ..." */
    int codec;                      /* Format: VeditCodec */
    bool no_gpu;                    /* Encoder: Processor (no graphics card) */
    char enc_note[200];             /* "Encoder: NVIDIA NVENC (graphics card)" */
    char err[300];
    VeditCopyCheck check;
    VeditReplaceCheck replace_check;
    uint64_t built_for;             /* the hash of the options of the last estimate */
    uint64_t built_scan;            /* the hash of the keyframe state of the last estimate */
    double built_at;
} X;

bool ui_vedit_sheet_open(void) { return V.sheet != SHEET_NONE; }

void ve_export_open(void) {
    X.check = vedit_copy_check(V.list);
    X.encode = X.check != VEDIT_COPY_OK;
    X.preset = VEDIT_BALANCED;
    X.what = VEDIT_OUT_VIDEO;
    X.height = X.fps = 0;
    snprintf(X.size_mb, sizeof X.size_mb, "50");
    X.built_for = ~0ull;
    X.err[0] = 0;
    X.name_edited = false;
    X.replace = false;
    X.name[0] = X.folder[0] = X.estimate[0] = X.ext_note[0] = X.enc_note[0] = 0;
    V.sheet = SHEET_EXPORT;
}

/* NULL when the name is good. Otherwise the message for the sheet. */
static const char *bad_name(const char *s) {
    static const char *const reserved[] = { "con", "prn", "aux", "nul" };
    if (!s[0]) return PLAT_ROOT_LEN == 1 ? "Enter a name without the character /" : "A name can't have these characters: \\ / : * ? \" < > |";
    for (const char *p = s; *p; p++)
        if (strchr(PLAT_NAME_BAD, *p)) return PLAT_ROOT_LEN == 1 ? "A name can't have the character /" : "A name can't have these characters: \\ / : * ? \" < > |";
    bool any_name = PLAT_ROOT_LEN == 1;      /* Linux has no names of devices */
    if (any_name) return NULL;
    /* The stem is the text before the first dot. Windows does not allow a device name as a stem. */
    size_t stem = strcspn(s, ".");
    while (stem > 0 && s[stem - 1] == ' ') stem--;
    for (size_t i = 0; i < sizeof reserved / sizeof *reserved; i++)
        if (stem == 3 && !_strnicmp(s, reserved[i], 3)) return W_OS " doesn't allow this name. Use another name.";
    if (stem == 4 && (!_strnicmp(s, "com", 3) || !_strnicmp(s, "lpt", 3)) && s[3] >= '1' && s[3] <= '9')
        return W_OS " doesn't allow this name. Use another name.";
    /* The extension and a number can go after the name: keep room for them in the 255 units of a leaf. */
    int units = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if ((*p & 0xC0) == 0x80) continue;
        units += *p >= 0xF0 ? 2 : 1;
    }
    if (units > 240) return "The name is too long. Use 240 characters or fewer.";
    return NULL;
}

/* The source of all clips (Replace needs one source). */
static int replace_source(void) { return V.list->nclips ? V.list->clips[0].source : 0; }

/* The options of the sheet as VeditOptions. name: the buffer for the typed name, or NULL for a free name. folder:
 * the buffer for the folder of a Replace (the folder of the source). With Replace the plan takes a free "(edited)"
 * name in that folder: the export uses it when the original can not go to the Recycle Bin. */
static VeditOptions sheet_options(wchar_t *name, int cap, wchar_t *folder, int fcap) {
    VeditOptions o = { 0 };
    o.what = (VeditOut)X.what;
    o.sound = (VeditSound)X.sound;
    o.encode = X.encode;
    if (X.encode || X.what == VEDIT_OUT_GIF) {
        o.height = X.height;
        o.fps_num = X.fps;
        o.fps_den = X.fps ? 1 : 0;
    }
    int64_t len = vedit_length(V.list);
    o.at_us = V.playhead < len ? V.playhead : len - 1;
    o.preset = (VeditPreset)X.preset;
    o.size_mb = atoi(X.size_mb);
    if (o.size_mb < 1) o.size_mb = 1;
    o.codec = (VeditCodec)X.codec;
    o.no_hardware = X.no_gpu;
    if (X.replace) {
        if (folder && path_parent(V.list->sources[replace_source()].path, folder, fcap)) o.folder = folder;
        return o;
    }
    if (name && X.name_edited && X.name[0]) {
        w_from_u8(name, cap, X.name, -1);
        o.name = name;
    }
    return o;
}

/* FNV-1a (nit a): the estimate is made again when a hash changes. */
#define FNV_START 14695981039346656037ull
static uint64_t fnv(uint64_t h, const void *data, size_t n) {
    const unsigned char *b = data;
    for (size_t i = 0; i < n; i++) {
        h ^= b[i];
        h *= 1099511628211ull;
    }
    return h;
}

/* The name, the folder, the estimate and the checks, again when the options, the typed name or the keyframes
 * change. A change of the keyframes only (a scan runs) makes the estimate again 4 times in a second at most. */
static void sheet_estimate(void) {
    VeditList *l = V.list;
    uint64_t key = FNV_START, scan = FNV_START;
    int size = atoi(X.size_mb);
    key = fnv(key, &X.what, sizeof X.what);
    key = fnv(key, &X.height, sizeof X.height);
    key = fnv(key, &X.fps, sizeof X.fps);
    key = fnv(key, &X.sound, sizeof X.sound);
    key = fnv(key, &X.encode, sizeof X.encode);
    key = fnv(key, &X.replace, sizeof X.replace);
    key = fnv(key, &X.preset, sizeof X.preset);
    key = fnv(key, &size, sizeof size);
    key = fnv(key, &X.codec, sizeof X.codec);
    key = fnv(key, &X.no_gpu, sizeof X.no_gpu);
    key = fnv(key, &V.caps.hw_tested, sizeof V.caps.hw_tested);
    key = fnv(key, &X.name_edited, sizeof X.name_edited);
    if (X.name_edited) key = fnv(key, X.name, strlen(X.name));
    key = fnv(key, &l->changes, sizeof l->changes);
    key = fnv(key, &l->on_keys, sizeof l->on_keys);
    for (int i = 0; i < l->nsources; i++) {
        int n = vedit_keys_count(l->sources[i].keys);
        bool done = vedit_keys_is_done(l->sources[i].keys);
        scan = fnv(scan, &n, sizeof n);
        scan = fnv(scan, &done, sizeof done);
    }
    if (key == X.built_for && scan == X.built_scan) return;
    if (key == X.built_for && bare_time() - X.built_at < 0.25) { bare_wake_in(0.25f); return; }
    X.built_for = key;
    X.built_scan = scan;
    X.built_at = bare_time();
    X.check = vedit_copy_check(l);
    if (X.check != VEDIT_COPY_OK) X.encode = true;
    X.replace_check = vedit_replace_check(l, X.encode);
    if (X.replace_check != VEDIT_REPLACE_OK) X.replace = false;
    /* A format with no encoder (HEVC with no card, or with Processor) goes back to H.264. While the cards are
     * tested, HEVC stays: the test can find an encoder. */
    VeditEnc pick[2];
    bool testing = V.caps_ok && !V.caps.hw_tested && !X.no_gpu;
    if (V.caps_ok && !testing && X.codec != VEDIT_H264 &&
        vedit_pick_encoders(&V.caps, (VeditCodec)X.codec, !X.no_gpu, pick, 2) == 0)
        X.codec = VEDIT_H264;
    VeditPlan *p = vedit_plan_new();
    if (!p) return;
    wchar_t name[512], folder[VEDIT_PATH];
    VeditOptions o = sheet_options(name, 512, folder, VEDIT_PATH);   /* the typed name too (nit b) */
    char err[300];
    X.ext_note[0] = 0;
    if (vedit_plan_build(l, &o, V.caps_ok ? &V.caps : NULL, V.ffmpeg, p, err, (int)sizeof err)) {
        if (!X.name_edited && !X.replace) u8_from_w(X.name, sizeof X.name, path_leaf(p->final_path), -1);
        wchar_t dir[VEDIT_PATH];
        if (path_parent(p->final_path, dir, VEDIT_PATH)) u8_from_w(X.folder, sizeof X.folder, dir, -1);
        char sz[32];
        fmt_size(sz, sizeof sz, p->estimated_bytes);
        if (X.what == VEDIT_OUT_FRAME) X.estimate[0] = 0;
        else snprintf(X.estimate, sizeof X.estimate, "About %s", sz);
        if (p->ext_changed && !X.replace) {
            const wchar_t *leaf = path_leaf(p->final_path), *dot = wcsrchr(leaf, L'.');
            char ext[32];
            u8_from_w(ext, sizeof ext, dot ? dot : L"", -1);
            snprintf(X.ext_note, sizeof X.ext_note, "The name ends in %s, because the video format needs it.", ext);
        }
        X.err[0] = 0;
        X.enc_note[0] = 0;
        if (X.what == VEDIT_OUT_VIDEO && !p->copy && p->nsteps) {
            char enc[96];
            vx_enc_text(p->steps[0].enc, enc, sizeof enc);
            if (testing) snprintf(X.enc_note, sizeof X.enc_note, "Encoder: %s. Testing the graphics card\xE2\x80\xA6",
                                  enc);
            else if (p->steps[0].alt) {
                const VeditEncInfo *next = vedit_enc_info(p->steps[0].alt->enc);
                snprintf(X.enc_note, sizeof X.enc_note, "Encoder: %s. If it fails, %s takes over.", enc,
                         next ? next->label : "the next encoder");
            } else snprintf(X.enc_note, sizeof X.enc_note, "Encoder: %s.", enc);
        }
        vedit_plan_free(p);
    } else {
        /* HEVC or AV1 while the cards are tested: the test can still find an encoder. */
        if (testing && X.encode && X.codec != VEDIT_H264)
            snprintf(X.err, sizeof X.err, "The graphics card test is still running. Try again in a moment.");
        else snprintf(X.err, sizeof X.err, "%s", err);
        X.estimate[0] = 0;
        X.enc_note[0] = 0;
    }
    free(p);
}

/* Export: the plan goes to the queue (ui_vedit_export.c) and the sheet closes at once. */
static void export_start(void) {
    const char *name_err = X.replace ? NULL : bad_name(X.name);
    if (name_err) {
        snprintf(X.err, sizeof X.err, "%s", name_err);
        return;
    }
    wchar_t name[512], folder[VEDIT_PATH];
    VeditOptions o = sheet_options(name, 512, folder, VEDIT_PATH);
    VeditPlan *p = vedit_plan_new();
    if (!p) { app_toast("There isn't enough memory."); return; }
    char err[300];
    if (!vedit_plan_build(V.list, &o, V.caps_ok ? &V.caps : NULL, V.ffmpeg, p, err, (int)sizeof err)) {
        snprintf(X.err, sizeof X.err, "%s", err);
        free(p);
        return;
    }
    if (!vx_enqueue(p, X.replace, V.ffprobe)) {   /* the queue is full: the message tells it */
        vedit_plan_free(p);
        free(p);
        return;
    }
    V.saved = false;
    X.err[0] = 0;
    V.sheet = SHEET_NONE;
    V.focus_next = 3;
}

/* A row of choices. Returns true when *value changed. */
static bool choices(const char *group, BareId base, const char *const *labels, const int *values, int n, int *value) {
    bool hit = false;
    bare_row(.gap = 6, .align = BARE_CENTER, .a11y = { .role = BARE_ROLE_GROUP, .label = group }) {
        bare_row(.width = 74) { ve_small_text(group, L.muted); }
        for (int i = 0; i < n; i++)
            if (ve_chip(base + (BareId)i, labels[i], *value == values[i], true, i + 1, n, NULL)) { *value = values[i]; hit = true; }
    }
    return hit;
}

static void size_rows(void) {
    static const char *const gl[4] = { "480p", "720p", "360p", "240p" }, *const gfl[4] = { "15", "10", "20", "25" };
    static const int gh[4] = { 0, 720, 360, 240 }, gf[4] = { 0, 10, 20, 25 };
    if (X.what == VEDIT_OUT_GIF) {
        choices("Size", BARE_ID("ve_gsize"), gl, gh, 4, &X.height);
        choices("Frames/s", BARE_ID("ve_gfps"), gfl, gf, 4, &X.fps);
        return;
    }
    static const int heights[] = { 2160, 1440, 1080, 720, 480 };
    static const char *const hl[] = { "4K", "1440p", "1080p", "720p", "480p" };
    const char *labels[6] = { "As the video" };
    int values[6] = { 0 }, n = 1, w, h;
    vedit_canvas(V.list, &w, &h);
    for (int i = 0; i < 5; i++) if (heights[i] < h || heights[i] == X.height) { labels[n] = hl[i]; values[n++] = heights[i]; }
    if (n > 1) choices("Size", BARE_ID("ve_hsize"), labels, values, n, &X.height);
    static const char *const fl[5] = { "As the video", "24", "25", "30", "60" };
    static const int fv[5] = { 0, 24, 25, 30, 60 };
    choices("Frames/s", BARE_ID("ve_fps"), fl, fv, 5, &X.fps);
}

static void export_sheet(void) {
    sheet_estimate();
    int pressed = 0;   /* 1 Export, 2 Cancel */
    if (V.esc_now) pressed = 2;
    bare_stack(.id = BARE_ID("vedit_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
               .a11y = { .role = BARE_ROLE_DIALOG, .label = "Export video" }, .align = BARE_CENTER,
               .justify = BARE_CENTER, .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110)) {
        bare_column(.id = BARE_ID("vedit_sheet"), .width = 540, .padding = 22, .gap = 12, .max_height = bare_window_size().y - 24, .scroll = BARE_SCROLL_Y, .radius = L.liquid ? 26.0f : 8.0f,
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_CLEAR : L.bar,
                    .border = 1, .border_color = L.edge, .shadow = L.float_shadow, .animate = L.ui) {
            bare_text("Export video", .font = app.font, .size = 16, .weight = BARE_SEMIBOLD, .color = L.text,
                      .shadow = L.text_shadow);
            static const char *const what[VEDIT_OUTS] = { "Video", "Sound only", "GIF", "Picture" };
            bare_row(.gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "What" }) {
                for (int i = 0; i < VEDIT_OUTS; i++) {
                    bool can = i != VEDIT_OUT_GIF || ve_can(VEDIT_NO_GIF);
                    if (ve_chip(BARE_IDI("ve_what", i), what[i], X.what == i, can, i + 1, VEDIT_OUTS, NULL) && X.what != i) {
                        X.what = i;
                        X.height = X.fps = 0;
                        X.replace = false;
                        X.name_edited = false;   /* the name gets the extension of the new kind */
                    }
                }
            }
            if (X.what == VEDIT_OUT_SOUND) {
                static const char *const sounds[VEDIT_SOUNDS] = { "MP3", "M4A", "WAV" };
                bare_row(.gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Format" }) {
                    for (int i = 0; i < VEDIT_SOUNDS; i++) {
                        bool can = i != VEDIT_MP3 || !V.caps_ok || !V.caps.no_mp3;
                        if (!can && X.sound == i) X.sound = VEDIT_M4A;
                        if (ve_chip(BARE_IDI("ve_sound", i), sounds[i], X.sound == i, can, i + 1, VEDIT_SOUNDS, NULL)) {
                            X.sound = i;
                            X.name_edited = false;
                        }
                    }
                }
            } else if (X.what == VEDIT_OUT_GIF) size_rows();
            else if (X.what == VEDIT_OUT_FRAME) {
                char at[32], text[80];
                vedit_fmt_time(at, sizeof at, V.playhead);
                snprintf(text, sizeof text, "The picture at the playhead, %s.", at);
                ve_small_text(text, L.muted);
            } else {
                bool copy_ok = X.check == VEDIT_COPY_OK;
                const char *why = copy_ok ? NULL : vedit_copy_check_text(X.check);
                bare_row(.gap = 8, .a11y = { .role = BARE_ROLE_GROUP, .label = "How" }) {
                    if (ve_chip(BARE_ID("ve_how_copy"), "Copy (no quality loss)", !X.encode, copy_ok, 1, 2, why)) {
                        X.encode = false;
                        if (!X.name_edited) X.built_for = ~0ull;
                    }
                    if (ve_chip(BARE_ID("ve_how_encode"), "Encode again", X.encode, true, 2, 2, NULL)) X.encode = true;
                }
                if (why && why[0]) bare_text(why, .font = app.font, .size = 12, .color = L.muted, .shadow = L.text_shadow);
                if (X.encode) {
                    size_rows();
                    static const char *const presets[4] = { "High quality", "Balanced", "Small file", "Fit a size" };
                    bare_row(.gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Quality" }) {
                        for (int i = 0; i < 4; i++)
                            if (ve_chip(BARE_IDI("ve_preset", i), presets[i], X.preset == i, true, i + 1, 4, NULL)) X.preset = i;
                    }
                    /* Format and encoder (docs/notes/video-editor.md, section "Hardware export") */
                    bool testing = V.caps_ok && !V.caps.hw_tested;
                    static const char *const formats[VEDIT_CODECS] = { "H.264", "HEVC", "AV1" };
                    bare_row(.gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Format" }) {
                        for (int i = 0; i < VEDIT_CODECS; i++) {
                            VeditEnc pk[2];
                            bool can = !V.caps_ok || vedit_pick_encoders(&V.caps, (VeditCodec)i, !X.no_gpu, pk, 2) > 0 ||
                                       (testing && !X.no_gpu);
                            const char *help = can ? NULL : X.no_gpu ? "The processor has no encoder for this format."
                                                                     : W_PC " has no encoder for this format.";
                            if (ve_chip(BARE_IDI("ve_codec", i), formats[i], X.codec == i, can, i + 1, VEDIT_CODECS, help))
                                X.codec = i;
                        }
                    }
                    VeditEnc hw[2];
                    bool gpu_ok = V.caps_ok && V.caps.hw_tested &&
                                  vedit_pick_encoders(&V.caps, (VeditCodec)X.codec, true, hw, 1) == 1 && vedit_enc_hardware(hw[0]);
                    const char *gpu_why = gpu_ok ? NULL : testing ? "Testing the graphics card\xE2\x80\xA6"
                                                                  : "This PC has no graphics card that can encode this format.";
                    bare_row(.gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Encoder" }) {
                        if (ve_chip(BARE_ID("ve_gpu_on"), "Graphics card", !X.no_gpu && gpu_ok, gpu_ok, 1, 2, gpu_why))
                            X.no_gpu = false;
                        if (ve_chip(BARE_ID("ve_gpu_off"), "Processor", X.no_gpu || !gpu_ok, true, 2, 2, NULL)) X.no_gpu = true;
                    }
                    if (X.enc_note[0]) ve_small_text(X.enc_note, L.muted);
                    if (X.preset == VEDIT_SIZE) {
                        bare_column(.gap = 3) {
                            ve_small_text("Size (MB)", L.muted);
                            BareBox box = ve_field_box();
                            BareTextStyle ts = ve_field_text();
                            bare_input(X.size_mb, sizeof X.size_mb, .id = BARE_ID("ve_size"), .label = "Size (MB)",
                                       .style = &box, .text_style = &ts, .caret = L.accent, .width = 120);
                        }
                    }
                }
            }
            /* Where: a new file, or in place of the original (docs/plans/m13-export.md, section 2.6) */
            bool replace_ok = X.replace_check == VEDIT_REPLACE_OK;
            const char *rwhy = replace_ok ? NULL : vedit_replace_check_text(X.replace_check);
            if (X.what != VEDIT_OUT_VIDEO) rwhy = NULL;
            else bare_row(.gap = 8, .a11y = { .role = BARE_ROLE_GROUP, .label = "Where" }) {
                if (ve_chip(BARE_ID("ve_where_new"), "Save as a new file", !X.replace, true, 1, 2, NULL)) X.replace = false;
                if (ve_chip(BARE_ID("ve_where_replace"), "Replace the original", X.replace, replace_ok, 2, 2, rwhy))
                    X.replace = true;
            }
            if (rwhy && rwhy[0]) bare_text(rwhy, .font = app.font, .size = 12, .color = L.muted, .shadow = L.text_shadow);
            bare_column(.width = BARE_GROW, .gap = 3) {
                ve_small_text("Name", L.muted);
                BareBox box = ve_field_box();
                if (X.replace) {   /* the name of the original; it can not be changed */
                    char orig[256];
                    u8_from_w(orig, sizeof orig, path_leaf(V.list->sources[replace_source()].path), -1);
                    bare_row(.width = 496, .padding = box.padding, .radius = box.radius, .color = L.field, .border = 1,
                             .border_color = L.field_border, .opacity = 0.7f,
                             .a11y = { .role = BARE_ROLE_TEXT, .label = "Name", .value = orig }) {
                        bare_text(orig, .font = app.font, .size = 13, .color = L.text, .nowrap = true, .ellipsis = true);
                    }
                } else {
                    BareTextStyle ts = ve_field_text();
                    BareState s = bare_input(X.name, sizeof X.name, .id = BARE_ID("ve_name"), .label = "Name",
                                             .style = &box, .text_style = &ts, .caret = L.accent, .width = 496);
                    if (s.changed) X.name_edited = true;
                    if (s.submitted) pressed = 1;
                }
            }
            if (X.ext_note[0]) ve_small_text(X.ext_note, L.muted);
            char folder[NAME_MAX_U8 + 16];
            snprintf(folder, sizeof folder, "Folder: %s", X.folder);
            bare_text(folder, .font = app.font, .size = 12, .color = L.muted, .shadow = L.text_shadow, .nowrap = true,
                      .ellipsis = true);
            if (X.estimate[0]) ve_small_text(X.estimate, L.muted);
            ve_small_text(X.replace ? T_REPLACE_NOTE : T_ORIGINAL, L.text);
            if (X.err[0]) bare_text(X.err, .font = app.font, .size = 12, .color = L.danger, .shadow = L.text_shadow);
            bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
                if (ui_button(BARE_ID("ve_cancel"), 0, "Cancel", true, false).clicked) pressed = 2;
                if (ui_button(BARE_ID("ve_go"), 0, "Export", true, true).clicked) pressed = 1;
            }
        }
    }
    if (pressed == 1) export_start();
    else if (pressed == 2) { V.sheet = SHEET_NONE; V.focus_next = 3; }
}

/* "Stop the export?": the window closes while exports run or wait. */
static void stop_sheet(void) {
    int pressed = 0;   /* 1 Stop and close, 2 Keep exporting */
    if (V.esc_now) pressed = 2;
    bare_stack(.id = BARE_ID("vedit_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
               .a11y = { .role = BARE_ROLE_DIALOG, .label = T_STOP_TITLE }, .align = BARE_CENTER,
               .justify = BARE_CENTER, .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110)) {
        bare_column(.id = BARE_ID("vedit_stop_sheet"), .width = 460, .padding = 22, .gap = 14,
                    .radius = L.liquid ? 26.0f : 8.0f, .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },
                    .color = L.liquid ? BARE_CLEAR : L.bar, .border = 1, .border_color = L.edge,
                    .shadow = L.float_shadow, .animate = L.ui) {
            ui_icon(IC_WARN, 20, L.accent);
            bare_text(T_STOP_TITLE, .font = app.font, .size = 16, .weight = BARE_SEMIBOLD, .color = L.text,
                      .shadow = L.text_shadow);
            bare_text(T_STOP_BODY, .font = app.font, .size = L.font, .color = L.muted, .shadow = L.text_shadow);
            bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
                if (ui_button(BARE_ID("ve_keep_export"), 0, "Keep exporting", true, true).clicked) pressed = 2;
                if (ui_button(BARE_ID("ve_stop_close"), 0, "Stop and close", true, false).clicked) pressed = 1;
            }
        }
    }
    if (!pressed) return;
    V.sheet = SHEET_NONE;
    if (pressed == 2) return;
    if (vx_busy()) vx_stop(true);   /* the window closes; ui_vedit_quit joins the export and its clean-up */
    ve_window_close_edit();
}

/* What waited for the answer: the close of the edit, another video, the window or a restore. */
void ve_do_then(void) {
    int then = V.then;
    V.then = THEN_NONE;
    ve_edit_free();
    if (then == THEN_OPEN) ve_edit_start(V.then_path);
    else if (then == THEN_WINDOW) ui_coder_window_close();   /* the documents of the code editor ask next */
    else if (then == THEN_RESTORE) vp_restore();
}

static void close_sheet(void) {
    int pressed = 0;   /* 1 Save, 2 Keep editing, 3 Don't save */
    if (V.esc_now) pressed = 2;
    bare_stack(.id = BARE_ID("vedit_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
               .a11y = { .role = BARE_ROLE_DIALOG, .label = "Save the edit?" }, .align = BARE_CENTER,
               .justify = BARE_CENTER, .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110)) {
        bare_column(.id = BARE_ID("vedit_close_sheet"), .width = 460, .padding = 22, .gap = 14,
                    .radius = L.liquid ? 26.0f : 8.0f, .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },
                    .color = L.liquid ? BARE_CLEAR : L.bar, .border = 1, .border_color = L.edge,
                    .shadow = L.float_shadow, .animate = L.ui) {
            ui_icon(IC_WARN, 20, L.accent);
            bare_text("Save the edit?", .font = app.font, .size = 16, .weight = BARE_SEMIBOLD, .color = L.text,
                      .shadow = L.text_shadow);
            bare_text("A project keeps your cuts, titles and music, so you can go on later. The video files don't change.",
                      .font = app.font, .size = L.font, .color = L.muted, .shadow = L.text_shadow);
            bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
                if (ui_button(BARE_ID("ve_keep"), 0, "Keep editing", true, false).clicked) pressed = 2;
                if (ui_button(BARE_ID("ve_close_go"), 0, "Don't save", true, false).clicked) pressed = 3;
                if (ui_button(BARE_ID("ve_close_save"), 0, "Save", true, true).clicked) pressed = 1;
            }
        }
    }
    if (!pressed) return;
    V.sheet = SHEET_NONE;
    if (pressed == 1) vp_save_then();
    else if (pressed == 3) ve_do_then();
    else { V.then = THEN_NONE; V.focus_next = 3; }
}

void ui_vedit_sheet(void) {
    if (V.sheet == SHEET_EXPORT && ve_have_edit()) export_sheet();
    else if (V.sheet == SHEET_CLOSE && ve_have_edit()) close_sheet();
    else if (V.sheet == SHEET_STOP) stop_sheet();
    else V.sheet = SHEET_NONE;
}
